#include <array>

#include "gl/GlProgram.hpp"

namespace hyprimate::gl {
    namespace {
        void report_program_error(ProgramDiagnostic report,
            const char *label,
            const char *stage,
            const char *message) noexcept {
            if (report) report(label, stage, message);
        }

        [[nodiscard]] GLuint compile_shader(GLenum type,
            const GLchar *source,
            const char *label,
            ProgramDiagnostic report) noexcept {
            const GLuint shader = glCreateShader(type);
            if (shader == 0) {
                return 0;
            }
            glShaderSource(shader, 1, &source, nullptr);
            glCompileShader(shader);
            GLint compiled = GL_FALSE;
            glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
            if (compiled == GL_TRUE) {
                return shader;
            }

            std::array<GLchar, 1024> log{};
            glGetShaderInfoLog(shader, static_cast<GLsizei>(log.size()), nullptr, log.data());
            report_program_error(report,
                label,
                type == GL_VERTEX_SHADER ? "vertex shader" : "fragment shader",
                log.data());
            glDeleteShader(shader);
            return 0;
        }
    }  // namespace

    GLuint build_program(const GLchar *vertex,
        const GLchar *fragment,
        const char *label,
        ProgramDiagnostic report) noexcept {
        const GLuint vertexShader = compile_shader(GL_VERTEX_SHADER, vertex, label, report);
        if (vertexShader == 0) {
            return 0;
        }
        const GLuint fragmentShader = compile_shader(GL_FRAGMENT_SHADER, fragment, label, report);
        const GLuint program = fragmentShader != 0 ? glCreateProgram() : 0;
        GLint linked = GL_FALSE;
        if (program != 0) {
            glAttachShader(program, vertexShader);
            glAttachShader(program, fragmentShader);
            glLinkProgram(program);
            glGetProgramiv(program, GL_LINK_STATUS, &linked);
            if (linked == GL_TRUE) {
                glDetachShader(program, vertexShader);
                glDetachShader(program, fragmentShader);
            } else {
                std::array<GLchar, 1024> log{};
                glGetProgramInfoLog(program, static_cast<GLsizei>(log.size()), nullptr, log.data());
                report_program_error(report, label, "program", log.data());
                glDeleteProgram(program);
            }
        }
        if (fragmentShader != 0) {
            glDeleteShader(fragmentShader);
        }
        glDeleteShader(vertexShader);
        return linked == GL_TRUE ? program : 0;
    }
}  // namespace hyprimate::gl
