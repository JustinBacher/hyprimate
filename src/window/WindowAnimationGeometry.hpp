#pragma once

#include <cstdint>

#include "WindowAnimationPort.hpp"

namespace hyprimate::animation::detail {
    constexpr Box translated(Box box, Vec2 offset) noexcept {
        box.x += offset.x;
        box.y += offset.y;
        return box;
    }

    inline constexpr bool same_box(const Box &lhs, const Box &rhs) noexcept {
        return lhs.x == rhs.x && lhs.y == rhs.y && lhs.w == rhs.w && lhs.h == rhs.h;
    }
    bool same_observation(const Observation &lhs, const Observation &rhs) noexcept;
    Place place(const Observation &observation, Neighbourhood near, std::uint64_t seed);
    Box presented_body(const Observation &observation);
    Box source_device(const Observation &observation);
    Box rest_capture(const Observation &observation, const Box &goal);
    Step dying_step(const Place &place,
        Box source_device,
        double captured_scale,
        bool public_owned,
        MonitorId monitor,
        double elapsed);
    Box dying_footprint(const Box &bounds, const Box &screen, double captured_scale);
    Box clip_output_bounds(const Box &bounds, Vec2 extent) noexcept;
    // Output-contained canvas that covers the visible part of `bounds`. Its size
    // depends only on bounds.w/h rounded up to a 64 px class, never on how the
    // box is clipped, so a box sliding across an output edge or growing slightly
    // keeps one pool-reusable work-buffer extent. Empty when the bounds or
    // extent are unusable.
    Box stable_canvas(const Box &bounds, Vec2 extent) noexcept;
    // Before compositor Pixman/GL conversions, require safe coordinates,
    // extents and endpoints in both logical and physical pixels.
    bool raster_safe(const Box &box, double scale) noexcept;
    // `bounds` around a capture of `size`, with every margin shrunk by one common
    // factor until the padded device canvas fits the surface limits. An effect
    // that outgrows them loses its far edges instead of the whole animation.
    Box fit_canvas(
        const Box &bounds, Vec2 size, double scale, double max_edge, double max_pixels) noexcept;

    template <class Port>
    void damage_box(Port &port, const Box &box, bool profile) {
        if constexpr (requires { port.damage_profile(box); }) {
            if (profile) {
                port.damage_profile(box);
                return;
            }
        }
        port.damage(box);
    }
}  // namespace hyprimate::animation::detail
