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

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "shader/Gles2Compiler.hpp"

namespace {
    using namespace hyprimate::shader;
    constexpr unsigned WIDTH = 4;
    constexpr unsigned HEIGHT = 4;
    constexpr std::size_t PIXEL_BYTES = WIDTH * HEIGHT * 4;
    using Pixels = std::array<std::uint8_t, PIXEL_BYTES>;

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

    void texel_fetch_and_size_reflection() {
        constexpr const char *source = R"(#version 310 es
precision highp float;
precision highp int;
layout(binding = 0) uniform sampler2D source_tex;
layout(location = 0) out vec4 color;
void main() {
    ivec2 size = textureSize(source_tex, 0);
    ivec2 mip_size = textureSize(source_tex, 1);
    vec4 texel = texelFetch(source_tex, ivec2(0, 0), 0);
    color = vec4(texel.r, float(size.x) * 0.25, float(size.y) * 0.25, float(mip_size.x) * 0.001);
}
)";
        const auto spirv = compile_fragment(source);
        const auto result = translate_gles2(spirv, Gles2Stage::Fragment);
        check(static_cast<bool>(result), result ? "" : result.error());
        check(
            result->source.find("uniform highp vec2 hypr_texsize_source_tex;") != std::string::npos,
            "texelFetch and textureSize declare one highp texture-size uniform");
        check(result->source.find("texture2D(source_tex") != std::string::npos,
            "LOD zero texelFetch is lowered to texture2D");
        check(result->source.find("(vec2(") != std::string::npos &&
                  result->source.find("+ 0.5) / hypr_texsize_source_tex") != std::string::npos,
            "texelFetch samples at the center of a texel");
        check(result->source.find("ivec2(max(floor(hypr_texsize_source_tex / exp2(float(1)))") !=
                  std::string::npos,
            "nonzero textureSize scales the base texture size with the requested level");
        check(
            result->reflection.uniforms.size() == 1, "the texture-size uniform is reflected once");
        const auto &uniform = result->reflection.uniforms.front();
        check(uniform.name == "hypr_texsize_source_tex" &&
                  uniform.role == Gles2UniformRole::TextureSize && uniform.source == "source_tex" &&
                  uniform.components == 2,
            "texture-size reflection records its sampler source and vec2 shape");
    }

    void nonzero_lod_and_extension() {
        constexpr const char *source = R"(#version 310 es
precision highp float;
precision highp int;
layout(binding = 0) uniform sampler2D source_tex;
uniform int level;
layout(location = 0) out vec4 color;
void main() {
    color = texelFetch(source_tex, ivec2(1, 2), level);
}
)";
        const auto spirv = compile_fragment(source);
        const auto result = translate_gles2(spirv, Gles2Stage::Fragment);
        check(static_cast<bool>(result), result ? "" : result.error());
        check(result->source.find("texture2DLodEXT(source_tex") != std::string::npos,
            "fragment nonzero LOD uses texture2DLodEXT");
        check(result->source.find("max(floor(hypr_texsize_source_tex / exp2(float(level)))") !=
                  std::string::npos,
            "nonzero LOD scales the base texture size with the requested level");
        check(std::find(result->required_extensions.begin(),
                  result->required_extensions.end(),
                  "GL_EXT_shader_texture_lod") != result->required_extensions.end(),
            "fragment explicit texture LOD requires GL_EXT_shader_texture_lod");
    }

    void vertex_id_and_derivative_extensions() {
        constexpr const char *vertexSource = R"(#version 310 es
precision highp float;
precision highp int;
uniform sampler2D vertex_tex;
uniform int vertex_level;
void main() {
    float low_bit = float(gl_VertexID & 1);
    float shifted_bit = float((gl_VertexID << 1) & 2);
    float next_bit = float(gl_VertexID & 2);
    float mask = float(gl_VertexID & 7);
    float high_bits = float(gl_VertexID >> 2);
    float left_shift = float(gl_VertexID << 2);
    float plain = float(gl_VertexID);
    float value = low_bit + shifted_bit + next_bit + mask + high_bits + left_shift + plain + texelFetch(vertex_tex, ivec2(0), vertex_level).x;
    gl_Position = vec4(value * 0.000001, value * 0.000001, 0.0, 1.0);
}
)";
        const auto vertexSpirv = compile_vertex(vertexSource);
        const auto vertex = translate_gles2(vertexSpirv, Gles2Stage::Vertex);
        check(static_cast<bool>(vertex), vertex ? "" : vertex.error());
        check(vertex->source.find("attribute highp float a_vertex_id;") != std::string::npos,
            "gl_VertexID uses a highp float vertex attribute");
        check(vertex->source.find("int(a_vertex_id)") != std::string::npos,
            "plain gl_VertexID use converts the synthetic attribute to int");
        check(vertex->source.find("int(mod(a_vertex_id, 2.0))") != std::string::npos,
            "gl_VertexID low-bit masking uses floating-point modulo");
        check(vertex->source.find("int(2.0 * mod(a_vertex_id, 2.0))") != std::string::npos,
            "shifted low-bit masking uses the specified lowering");
        check(vertex->source.find("int(2.0 * mod(floor(a_vertex_id / 2.0), 2.0))") !=
                  std::string::npos,
            "gl_VertexID bit-one masking uses the specified lowering");
        check(vertex->source.find("exp2(float(3))") != std::string::npos &&
                  vertex->source.find("floor(a_vertex_id / exp2(float(2)))") != std::string::npos &&
                  vertex->source.find("a_vertex_id * exp2(float(2))") != std::string::npos,
            "vertex ID masks and shifts lower through exp2 and floor");
        check(vertex->source.find("texture2DLod(vertex_tex") != std::string::npos,
            "vertex nonzero LOD uses texture2DLod");
        check(std::find(vertex->required_extensions.begin(),
                  vertex->required_extensions.end(),
                  "GL_EXT_shader_texture_lod") == vertex->required_extensions.end(),
            "vertex explicit texture LOD does not require GL_EXT_shader_texture_lod");
        check(vertex->reflection.attributes.size() == 1 &&
                  vertex->reflection.attributes.front().name == "a_vertex_id" &&
                  vertex->reflection.attributes.front().type == Gles2ScalarType::Float,
            "the synthetic vertex ID attribute is reflected");

        constexpr const char *fragmentSource = R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 color;
