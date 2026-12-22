#include <algorithm>
#include <cmath>
#include <limits>

#include "window/paper/PaperBounds.hpp"

namespace hyprimate {
    // Capture-local conservative bounds for the reconstructed sheet and desktop SHADOW.
    Box paper_bounds(const PaperSurface &surface, Box capture) {
        // Empty/nonpositive or non-finite surface/capture geometry has no valid
        // projection; fall back to a finite 1x1 box instead of propagating NaN/inf.
        // A map with no published pose still needs a scheduled frame on this monitor.
        const Box fallback =
            std::isfinite(capture.w) && capture.w > 0 && std::isfinite(capture.h) && capture.h > 0
                ? Box{.x = capture.w * .5, .y = capture.h * .5, .w = 1, .h = 1}
                : Box{.x = 0, .y = 0, .w = 1, .h = 1};
        if (surface.points.empty() || !(surface.size.x > 0) || !(surface.size.y > 0) ||
            !std::isfinite(surface.size.x) || !std::isfinite(surface.size.y) ||
            !std::isfinite(capture.w) || capture.w <= 0 || !std::isfinite(capture.h) ||
            capture.h <= 0)
            return fallback;
        const double length = std::sqrt(surface.size.x * surface.size.y);
        const double unit = std::sqrt(capture.w * capture.h);
        const Vec2 axes{length * capture.w / surface.size.x, length * capture.h / surface.size.y};
        const Vec2 center{.5 * capture.w, .5 * capture.h};
        if (!std::isfinite(length) || !std::isfinite(unit) || !std::isfinite(axes.x) ||
            !std::isfinite(axes.y))
            return fallback;
        const bool shadow = std::isfinite(surface.shadow_strength) && surface.shadow_strength > 0;
        double left = std::numeric_limits<double>::infinity(), top = left, right = -left,
               bottom = -left;
        double nearest = 3, lateral = 0;
        for (const auto &point : surface.points) {
            if (!std::isfinite(point.position.x) || !std::isfinite(point.position.y) ||
                !std::isfinite(point.position.z))
                continue;
            nearest = std::min(nearest, 3.0 - point.position.z);
            lateral = std::max({lateral, std::abs(point.position.x), std::abs(point.position.y)});
            const double scale = 3. / std::max(.25, 3. - point.position.z);
            const double dx = point.position.x * axes.x, dy = point.position.y * axes.y;
            const double xValue = center.x + dx * scale, yValue = center.y + dy * scale;
            if (std::isfinite(xValue) && std::isfinite(yValue)) {
                left = std::min(left, xValue);
                right = std::max(right, xValue);
                top = std::min(top, yValue);
                bottom = std::max(bottom, yValue);
            }
            if (shadow) {
                // The material projects the SHADOW onto the desktop, not through the camera.
                const double height = unit * std::max(0., point.position.z);
                const double shadowX = center.x + dx + .32 * height;
                const double shadowY = center.y + dy + .42 * height;
                if (std::isfinite(shadowX) && std::isfinite(shadowY)) {
                    left = std::min(left, shadowX);
                    right = std::max(right, shadowX);
                    top = std::min(top, shadowY);
                    bottom = std::max(bottom, shadowY);
                }
            }
        }
        if (!std::isfinite(left) || !std::isfinite(right) || !std::isfinite(top) ||
            !std::isfinite(bottom))
            return fallback;
        // Include both lateral displacement and the perspective change from a curved
        // edge moving toward the eye. Use the same displacement limit as reconstruction.
        nearest = std::max(nearest - PAPER_PATCH_BULGE, .25);
        const double patch = surface.interaction_mesh ? 0. : PAPER_PATCH_BULGE;
        const double pad =
            2.0 + patch * ((3 / nearest) * (1 + lateral / nearest) * std::max(axes.x, axes.y) +
                              (shadow ? .42 * unit : 0.));
        if (!std::isfinite(pad)) return fallback;
        return {.x = left - pad,
            .y = top - pad,
            .w = right - left + 2 * pad,
            .h = bottom - top + 2 * pad};
    }
}  // namespace hyprimate
