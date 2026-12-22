#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

#include "WindowAnimationGeometry.hpp"

namespace hyprimate::animation::detail {
    bool same_observation(const Observation &lhs, const Observation &rhs) noexcept {
        return lhs.window == rhs.window && lhs.monitor == rhs.monitor &&
               lhs.workspace == rhs.workspace && same_box(lhs.body, rhs.body) &&
               same_box(lhs.capture, rhs.capture) && same_box(lhs.goal_body, rhs.goal_body) &&
               same_box(lhs.screen, rhs.screen) && same_box(lhs.work_area, rhs.work_area) &&
               lhs.workspace_offset.x == rhs.workspace_offset.x &&
               lhs.workspace_offset.y == rhs.workspace_offset.y &&
               lhs.floating_offset.x == rhs.floating_offset.x &&
               lhs.floating_offset.y == rhs.floating_offset.y && lhs.scale == rhs.scale &&
               lhs.mapped == rhs.mapped && lhs.fullscreen == rhs.fullscreen &&
               lhs.hidden == rhs.hidden && lhs.floating == rhs.floating &&
               lhs.animating_in == rhs.animating_in && lhs.layout_animated == rhs.layout_animated &&
               lhs.held == rhs.held && lhs.workspace_visible == rhs.workspace_visible &&
               lhs.workspace_moving == rhs.workspace_moving && lhs.pinned == rhs.pinned &&
               lhs.no_screen_share == rhs.no_screen_share && lhs.resize_held == rhs.resize_held;
    }

    Box presented_body(const Observation &observation) {
        return translated(observation.body,
            {observation.workspace_offset.x + observation.floating_offset.x,
                observation.workspace_offset.y + observation.floating_offset.y});
    }

    Box source_device(const Observation &observation) {
        const Vec2 offset{
            observation.workspace_offset.x + observation.floating_offset.x - observation.screen.x,
            observation.workspace_offset.y + observation.floating_offset.y - observation.screen.y};
        const auto source = translated(observation.capture, offset);
        return {source.x * observation.scale,
            source.y * observation.scale,
            source.w * observation.scale,
            source.h * observation.scale};
    }

    Box rest_capture(const Observation &observation, const Box &goal) {
        // Derive the decoration margins before applying the goal. Adding the
        // goal first can leave a one-ULP error when an animated body has exact
        // pixel margins, causing integral window-source admission to fail.
        return {.x = goal.x + (observation.capture.x - observation.body.x),
            .y = goal.y + (observation.capture.y - observation.body.y),
            .w = goal.w + (observation.capture.w - observation.body.w),
            .h = goal.h + (observation.capture.h - observation.body.h)};
    }

    Place place(const Observation &observation, Neighbourhood near, std::uint64_t seed) {
        if (near.cursor) {
            near.cursor->x -= observation.workspace_offset.x + observation.floating_offset.x;
            near.cursor->y -= observation.workspace_offset.y + observation.floating_offset.y;
        }
        return {.body = observation.body,
            .capture = observation.capture,
            .goal_body = observation.goal_body,
            .rest_capture = rest_capture(observation, observation.goal_body),
            .screen = observation.screen,
            .work_area = observation.work_area,
            .near = near,
            .seed = seed,
            .opening_edge = std::nullopt,
            .monitor = observation.monitor,
            .workspace = observation.workspace,
            .pinned = observation.pinned,
            .scale = observation.scale,
            .fullscreen = observation.fullscreen,
            .output_transform = observation.output_transform};
    }

