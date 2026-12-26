#pragma once

#include <cstdint>

namespace hyprimate::config {
    enum class Style : std::uint8_t;
}

namespace hyprimate::animation {
    struct Handle {
        config::Style style{};
        std::uint32_t index = 0, generation = 0;
        bool operator==(const Handle &) const = default;
    };
}  // namespace hyprimate::animation
