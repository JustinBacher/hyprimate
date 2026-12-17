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

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "shader/Gles2Compiler.hpp"

namespace {

    void check(bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    }

    [[nodiscard]] std::vector<std::uint32_t> compile_fragment(const char *fragment_source) {
        glslang::TShader fragment{EShLangFragment};
        const char *text = fragment_source;
        fragment.setStrings(&text, 1);
        fragment.setEnvInput(
            glslang::EShSourceGlsl, EShLangFragment, glslang::EShClientOpenGL, 310);
        fragment.setEnvClient(glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
        fragment.setAutoMapLocations(true);
        fragment.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
        if (!fragment.parse(GetDefaultResources(), 310, ENoProfile, false, false, EShMsgSpvRules))
            throw std::runtime_error(fragment.getInfoLog());

        std::vector<std::uint32_t> words;
        const auto *intermediate = fragment.getIntermediate();
        if (!intermediate) throw std::runtime_error("glslang did not produce fragment SPIR-V");
        glslang::GlslangToSpv(*intermediate, words);
        return words;
    }

    struct StagePair {
        std::vector<std::uint32_t> vertex;
        std::vector<std::uint32_t> fragment;
    };

    [[nodiscard]] StagePair compile_pair(const char *vertex_source, const char *fragment_source) {
        glslang::TShader vertex{EShLangVertex};
        glslang::TShader fragment{EShLangFragment};
        const char *vertex_text = vertex_source;
        const char *fragment_text = fragment_source;
        vertex.setStrings(&vertex_text, 1);
        fragment.setStrings(&fragment_text, 1);
        for (auto *shader : {&vertex, &fragment}) {
            shader->setEnvInput(glslang::EShSourceGlsl,
                shader == &vertex ? EShLangVertex : EShLangFragment,
                glslang::EShClientOpenGL,
                310);
            shader->setEnvClient(glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
            shader->setAutoMapLocations(true);
            shader->setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
            if (!shader->parse(
                    GetDefaultResources(), 310, ENoProfile, false, false, EShMsgSpvRules))
                throw std::runtime_error(shader->getInfoLog());
        }

        glslang::TProgram program;
        program.addShader(&vertex);
        program.addShader(&fragment);
        if (!program.link(EShMsgSpvRules)) throw std::runtime_error(program.getInfoLog());

        StagePair pair;
        const auto *vertex_ir = program.getIntermediate(EShLangVertex);
        const auto *fragment_ir = program.getIntermediate(EShLangFragment);
        if (!vertex_ir || !fragment_ir) throw std::runtime_error("glslang did not produce SPIR-V");
        glslang::GlslangToSpv(*vertex_ir, pair.vertex);
        glslang::GlslangToSpv(*fragment_ir, pair.fragment);
        return pair;
    }

    // gl_FragCoord-derived operands keep every uint operation non-constant so the
    // emulation helpers survive into the ESSL 1.00 output. The runtime test reads
    // the center pixel of a 1920x1080 pbuffer, where gl_FragCoord is (960.5, 540.5).
    constexpr const char *vertex_source = R"(#version 310 es
layout(location = 0) in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); }
)";

    constexpr const char *uint_fragment_source = R"(#version 310 es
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

    constexpr const char *parity_fragment_source = R"(#version 310 es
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
        const auto source = translate(compile_fragment(uint_fragment_source),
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
        constexpr const char *fragment_source = R"(#version 310 es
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
        const auto source = translate(compile_fragment(fragment_source),
            hyprimate::shader::Gles2Stage::Fragment,
            hyprimate::shader::Gles2Options{});
        for (const char *helper : {"g_u_not", "g_u_lt", "g_u_eq"}) {
            check(source.find(helper) != std::string::npos,
                std::string("uint32 emulation emits the ") + helper + " helper");
        }
    }

    void uint32_vector_operands() {
        constexpr const char *fragment_source = R"(#version 310 es
precision highp float;
precision highp int;
layout(location = 0) out vec4 color;
void main() {
    uvec2 t = uvec2(uint(gl_FragCoord.x), uint(gl_FragCoord.y));
    uvec2 s = t + uvec2(1u, 2u);
    color = vec4(float(s.x & 255u) / 255.0, float(s.y & 255u) / 255.0, 0.0, 1.0);
}
)";
        const auto source = translate(compile_fragment(fragment_source),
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
            hyprimate::shader::translate_gles2(compile_fragment(uint_fragment_source),
                hyprimate::shader::Gles2Stage::Fragment,
                options);
        check(!static_cast<bool>(translated), "uint32 use is rejected when emulation is disabled");
        check(translated.error().find("emulation is disabled") != std::string::npos,
            "the rejection explains that emulation is disabled");
    }

    void float_shader_without_prelude() {
        constexpr const char *fragment_source = R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 color;
void main() { color = vec4(gl_FragCoord.xy / 1024.0, 0.0, 1.0); }
)";
        const auto source = translate(compile_fragment(fragment_source),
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

    const std::uint32_t seed = 747796405U;
    const std::uint32_t shift = seed & 31U;
    // Known operand pairs: 0/1 (borrow), all-ones (carry/overflow),
    // high-bit/one, and split halves.
    const std::array<std::uint32_t, 8> operands{
        0U, 1U, 0xFFFFFFFFU, 0xFFFFFFFFU, 0x80000000U, 1U, 0xFFFF0000U, 0x0000FFFFU};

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
            const EGLint config_attributes[] = {EGL_SURFACE_TYPE,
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
            if (eglChooseConfig(display, config_attributes, &config, 1, &count) == EGL_FALSE ||
                count != 1)
                return;
            const EGLint surface_attributes[] = {EGL_WIDTH,
                static_cast<EGLint>(WIDTH),
                EGL_HEIGHT,
                static_cast<EGLint>(HEIGHT),
                EGL_NONE};
            const EGLint context_attributes[] = {EGL_CONTEXT_CLIENT_VERSION, version, EGL_NONE};
            surface = eglCreatePbufferSurface(display, config, surface_attributes);
            context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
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

    [[nodiscard]] GLuint link_program(const char *vertex_source, const char *fragment_source) {
        const auto compile = [](GLenum kind, const char *source) {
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
                return GLuint{0};
            }
            return shader;
        };
        const GLuint vertex = compile(GL_VERTEX_SHADER, vertex_source);
        const GLuint fragment = compile(GL_FRAGMENT_SHADER, fragment_source);
        if (vertex == 0 || fragment == 0) {
            if (vertex != 0) glDeleteShader(vertex);
            if (fragment != 0) glDeleteShader(fragment);
            return 0;
        }
        const GLuint program = glCreateProgram();
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        glLinkProgram(program);
        glDeleteShader(vertex);
        glDeleteShader(fragment);
        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (linked == GL_FALSE) {
            std::array<char, 4096> message{};
            glGetProgramInfoLog(
                program, static_cast<GLsizei>(message.size()), nullptr, message.data());
            std::cerr << "GL program link failed: " << message.data() << '\n';
            glDeleteProgram(program);
            return 0;
        }
        return program;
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

    // Renders the native ESSL 3.00 program in the forked ES 3.0 process, one
    // operand pair per 14-pixel row, and pipes the raw readback bytes back.
    [[nodiscard]] int reference_process() {
        Pixels pixels{};
        std::uint8_t status = 1;
        EglContext context{3};
        if (!context.valid) {
            status = 77;
        } else {
            std::string vertex(vertex_source);
            std::string fragment(parity_fragment_source);
            vertex.replace(sizeof("#version ") - 1, 3, "300");
            fragment.replace(sizeof("#version ") - 1, 3, "300");
            const GLuint program = link_program(vertex.c_str(), fragment.c_str());
            if (program != 0) {
                const std::array<GLfloat, 6> positions{-1.0F, -1.0F, 3.0F, -1.0F, -1.0F, 3.0F};
                GLuint vertex_buffer = 0;
                glGenBuffers(1, &vertex_buffer);
                glBindBuffer(GL_ARRAY_BUFFER, vertex_buffer);
                glBufferData(GL_ARRAY_BUFFER, sizeof(positions), positions.data(), GL_STATIC_DRAW);
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
                const GLint uniform_a = glGetUniformLocation(program, "a");
                const GLint uniform_b = glGetUniformLocation(program, "b");
                const GLint uniform_seed = glGetUniformLocation(program, "seed");
                glViewport(0, 0, WIDTH, HEIGHT);
                glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
                glUseProgram(program);
                bool drawn = uniform_a != -1 && uniform_b != -1 && uniform_seed != -1;
                for (std::size_t operand = 0; drawn && operand < operands.size() / 2; ++operand) {
                    glClear(GL_COLOR_BUFFER_BIT);
                    glUniform1ui(uniform_a, operands[2 * operand]);
                    glUniform1ui(uniform_b, operands[2 * operand + 1]);
                    glUniform1ui(uniform_seed, seed);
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
                status = drawn ? 0 : 1;
            }
        }
        if (!write_all(STDOUT_FILENO, &status, sizeof(status))) return EXIT_FAILURE;
        if (status != 0) return status == 77 ? 77 : EXIT_FAILURE;
        return write_all(STDOUT_FILENO, pixels.data(), pixels.size()) ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    [[nodiscard]] int uint32_runtime_parity(const char *executable) {
        const auto reference = es3_reference(executable);
        if (!reference) return 77;

        const auto pair = compile_pair(vertex_source, parity_fragment_source);
        const auto emulated_vertex = translate(
            pair.vertex, hyprimate::shader::Gles2Stage::Vertex, hyprimate::shader::Gles2Options{});
        const auto emulated_fragment = translate_translation(pair.fragment,
            hyprimate::shader::Gles2Stage::Fragment,
            hyprimate::shader::Gles2Options{});

        // The test process runs under MESA_GLES_VERSION_OVERRIDE=2.0: the
        // translated ESSL 1.00 program renders in a real GLES 2.0 context.
        EglContext context{2};
        if (!context.valid) return 77;

        std::cerr << "GL_VERSION: " << reinterpret_cast<const char *>(glGetString(GL_VERSION))
                  << '\n';

        const GLuint program =
            link_program(emulated_vertex.c_str(), emulated_fragment.source.c_str());
        if (program == 0) throw std::runtime_error("the emulated ESSL 1.00 program does not build");

        // Lowered uint32 uniforms upload as lo16/hi16 vec2 pairs; the
        // reflection source names identify them inside the ESSL 1.00 program.
        const auto uniform_source = [&](const char *name) {
            for (const auto &uniform : emulated_fragment.reflection.uniforms) {
                if (uniform.name == name &&
                    uniform.role == hyprimate::shader::Gles2UniformRole::LoweredUint32)
                    return uniform.source;
            }
            throw std::runtime_error(std::string("uint32 uniform reflection is missing: ") + name);
        };
        const auto emulated_a = glGetUniformLocation(program, uniform_source("a").c_str());
        const auto emulated_b = glGetUniformLocation(program, uniform_source("b").c_str());
        const auto emulated_seed = glGetUniformLocation(program, uniform_source("seed").c_str());
        if (emulated_a == -1 || emulated_b == -1 || emulated_seed == -1)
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

        const auto prng_mix = [](std::uint32_t value) {
            value ^= value << 13U;
            value ^= value >> 17U;
            value ^= value << 5U;
            return value;
        };

        for (std::size_t operand = 0; operand < operands.size() / 2; ++operand) {
            const auto a = operands[2 * operand];
            const auto b = operands[2 * operand + 1];
            const std::array<std::uint32_t, 14> results{a + b,
                a - b,
                a * b,
                a & b,
                a | b,
                a ^ b,
                ~a,
                a << 13U,
                a >> 5U,
                a << shift,
                a >> shift,
                (a < b) ? 1U : 0U,
                (a == b) ? 1U : 0U,
                prng_mix(seed)};

            glClear(GL_COLOR_BUFFER_BIT);
            glUniform2f(
                emulated_a, static_cast<GLfloat>(a & 0xFFFFU), static_cast<GLfloat>(a >> 16));
            glUniform2f(
                emulated_b, static_cast<GLfloat>(b & 0xFFFFU), static_cast<GLfloat>(b >> 16));
            glUniform2f(emulated_seed,
                static_cast<GLfloat>(seed & 0xFFFFU),
                static_cast<GLfloat>(seed >> 16));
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

int main(int argc, char **argv) {
    if (argc > 1 && std::string_view{argv[1]} == "--gles3-reference") return reference_process();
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
