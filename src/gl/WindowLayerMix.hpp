#pragma once

#include <algorithm>
#include <array>
#include <chrono>

#include "gl/RawGlState.hpp"
#include "gl/ShaderCompile.hpp"

namespace hyprimate::gl {
    // How long the last image of one effect waits for the next effect to draw, and how long
    // the two then overlap.
    inline constexpr std::chrono::milliseconds WINDOW_HANDOFF_PENDING{80};
    inline constexpr std::chrono::milliseconds WINDOW_HANDOFF_BLEND{120};

    // The next effect's share of the picture.
    [[nodiscard]] inline float window_handoff_weight(
        std::chrono::steady_clock::duration elapsed) noexcept {
        const float t = std::clamp(std::chrono::duration<float>(elapsed) /
                                       std::chrono::duration<float>(WINDOW_HANDOFF_BLEND),
            0.F,
            1.F);
        return t * t * (3.F - 2.F * t);
    }

    // A premultiplied image and the pixels it covers (x, y, width, height). Texture 0 is
    // transparent, as is everything outside the box.
    struct WindowLayerMixInput {
        GLuint texture = 0;
        std::array<GLint, 4> box{};
        float opacity = 1;
    };

    // One pass per verified context owner. The owner must reset it before switching contexts.
    class WindowLayerMix {
      public:
        // Overwrites the framebuffer in state, whose first pixel is at origin.
        template <class Bracket, class... Shadow>
        [[nodiscard]] bool draw(const WindowLayerMixInput &outgoing,
            const WindowLayerMixInput &incoming,
            const std::array<GLint, 2> &origin,
            float incoming_weight,
            const SShadowedState &state,
            Shadow &...shadow) {
            if (m_failed) return false;
            const Bracket bracket{state, shadow...};
            if (!m_program && !initialize()) return false;
            glUseProgram(m_program);
            glBindVertexArray(m_vao);
            glUniform2i(m_origin, origin[0], origin[1]);
            bind(0, outgoing, 1.F - incoming_weight);
            bind(1, incoming, incoming_weight);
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
        void bind(std::size_t index, const WindowLayerMixInput &input, float weight) const {
            glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(index));
            glBindTexture(GL_TEXTURE_2D, input.texture);
            const auto &box = input.box;
            glUniform4i(m_boxes[index],
                box[0],
                box[1],
                input.texture ? box[2] : 0,
                input.texture ? box[3] : 0);
            glUniform1f(m_weights[index], weight * input.opacity);
        }

        bool initialize() {
            constexpr std::string_view vertex = R"(#version 300 es
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
            constexpr std::string_view fragment = R"(#version 300 es
precision highp float;
precision highp int;
uniform highp sampler2D outgoing;
uniform highp sampler2D incoming;
uniform ivec2 origin;
uniform ivec4 outgoing_box;
uniform ivec4 incoming_box;
uniform float outgoing_weight;
uniform float incoming_weight;
layout(location = 0) out vec4 color;
vec4 layer(highp sampler2D image, ivec4 box, float weight) {
    ivec2 at = ivec2(gl_FragCoord.xy) + origin - box.xy;
    if (any(lessThan(at, ivec2(0))) || any(greaterThanEqual(at, box.zw))) return vec4(0.0);
    return texelFetch(image, at, 0) * weight;
}
void main() {
    color = layer(outgoing, outgoing_box, outgoing_weight) +
            layer(incoming, incoming_box, incoming_weight);
}
)";
            std::string error;
            m_program = compile_raster_program(vertex, fragment, error);
            if (m_program) glGenVertexArrays(1, &m_vao);
            if (!m_program || !m_vao) {
                reset(true);
                m_failed = true;
                return false;
            }
            const auto uniform = [&](const char *name) {
                return glGetUniformLocation(m_program, name);
            };
            glUseProgram(m_program);
            glUniform1i(uniform("outgoing"), 0);
            glUniform1i(uniform("incoming"), 1);
            m_origin = uniform("origin");
            m_boxes = {uniform("outgoing_box"), uniform("incoming_box")};
            m_weights = {uniform("outgoing_weight"), uniform("incoming_weight")};
            return true;
        }

        GLuint m_program = 0, m_vao = 0;
        GLint m_origin = -1;
        std::array<GLint, 2> m_boxes{-1, -1}, m_weights{-1, -1};
        bool m_failed = false;
    };
}  // namespace hyprimate::gl