void main() { color = vec4(dFdx(gl_FragCoord.x), dFdy(gl_FragCoord.y), fwidth(gl_FragCoord.x), 1.0); }
)";
        const auto fragment =
            translate_gles2(compile_fragment(fragmentSource), Gles2Stage::Fragment);
        check(static_cast<bool>(fragment), fragment ? "" : fragment.error());
        check(fragment->source.find("#extension GL_OES_standard_derivatives : require") !=
                  std::string::npos,
            "fragment derivatives emit the standard-derivatives extension pragma");
        check(std::find(fragment->required_extensions.begin(),
                  fragment->required_extensions.end(),
                  "GL_OES_standard_derivatives") != fragment->required_extensions.end(),
            "the fragment derivative extension is reflected");
    }

    void rejection_diagnostic(
        const char *source, std::string_view construct, std::string_view sampler) {
        const auto result = translate_gles2(compile_fragment(source), Gles2Stage::Fragment);
        check(!result, "unsupported texture construct is rejected");
        check(result.error().find("fragment stage") != std::string::npos,
            "texture diagnostic names its shader stage");
        check(result.error().find(construct) != std::string::npos,
            "texture diagnostic names its construct");
        check(result.error().find(sampler) != std::string::npos,
            "texture diagnostic names its sampler");
    }

    void unsupported_samplers_and_offsets() {
        rejection_diagnostic(R"(#version 310 es
precision highp float;
precision highp int;
uniform highp isampler2D signed_tex;
layout(location=0) out vec4 color;
void main() { color = vec4(texelFetch(signed_tex, ivec2(0), 0)); }
)",
            "texelFetch",
            "signed_tex");
        rejection_diagnostic(R"(#version 310 es
precision highp float;
precision highp int;
uniform highp usampler2D unsigned_tex;
layout(location=0) out vec4 color;
void main() { color = vec4(texelFetch(unsigned_tex, ivec2(0), 0)); }
)",
            "texelFetch",
            "unsigned_tex");
        rejection_diagnostic(R"(#version 310 es
precision highp float;
precision highp int;
uniform highp sampler3D volume_tex;
layout(location=0) out vec4 color;
void main() { color = texelFetch(volume_tex, ivec3(0), 0); }
)",
            "texelFetch",
            "volume_tex");
        rejection_diagnostic(R"(#version 310 es
precision highp float;
precision highp int;
uniform highp usampler2D integer_rgb;
layout(location=0) out vec4 color;
void main() { color = vec4(texture(integer_rgb, vec2(0.5))); }
)",
            "integer texture packing",
            "integer_rgb");
        rejection_diagnostic(R"(#version 310 es
precision highp float;
precision highp int;
uniform highp sampler2DArray array_tex;
layout(location=0) out vec4 color;
void main() { color = texelFetch(array_tex, ivec3(0), 0); }
)",
            "texelFetch",
            "array_tex");
        rejection_diagnostic(R"(#version 310 es
precision highp float;
precision highp int;
uniform highp sampler2DShadow shadow_tex;
layout(location=0) out vec4 color;
void main() { color = vec4(float(textureSize(shadow_tex, 0).x)); }
)",
            "textureSize",
            "shadow_tex");
        rejection_diagnostic(R"(#version 310 es
precision highp float;
precision highp int;
uniform sampler2D source_tex;
layout(location=0) out vec4 color;
uniform sampler2D other_tex;
vec4 sample_local(sampler2D local_tex) { return texelFetch(local_tex, ivec2(0), 0); }
void main() { color = sample_local(source_tex) + sample_local(other_tex); }
)",
            "texelFetch",
            "local_tex");
        rejection_diagnostic(R"(#version 310 es
precision highp float;
precision highp int;
uniform sampler2D source_tex;
layout(location=0) out vec4 color;
void main() { color = texelFetchOffset(source_tex, ivec2(0), 0, ivec2(1)); }
)",
            "texelFetch",
            "source_tex");
    }

    void named_source_sampling() {
        constexpr const char *source = R"(#version 310 es
precision highp float;
precision highp int;
uniform sampler2D window_tex;
layout(location=0) out vec4 color;
vec4 tap(sampler2D tex, ivec2 p) { return texelFetch(tex, p, 0); }
vec4 sample_local(sampler2D src) { return tap(src, textureSize(src, 0) / 2); }
void main() { color = sample_local(window_tex); }
)";
        const auto result = translate_gles2(compile_fragment(source), Gles2Stage::Fragment);
        check(static_cast<bool>(result), result ? "" : result.error());
        check(result->source.contains("hypr_texsize_window_tex") &&
                  !result->source.contains("hypr_texsize_src"),
            "nested helpers resolve their size uniform to the source binding");
    }

    void ordinary_texture_and_cube_size() {
        constexpr const char *source = R"(#version 310 es
precision highp float;
precision highp int;
uniform highp samplerCube environment_tex;
layout(location = 0) out vec4 color;
void main() {
    color = vec4(float(textureSize(environment_tex, 0).x) * 0.001);
}
)";
        const auto result = translate_gles2(compile_fragment(source), Gles2Stage::Fragment);
        check(static_cast<bool>(result), result ? "" : result.error());
        check(result->source.find("ivec2(hypr_texsize_environment_tex)") != std::string::npos,
            "textureSize accepts samplerCube and returns the base width and height");
    }

    void multiple_fragment_outputs_require_draw_buffers() {
        constexpr const char *source = R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 first;
layout(location = 1) out vec4 second;
void main() { first = vec4(1.0); second = vec4(0.0, 1.0, 0.0, 1.0); }
)";
        const auto result = translate_gles2(compile_fragment(source), Gles2Stage::Fragment);
        check(static_cast<bool>(result), result ? "" : result.error());
        check(result->source.find("#extension GL_EXT_draw_buffers : require") != std::string::npos,
            "multiple fragment outputs emit the draw-buffers pragma");
        check(std::find(result->required_extensions.begin(),
                  result->required_extensions.end(),
                  "GL_EXT_draw_buffers") != result->required_extensions.end(),
            "multiple fragment outputs require GL_EXT_draw_buffers");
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

    [[nodiscard]] GLuint compile_gl_shader(GLenum kind, const char *source) {
        const GLuint shader = glCreateShader(kind);
        const GLint length = static_cast<GLint>(std::strlen(source));
        glShaderSource(shader, 1, &source, &length);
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

    [[nodiscard]] GLuint link_gl_program(const char *vertex_source,
        const char *fragment_source,
        const Gles2Reflection *vertex_reflection = nullptr) {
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
        if (vertex_reflection) {
            for (const auto &attribute : vertex_reflection->attributes)
                glBindAttribLocation(program, attribute.location, attribute.name.c_str());
        }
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

    [[nodiscard]] GLuint make_source_texture() {
        constexpr std::array<std::uint8_t, 16> pixels = {
            255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255};
        GLuint texture = 0;
        glGenTextures(1, &texture);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return texture;
    }

    [[nodiscard]] bool draw_and_read(
        GLuint program, bool translated, const Gles2Reflection *reflection, Pixels &pixels) {
        if (program == 0) return false;
        const GLuint texture = make_source_texture();
        glUseProgram(program);
        const GLint sampler = glGetUniformLocation(program, "source_tex");
        if (sampler >= 0) glUniform1i(sampler, 0);
        const GLint size = glGetUniformLocation(program, "hypr_texsize_source_tex");
        if (size >= 0) glUniform2f(size, 2.0F, 2.0F);

        constexpr std::array<float, 4> vertexIds = {0.0F, 1.0F, 2.0F, 3.0F};
        GLuint buffer = 0;
        glGenBuffers(1, &buffer);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glBufferData(GL_ARRAY_BUFFER, sizeof(vertexIds), vertexIds.data(), GL_STATIC_DRAW);
        if (translated && reflection) {
            const GLint location = glGetAttribLocation(program, "a_vertex_id");
            if (location < 0) {
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                glDeleteBuffers(1, &buffer);
                glBindTexture(GL_TEXTURE_2D, 0);
                glDeleteTextures(1, &texture);
                glDeleteProgram(program);
                return false;
            }
            glEnableVertexAttribArray(static_cast<GLuint>(location));
            glVertexAttribPointer(static_cast<GLuint>(location), 1, GL_FLOAT, GL_FALSE, 0, nullptr);
        }

        glViewport(0, 0, WIDTH, HEIGHT);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_DITHER);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glFinish();
        glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        const bool success = glGetError() == GL_NO_ERROR;
        if (translated && reflection) {
            const GLint location = glGetAttribLocation(program, "a_vertex_id");
            if (location >= 0) glDisableVertexAttribArray(static_cast<GLuint>(location));
        }
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glDeleteBuffers(1, &buffer);
        glBindTexture(GL_TEXTURE_2D, 0);
        glDeleteTextures(1, &texture);
        glDeleteProgram(program);
        return success;
    }

    constexpr const char *ORIGINAL_VERTEX = R"(#version 300 es
precision highp float;
precision highp int;
void main() {
    float x = float(gl_VertexID & 1);
    float y = float(gl_VertexID & 2) * 0.5;
    gl_Position = vec4(vec2(x, y) * 2.0 - 1.0, 0.0, 1.0);
}
)";

    constexpr const char *ORIGINAL_FRAGMENT = R"(#version 300 es
