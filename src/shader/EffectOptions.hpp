#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "PackageTypes.hpp"

namespace hyprimate::shader {
    // Every Event before Wallpaper, which effects do not configure.
    inline constexpr std::size_t EFFECT_EVENT_COUNT = static_cast<std::size_t>(Event::Wallpaper);
    // The user-facing name: Move is "movement".
    std::string_view effect_event_name(Event event) noexcept;

    // Colors are 0xAARRGGBB integers or strings. Sets are comma-separated names.
    using OptionValue = std::variant<bool, std::int64_t, double, std::string, std::vector<double>>;
    // Names of nested tables are joined with dots, as in "fire.color".
    using OptionValues = std::vector<std::pair<std::string, OptionValue>>;
}  // namespace hyprimate::shader
