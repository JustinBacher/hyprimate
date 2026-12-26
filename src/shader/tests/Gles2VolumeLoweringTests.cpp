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

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "gl/Gles2PixelTransfer.hpp"
#include "gl/Gles2TextureAtlas.hpp"
#include "gl/Gles2VolumeAtlas.hpp"
#include "shader/Gles2Compiler.hpp"

namespace {
    using namespace hyprimate::gl;
    using namespace hyprimate::shader;
    constexpr unsigned WIDTH = 16;
    constexpr unsigned HEIGHT = 16;
    constexpr std::size_t PIXEL_BYTES = WIDTH * HEIGHT * 4;
    using Pixels = std::array<std::uint8_t, PIXEL_BYTES>;
    constexpr std::uint32_t VOLUME_SIZE = 8;

    void check(bool condition, std::string_view message) {
        if (!condition) throw std::runtime_error(std::string{message});
    }

    [[nodiscard]] std::vector<std::uint32_t> compile_shader(
        const char *source, EShLanguage language) {
        glslang::TShader shader{language};
        shader.setStrings(&source, 1);
        shader.setEnvInput(glslang::EShSourceGlsl, language, glslang::EShClientOpenGL, 310);
        shader.setEnvClient(glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
        shader.setAutoMapLocations(true);
        shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
        if (!shader.parse(GetDefaultResources(), 310, ENoProfile, false, false, EShMsgSpvRules))
            throw std::runtime_error(shader.getInfoLog());
        const auto *intermediate = shader.getIntermediate();
        if (!intermediate) throw std::runtime_error("glslang did not produce shader SPIR-V");
        std::vector<std::uint32_t> words;
        glslang::GlslangToSpv(*intermediate, words);
        return words;
    }

    [[nodiscard]] std::vector<std::uint32_t> compile_fragment(const char *body) {
        return compile_shader(body, EShLangFragment);
    }

    [[nodiscard]] std::vector<std::uint32_t> compile_vertex(const char *body) {
        return compile_shader(body, EShLangVertex);
    }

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

    struct EglContext {
        EGLDisplay display = EGL_NO_DISPLAY;
        EGLSurface surface = EGL_NO_SURFACE;
        EGLContext context = EGL_NO_CONTEXT;
        bool valid = false;

        explicit EglContext(EGLint version) {
            display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
            EGLint major = 0;
            EGLint minor = 0;
            if (display == EGL_NO_DISPLAY || eglInitialize(display, &major, &minor) == EGL_FALSE ||
                eglBindAPI(EGL_OPENGL_ES_API) == EGL_FALSE)
                return;
            const EGLint renderable = version >= 3 ? EGL_OPENGL_ES3_BIT_KHR : EGL_OPENGL_ES2_BIT;
            const EGLint configAttributes[] = {EGL_SURFACE_TYPE,
                EGL_PBUFFER_BIT,
                EGL_RENDERABLE_TYPE,
                renderable,
                EGL_RED_SIZE,
                8,
                EGL_GREEN_SIZE,
                8,
                EGL_BLUE_SIZE,
                8,
                EGL_ALPHA_SIZE,
                8,
                EGL_NONE};
            EGLConfig config{};
            EGLint count = 0;
            if (eglChooseConfig(display, configAttributes, &config, 1, &count) == EGL_FALSE ||
                count != 1)
                return;
            const EGLint surfaceAttributes[] = {EGL_WIDTH,
                static_cast<EGLint>(WIDTH),
                EGL_HEIGHT,
                static_cast<EGLint>(HEIGHT),
                EGL_NONE};
            const EGLint contextAttributes[] = {EGL_CONTEXT_CLIENT_VERSION, version, EGL_NONE};
            surface = eglCreatePbufferSurface(display, config, surfaceAttributes);
            context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttributes);
            valid = surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT &&
                    eglMakeCurrent(display, surface, surface, context) != EGL_FALSE;
        }

        ~EglContext() {
            if (display == EGL_NO_DISPLAY) return;
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
            if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
            eglTerminate(display);
        }
    };

    [[nodiscard]] GLuint compile_gl_shader(GLenum kind, const std::string &source) {
        const GLuint shader = glCreateShader(kind);
        const GLint length = static_cast<GLint>(source.size());
        const char *text = source.c_str();
        glShaderSource(shader, 1, &text, &length);
        glCompileShader(shader);
        GLint compiled = GL_FALSE;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
        if (compiled == GL_FALSE) {
            std::array<char, 4096> message{};
            glGetShaderInfoLog(
                shader, static_cast<GLsizei>(message.size()), nullptr, message.data());
            std::cerr << "GL shader compilation failed: " << message.data() << '\n';
            glDeleteShader(shader);
            return 0;
        }
        return shader;
    }

