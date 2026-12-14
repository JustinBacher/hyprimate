#pragma once

#include <algorithm>
#include <cmath>

#include "IntactTransport.hpp"

// Shared episode math; mode-specific solvers and constants stay in their own units.
namespace hyprimate::construction::studies::intact_transport_detail {
    constexpr Vec2 operator+(Vec2 a, Vec2 b) noexcept {
        return vec_add(a, b);
    }
    constexpr Vec2 operator-(Vec2 a, Vec2 b) noexcept {
        return vec_subtract(a, b);
    }
    constexpr Vec2 operator*(Vec2 a, double s) noexcept {
        return vec_scale(a, s);
    }
    constexpr Vec3 operator+(Vec3 a, Vec3 b) noexcept {
        return vec_add(a, b);
    }
    constexpr Vec3 operator-(Vec3 a, Vec3 b) noexcept {
        return vec_subtract(a, b);
    }
    constexpr Vec3 operator*(Vec3 a, double s) noexcept {
        return vec_scale(a, s);
    }
    constexpr double right(Box b) noexcept {
        return b.x + b.w;
    }
    constexpr double bottom(Box b) noexcept {
        return b.y + b.h;
    }
    constexpr double dot(Vec2 a, Vec2 b) noexcept {
        return vec_dot(a, b);
    }
    inline double length(Vec2 v) noexcept {
        return vec_length(v);
    }
    inline bool usable(Box b) noexcept {
        return is_usable(b) && std::isfinite(right(b)) && std::isfinite(bottom(b));
    }
    inline double ease(double x) noexcept {
        return smoothstep(0, 1, x);
    }
    inline double approach(double from, double to, double amount) noexcept {
        return from + std::clamp(to - from, -amount, amount);
    }
}  // namespace hyprimate::construction::studies::intact_transport_detail
