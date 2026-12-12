#pragma once

#include <array>

#include <GLES3/gl32.h>

namespace hyprimate::workspace::lava {
    // Prepared by the style; inactive variants do not contribute to these packs.
    struct Material {
        int variant = 0;
        // NOLINTBEGIN(readability-identifier-naming) Match the shader uniform pack names.
        std::array<float, 4> sharedA{};
        std::array<float, 4> sharedB{};
        std::array<float, 4> specialA{};
        std::array<float, 2> specialB{};
        // NOLINTEND(readability-identifier-naming)
        bool burn_up = false;

        bool operator==(const Material &) const = default;
    };

    // Each plane carries native accumulated RGB and this pass's coverage in alpha.
    // With these planes, the full scene images carry top-pass coverage in alpha.
    struct WindowPlanes {
        GLuint source_bottom = 0;
        GLuint source_windows = 0;
        GLuint destination_bottom = 0;
        GLuint destination_windows = 0;
    };
}  // namespace hyprimate::workspace::lava
