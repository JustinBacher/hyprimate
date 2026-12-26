#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <GLES3/gl3.h>

#include "Gles2ParityTestHarness.hpp"
#include "Gles2SpirvTestHarness.hpp"
#include "shader/Gles2Compiler.hpp"
#include "shader/Gles2MrtSplit.hpp"

namespace {
    using namespace hyprimate::shader;
    using gles2_test::check;
    using gles2_test::compile_fragment;
    using gles2_test::compile_vertex;
    using gles2_test::EglContext;
    using gles2_test::RenderStatus;
    constexpr unsigned WIDTH = 4;
    constexpr unsigned HEIGHT = 4;
    constexpr std::size_t ATTACHMENT_BYTES = WIDTH * HEIGHT * 4;
    constexpr std::size_t TOTAL_ATTACHMENT_BYTES = 2 * ATTACHMENT_BYTES;
    constexpr float SCALE = 0.5F;

    // Finds the id OpName assigns to `name` in a SPIR-V word stream.
    [[nodiscard]] std::uint32_t named_id(
        const std::vector<std::uint32_t> &spirv, std::string_view name) {
        std::size_t offset = 5;
        while (offset < spirv.size()) {
            const std::uint32_t word = spirv[offset];
            const std::uint32_t wordCount = word >> 16;
            const std::uint32_t opcode = word & 0xffff;
            if (wordCount == 0 || offset + wordCount > spirv.size())
                throw std::runtime_error("test SPIR-V stream is truncated");
            if (opcode == 5 /* OpName */ && wordCount >= 3) {
                std::string candidate;
                for (std::uint32_t index = 2; index < wordCount; ++index) {
                    const std::uint32_t chunk = spirv[offset + index];
                    for (unsigned byte = 0; byte < 4; ++byte) {
                        const char value = static_cast<char>((chunk >> (byte * 8)) & 0xff);
                        if (value == '\0') break;
                        candidate.push_back(value);
                    }
                }
                if (candidate == name) return spirv[offset + 1];
            }
            offset += wordCount;
        }
        throw std::runtime_error("no SPIR-V name matches " + std::string{name});
    }

    // glslang mangles function names with their parameter types; match by prefix.
    [[nodiscard]] std::uint32_t named_id_prefix(
        const std::vector<std::uint32_t> &spirv, std::string_view name) {
        std::size_t offset = 5;
        while (offset < spirv.size()) {
            const std::uint32_t word = spirv[offset];
            const std::uint32_t wordCount = word >> 16;
            const std::uint32_t opcode = word & 0xffff;
            if (wordCount == 0 || offset + wordCount > spirv.size())
                throw std::runtime_error("test SPIR-V stream is truncated");
            if (opcode == 5 /* OpName */ && wordCount >= 3) {
                std::string candidate;
                for (std::uint32_t index = 2; index < wordCount; ++index) {
                    const std::uint32_t chunk = spirv[offset + index];
                    for (unsigned byte = 0; byte < 4; ++byte) {
                        const char value = static_cast<char>((chunk >> (byte * 8)) & 0xff);
                        if (value == '\0') break;
                        candidate.push_back(value);
                    }
                }
                if (candidate.starts_with(name)) return spirv[offset + 1];
            }
            offset += wordCount;
        }
        throw std::runtime_error("no SPIR-V name starts with " + std::string{name});
    }

    [[nodiscard]] bool contains_id(const std::vector<std::uint32_t> &spirv, std::uint32_t id) {
        return std::find(spirv.begin(), spirv.end(), id) != spirv.end();
    }