precision highp float;
precision highp int;
uniform sampler2D source_tex;
out vec4 color;
void main() {
    ivec2 size = textureSize(source_tex, 0);
    ivec2 coordinate = ivec2(mod(gl_FragCoord.xy, vec2(size)));
    vec4 texel = texelFetch(source_tex, coordinate, 0);
    color = vec4(texel.rgb, float(size.x + size.y) * 0.25);
}
)";

    enum class RenderStatus : std::uint8_t { Success = 0, Failure = 1, NoContext = 77 };

    [[nodiscard]] RenderStatus render_reference(Pixels &pixels) {
        const EglContext context{3};
        if (!context.valid) return RenderStatus::NoContext;
        const GLuint program = link_gl_program(ORIGINAL_VERTEX, ORIGINAL_FRAGMENT);
        return draw_and_read(program, false, nullptr, pixels) ? RenderStatus::Success
                                                              : RenderStatus::Failure;
    }

    [[nodiscard]] RenderStatus render_translated(Pixels &pixels) {
        constexpr const char *vertexSource = R"(#version 310 es
precision highp float;
precision highp int;
void main() {
    float x = float(gl_VertexID & 1);
    float y = float(gl_VertexID & 2) * 0.5;
    gl_Position = vec4(vec2(x, y) * 2.0 - 1.0, 0.0, 1.0);
}
)";
        constexpr const char *fragmentSource = R"(#version 310 es
