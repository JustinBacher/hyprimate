#pragma once

#include <cstdio>

#include "gl/RawGlState.hpp"
#include "gl/ShaderCompile.hpp"

namespace hyprimate::gl {
    // One pass per verified context owner. The owner must reset it before switching contexts.
    class AlphaMatte {
      public:
        template <class Bracket, class... Shadow>
        [[nodiscard]] bool draw(GLuint source, const SShadowedState &state, Shadow &...shadow) {
            if (m_failed) return false;
            const Bracket bracket{state, shadow...};
            if (!m_program && !initialize()) return false;
            glUseProgram(m_program);
            glBindVertexArray(m_vao);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, source);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            return true;
        }

        void reset(bool owner_current) noexcept {
            if (owner_current) {
                if (m_vao) glDeleteVertexArrays(1, &m_vao);
                if (m_program) glDeleteProgram(m_program);
            }
            m_vao = m_program = 0;
            m_failed = false;
        }

      private:
        bool initialize() {
            constexpr std::string_view vertex = R"(#version 300 es
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
            constexpr std::string_view fragment = R"(#version 300 es
precision highp float;
uniform highp sampler2D hypr_color;
layout(location = 0) out vec4 matte;
void main() { matte = vec4(texelFetch(hypr_color, ivec2(gl_FragCoord.xy), 0).a); }
)";
            std::string error;
            m_program = compile_raster_program(vertex, fragment, error);
            if (!m_program && !error.empty())
                std::fprintf(stderr, "hyprimate: alpha matte %s\n", error.c_str());
            if (m_program) {
                const GLint sampler = glGetUniformLocation(m_program, "hypr_color");
                if (sampler >= 0) {
                    glGenVertexArrays(1, &m_vao);
                    if (m_vao) {
                        glUseProgram(m_program);
                        glUniform1i(sampler, 0);
                        return true;
                    }
                }
            }
            reset(true);
            m_failed = true;
            return false;
        }

        GLuint m_program = 0, m_vao = 0;
        bool m_failed = false;
    };
}  // namespace hyprimate::gl
