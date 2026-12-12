#include <algorithm>
#include <array>
#include <cmath>

#include "workspace/rotation/RotationGeometry.hpp"
#include "workspace/rotation/RotationRenderer.hpp"

namespace hyprimate::workspace {
    bool rotation_uniforms(GLuint program, RotationUniforms &uniforms) {
        const std::array<const char *, 13> NAMES{"sourceImage",
            "destinationImage",
            "sourceWall",
            "destinationWall",
            "sourceInverse",
            "destinationInverse",
            "size",
            "progress",
            "direction",
            "blurRadius",
            "style",
            "matching",
            "gapColor"};
        for (std::size_t i = 0; i < NAMES.size(); ++i) {
            uniforms[i] = glGetUniformLocation(program, NAMES[i]);
            if (uniforms[i] < 0) {
                return false;
            }
        }
        return true;
    }

    bool draw_rotation(GLuint program,
        GLuint vao,
        const RotationUniforms &uniforms,
        GLuint src,
        GLuint dst,
        GLuint out,
        GLuint source_framebuffer,
        GLuint presentation_framebuffer,
        int width,
        int height,
        double position,
        Direction direction,
        const GapFill &gap,
        bool matching_wallpaper,
        GLuint source_wallpaper,
        GLuint destination_wallpaper) {
        if (program == 0 || vao == 0 || src == 0 || dst == 0 || out == 0 || source_wallpaper == 0 ||
            destination_wallpaper == 0 || src == dst || src == out || dst == out ||
            out == source_wallpaper || out == destination_wallpaper || source_framebuffer == 0 ||
            presentation_framebuffer == 0 || source_framebuffer == presentation_framebuffer ||
            width <= 0 || height <= 0 || !std::isfinite(position) || position < 0 || position > 1) {
            return false;
        }
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        const std::array<GLuint, 4> INPUTS{src, dst, source_wallpaper, destination_wallpaper};
        for (std::size_t i = 0; i < INPUTS.size(); ++i) {
            glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i));
            glBindSampler(static_cast<GLuint>(i), 0);
            glBindTexture(GL_TEXTURE_2D, INPUTS[i]);
        }
        glActiveTexture(GL_TEXTURE0);
        const auto FRAME =
            rotation::make_frame({.width = width, .height = height}, position, direction);
        glUseProgram(program);
        for (std::size_t i = 0; i < INPUTS.size(); ++i) {
            glUniform1i(uniforms[i], static_cast<GLint>(i));
        }
        glUniformMatrix3fv(uniforms[4], 1, GL_FALSE, FRAME.source.data());
        glUniformMatrix3fv(uniforms[5], 1, GL_FALSE, FRAME.destination.data());
        glUniform2f(uniforms[6], static_cast<float>(width), static_cast<float>(height));
        glUniform1f(uniforms[7], static_cast<float>(position));
        glUniform1f(uniforms[8], direction == Direction::Forward ? 1.0F : -1.0F);
        glUniform1f(
            uniforms[9], std::isfinite(gap.blur) ? std::clamp(gap.blur, 0.0F, 64.0F) : 0.0F);
        glUniform1i(uniforms[10], static_cast<int>(gap.style));
        glUniform1i(uniforms[11], matching_wallpaper ? 1 : 0);
        glUniform4fv(uniforms[12], 1, gap.color.data());
        glBindVertexArray(vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        return true;
    }
}  // namespace hyprimate::workspace
