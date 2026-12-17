#include <cstdint>
#include <string>

#include "gl/Gles2TextureAtlas.hpp"

namespace hyprimate::gl {
    std::expected<GLuint, std::string> upload_gles2_texture_atlas(
        GLint unit, const Gles2TextureAtlasLayout &layout, std::span<const std::uint8_t> atlas) {
        if (layout.tiles_per_row == 0 || layout.tiles_per_column == 0 || layout.atlas_width == 0 ||
            layout.atlas_height == 0)
            return std::unexpected("atlas layout is degenerate");
        const std::uint64_t expected =
            static_cast<std::uint64_t>(layout.atlas_width) * layout.atlas_height;
        if (atlas.size() != expected)
            return std::unexpected("atlas buffer holds " + std::to_string(atlas.size()) +
                                   " bytes, expected " + std::to_string(expected));

        GLint saved_active = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &saved_active);
        GLint saved_alignment = 0;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &saved_alignment);
        glActiveTexture(GL_TEXTURE0 + unit);
        GLint saved_binding = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &saved_binding);
        GLuint texture = 0;
        glGenTextures(1, &texture);
        if (texture == 0) {
            glBindTexture(GL_TEXTURE_2D, saved_binding);
            glPixelStorei(GL_UNPACK_ALIGNMENT, saved_alignment);
            glActiveTexture(saved_active);
            return std::unexpected("cannot create the atlas texture");
        }
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D,
            0,
            GL_LUMINANCE,
            static_cast<GLsizei>(layout.atlas_width),
            static_cast<GLsizei>(layout.atlas_height),
            0,
            GL_LUMINANCE,
            GL_UNSIGNED_BYTE,
            atlas.data());
        glBindTexture(GL_TEXTURE_2D, saved_binding);
        glPixelStorei(GL_UNPACK_ALIGNMENT, saved_alignment);
        glActiveTexture(saved_active);
        return texture;
    }
}  // namespace hyprimate::gl