#pragma once

#include <array>

#include <GLES3/gl32.h>

#include "workspace/WorkspaceTransition.hpp"
#include "workspace/rotation/GapFill.hpp"

namespace hyprimate::workspace {
    // The caller owns the program, VAO and GL state bracket.
    using RotationUniforms = std::array<GLint, 13>;
    bool rotation_uniforms(GLuint program, RotationUniforms &uniforms);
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
        GLuint destination_wallpaper);
}  // namespace hyprimate::workspace