precision highp float;
precision highp int;
layout(binding = 0) uniform sampler2D source_tex;
layout(location = 0) out vec4 color;
void main() {
    ivec2 size = textureSize(source_tex, 0);
    ivec2 coordinate = ivec2(mod(gl_FragCoord.xy, vec2(size)));
    vec4 texel = texelFetch(source_tex, coordinate, 0);
    color = vec4(texel.rgb, float(size.x + size.y) * 0.25);
}
)";
        const auto vertexSpirv = compile_vertex(vertexSource);
        const auto fragmentSpirv = compile_fragment(fragmentSource);
        const auto vertex = translate_gles2(vertexSpirv, Gles2Stage::Vertex);
        const auto fragment = translate_gles2(fragmentSpirv, Gles2Stage::Fragment);
        check(static_cast<bool>(vertex), vertex ? "" : vertex.error());
        check(static_cast<bool>(fragment), fragment ? "" : fragment.error());
        const EglContext context{2};
        if (!context.valid) return RenderStatus::NoContext;
        const GLuint program =
            link_gl_program(vertex->source.c_str(), fragment->source.c_str(), &vertex->reflection);
        return draw_and_read(program, true, &vertex->reflection, pixels) ? RenderStatus::Success
                                                                         : RenderStatus::Failure;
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
        const RenderStatus status = render_reference(pixels);
        const std::uint8_t statusValue = static_cast<std::uint8_t>(status);
        if (!write_all(STDOUT_FILENO, &statusValue, sizeof(statusValue))) return EXIT_FAILURE;
        if (status != RenderStatus::Success) return statusValue;
        return write_all(STDOUT_FILENO, pixels.data(), pixels.size()) ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    [[nodiscard]] int runtime_equivalence(const char *executable) {
        const auto reference = es3_reference(executable);
        if (!reference) return 77;
        Pixels translated{};
        const RenderStatus status = render_translated(translated);
        if (status == RenderStatus::NoContext) return 77;
        if (status == RenderStatus::Failure)
            throw std::runtime_error("could not render the translated shader in a GLES 2 context");
        check(translated == *reference,
            "translated GLES 2 texelFetch/textureSize/gl_VertexID quad matches GLES 3 readback "
            "bytes");
        return EXIT_SUCCESS;
    }
    // The int-vertex-varying / constant-array / integer-modulo patterns must
    // survive translation into real, compilable ESSL 1.00: the translated pair
    // is compiled and linked on a genuine GLES 2.0 context, not merely matched
    // as text.
    void int_varying_array_constant_and_modulo() {
        constexpr const char *vertexSource = R"(#version 310 es
precision highp float;
precision highp int;
out vec2 uv;
flat out int panel;
const vec2 corners[6] = vec2[6](vec2(0, 0), vec2(1, 0), vec2(0, 1),
                                vec2(0, 1), vec2(1, 0), vec2(1, 1));
void main() {
    panel = gl_VertexID / 6;
    uv = corners[gl_VertexID % 6];
    vec2 lo = panel == 0 ? vec2(0.0) : vec2(1.0);
    vec2 hi = panel == 0 ? vec2(0.5) : vec2(1.0);
    gl_Position = vec4(mix(lo, hi, uv) * 2.0 - 1.0, 0.0, 1.0);
}
)";
        constexpr const char *fragmentSource = R"(#version 310 es
