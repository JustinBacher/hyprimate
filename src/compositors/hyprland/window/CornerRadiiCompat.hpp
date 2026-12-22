#pragma once

#include <type_traits>

#include "shared/CornerRadii.hpp"

namespace hyprimate::hyprland {
    // Inspect the actual API type, not a compositor version or an optional header.
    template <typename Native>
    constexpr CornerRadii corner_radii(const Native &radii) {
        if constexpr (requires {
                          radii.topLeft;
                          radii.topRight;
                          radii.bottomRight;
                          radii.bottomLeft;
                      })
            return {radii.topLeft, radii.topRight, radii.bottomRight, radii.bottomLeft};
        else
            return CornerRadii{static_cast<float>(radii)};
    }

    template <typename Native>
    constexpr auto native_corner_radii(const CornerRadii &radii) {
        using Result = std::remove_cvref_t<Native>;
        if constexpr (requires(Result value) {
                          value.topLeft;
                          value.topRight;
                          value.bottomRight;
                          value.bottomLeft;
                      })
            return Result{radii.top_left, radii.top_right, radii.bottom_right, radii.bottom_left};
        else
            // Older compositors only supply uniform radii in the first place.
            return static_cast<Result>(radii.max());
    }
}  // namespace hyprimate::hyprland