    // Smoke advect/dye shape: two outputs written unconditionally from the
    // same shared computation, plus one uniform feeding only the second
    // output so the split can be checked for dead-computation removal.
    constexpr const char *TWO_OUTPUT_SHADER = R"(#version 310 es
precision highp float;
uniform float u_scale;
uniform float u_dead_only;
layout(location = 0) out vec4 predicted;
layout(location = 1) out vec4 predicted_age;
float shared_term(float t) { return t - floor(t); }
void main() {
    vec2 uv = gl_FragCoord.xy * u_scale;
    float field = shared_term(uv.x + 0.5 * uv.y);
    predicted = vec4(field, field * 0.5, uv.x, uv.y);
    predicted_age = vec4(u_dead_only * field, 1.0 - field, 0.25, 0.75);
}
)";

    void split_two_outputs_remaps_and_prunes() {
        const auto spirv = compile_fragment(TWO_OUTPUT_SHADER);
        const auto split = split_gles2_mrt(spirv);
        check(static_cast<bool>(split), split ? "" : split.error());
        check(split->size() == 2, "the two-output shader splits into two variants");
        check(split->at(0).location == 0 && split->at(0).name == "predicted",
            "variant 0 maps to location 0 named 'predicted'");
        check(split->at(1).location == 1 && split->at(1).name == "predicted_age",
            "variant 1 maps to location 1 named 'predicted_age'");

        const std::uint32_t scaleId = named_id(spirv, "u_scale");
        const std::uint32_t deadId = named_id(spirv, "u_dead_only");
        const std::uint32_t sharedFunction = named_id_prefix(spirv, "shared_term");
        const std::uint32_t ageVariable = named_id(spirv, "predicted_age");

        check(contains_id(split->at(0).spirv, scaleId) &&
                  contains_id(split->at(0).spirv, sharedFunction),
            "variant 0 keeps the shared computation");
        check(!contains_id(split->at(0).spirv, deadId),
            "variant 0 removes the computation feeding only the dropped output");
        check(!contains_id(split->at(0).spirv, ageVariable),
            "variant 0 removes the dropped output variable");
        check(contains_id(split->at(1).spirv, deadId) && contains_id(split->at(1).spirv, scaleId) &&
                  contains_id(split->at(1).spirv, sharedFunction),
            "variant 1 keeps every computation its output needs");

        for (const auto &variant : *split) {
            const auto translated = translate_gles2(variant.spirv, Gles2Stage::Fragment);
            check(static_cast<bool>(translated), translated ? "" : translated.error());
            // A single location-0 output is the ESSL 1.00 single color write;
            // SPIRV-Cross renders it as gl_FragData[0] (older versions as
            // gl_FragColor). Both are valid; neither needs GL_EXT_draw_buffers.
            check(translated->source.find("gl_FragData[0]") != std::string::npos ||
                      translated->source.find("gl_FragColor") != std::string::npos,
                "a single-output variant translates to the single color output");
            check(std::find(translated->required_extensions.begin(),
                      translated->required_extensions.end(),
                      "GL_EXT_draw_buffers") == translated->required_extensions.end(),
                "a single-output variant does not require draw buffers");
        }
    }

    void decline_unsafe_constructs() {
        struct DeclineCase {
            const char *source;
            std::string_view expected;
            const char *label;
        };
        const std::array<DeclineCase, 5> cases = {{
            {R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 first;
layout(location = 1) out vec4 second;
void main() {
    if (gl_FragCoord.x < 0.5) discard;
    first = vec4(1.0);
    second = vec4(0.0);
}
)",
                "discard",
                "discard"},
            {R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 first;
layout(location = 1) out vec4 second;
void main() {
    gl_FragDepth = 0.5;
    first = vec4(1.0);
    second = vec4(0.0);
}
)",
                "gl_FragDepth",
                "gl_FragDepth"},
            {R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 first;
layout(location = 1) out vec4 second;
layout(binding = 0, rgba8) writeonly uniform highp image2D sink;
void main() {
    imageStore(sink, ivec2(0), vec4(1.0));
    first = vec4(1.0);
    second = vec4(0.0);
}
)",
                "image",
                "image write"},
            // glslang's OpenGL client rejects atomic_uint block members in the
            // fragment stage, so the side-effect decline is exercised through a
            // plain buffer store; the analyzer still declines atomics.
            {R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 first;
layout(location = 1) out vec4 second;
layout(binding = 0) buffer Counter { float value; } counter;
void main() {
    counter.value = 1.0;
    first = vec4(1.0);
    second = vec4(0.0);
}
)",
                "buffer",
                "buffer write"},
            {R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 first;
void main() { first = vec4(1.0); }
)",
                "more than one output",
                "single output"},
        }};
        for (const auto &test_case : cases) {
            const auto result = split_gles2_mrt(compile_fragment(test_case.source));
            check(!result, std::string{test_case.label} + " must decline the split");
            check(result.error().find(test_case.expected) != std::string::npos,
                std::string{test_case.label} + " decline names its reason");
        }

        const auto vertex = compile_vertex(R"(#version 310 es
precision highp float;
void main() { gl_Position = vec4(0.0); }
)");
        const auto vertexResult = split_gles2_mrt(vertex);
        check(!vertexResult, "a vertex module declines the split");
        check(vertexResult.error().find("Fragment") != std::string::npos,
            "the vertex-stage decline names the execution model");
    }

    [[nodiscard]] GLuint link_gl_program(const char *vertex_source, const char *fragment_source) {
        return gles2_test::link_gl_program(vertex_source, fragment_source, [](GLuint program) {
            glBindAttribLocation(program, 0, "a_vertex_id");
        });
    }

    struct VertexState {
        GLuint buffer = 0;
        bool enabled = false;

        ~VertexState() {
            if (buffer != 0) glDeleteBuffers(1, &buffer);
        }

        void draw() {
            constexpr std::array<float, 4> vertexIds = {0.0F, 1.0F, 2.0F, 3.0F};
            glGenBuffers(1, &buffer);
            glBindBuffer(GL_ARRAY_BUFFER, buffer);
            glBufferData(GL_ARRAY_BUFFER, sizeof(vertexIds), vertexIds.data(), GL_STATIC_DRAW);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 1, GL_FLOAT, GL_FALSE, 0, nullptr);
            enabled = true;
        }

        void stop() {
            if (!enabled) return;
            glDisableVertexAttribArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glDeleteBuffers(1, &buffer);
            buffer = 0;
            enabled = false;
        }
    };

    void draw_full_screen() {
        glViewport(0, 0, WIDTH, HEIGHT);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_DITHER);
        glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glFinish();
    }

    void read_attachment(std::array<std::uint8_t, ATTACHMENT_BYTES> &pixels) {
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        check(glGetError() == GL_NO_ERROR, "attachment readback failed");
    }

    // GLES 3.0 reference fragment: the same MRT shader the split variants are
    // derived from, rendered natively into two color attachments.
    constexpr const char *REFERENCE_VERTEX = R"(#version 300 es