precision highp float;
precision highp int;
flat in int panel;
out vec4 color;
void main() {
    color = panel == 0 ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0, 0.0, 1.0, 1.0);
}
)";
        const auto vertex = translate_gles2(compile_vertex(vertexSource), Gles2Stage::Vertex);
        check(static_cast<bool>(vertex), vertex ? "" : vertex.error());
        const auto fragment =
            translate_gles2(compile_fragment(fragmentSource), Gles2Stage::Fragment);
        check(static_cast<bool>(fragment), fragment ? "" : fragment.error());
        const EglContext context{2};
        if (!context.valid) return;
        const GLuint vertexShader = compile_gl_shader(GL_VERTEX_SHADER, vertex->source.c_str());
        const GLuint fragmentShader =
            compile_gl_shader(GL_FRAGMENT_SHADER, fragment->source.c_str());
        check(vertexShader != 0 && fragmentShader != 0,
            "the translated int-varying/array-constant/modulo pair compiles under ESSL 1.00");
        const GLuint program = glCreateProgram();
        glAttachShader(program, vertexShader);
        glAttachShader(program, fragmentShader);
        for (const auto &attribute : vertex->reflection.attributes)
            glBindAttribLocation(program, attribute.location, attribute.name.c_str());
        glLinkProgram(program);
        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        check(linked == GL_TRUE, "the translated program links on a GLES 2.0 context");
        glDeleteProgram(program);
        check(glGetError() == GL_NO_ERROR, "no GL error after compiling the translated pair");
    }

    void packed_texel_fetch_lowering() {
        constexpr const char *vertexSource = R"(#version 310 es
precision highp float;
out vec2 uv;
void main() { uv = vec2(0.0); gl_Position = vec4(0.0, 0.0, 0.0, 1.0); }
)";
        Gles2Options options;
        // uvec2 fetch translates and reflects.
        {
            constexpr const char *fragmentSource = R"(#version 310 es
precision highp float;
precision highp usampler2D;
uniform usampler2D hypr_packed;
out vec4 color;
void main() { uvec2 v = texelFetch(hypr_packed, ivec2(0, 0), 0).xy; color = vec4(float(v.x), float(v.y), 0.0, 1.0); }
)";
            options.packed_fields = {{"hypr_packed", 2}};
            const auto vertex = translate_gles2(compile_vertex(vertexSource), Gles2Stage::Vertex);
            check(static_cast<bool>(vertex), vertex ? "" : vertex.error());
            const auto fragment =
                translate_gles2(compile_fragment(fragmentSource), Gles2Stage::Fragment, options);
            check(static_cast<bool>(fragment), fragment ? "" : fragment.error());

            check(fragment->source.find("highp sampler2D hypr_packed;") != std::string::npos,
                "the packed sampler is emitted as a plain highp sampler2D");
            check(fragment->source.find("hypr_texsize_hypr_packed") != std::string::npos,
                "the packed field exposes its logical size through hypr_texsize_");
            check(std::any_of(fragment->reflection.samplers.begin(),
                      fragment->reflection.samplers.end(),
                      [](const Gles2Sampler &sampler) { return sampler.name == "hypr_packed"; }),
                "the packed sampler is reflected");
            const EglContext context{2};
            if (context.valid) {
                const GLuint fragmentShader =
                    compile_gl_shader(GL_FRAGMENT_SHADER, fragment->source.c_str());
                check(fragmentShader != 0, "the uvec2 packed fetch compiles under ESSL 1.00");
                glDeleteShader(fragmentShader);
            }
        }
        // uvec4 fetch translates.
        {
            constexpr const char *fragmentSourceValue = R"(#version 310 es
precision highp float;
precision highp usampler2D;
uniform usampler2D hypr_packed;
out vec4 color;
void main() { uvec4 v = texelFetch(hypr_packed, ivec2(0, 0), 0); color = vec4(float(v.x), float(v.y), float(v.z), float(v.w)); }
)";
            options.packed_fields = {{"hypr_packed", 4}};
            const auto fragment = translate_gles2(
                compile_fragment(fragmentSourceValue), Gles2Stage::Fragment, options);
            check(static_cast<bool>(fragment), fragment ? "" : fragment.error());
            check(fragment->source.find("hypr_texsize_hypr_packed") != std::string::npos,
                "the 4-lane packed field exposes its logical size");
        }
        // An unregistered usampler declines.
        {
            constexpr const char *fragmentSourceValue2 = R"(#version 310 es
precision highp float;
precision highp usampler2D;
uniform usampler2D hypr_packed;
out vec4 color;
void main() { color = vec4(float(texelFetch(hypr_packed, ivec2(0, 0), 0).x)); }
)";
            const auto fragment =
                translate_gles2(compile_fragment(fragmentSourceValue2), Gles2Stage::Fragment);
            check(!static_cast<bool>(fragment), "an unregistered usampler declines");
        }
        // texture() on a packed sampler declines naming texelFetch.
        {
            constexpr const char *fragmentSourceValue3 = R"(#version 310 es
precision highp float;
precision highp usampler2D;
uniform usampler2D hypr_packed;
out vec4 color;
void main() { color = vec4(float(texture(hypr_packed, vec2(0.5)).x)); }
)";
            options.packed_fields = {{"hypr_packed", 1}};
            const auto fragment = translate_gles2(
                compile_fragment(fragmentSourceValue3), Gles2Stage::Fragment, options);
            check(!static_cast<bool>(fragment), "texture() on a packed sampler declines");
            check(fragment.error().find("texelFetch") != std::string::npos,
                "the texture() decline names texelFetch");
        }
        // Dref (shadow) sample on a packed sampler declines naming texelFetch.
        {
            constexpr const char *fragmentSourceValue4 = R"(#version 310 es
precision highp float;
precision highp usampler2D;
uniform usampler2D hypr_packed;
out vec4 color;
void main() { color = vec4(float(texture(hypr_packed, vec2(0.5), 0.5).x)); }
)";
            options.packed_fields = {{"hypr_packed", 1}};
            const auto fragment = translate_gles2(
                compile_fragment(fragmentSourceValue4), Gles2Stage::Fragment, options);
            check(!static_cast<bool>(fragment), "Dref sample on a packed sampler declines");
            check(fragment.error().find("texelFetch") != std::string::npos,
                "the Dref decline names texelFetch");
        }
        // textureGather on a packed sampler declines naming texelFetch.
        {
            constexpr const char *fragmentSourceValue5 = R"(#version 310 es
precision highp float;
precision highp usampler2D;
uniform usampler2D hypr_packed;
out vec4 color;
void main() { color = vec4(float(textureGather(hypr_packed, vec2(0.5)).x)); }
)";
            options.packed_fields = {{"hypr_packed", 1}};
            const auto fragment = translate_gles2(
                compile_fragment(fragmentSourceValue5), Gles2Stage::Fragment, options);
            check(!static_cast<bool>(fragment), "textureGather on a packed sampler declines");
            check(fragment.error().find("texelFetch") != std::string::npos,
                "the textureGather decline names texelFetch");
        }
        // A nonzero LOD declines.
        {
            constexpr const char *fragmentSourceValue6 = R"(#version 310 es
precision highp float;
precision highp usampler2D;
uniform usampler2D hypr_packed;
out vec4 color;
void main() { color = vec4(float(texelFetch(hypr_packed, ivec2(0, 0), 1).x)); }
)";
            options.packed_fields = {{"hypr_packed", 1}};
            const auto fragment = translate_gles2(
                compile_fragment(fragmentSourceValue6), Gles2Stage::Fragment, options);
            check(!static_cast<bool>(fragment), "a nonzero LOD declines");
        }
        // Explicit LOD 0 admits.
        {
            constexpr const char *fragmentSourceValue7 = R"(#version 310 es
precision highp float;
precision highp usampler2D;
uniform usampler2D hypr_packed;
out vec4 color;
void main() { color = vec4(float(texelFetch(hypr_packed, ivec2(0, 0), 0).x)); }
)";
            options.packed_fields = {{"hypr_packed", 1}};
            const auto fragment = translate_gles2(
                compile_fragment(fragmentSourceValue7), Gles2Stage::Fragment, options);
            check(static_cast<bool>(fragment), fragment ? "" : fragment.error());
        }
    }

}  // namespace

