#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "workspace/WorkspaceTransition.hpp"

namespace hyprimate::workspace {
    // startAnimation's `left` means the incoming workspace starts to the right.
    // A slide style's optional direction overrides that sign; vertical slides
    // still use the material's horizontal travel axis.
    inline Direction animation_direction(bool left, std::string_view style) {
        const auto separator = style.find_first_of(" \t");
        if (separator != std::string_view::npos) {
            const auto start = style.find_first_not_of(" \t", separator);
            if (start != std::string_view::npos) {
                const auto word = style.substr(start, style.find_first_of(" \t", start) - start);
                if (word == "left" || word == "top") {
                    return Direction::Backward;
                }
                if (word == "right" || word == "bottom") {
                    return Direction::Forward;
                }
            }
        }
        return left ? Direction::Forward : Direction::Backward;
    }

    inline Direction direction_between(std::optional<std::uint32_t> source,
        std::optional<std::uint32_t> destination,
        bool source_special,
        bool destination_special) {
        if (source_special != destination_special) {
            return destination_special ? Direction::Forward : Direction::Backward;
        }
        return source && destination && *destination < *source ? Direction::Backward
                                                               : Direction::Forward;
    }
}  // namespace hyprimate::workspace
