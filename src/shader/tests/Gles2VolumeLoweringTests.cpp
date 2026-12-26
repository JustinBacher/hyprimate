// P3 Phase D3b tests for the GLES 2.0 3D-texture atlas lowering in the
// Phase B compiler: sampler3D admission through Gles2Options::volume_atlases,
// the decline messages for everything else, and byte-exact runtime
// equivalence of texture(sampler3D, p) against a real GLES 3.0 sampler3D.
//
// Modes:
//   (no argument)        unit tests plus the ES 2.0/ES 3.0 equivalence run.
//   --gles3-reference    internal child process rendering the ES 3.0
//                        reference into the pipe (status byte + pixels).

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iterator>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <GLES3/gl3.h>

#include "Gles2ParityTestHarness.hpp"
#include "Gles2SpirvTestHarness.hpp"
#include "gl/Gles2PixelTransfer.hpp"
#include "gl/Gles2TextureAtlas.hpp"
#include "gl/Gles2VolumeAtlas.hpp"
#include "shader/Gles2Compiler.hpp"

namespace {
    using namespace hyprimate::gl;
    using namespace hyprimate::shader;
    using gles2_test::check;
    using gles2_test::compile_fragment;
    using gles2_test::compile_vertex;
    using gles2_test::EglContext;
    using gles2_test::RenderStatus;
    constexpr unsigned WIDTH = 16;
    constexpr unsigned HEIGHT = 16;
    constexpr std::size_t PIXEL_BYTES = WIDTH * HEIGHT * 4;
    using Pixels = std::array<std::uint8_t, PIXEL_BYTES>;
    constexpr std::uint32_t VOLUME_SIZE = 8;

    [[nodiscard]] Gles2VolumeDescriptor volume_descriptor() {
        Gles2VolumeDescriptor descriptor;
        descriptor.width = VOLUME_SIZE;
        descriptor.height = VOLUME_SIZE;
        descriptor.depth = VOLUME_SIZE;
        descriptor.filter = Gles2VolumeFilter::Nearest;
        descriptor.wrap = {
            Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat};
        return descriptor;
    }

    [[nodiscard]] Gles2TextureAtlasLayout volume_layout() {
        const auto planned = plan_gles2_texture_atlas(volume_descriptor(), 2048);
        check(static_cast<bool>(planned), planned ? "" : planned.error());
        return *planned;
    }

    [[nodiscard]] std::vector<std::uint8_t> volume_bytes() {
        std::vector<std::uint8_t> volume;
        volume.reserve(VOLUME_SIZE * VOLUME_SIZE * VOLUME_SIZE);
        for (std::uint32_t z = 0; z < VOLUME_SIZE; ++z)
            for (std::uint32_t y = 0; y < VOLUME_SIZE; ++y)
                for (std::uint32_t x = 0; x < VOLUME_SIZE; ++x)
                    volume.push_back(
                        static_cast<std::uint8_t>((x * 31U + y * 17U + z * 13U) & 255U));
        return volume;
    }

    [[nodiscard]] Gles2Options volume_options(std::string sampler_name = "u_volume") {
        Gles2Options options;
        options.volume_atlases.push_back(
            {std::move(sampler_name), volume_descriptor(), volume_layout()});
        return options;
    }

