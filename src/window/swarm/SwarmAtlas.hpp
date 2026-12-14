#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "window/swarm/SwarmSprite.hpp"

namespace hyprimate {
    struct SwarmSpriteSheet {
        std::vector<SpriteFrame> frames;
        double forward = 0.0;
        double stride = 1.0;
        double core_share = 0.0;
    };

    // On success, writes a row-major premultiplied RGBA8 atlas and its measured frame metadata.
    [[nodiscard]] bool bake_swarm_atlas(std::string_view creature,
        std::string_view directory,
        bool allow_embedded,
        SwarmSpriteSheet &sheet,
        std::vector<std::uint8_t> &pixels);
}  // namespace hyprimate
