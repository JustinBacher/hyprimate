#pragma once

#include <algorithm>
#include <cmath>

namespace hyprimate {
    // Clockwise, starting at the top-left, in the coordinate space of the window body.
    struct CornerRadii {
        float top_left = 0, top_right = 0, bottom_right = 0, bottom_left = 0;

        constexpr CornerRadii() = default;
        constexpr CornerRadii(float radius)
            : top_left(radius), top_right(radius), bottom_right(radius), bottom_left(radius) {
        }
        constexpr CornerRadii(float tl, float tr, float br, float bl)
            : top_left(tl), top_right(tr), bottom_right(br), bottom_left(bl) {
        }

        constexpr bool operator==(const CornerRadii &) const = default;
        constexpr CornerRadii operator*(double scale) const {
            return {static_cast<float>(top_left * scale),
                static_cast<float>(top_right * scale),
                static_cast<float>(bottom_right * scale),
                static_cast<float>(bottom_left * scale)};
        }
        constexpr CornerRadii operator/(double scale) const {
            return {static_cast<float>(top_left / scale),
                static_cast<float>(top_right / scale),
                static_cast<float>(bottom_right / scale),
                static_cast<float>(bottom_left / scale)};
        }
        [[nodiscard]] constexpr CornerRadii inset(float amount) const {
            return {std::max(top_left - amount, 0.F),
                std::max(top_right - amount, 0.F),
                std::max(bottom_right - amount, 0.F),
                std::max(bottom_left - amount, 0.F)};
        }
        [[nodiscard]] constexpr float max() const {
            return std::max({top_left, top_right, bottom_right, bottom_left});
        }
        [[nodiscard]] constexpr bool is_rounded() const {
            return max() > 0;
        }
        [[nodiscard]] constexpr bool uniform() const {
            return top_left == top_right && top_left == bottom_right && top_left == bottom_left;
        }
        [[nodiscard]] bool valid() const {
            return std::isfinite(top_left) && top_left >= 0 && std::isfinite(top_right) &&
                   top_right >= 0 && std::isfinite(bottom_right) && bottom_right >= 0 &&
                   std::isfinite(bottom_left) && bottom_left >= 0;
        }
    };
}  // namespace hyprimate
