#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>

#include "window/bubble/Bubble.hpp"

namespace hyprimate::detail {
    inline constexpr double PI_VALUE = std::numbers::pi;

    inline Vec3 normalize(Vec3 lhs) {
        const double length = std::sqrt(vec_dot(lhs, lhs));
        return length > 0 ? Vec3{.x = lhs.x / length, .y = lhs.y / length, .z = lhs.z / length}
                          : Vec3{.x = 1, .y = 0, .z = 0};
    }
    // The peel's degenerate input historically keeps the raw cross product; the other hole
    // geometry uses normalize's x-axis fallback. Valid spherical centres are unit vectors.
    inline void spherical_hole_frame(
        Vec3 centre, Vec3 &tangent, Vec3 &bitangent, bool fallback = true) {
        tangent = vec_cross(
            std::abs(centre.z) < .9 ? Vec3{.x = 0, .y = 0, .z = 1} : Vec3{.x = 1, .y = 0, .z = 0},
            centre);
        const double length = std::sqrt(vec_dot(tangent, tangent));
        if (length > 0) {
            tangent = {.x = tangent.x / length, .y = tangent.y / length, .z = tangent.z / length};
        } else if (fallback) {
            tangent = {.x = 1, .y = 0, .z = 0};
        }
        bitangent = vec_cross(centre, tangent);
    }
    inline void basis(Vec3 centre, Vec3 &tangent, Vec3 &bitangent) {
        spherical_hole_frame(centre, tangent, bitangent);
    }
    inline double radius_at(const BubbleSurface &surface, const BubbleHole &hole, double clock) {
        const double age = std::max(0.0, clock - hole.start);
        const double transient = surface.spherical ? .05 : .075;
        return surface.speed * (age - (transient * (1 - std::exp(-age / transient))));
    }
}  // namespace hyprimate::detail
