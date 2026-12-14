#pragma once

#include <algorithm>
#include <cmath>

namespace hyprimate {
    // Clockwise, starting at the top-left, in the coordinate space of the window body.
    struct CornerRadii {
        float topLeft = 0, topRight = 0, bottomRight = 0, bottomLeft = 0;

        constexpr CornerRadii() = default;
        constexpr CornerRadii(float radius)
            : topLeft(radius), topRight(radius), bottomRight(radius), bottomLeft(radius) {
        }
        constexpr CornerRadii(float tl, float tr, float br, float bl)
            : topLeft(tl), topRight(tr), bottomRight(br), bottomLeft(bl) {
        }

        constexpr bool operator==(const CornerRadii &) const = default;
        constexpr CornerRadii operator*(double scale) const {
            return {static_cast<float>(topLeft * scale),
                static_cast<float>(topRight * scale),
                static_cast<float>(bottomRight * scale),
                static_cast<float>(bottomLeft * scale)};
        }
        constexpr CornerRadii operator/(double scale) const {
            return {static_cast<float>(topLeft / scale),
                static_cast<float>(topRight / scale),
                static_cast<float>(bottomRight / scale),
                static_cast<float>(bottomLeft / scale)};
        }
        constexpr CornerRadii inset(float amount) const {
            return {std::max(topLeft - amount, 0.F),
                std::max(topRight - amount, 0.F),
                std::max(bottomRight - amount, 0.F),
                std::max(bottomLeft - amount, 0.F)};
        }
        constexpr float max() const {
            return std::max({topLeft, topRight, bottomRight, bottomLeft});
        }
        constexpr bool isRounded() const {
            return max() > 0;
        }
        constexpr bool uniform() const {
            return topLeft == topRight && topLeft == bottomRight && topLeft == bottomLeft;
        }
        bool valid() const {
            return std::isfinite(topLeft) && topLeft >= 0 && std::isfinite(topRight) &&
                   topRight >= 0 && std::isfinite(bottomRight) && bottomRight >= 0 &&
                   std::isfinite(bottomLeft) && bottomLeft >= 0;
        }
    };
}  // namespace hyprimate
