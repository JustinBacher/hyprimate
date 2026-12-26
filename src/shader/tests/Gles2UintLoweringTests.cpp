#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <GLES3/gl3.h>

#include "Gles2ParityTestHarness.hpp"
#include "Gles2SpirvTestHarness.hpp"
#include "shader/Gles2Compiler.hpp"

namespace {
    using hyprimate::shader::gles2_test::check;
    using hyprimate::shader::gles2_test::compile_fragment;
    using hyprimate::shader::gles2_test::compile_pair;
    using hyprimate::shader::gles2_test::EglContext;
    using hyprimate::shader::gles2_test::link_gl_program;
    using hyprimate::shader::gles2_test::RenderStatus;

    // gl_FragCoord-derived operands keep every uint operation non-constant so the
    // emulation helpers survive into the ESSL 1.00 output. The runtime test reads
    // the center pixel of a 1920x1080 pbuffer, where gl_FragCoord is (960.5, 540.5).
    constexpr const char *VERTEX_SOURCE = R"(#version 310 es
layout(location = 0) in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); }
)";

    constexpr const char *UINT_FRAGMENT_SOURCE = R"(#version 310 es
precision highp float;
precision highp int;
layout(location = 0) out vec4 color;
void main() {
    uint x = uint(gl_FragCoord.x);
    uint y = uint(gl_FragCoord.y);
    uint a = x * 16777619u;
    uint b = (a << 7u) ^ (a >> 3u);
    uint c = b + y;
    uint k = 65535u << 17u;
    color = vec4(
        float(c & 255u) / 255.0,
        float((c >> 8u) & 255u) / 255.0,
        float(b & 255u) / 255.0,
        float((k | y) & 255u) / 255.0);
}
)";

    constexpr const char *PARITY_FRAGMENT_SOURCE = R"(#version 310 es
    precision highp float;
    precision highp int;
    uniform highp uint a;
    uniform highp uint b;
    uniform highp uint seed;
    layout(location = 0) out vec4 color;
    highp uint add_split(highp uint lhs, highp uint rhs) { return lhs + rhs; }
    void subtract_split(inout highp uint value, highp uint rhs) { value -= rhs; }
    void main() {
        vec2 p = gl_FragCoord.xy;
        float x = p.x;
        uint s = seed & 31u;
        uint v = 0u;
        if (x < 1.0) v = add_split(a, b);
        else if (x < 2.0) {
            v = a;
            subtract_split(v, b);
        }
        else if (x < 3.0) v = a * b;
        else if (x < 4.0) v = a & b;
        else if (x < 5.0) v = a | b;
        else if (x < 6.0) v = a ^ b;
        else if (x < 7.0) v = ~a;
        else if (x < 8.0) v = a << 13u;
        else if (x < 9.0) v = a >> 5u;
        else if (x < 10.0) v = a << s;
        else if (x < 11.0) v = a >> s;
        else if (x < 12.0) v = a < b ? 1u : 0u;
        else if (x < 13.0) v = a == b ? (uint(p[1u]) & 7u) + 1u : 0u;
        else {
            uint m = seed;
            m ^= m << 13u;
            m ^= m >> 17u;
            m ^= m << 5u;
            v = m;
        }
        color = vec4(float(v & 255u) / 255.0,
                     float((v >> 8u) & 255u) / 255.0,
                     float((v >> 16u) & 255u) / 255.0,
                     float((v >> 24u) & 255u) / 255.0);
    }
    )";

    [[nodiscard]] std::string translate(const std::vector<std::uint32_t> &spirv,
        hyprimate::shader::Gles2Stage stage,
        const hyprimate::shader::Gles2Options &options) {
        const auto translated = hyprimate::shader::translate_gles2(spirv, stage, options);
        check(static_cast<bool>(translated), translated ? "" : translated.error().c_str());
        return translated->source;
    }

    [[nodiscard]] hyprimate::shader::Gles2Translation translate_translation(
        const std::vector<std::uint32_t> &spirv,
        hyprimate::shader::Gles2Stage stage,
        const hyprimate::shader::Gles2Options &options) {
        const auto translated = hyprimate::shader::translate_gles2(spirv, stage, options);
        check(static_cast<bool>(translated), translated ? "" : translated.error().c_str());
        return *translated;
    }

    void uint32_helpers_emitted() {
        const auto source = translate(compile_fragment(UINT_FRAGMENT_SOURCE),
            hyprimate::shader::Gles2Stage::Fragment,
            hyprimate::shader::Gles2Options{});
        check(source.starts_with("#version 100"), "uint32 emulation emits the ESSL 1.00 dialect");
        for (const char *helper : {"g_u_add",
                 "g_u_mul",
                 "g_u_and",
                 "g_u_or",
                 "g_u_xor",
                 "g_u_shl",
                 "g_u_shr",
                 "g_u_to_f",
                 "g_u_to_s"}) {
            check(source.find(helper) != std::string::npos,
                std::string("uint32 emulation emits the ") + helper + " helper");
        }
        check(source.find("uvec") == std::string::npos,
            "uint32 emulation avoids unsigned GLSL types");
        check(source.find("uint") == std::string::npos,
            "uint32 emulation avoids the uint keyword in ESSL 1.00 output");
    }

    void uint32_logical_operators() {
        constexpr const char *fragmentSource = R"(#version 310 es
precision highp float;
precision highp int;
layout(location = 0) out vec4 color;
void main() {
    uint a = uint(gl_FragCoord.x);
    uint b = uint(gl_FragCoord.y);
    uint not_a = ~a;
    uint selected = (a < b) ? not_a : b;
    uint compared = (a == b) ? selected : a;
    color = vec4(float(compared & 255u) / 255.0, 0.0, 0.0, 1.0);
}
)";
        const auto source = translate(compile_fragment(fragmentSource),
            hyprimate::shader::Gles2Stage::Fragment,
            hyprimate::shader::Gles2Options{});
        for (const char *helper : {"g_u_not", "g_u_lt", "g_u_eq"}) {
            check(source.find(helper) != std::string::npos,
                std::string("uint32 emulation emits the ") + helper + " helper");
        }
    }

    void uint32_vector_operands() {
        constexpr const char *fragmentSource = R"(#version 310 es
precision highp float;
precision highp int;
layout(location = 0) out vec4 color;
void main() {
    uvec2 t = uvec2(uint(gl_FragCoord.x), uint(gl_FragCoord.y));
    uvec2 s = t + uvec2(1u, 2u);
    color = vec4(float(s.x & 255u) / 255.0, float(s.y & 255u) / 255.0, 0.0, 1.0);
}
)";
        const auto source = translate(compile_fragment(fragmentSource),
            hyprimate::shader::Gles2Stage::Fragment,
            hyprimate::shader::Gles2Options{});
        check(
            source.find("mat2(") != std::string::npos, "uint32 vectors lower to mat2 pair values");
        check(
            source.find("uvec2") == std::string::npos, "uint32 vectors avoid unsigned GLSL types");
        check(
            source.find("g_u_add") != std::string::npos, "uint32 vector addition uses the helpers");
    }

    void uint32_disabled_rejected() {
        hyprimate::shader::Gles2Options options;
        options.emulate_uint32 = false;
        const auto translated =
            hyprimate::shader::translate_gles2(compile_fragment(UINT_FRAGMENT_SOURCE),
                hyprimate::shader::Gles2Stage::Fragment,
                options);
        check(!static_cast<bool>(translated), "uint32 use is rejected when emulation is disabled");
        check(translated.error().find("emulation is disabled") != std::string::npos,
            "the rejection explains that emulation is disabled");
    }

    void float_shader_without_prelude() {
        constexpr const char *fragmentSource = R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 color;
void main() { color = vec4(gl_FragCoord.xy / 1024.0, 0.0, 1.0); }
)";
        const auto source = translate(compile_fragment(fragmentSource),
            hyprimate::shader::Gles2Stage::Fragment,
            hyprimate::shader::Gles2Options{});
        check(source.find("g_u_add") == std::string::npos,
            "shaders without uint operations do not gain the emulation prelude");
    }

    constexpr unsigned WIDTH = 14;
    constexpr unsigned HEIGHT = 1;
    constexpr std::size_t PIXEL_BYTES = WIDTH * HEIGHT * 4;
    constexpr std::size_t PAIR_COUNT = 4;
    using Pixels = std::array<std::uint8_t, PAIR_COUNT * PIXEL_BYTES>;

    const std::uint32_t SEED = 747796405U;
    const std::uint32_t SHIFT = SEED & 31U;
    // Known operand pairs: 0/1 (borrow), all-ones (carry/overflow),
    // high-bit/one, and split halves.
    const std::array<std::uint32_t, 8> OPERANDS{
        0U, 1U, 0xFFFFFFFFU, 0xFFFFFFFFU, 0x80000000U, 1U, 0xFFFF0000U, 0x0000FFFFU};

    // Renders the native ESSL 3.00 program in the forked ES 3.0 process, one
    // operand pair per 14-pixel row, and pipes the raw readback bytes back.
    [[nodiscard]] RenderStatus render_reference(Pixels &pixels) {
        const EglContext context{3, WIDTH, HEIGHT};
        if (!context.valid) return RenderStatus::NoContext;
        std::string vertex(VERTEX_SOURCE);
        std::string fragment(PARITY_FRAGMENT_SOURCE);
        vertex.replace(sizeof("#version ") - 1, 3, "300");
        fragment.replace(sizeof("#version ") - 1, 3, "300");
        const GLuint program = link_gl_program(vertex, fragment);
        if (program == 0) return RenderStatus::Failure;
        const std::array<GLfloat, 6> positions{-1.0F, -1.0F, 3.0F, -1.0F, -1.0F, 3.0F};
        GLuint vertex_buffer = 0;
        glGenBuffers(1, &vertex_buffer);
        glBindBuffer(GL_ARRAY_BUFFER, vertex_buffer);
        glBufferData(GL_ARRAY_BUFFER, sizeof(positions), positions.data(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        const GLint uniformA = glGetUniformLocation(program, "a");
        const GLint uniformB = glGetUniformLocation(program, "b");
        const GLint uniformSeed = glGetUniformLocation(program, "seed");
        glViewport(0, 0, WIDTH, HEIGHT);
        glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
        glUseProgram(program);
        bool drawn = uniformA != -1 && uniformB != -1 && uniformSeed != -1;
        for (std::size_t operand = 0; drawn && operand < OPERANDS.size() / 2; ++operand) {
            glClear(GL_COLOR_BUFFER_BIT);
            glUniform1ui(uniformA, OPERANDS[2 * operand]);
            glUniform1ui(uniformB, OPERANDS[2 * operand + 1]);
            glUniform1ui(uniformSeed, SEED);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glReadPixels(0,
                0,
                WIDTH,
                HEIGHT,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                pixels.data() + operand * PIXEL_BYTES);
            drawn = glGetError() == GL_NO_ERROR;
        }
        glDeleteBuffers(1, &vertex_buffer);
        glDeleteProgram(program);
        return drawn ? RenderStatus::Success : RenderStatus::Failure;
    }

    [[nodiscard]] int uint32_runtime_parity(const char *executable) {
        const auto reference =
            hyprimate::shader::gles2_test::es3_reference<PAIR_COUNT * PIXEL_BYTES>(executable);
        if (!reference) return 77;

        const auto pair = compile_pair(VERTEX_SOURCE, PARITY_FRAGMENT_SOURCE);
        const auto emulatedVertex = translate(
            pair.vertex, hyprimate::shader::Gles2Stage::Vertex, hyprimate::shader::Gles2Options{});
        const auto emulatedFragment = translate_translation(pair.fragment,
            hyprimate::shader::Gles2Stage::Fragment,
            hyprimate::shader::Gles2Options{});

        // The test process runs under MESA_GLES_VERSION_OVERRIDE=2.0: the
        // translated ESSL 1.00 program renders in a real GLES 2.0 context.
        const EglContext context{2, WIDTH, HEIGHT};
        if (!context.valid) return 77;

        std::cerr << "GL_VERSION: " << reinterpret_cast<const char *>(glGetString(GL_VERSION))
                  << '\n';

        const GLuint program = link_gl_program(emulatedVertex, emulatedFragment.source);
        if (program == 0) throw std::runtime_error("the emulated ESSL 1.00 program does not build");

        // Lowered uint32 uniforms upload as lo16/hi16 vec2 pairs; the
        // reflection source names identify them inside the ESSL 1.00 program.
        const auto uniformSource = [&](const char *name) {
            for (const auto &uniform : emulatedFragment.reflection.uniforms) {
                if (uniform.name == name &&
                    uniform.role == hyprimate::shader::Gles2UniformRole::LoweredUint32)
                    return uniform.source;
            }
            throw std::runtime_error(std::string("uint32 uniform reflection is missing: ") + name);
        };
        const auto emulatedA = glGetUniformLocation(program, uniformSource("a").c_str());
        const auto emulatedB = glGetUniformLocation(program, uniformSource("b").c_str());
        const auto emulatedSeed = glGetUniformLocation(program, uniformSource("seed").c_str());
        if (emulatedA == -1 || emulatedB == -1 || emulatedSeed == -1)
            throw std::runtime_error("the uint32 uniforms are missing from the emulated program");

        const std::array<GLfloat, 6> positions{-1.0F, -1.0F, 3.0F, -1.0F, -1.0F, 3.0F};
        GLuint vertex_buffer = 0;
        glGenBuffers(1, &vertex_buffer);
        glBindBuffer(GL_ARRAY_BUFFER, vertex_buffer);
        glBufferData(GL_ARRAY_BUFFER, sizeof(positions), positions.data(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);

        glViewport(0, 0, WIDTH, HEIGHT);
        glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
        glUseProgram(program);

        const auto prngMix = [](std::uint32_t value) {
            value ^= value << 13U;
            value ^= value >> 17U;
            value ^= value << 5U;
            return value;
        };

        for (std::size_t operand = 0; operand < OPERANDS.size() / 2; ++operand) {
            const auto a = OPERANDS[2 * operand];
            const auto b = OPERANDS[2 * operand + 1];
            const std::array<std::uint32_t, 14> results{a + b,
                a - b,
                a * b,
                a & b,
                a | b,
                a ^ b,
                ~a,
                a << 13U,
                a >> 5U,
                a << SHIFT,
                a >> SHIFT,
                (a < b) ? 1U : 0U,
                (a == b) ? 1U : 0U,
                prngMix(SEED)};

            glClear(GL_COLOR_BUFFER_BIT);
            glUniform2f(
                emulatedA, static_cast<GLfloat>(a & 0xFFFFU), static_cast<GLfloat>(a >> 16));
            glUniform2f(
                emulatedB, static_cast<GLfloat>(b & 0xFFFFU), static_cast<GLfloat>(b >> 16));
            glUniform2f(emulatedSeed,
                static_cast<GLfloat>(SEED & 0xFFFFU),
                static_cast<GLfloat>(SEED >> 16));
            glDrawArrays(GL_TRIANGLES, 0, 3);
            Pixels emulated{};
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, emulated.data());
            if (glGetError() != GL_NO_ERROR)
                throw std::runtime_error("the emulated program could not be read back");

            // One uint32 result per pixel, packed little-endian into RGBA8
            // (four 8-bit lanes recovered exactly through float/255.0).
            for (std::size_t pixel = 0; pixel < results.size(); ++pixel) {
                for (std::size_t channel = 0; channel < 4; ++channel) {
                    const auto offset = operand * PIXEL_BYTES + pixel * 4 + channel;
                    const auto expected =
                        static_cast<std::uint8_t>((results[pixel] >> (8 * channel)) & 255U);
                    if (emulated[pixel * 4 + channel] != expected ||
                        (*reference)[offset] != expected) {
                        throw std::runtime_error(
                            "uint32 rendering mismatch at operand pair " + std::to_string(operand) +
                            ", pixel " + std::to_string(pixel) + ", byte " +
                            std::to_string(channel) + ": expected " + std::to_string(expected) +
                            ", ES2 " + std::to_string(emulated[pixel * 4 + channel]) + ", ES3 " +
                            std::to_string((*reference)[offset]));
                    }
                }
            }
        }

        glDeleteBuffers(1, &vertex_buffer);
        glDeleteProgram(program);
        return EXIT_SUCCESS;
    }
    void uint32_float_reinterpretation_declined() {
        constexpr const char *source = R"(#version 310 es
precision highp float;
precision highp int;
layout(location=0) out vec4 color;
void main() { color = vec4(float(floatBitsToUint(gl_FragCoord.x) & 255u)); }
)";
        const auto result = hyprimate::shader::translate_gles2(
            compile_fragment(source), hyprimate::shader::Gles2Stage::Fragment);
        check(!result && result.error().contains("cannot reinterpret floating-point bits"),
            "a binary32 bitcast must not be treated as numeric uint conversion");
    }
}  // namespace

int main(int argc, char *const *argv) {
    if (argc > 1 && std::string_view{argv[1]} == "--gles3-reference")
        return hyprimate::shader::gles2_test::run_es3_reference_process<PAIR_COUNT * PIXEL_BYTES>(
            render_reference);
    if (!glslang::InitializeProcess()) {
        std::cerr << "glslang process initialization failed\n";
        return EXIT_FAILURE;
    }
    int result = EXIT_SUCCESS;
    try {
        uint32_helpers_emitted();
        uint32_logical_operators();
        uint32_vector_operands();
        uint32_disabled_rejected();
        float_shader_without_prelude();
        uint32_float_reinterpretation_declined();
        result = uint32_runtime_parity(argv[0]);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        result = EXIT_FAILURE;
    }
    glslang::FinalizeProcess();
    return result;
}