    // Both dialects sample the same coordinate: x sweeps two repeats, y one
    // repeat plus a quarter offset, z sits past one full repeat. Nearest
    // filtering makes the ES 2.0 atlas and the ES 3.0 sampler3D byte-exact.
    constexpr const char *SAMPLE_BODY = R"GLSL(
    vec3 p = vec3(gl_FragCoord.x * 0.125, gl_FragCoord.y * 0.09375 + 0.25, 1.125);
    float v = texture(u_volume, p).r;
    frag_color = vec4(v, v, v, 1.0);
)GLSL";

    [[nodiscard]] std::string es3_reference_fragment() {
        return std::string(
                   "#version 300 es\nprecision highp float;\nprecision highp sampler3D;\n"
                   "uniform highp sampler3D u_volume;\nout vec4 frag_color;\nvoid main() {\n") +
               SAMPLE_BODY + "}\n";
    }

    [[nodiscard]] std::string translated_input_fragment() {
        return std::string(
                   "#version 310 es\nprecision highp float;\nprecision highp int;\n"
                   "precision highp sampler3D;\nuniform sampler3D u_volume;\nlayout(location = 0) "
                   "out vec4 frag_color;\n"
                   "void main() {\n") +
               SAMPLE_BODY + "}\n";
    }

    void decline_without_input() {
        const auto textureResult = translate_gles2(compile_fragment(R"GLSL(#version 310 es
precision highp float;
precision highp sampler3D;
uniform sampler3D u_volume;
layout(location = 0) out vec4 frag_color;
void main() { frag_color = vec4(texture(u_volume, vec3(0.5)).r); }
)GLSL"),
            Gles2Stage::Fragment);
        check(!textureResult, "sampler3D texture() without an admitted input is rejected");
        check(textureResult.error().find("requires an admitted volume atlas input") !=
                  std::string::npos,
            "the diagnostic asks for an admitted volume atlas input");
        check(textureResult.error().find("u_volume") != std::string::npos,
            "the diagnostic names the sampler");

        const auto fetchResult = translate_gles2(compile_fragment(R"GLSL(#version 310 es
precision highp float;
precision highp sampler3D;
uniform sampler3D u_volume;
layout(location = 0) out vec4 frag_color;
void main() { frag_color = vec4(texelFetch(u_volume, ivec3(0), 0)); }
)GLSL"),
            Gles2Stage::Fragment);
        check(!fetchResult, "sampler3D texelFetch without an input is rejected");
        check(fetchResult.error().find("texelFetch") != std::string::npos &&
                  fetchResult.error().find("Phase D texture-atlas lowering") != std::string::npos,
            "texelFetch keeps the Phase D atlas decline message");

        const auto sizeResult = translate_gles2(compile_fragment(R"GLSL(#version 310 es
precision highp float;
precision highp sampler3D;
uniform sampler3D u_volume;
layout(location = 0) out vec4 frag_color;
void main() { frag_color = vec4(float(textureSize(u_volume, 0).x)); }
)GLSL"),
            Gles2Stage::Fragment);
        check(!sizeResult, "sampler3D textureSize without an input is rejected");
        check(sizeResult.error().find("textureSize") != std::string::npos &&
                  sizeResult.error().find("Phase D texture-atlas lowering") != std::string::npos,
            "textureSize keeps the Phase D atlas decline message");
    }

    void declined_constructs_with_input() {
        const auto options = volume_options();
        const char *constructs[] = {
            R"GLSL(frag_color = vec4(texelFetch(u_volume, ivec3(0), 0));
)GLSL",
            R"GLSL(frag_color = vec4(textureLod(u_volume, vec3(0.5), 1.0).r);
)GLSL",
            R"GLSL(frag_color = vec4(float(textureSize(u_volume, 0).x));
)GLSL",
        };
        const char *names[] = {"texelFetch", "textureLod", "textureSize"};
        for (std::size_t index = 0; index < std::size(constructs); ++index) {
            const std::string source =
                std::string(
                    "#version 310 es\nprecision highp float;\nprecision highp sampler3D;\nuniform "
                    "sampler3D u_volume;\nlayout(location = 0) out "
                    "vec4 frag_color;\nvoid main() {\n") +
                constructs[index] + "}\n";
            const auto result =
                translate_gles2(compile_fragment(source.c_str()), Gles2Stage::Fragment, options);
            check(!result, std::string(names[index]) + " on an admitted volume is rejected");
            check(result.error().find(names[index]) != std::string::npos &&
                      result.error().find("is not served by the 3D texture atlas lowering") !=
                          std::string::npos,
                std::string(names[index]) + " names the unserved construct");
        }
    }

    void input_validation() {
        Gles2Options duplicate = volume_options();
        duplicate.volume_atlases.push_back({"u_volume", volume_descriptor(), volume_layout()});
        const auto duplicateResult = translate_gles2(compile_fragment(R"GLSL(#version 310 es
precision highp float;
precision highp sampler3D;
uniform sampler3D u_volume;
layout(location = 0) out vec4 frag_color;
void main() { frag_color = vec4(texture(u_volume, vec3(0.5)).r); }
)GLSL"),
            Gles2Stage::Fragment,
            duplicate);
        check(!duplicateResult, "duplicate volume inputs are rejected");
        check(duplicateResult.error().find("duplicate sampler name") != std::string::npos,
            "the diagnostic names the duplicate");

        Gles2Options mipmapped = volume_options();
        mipmapped.volume_atlases.front().volume.mipmapped = true;
        const auto mipmappedResult = translate_gles2(compile_fragment(R"GLSL(#version 310 es
precision highp float;
precision highp sampler3D;
uniform sampler3D u_volume;
layout(location = 0) out vec4 frag_color;
void main() { frag_color = vec4(texture(u_volume, vec3(0.5)).r); }
)GLSL"),
            Gles2Stage::Fragment,
            mipmapped);
        check(!mipmappedResult, "mipmapped volume inputs are rejected");
        check(mipmappedResult.error().find("mipmapped") != std::string::npos,
            "the diagnostic names the mipmapped volume");

        Gles2Options mismatched_layout = volume_options();
        mismatched_layout.volume_atlases.front().layout.atlas_width += 1;
        const auto layoutResult = translate_gles2(compile_fragment(R"GLSL(#version 310 es
precision highp float;
precision highp sampler3D;
uniform sampler3D u_volume;
layout(location = 0) out vec4 frag_color;
void main() { frag_color = vec4(texture(u_volume, vec3(0.5)).r); }
)GLSL"),
            Gles2Stage::Fragment,
            mismatched_layout);
        check(!layoutResult, "inconsistent atlas layouts are rejected");
        check(layoutResult.error().find("inconsistent") != std::string::npos,
            "the diagnostic names the layout mismatch");

        const auto mismatchResult = translate_gles2(compile_fragment(R"GLSL(#version 310 es
precision highp float;
uniform sampler2D flat_tex;
layout(location = 0) out vec4 frag_color;
void main() { frag_color = texture(flat_tex, vec2(0.5)); }
)GLSL"),
            Gles2Stage::Fragment,
            volume_options("flat_tex"));
        check(!mismatchResult, "inputs naming a non-sampler3D sampler are rejected");
        check(
            mismatchResult.error().find("declared sampler is not a sampler3D") != std::string::npos,
            "the diagnostic names the mismatch");

        const auto unknown = translate_gles2(compile_fragment(R"GLSL(#version 310 es
precision highp float;
uniform sampler2D flat_tex;
layout(location = 0) out vec4 frag_color;
void main() { frag_color = texture(flat_tex, vec2(0.5)); }
)GLSL"),
            Gles2Stage::Fragment,
            volume_options("missing_tex"));
        check(static_cast<bool>(unknown), unknown ? "" : unknown.error());
        check(unknown->source.find("hypr_volume3_missing_tex") == std::string::npos,
            "inputs naming an undeclared sampler are ignored");
    }

    void translation_shape() {
        const auto fragment = translate_gles2(compile_fragment(translated_input_fragment().c_str()),
            Gles2Stage::Fragment,
            volume_options());
        check(static_cast<bool>(fragment), fragment ? "" : fragment.error());
        check(fragment->source.find("sampler2D u_volume;") != std::string::npos,
            "the admitted sampler3D is declared as sampler2D under its own name");
        check(fragment->source.find("sampler3D") == std::string::npos,
            "no sampler3D survives in the translated source");
        check(fragment->source.find("precision highp float;") != std::string::npos,
            "the atlas helper carries its own highp float precision");
        check(
            fragment->source.find("vec4(hypr_volume3_u_volume(u_volume, p))") != std::string::npos,
            "texture() lowers to the vec4-wrapped atlas helper call");
        bool sampler_reflected = false;
        for (const auto &sampler : fragment->reflection.samplers)
            if (sampler.name == "u_volume") sampler_reflected = true;
        check(sampler_reflected, "the admitted sampler keeps its reflected name");

        const auto vertex = translate_gles2(compile_vertex(R"GLSL(#version 310 es
precision highp float;
precision highp sampler3D;
uniform sampler3D u_volume;
void main() {
    gl_Position = vec4(texture(u_volume, vec3(0.5)).rgb, 1.0);
}
)GLSL"),
            Gles2Stage::Vertex,
            volume_options());
        check(static_cast<bool>(vertex), vertex ? "" : vertex.error());
        check(vertex->source.find("sampler2D u_volume;") != std::string::npos &&
                  vertex->source.find("hypr_volume3_u_volume(u_volume,") != std::string::npos,
            "the vertex stage lowers the admitted volume the same way");
    }

    [[nodiscard]] GLuint link_program(
        const std::string &vertex_source, const std::string &fragment_source) {
        return gles2_test::link_gl_program(vertex_source, fragment_source, [](GLuint program) {
            glBindAttribLocation(program, 0, "a_position");
        });
    }

    void draw_and_read(GLuint program, Pixels &pixels) {
        constexpr std::array<float, 8> quad = {-1.0F, -1.0F, 1.0F, -1.0F, -1.0F, 1.0F, 1.0F, 1.0F};
        GLuint buffer = 0;
        glGenBuffers(1, &buffer);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad.data(), GL_STATIC_DRAW);
        glViewport(0, 0, WIDTH, HEIGHT);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_DITHER);
        glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
        glClear(GL_COLOR_BUFFER_BIT);
        glUseProgram(program);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glFinish();
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        const GLenum error = glGetError();
        check(error == GL_NO_ERROR, "draw produced no GL error");
        glDisableVertexAttribArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glDeleteBuffers(1, &buffer);
        glDeleteProgram(program);
    }

    [[nodiscard]] RenderStatus render_es3_reference(Pixels &pixels) {
        const EglContext context{3, WIDTH, HEIGHT};
        if (!context.valid) return RenderStatus::NoContext;
        const GLuint program = link_program(R"GLSL(#version 300 es
in vec2 a_position;
void main() { gl_Position = vec4(a_position, 0.0, 1.0); }
)GLSL",
            es3_reference_fragment());
        if (program == 0) return RenderStatus::Failure;
        glUseProgram(program);
        const auto volume = volume_bytes();
        GLuint texture = 0;
        glGenTextures(1, &texture);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_3D, texture);
        glTexImage3D(GL_TEXTURE_3D,
            0,
            GL_R8,
            VOLUME_SIZE,
            VOLUME_SIZE,
            VOLUME_SIZE,
            0,
            GL_RED,
            GL_UNSIGNED_BYTE,
            volume.data());
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        for (const GLenum axis : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R})
            glTexParameteri(GL_TEXTURE_3D, axis, GL_REPEAT);
        const GLint sampler = glGetUniformLocation(program, "u_volume");
        check(sampler >= 0, "the reference program reflects the volume sampler");
        glUniform1i(sampler, 0);
        draw_and_read(program, pixels);
        glDeleteTextures(1, &texture);
        return RenderStatus::Success;
    }

    [[nodiscard]] RenderStatus render_es2_translated(Pixels &pixels) {
        const auto fragment = translate_gles2(compile_fragment(translated_input_fragment().c_str()),
            Gles2Stage::Fragment,
            volume_options());
        check(static_cast<bool>(fragment), fragment ? "" : fragment.error());
        const EglContext context{2, WIDTH, HEIGHT};
        if (!context.valid) return RenderStatus::NoContext;
        const GLuint program = link_program(R"GLSL(
attribute vec2 a_position;
void main() { gl_Position = vec4(a_position, 0.0, 1.0); }
)GLSL",
            fragment->source);
        if (program == 0) return RenderStatus::Failure;
        glUseProgram(program);
        const auto volume = volume_bytes();
        const auto layout = volume_layout();
        const auto client = hyprimate::gl::current_pixel_transfer_caps();
        const auto atlasBytes = std::size_t{layout.atlas_width} * layout.atlas_height;
        // Back the tight view with enough memory that a regressed uploader
        // using the caller's longer stride gets wrong pixels, not an OOB read.
        std::vector<std::uint8_t> storage(
            client.unpack_subimage
                ? std::size_t{layout.atlas_width + 1} * (layout.atlas_height + 1) + 1
                : atlasBytes);
        const auto atlas = std::span{storage}.first(atlasBytes);
        const auto repacked =
            repack_gles2_volume_r8(volume, VOLUME_SIZE, VOLUME_SIZE, VOLUME_SIZE, layout, atlas);
        check(static_cast<bool>(repacked), repacked ? "" : repacked.error());
        if (client.unpack_subimage) {
            glPixelStorei(GL_UNPACK_ROW_LENGTH, layout.atlas_width + 1);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 1);
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, 1);
        }
        const auto uploaded = upload_gles2_texture_atlas(0, layout, atlas);
        check(static_cast<bool>(uploaded), uploaded ? "" : uploaded.error());
        if (client.unpack_subimage) {
            for (const auto &[token, expected] : std::array<std::pair<GLenum, GLint>, 3>{
                     {{GL_UNPACK_ROW_LENGTH, static_cast<GLint>(layout.atlas_width + 1)},
                         {GL_UNPACK_SKIP_ROWS, 1},
                         {GL_UNPACK_SKIP_PIXELS, 1}}}) {
                GLint actual = 0;
                glGetIntegerv(token, &actual);
                check(actual == expected, "atlas upload restores the caller's unpack rectangle");
                glPixelStorei(token, 0);
            }
        }
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, *uploaded);
        const GLint sampler = glGetUniformLocation(program, "u_volume");
        check(sampler >= 0, "the translated program keeps the sampler name");
        glUniform1i(sampler, 0);
        draw_and_read(program, pixels);
        glDeleteTextures(1, &*uploaded);
        return RenderStatus::Success;
    }

    [[nodiscard]] int runtime_equivalence(const char *executable) {
        const auto reference = gles2_test::es3_reference<PIXEL_BYTES>(executable);
        if (!reference) return 77;
        Pixels translated{};
        const RenderStatus status = render_es2_translated(translated);
        if (status == RenderStatus::NoContext) return 77;
        if (status == RenderStatus::Failure)
            throw std::runtime_error("could not render the translated shader in a GLES 2 context");
        check(translated == *reference,
            "translated GLES 2 atlas sampling matches GLES 3 sampler3D readback bytes");
        return EXIT_SUCCESS;
    }
}  // namespace

int main(int argc, char *const *argv) {
    if (argc > 1 && std::string_view{argv[1]} == "--gles3-reference")
        return gles2_test::run_es3_reference_process<PIXEL_BYTES>(render_es3_reference);
    if (!glslang::InitializeProcess()) {
        std::cerr << "glslang process initialization failed\n";
        return EXIT_FAILURE;
    }
    int result = EXIT_SUCCESS;
    try {
        decline_without_input();
        declined_constructs_with_input();
        input_validation();
        translation_shape();
        result = runtime_equivalence(argv[0]);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        result = EXIT_FAILURE;
    }
    glslang::FinalizeProcess();
    return result;
}