void packed_sampler_declared_only_in_vertex_stage() {
    // The raster source appends the field helpers to every stage, so the vertex
    // stage declares the packed sampler and size without ever sampling it.
    constexpr const char *vertexSource = R"(#version 310 es
precision highp float;
precision highp int;
uniform highp usampler2D hc_tex_packed2;
uniform highp ivec3 hc_size_packed2;
highp uvec2 hc_read_packed2(highp int i){
    if(i<0 || i>=hc_size_packed2.x*hc_size_packed2.y*hc_size_packed2.z) return uvec2(0);
    highp int w=textureSize(hc_tex_packed2,0).x;
    return texelFetch(hc_tex_packed2,ivec2(i%w,i/w),0).xy;
}
void main() { gl_Position = vec4(0.0, 0.0, 0.0, 1.0); }
)";
    Gles2Options options;
    options.packed_fields = {{"hc_tex_packed2", 2}};
    const auto vertex = translate_gles2(compile_vertex(vertexSource), Gles2Stage::Vertex, options);
    check(static_cast<bool>(vertex), vertex ? "" : vertex.error());
    check(vertex->source.find("uniform highp sampler2D hc_tex_packed2;") != std::string::npos,
        "a vertex stage that only declares the packed sampler lowers its declaration");
    check(vertex->source.find("usampler2D") == std::string::npos,
        "no usampler2D token survives in the vertex stage");
}

