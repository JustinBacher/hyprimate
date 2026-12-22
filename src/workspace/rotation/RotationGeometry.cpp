#include <algorithm>
#include <cmath>

#include "RotationGeometry.hpp"

namespace hyprimate::workspace::rotation {
    namespace {
        std::array<float, 9> inverse(double angle, double center_x, double center_y) {
            const double cosine = std::cos(angle);
            const double sine = std::sin(angle);
            return {static_cast<float>(cosine),
                static_cast<float>(-sine),
                0,
                static_cast<float>(sine),
                static_cast<float>(cosine),
                0,
                static_cast<float>(center_x - (cosine * center_x) - (sine * center_y)),
                static_cast<float>(center_y + (sine * center_x) - (cosine * center_y)),
                1};
        }
    }  // namespace
    Frame make_frame(Extent extent, double position, Direction direction) {
        const double progress = std::isfinite(position) ? std::clamp(position, 0.0, 1.0) : 0.0;
        const double width = std::max(extent.width, 1);
        const double radius = 2.0 * width;
        const double step = 2.0 * std::atan(width / (2.0 * radius));
        const double sign = direction == Direction::Forward ? 1.0 : -1.0;
        const double outgoing = -sign * step * progress;
        const double incoming = sign * step * (1.0 - progress);
        return {.source = inverse(outgoing, width / 2.0, extent.height + radius),
            .destination = inverse(incoming, width / 2.0, extent.height + radius),
            .source_angle = outgoing,
            .destination_angle = incoming};
    }
}  // namespace hyprimate::workspace::rotation
