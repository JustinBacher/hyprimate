#pragma once

// GL-only half of the GLES 2.0 3D-texture atlas lowering (P3 Phase D3a): the
// atlas upload that binds the repacked R8 bytes as a GL_LUMINANCE 2D texture.
// The GL-free plan, repack and ESSL 1.00 helper generation live in
// gl/Gles2VolumeAtlas.hpp so the pinned GLES2 compiler can use them without
// linking GL; this header re-exports that pure API for GL-side callers.

#include <cstdint>
#include <expected>
#include <span>
#include <string>

#include <GLES3/gl3.h>

#include "gl/Gles2VolumeAtlas.hpp"

namespace hyprimate::gl {
    // Uploads the repacked atlas as a fresh GL_TEXTURE_2D (GL_LUMINANCE,
    // GL_UNSIGNED_BYTE, GL_NEAREST min/mag, GL_CLAMP_TO_EDGE wrap — every tap
    // the helper takes lands on a pixel centre, so no hardware filtering ever
    // crosses a tile border) on texture unit `unit`. The active texture unit,
    // the unit's previous GL_TEXTURE_2D binding and GL_UNPACK_ALIGNMENT are
    // restored before returning, including on the failure paths. Returns the
    // new texture name.
    [[nodiscard]] std::expected<GLuint, std::string> upload_gles2_texture_atlas(
        GLint unit, const Gles2TextureAtlasLayout &layout, std::span<const std::uint8_t> atlas);
}  // namespace hyprimate::gl