#pragma once

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#if !defined(__gl2_h_) && !defined(__gl3_h_)
#include <GLES3/gl3.h>
#endif
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace hyprimate::shader::gles2_test {

    struct EglContext {
        EGLDisplay display = EGL_NO_DISPLAY;
        EGLSurface surface = EGL_NO_SURFACE;
        EGLContext context = EGL_NO_CONTEXT;
        bool valid = false;

        EglContext(EGLint version, unsigned width, unsigned height) {
            display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
            EGLint major = 0;
            EGLint minor = 0;
            if (display == EGL_NO_DISPLAY || eglInitialize(display, &major, &minor) == EGL_FALSE ||
                eglBindAPI(EGL_OPENGL_ES_API) == EGL_FALSE)
                return;
            const EGLint renderable = version >= 3 ? EGL_OPENGL_ES3_BIT_KHR : EGL_OPENGL_ES2_BIT;
            const std::array<EGLint, 13> configAttributes = {EGL_SURFACE_TYPE,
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
            if (eglChooseConfig(display, configAttributes.data(), &config, 1, &count) ==
                    EGL_FALSE ||
                count != 1)
                return;
            const std::array<EGLint, 5> surfaceAttributes = {EGL_WIDTH,
                static_cast<EGLint>(width),
                EGL_HEIGHT,
                static_cast<EGLint>(height),
                EGL_NONE};
            const std::array<EGLint, 3> contextAttributes = {
                EGL_CONTEXT_CLIENT_VERSION, version, EGL_NONE};
            surface = eglCreatePbufferSurface(display, config, surfaceAttributes.data());
            context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttributes.data());
            valid = surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT &&
                    eglMakeCurrent(display, surface, surface, context) != EGL_FALSE;
        }

        EglContext(const EglContext &) = delete;
        EglContext &operator=(const EglContext &) = delete;
        EglContext(EglContext &&) = delete;
        EglContext &operator=(EglContext &&) = delete;

        ~EglContext() {
            if (display == EGL_NO_DISPLAY) return;
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
            if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
            eglTerminate(display);
        }
    };

    [[nodiscard]] inline GLuint compile_gl_shader(GLenum kind, std::string_view source) {
        const GLuint shader = glCreateShader(kind);
        const char *text = source.data();
        const auto length = static_cast<GLint>(source.size());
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

    template <typename BindAttributes>
    [[nodiscard]] inline GLuint link_gl_program(std::string_view vertex_source,
        std::string_view fragment_source,
        BindAttributes &&bind_attributes) {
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
        bind_attributes(program);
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

    [[nodiscard]] inline GLuint link_gl_program(
        std::string_view vertex_source, std::string_view fragment_source) {
        return link_gl_program(vertex_source, fragment_source, [](GLuint) {});
    }

    enum class RenderStatus : std::uint8_t { Success = 0, Failure = 1, NoContext = 77 };

    [[nodiscard]] inline bool write_all(int descriptor, const void *data, std::size_t size) {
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

    [[nodiscard]] inline bool read_all(int descriptor, void *data, std::size_t size) {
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

    template <std::size_t ByteCount>
    [[nodiscard]] inline std::optional<std::array<std::uint8_t, ByteCount>> es3_reference(
        const char *executable) {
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
            std::array<std::uint8_t, ByteCount> pixels{};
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

    template <std::size_t ByteCount, typename RenderReference>
    [[nodiscard]] inline int run_es3_reference_process(RenderReference &&render_reference) {
        try {
            std::array<std::uint8_t, ByteCount> pixels{};
            const RenderStatus status = render_reference(pixels);
            const auto statusValue = static_cast<std::uint8_t>(status);
            if (!write_all(STDOUT_FILENO, &statusValue, sizeof(statusValue))) return EXIT_FAILURE;
            if (status != RenderStatus::Success) return statusValue;
            return write_all(STDOUT_FILENO, pixels.data(), pixels.size()) ? EXIT_SUCCESS
                                                                          : EXIT_FAILURE;
        } catch (const std::exception &error) {
            std::cerr << error.what() << '\n';
            return EXIT_FAILURE;
        } catch (...) {
            std::cerr << "non-std exception escaped the GLES 3 reference process\n";
            return EXIT_FAILURE;
        }
    }

}  // namespace hyprimate::shader::gles2_test