void packed_sampler_function_use() {
    // Exact S6 shape: packed sampler used inside a helper function via
    // textureSize + texelFetch, with an ivec3 size uniform.
    constexpr const char *fragmentSource = R"(#version 310 es
precision highp float;
precision highp int;
uniform highp usampler2D hc_tex_packed2;
uniform highp ivec3 hc_size_packed2;
highp uvec2 hc_read_packed2(highp int i){
    if(i<0 || i>=hc_size_packed2.x*hc_size_packed2.y*hc_size_packed2.z) return uvec2(0);
    highp int w=textureSize(hc_tex_packed2,0).x;
    return texelFetch(hc_tex_packed2,ivec2(i%w,i/w),0).xy;
}
layout(location = 0) out vec4 color;
void main() { color = vec4(float(hc_read_packed2(0).x), 0.0, 0.0, 1.0); }
)";
    Gles2Options options;
    options.packed_fields = {{"hc_tex_packed2", 2}};
    const auto fragment =
        translate_gles2(compile_fragment(fragmentSource), Gles2Stage::Fragment, options);
    check(static_cast<bool>(fragment), fragment ? "" : fragment.error());
    check(fragment->source.find("uniform highp sampler2D hc_tex_packed2;") != std::string::npos,
        "the packed sampler is declared as highp sampler2D, not usampler2D");
    check(fragment->source.find("usampler2D") == std::string::npos,
        "no usampler2D token appears in the emitted source");
}

int main(int argc, char *const *argv) {
    if (argc > 1 && std::string_view{argv[1]} == "--gles3-reference") return reference_process();
    if (!glslang::InitializeProcess()) {
        std::cerr << "glslang process initialization failed\n";
        return EXIT_FAILURE;
    }
    int result = EXIT_SUCCESS;
    try {
        texel_fetch_and_size_reflection();
        nonzero_lod_and_extension();
        vertex_id_and_derivative_extensions();
        unsupported_samplers_and_offsets();
        named_source_sampling();
        ordinary_texture_and_cube_size();
        multiple_fragment_outputs_require_draw_buffers();
        int_varying_array_constant_and_modulo();
        packed_texel_fetch_lowering();
        packed_sampler_function_use();
        packed_sampler_declared_only_in_vertex_stage();
        result = runtime_equivalence(argv[0]);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        result = EXIT_FAILURE;
    }
    glslang::FinalizeProcess();
    return result;
}
