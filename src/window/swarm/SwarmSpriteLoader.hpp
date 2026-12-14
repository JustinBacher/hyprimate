#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace hyprimate {
    struct SwarmSpriteImage {
        unsigned width;
        unsigned height;
        std::vector<std::uint8_t> pixels;  // row-major straight RGBA8
    };

    // Only missing built-ins fall back, and only when allow_embedded is true.
    [[nodiscard]] std::optional<SwarmSpriteImage> load_swarm_sprite_png(
        std::string_view name, std::string_view directory, bool allow_embedded);
}  // namespace hyprimate