    [[nodiscard]] GLuint link_program(
        const std::string &vertex_source, const std::string &fragment_source) {
        const GLuint vertex = compile_gl_shader(GL_VERTEX_SHADER, vertex_source);
        const GLuint fragment = compile_gl_shader(GL_FRAGMENT_SHADER, fragment_source);
        if (vertex == 0 || fragment == 0) {
            if (vertex != 0) glDeleteShader(vertex);
            if (fragment != 0) glDeleteShader(fragment);
            return 0;
        }
        const GLuint program = glCreateProgram();
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        glBindAttribLocation(program, 0, "a_position");
        glLinkProgram(program);
        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (linked == GL_FALSE) {
            std::array<char, 4096> message{};
            glGetProgramInfoLog(
                program, static_cast<GLsizei>(message.size()), nullptr, message.data());
            std::cerr << "GL program link failed: " << message.data() << '\n';
            glDeleteProgram(program);
            glDeleteShader(vertex);
            glDeleteShader(fragment);
            return 0;
        }
        glDeleteShader(vertex);
        glDeleteShader(fragment);
        return program;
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

    enum class RenderStatus : std::uint8_t { Success = 0, Failure = 1, NoContext = 77 };

    [[nodiscard]] RenderStatus render_es3_reference(Pixels &pixels) {
        const EglContext context{3};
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
        const EglContext context{2};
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

    [[nodiscard]] bool write_all(int descriptor, const void *data, std::size_t size) {
        const auto *bytes = static_cast<const std::uint8_t *>(data);
        while (size != 0) {
            const auto written = write(descriptor, bytes, size);
            if (written < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            bytes += written;
            size -= static_cast<std::size_t>(written);
        }
        return true;
    }

    [[nodiscard]] bool read_all(int descriptor, void *data, std::size_t size) {
        auto *bytes = static_cast<std::uint8_t *>(data);
        while (size != 0) {
            const auto count = read(descriptor, bytes, size);
            if (count < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (count == 0) return false;
            bytes += count;
            size -= static_cast<std::size_t>(count);
        }
        return true;
    }

    [[nodiscard]] std::optional<Pixels> es3_reference(const char *executable) {
        int descriptors[2]{};
        if (pipe(descriptors) != 0)
            throw std::runtime_error("could not create GLES 3 reference pipe");
        const pid_t child = fork();
        if (child < 0) {
            close(descriptors[0]);
            close(descriptors[1]);
            throw std::runtime_error("could not fork GLES 3 reference process");
        }
        if (child == 0) {
            close(descriptors[0]);
            if (dup2(descriptors[1], STDOUT_FILENO) < 0) _exit(EXIT_FAILURE);
            close(descriptors[1]);
            if (setenv("EGL_PLATFORM", "surfaceless", 1) != 0 ||
                setenv("MESA_GLES_VERSION_OVERRIDE", "3.0", 1) != 0)
                _exit(EXIT_FAILURE);
            execlp(executable, executable, "--gles3-reference", nullptr);
            _exit(EXIT_FAILURE);
        }
        close(descriptors[1]);
        std::uint8_t status = 0xff;
        if (!read_all(descriptors[0], &status, sizeof(status))) {
            close(descriptors[0]);
            (void)waitpid(child, nullptr, 0);
            throw std::runtime_error("GLES 3 reference process returned no status");
        }
        if (status == 0) {
            Pixels pixels{};
            if (!read_all(descriptors[0], pixels.data(), pixels.size())) {
                close(descriptors[0]);
                (void)waitpid(child, nullptr, 0);
                throw std::runtime_error("GLES 3 reference process returned incomplete pixels");
            }
            close(descriptors[0]);
            int result = 0;
            if (waitpid(child, &result, 0) < 0 || !WIFEXITED(result) || WEXITSTATUS(result) != 0)
                throw std::runtime_error("GLES 3 reference process failed");
            return pixels;
        }
        close(descriptors[0]);
        int result = 0;
        if (waitpid(child, &result, 0) < 0)
            throw std::runtime_error("could not wait for GLES 3 reference");
        if (status == 77 && WIFEXITED(result) && WEXITSTATUS(result) == 77) return std::nullopt;
        throw std::runtime_error("GLES 3 reference context could not be created");
    }

    [[nodiscard]] int reference_process() {
        Pixels pixels{};
        const RenderStatus status = render_es3_reference(pixels);
        const std::uint8_t statusValue = static_cast<std::uint8_t>(status);
        if (!write_all(STDOUT_FILENO, &statusValue, sizeof(statusValue))) return EXIT_FAILURE;
        if (status != RenderStatus::Success) return statusValue;
        return write_all(STDOUT_FILENO, pixels.data(), pixels.size()) ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    [[nodiscard]] int runtime_equivalence(const char *executable) {
        const auto reference = es3_reference(executable);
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
    if (argc > 1 && std::string_view{argv[1]} == "--gles3-reference") {
        try {
            return reference_process();
        } catch (const std::exception &error) {
            std::cerr << error.what() << '\n';
            return EXIT_FAILURE;
        } catch (...) {
            std::cerr << "reference process failed with an unknown error\n";
            return EXIT_FAILURE;
        }
    }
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