    Step dying_step(const Place &place,
        Box source_device,
        double captured_scale,
        bool public_owned,
        MonitorId monitor,
        double elapsed) {
        auto screen = place.screen;
        if (public_owned) {
            // The model uses unoffset geometry; the snapshot includes workspace/floating offsets.
            screen.x = place.capture.x - source_device.x / captured_scale;
            screen.y = place.capture.y - source_device.y / captured_scale;
        }
        return {.elapsed = elapsed,
            .stalled = elapsed > STALL_SECONDS,
            .body = place.body,
            .capture = place.capture,
            .goal_body = place.goal_body,
            .rest_capture = place.rest_capture,
            .screen = screen,
            .work_area = place.work_area,
            .motion = std::nullopt,
            .dying = true,
            .monitor = monitor,
            .workspace = place.workspace,
            .pinned = place.pinned,
            .scale = place.scale,
            .fullscreen = place.fullscreen,
            .presentation_offset = {place.screen.x - screen.x, place.screen.y - screen.y}};
    }

    Box dying_footprint(const Box &bounds, const Box &screen, double captured_scale) {
        return {screen.x + (bounds.x / captured_scale),
            screen.y + (bounds.y / captured_scale),
            bounds.w / captured_scale,
            bounds.h / captured_scale};
    }

    Box clip_output_bounds(const Box &box, Vec2 extent) noexcept {
        if (!is_usable(box) || !std::isfinite(box.x + box.w) || !std::isfinite(box.y + box.h)) {
            return {};
        }
        const double x = std::max(0.0, box.x), y = std::max(0.0, box.y);
        return {x, y, std::min(extent.x, box.x + box.w) - x, std::min(extent.y, box.y + box.h) - y};
    }

    Box stable_canvas(const Box &box, Vec2 extent) noexcept {
        if (!is_usable(clip_output_bounds(box, extent)) || !std::isfinite(extent.x) ||
            !std::isfinite(extent.y) || extent.x < 1 || extent.y < 1) {
            return {};
        }
        // The span covers the box plus one pixel for the fractional phase of its
        // origin, rounded up to a 64 px class so small growth keeps one extent.
        // The origin is clamped so the canvas stays inside the output while still
        // covering the visible part.
        constexpr double classValue = 64.0;
        const auto axis = [](double low, double size, double limit) {
            const double whole = std::floor(limit);
            const double span =
                std::min(std::ceil((std::ceil(size) + 1.0) / classValue) * classValue, whole);
            return std::pair{std::clamp(std::floor(low), 0.0, whole - span), span};
        };
        const auto [x, w] = axis(box.x, box.w, extent.x);
        const auto [y, h] = axis(box.y, box.h, extent.y);
        return {x, y, w, h};
    }

    bool raster_safe(const Box &box, double scale) noexcept {
        // Leave room for compositor translation, integer rounding and padding.
        constexpr double limit = std::numeric_limits<int>::max() / 4.0;
        const auto fits = [scale](double value) {
            return std::isfinite(value) && std::abs(value) <= limit &&
                   std::abs(value * scale) <= limit;
        };
        return std::isfinite(scale) && scale > 0 && box.w > 0 && box.h > 0 && fits(box.x) &&
               fits(box.y) && fits(box.w) && fits(box.h) && fits(box.x + box.w) &&
               fits(box.y + box.h);
    }

    Box fit_canvas(
        const Box &bounds, Vec2 size, double scale, double max_edge, double max_pixels) noexcept {
        const double left = std::max(0.0, -bounds.x), top = std::max(0.0, -bounds.y);
        const double right = std::max(0.0, bounds.x + bounds.w - size.x);
        const double bottom = std::max(0.0, bounds.y + bounds.h - size.y);
        const auto fits = [&](double share) {
            // Mapped admission pads each side by two device pixels, then rounds outward.
            const double width = std::ceil((size.x + share * (left + right)) * scale) + 8;
            const double height = std::ceil((size.y + share * (top + bottom)) * scale) + 8;
            return width <= max_edge && height <= max_edge && width * height <= max_pixels;
        };
        if (fits(1)) return bounds;
        double low = 0, high = 1;
        for (int step = 0; step < 20; ++step) {
            const double middle = (low + high) / 2;
            (fits(middle) ? low : high) = middle;
        }
        return {
            -low * left, -low * top, size.x + low * (left + right), size.y + low * (top + bottom)};
    }
}  // namespace hyprimate::animation::detail
