#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>

#include "BurnGround.hpp"

namespace burn_ground_detail {
    using namespace hyprimate;
    inline bool inside(Vec2 point, Box box) noexcept {
        return point.x >= box.x && point.y >= box.y && point.x <= box.x + box.w &&
               point.y <= box.y + box.h;
    }
    struct GridAxis {
        double origin, pitch;
        std::size_t count;

        [[nodiscard]] double boundary(std::size_t index) const noexcept {
            return origin + static_cast<double>(index) * pitch;
        }
        [[nodiscard]] std::pair<std::size_t, std::size_t> crossed(
            double low, double high) const noexcept {
            if (!(low < high)) return {};
            const double limit = static_cast<double>(count);
            const double first = std::clamp((low - origin) / pitch, 0., limit);
            const double last = std::clamp((high - origin) / pitch, 0., limit);
            return {static_cast<std::size_t>(std::floor(first)),
                static_cast<std::size_t>(std::ceil(last))};
        }
    };
    // Normal burn durations are a few seconds, well within float's exact
    // millisecond-scale range here, so this preserves the existing healing
    // curves while keeping Cell compact. NaN is the only unusable duration;
    // it falls back, and infinities clamp to the float range.
    inline float duration_as_float(double value, float fallback, float minimum) noexcept {
        if (std::isnan(value)) return fallback;
        return static_cast<float>(std::clamp(value,
            static_cast<double>(minimum),
            static_cast<double>(std::numeric_limits<float>::max())));
    }
    inline float scorch_damage(float severity, float age, float lifetime, float healing) noexcept {
        if (severity <= 0) return 0;
        return severity *
               static_cast<float>(1.0 - smoothstep(static_cast<double>(lifetime),
                                            static_cast<double>(lifetime) +
                                                std::max(.001, static_cast<double>(healing)),
                                            static_cast<double>(age)));
    }
}  // namespace burn_ground_detail
