#pragma once

#include <array>
#include <cstddef>

#include <GLES3/gl3.h>

namespace hyprimate::gl {
    inline constexpr std::array<GLenum, 9> RASTER_CAPABILITIES{GL_STENCIL_TEST,
        GL_DEPTH_TEST,
        GL_CULL_FACE,
        GL_RASTERIZER_DISCARD,
        GL_SAMPLE_ALPHA_TO_COVERAGE,
        GL_SAMPLE_COVERAGE,
        GL_POLYGON_OFFSET_FILL,
        GL_PRIMITIVE_RESTART_FIXED_INDEX,
        GL_DITHER};

    inline void set_capability(GLenum cap, bool enabled) {
        if (enabled)
            glEnable(cap);
        else
            glDisable(cap);
    }

    template <std::size_t Size>
    std::array<bool, Size> suspend_capabilities(const std::array<GLenum, Size> &caps) {
        std::array<bool, Size> enabled;
        for (std::size_t i = 0; i < Size; ++i) {
            enabled[i] = glIsEnabled(caps[i]) != GL_FALSE;
            if (enabled[i]) glDisable(caps[i]);
        }
        return enabled;
    }

    template <std::size_t Size>
    void restore_capabilities(
        const std::array<GLenum, Size> &caps, const std::array<bool, Size> &enabled) {
        for (std::size_t i = 0; i < Size; ++i) set_capability(caps[i], enabled[i]);
    }
}  // namespace hyprimate::gl