precision highp float;
in float a_vertex_id;
void main() {
    float x = mod(a_vertex_id, 2.0);
    float y = mod(floor(a_vertex_id / 2.0), 2.0);
    gl_Position = vec4(vec2(x, y) * 2.0 - 1.0, 0.0, 1.0);
}
)";

    constexpr const char *ES2_VERTEX = R"(precision highp float;
attribute float a_vertex_id;
void main() {
    float x = mod(a_vertex_id, 2.0);
    float y = mod(floor(a_vertex_id / 2.0), 2.0);
    gl_Position = vec4(vec2(x, y) * 2.0 - 1.0, 0.0, 1.0);
}
)";

    [[nodiscard]] RenderStatus render_reference(
        std::array<std::uint8_t, TOTAL_ATTACHMENT_BYTES> &attachments) {
        const EglContext context{3, WIDTH, HEIGHT};
        if (!context.valid) return RenderStatus::NoContext;
        std::string fragment{TWO_OUTPUT_SHADER};
        // The same shader body is used by both render lanes; only the version differs.
        fragment.replace(sizeof("#version ") - 1, 3, "300");
        const GLuint program = link_gl_program(REFERENCE_VERTEX, fragment.c_str());
        if (program == 0) return RenderStatus::Failure;
        GLuint textures[2] = {};
        glGenTextures(2, textures);
        for (GLuint index = 0; index < 2; ++index) {
            glBindTexture(GL_TEXTURE_2D, textures[index]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(
                GL_TEXTURE_2D, 0, GL_RGBA8, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        }
        GLuint framebuffer = 0;
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[0], 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, textures[1], 0);
        const GLenum buffers[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
        glDrawBuffers(2, buffers);
        glUseProgram(program);
        const GLint scale = glGetUniformLocation(program, "u_scale");
        check(scale >= 0, "reference program lacks u_scale");
        glUniform1f(scale, SCALE);
        VertexState vertices;
        vertices.draw();
        draw_full_screen();
        vertices.stop();
        // Read each color attachment of the MRT framebuffer explicitly.
        std::array<std::uint8_t, ATTACHMENT_BYTES> first{};
        std::array<std::uint8_t, ATTACHMENT_BYTES> second{};
        glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        read_attachment(first);
        glReadBuffer(GL_COLOR_ATTACHMENT1);
        read_attachment(second);
        std::copy(first.begin(), first.end(), attachments.begin());
        std::copy(second.begin(), second.end(), attachments.begin() + ATTACHMENT_BYTES);
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteTextures(2, textures);
        glDeleteProgram(program);
        return RenderStatus::Success;
    }

    [[nodiscard]] int runtime_equivalence(const char *executable) {
        const auto reference = gles2_test::es3_reference<TOTAL_ATTACHMENT_BYTES>(executable);
        if (!reference) return 77;
        const auto spirv = compile_fragment(TWO_OUTPUT_SHADER);
        const auto split = split_gles2_mrt(spirv);
        check(static_cast<bool>(split), split ? "" : split.error());
        const EglContext context{2, WIDTH, HEIGHT};
        if (!context.valid) return 77;
        // Real-context tests report the driver version so a harness can tell a
        // genuine GLES 2.0 result from a fallback skip.
        const char *const glVersion = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        std::cerr << "GL_VERSION: " << (glVersion ? glVersion : "?") << '\n';
        for (std::size_t index = 0; index < split->size(); ++index) {
            const auto translated = translate_gles2(split->at(index).spirv, Gles2Stage::Fragment);
            check(static_cast<bool>(translated), translated ? "" : translated.error());
            const GLuint program = link_gl_program(ES2_VERTEX, translated->source.c_str());
            if (program == 0)
                throw std::runtime_error(
                    "split variant " + std::to_string(index) +
                    " did not compile and link as ESSL 1.00 on the GLES 2 context");
            glUseProgram(program);
            const GLint scale = glGetUniformLocation(program, "u_scale");
            check(scale >= 0, "variant program lacks u_scale");
            glUniform1f(scale, SCALE);
            VertexState vertices;
            vertices.draw();
            draw_full_screen();
            vertices.stop();
            std::array<std::uint8_t, ATTACHMENT_BYTES> pixels{};
            read_attachment(pixels);
            glDeleteProgram(program);
            const auto offset = index * ATTACHMENT_BYTES;
            check(std::equal(pixels.begin(), pixels.end(), reference->begin() + offset),
                "split variant " + std::to_string(index) +
                    " rendered bytes differ from the MRT attachment of the same location");
        }
        return EXIT_SUCCESS;
    }
}  // namespace

int main(int argc, char *const *argv) {
    if (argc > 1 && std::string_view{argv[1]} == "--gles3-reference")
        return gles2_test::run_es3_reference_process<TOTAL_ATTACHMENT_BYTES>(render_reference);
    if (!glslang::InitializeProcess()) {
        std::cerr << "glslang process initialization failed\n";
        return EXIT_FAILURE;
    }
    int result = EXIT_SUCCESS;
    try {
        split_two_outputs_remaps_and_prunes();
        decline_unsafe_constructs();
        result = runtime_equivalence(argv[0]);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        result = EXIT_FAILURE;
    }
    glslang::FinalizeProcess();
    return result;
}
