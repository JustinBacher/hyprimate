#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace hyprimate {

    struct Vec2 {
        double x = 0;
        double y = 0;
        constexpr bool operator==(const Vec2 &) const = default;
    };

    struct Vec3 {
        double x = 0, y = 0, z = 0;
        constexpr bool operator==(const Vec3 &) const = default;
    };

    // Deliberately named functions, not binary operators: hyprimate-adjacent namespaces and
    // TU-local scopes already define free operator+/-/* for these types (construction,
    // swarm_detail, SheetFrame and the construction studies), so a hyprimate-level member or
    // free operator would compete with them and be ambiguous at those call sites. Qualified
    // hyprimate::vec_* calls are unambiguous everywhere. Templated on the vector type (rather
    // than overloaded on Vec2/Vec3) so the field-identical planet_hop::Vec3 can reuse them
    // without a conversion.
    template <typename V>
    [[nodiscard]] constexpr V vec_add(V lhs, V rhs) noexcept {
        if constexpr (requires { lhs.z; }) {
            return {.x = lhs.x + rhs.x, .y = lhs.y + rhs.y, .z = lhs.z + rhs.z};
        } else {
            return {.x = lhs.x + rhs.x, .y = lhs.y + rhs.y};
        }
    }
    template <typename V>
    [[nodiscard]] constexpr V vec_subtract(V lhs, V rhs) noexcept {
        if constexpr (requires { lhs.z; }) {
            return {.x = lhs.x - rhs.x, .y = lhs.y - rhs.y, .z = lhs.z - rhs.z};
        } else {
            return {.x = lhs.x - rhs.x, .y = lhs.y - rhs.y};
        }
    }
    template <typename V>
    [[nodiscard]] constexpr V vec_negate(V value) noexcept {
        if constexpr (requires { value.z; }) {
            return {.x = -value.x, .y = -value.y, .z = -value.z};
        } else {
            return {.x = -value.x, .y = -value.y};
        }
    }
    template <typename V>
    [[nodiscard]] constexpr V vec_scale(V value, double factor) noexcept {
        if constexpr (requires { value.z; }) {
            return {.x = value.x * factor, .y = value.y * factor, .z = value.z * factor};
        } else {
            return {.x = value.x * factor, .y = value.y * factor};
        }
    }
    template <typename V>
    [[nodiscard]] constexpr double vec_dot(V lhs, V rhs) noexcept {
        if constexpr (requires { lhs.z; }) {
            return (lhs.x * rhs.x) + (lhs.y * rhs.y) + (lhs.z * rhs.z);
        } else {
            return (lhs.x * rhs.x) + (lhs.y * rhs.y);
        }
    }
    // Three-dimensional vectors only.
    template <typename V>
    [[nodiscard]] constexpr V vec_cross(V lhs, V rhs) noexcept {
        return {.x = (lhs.y * rhs.z) - (lhs.z * rhs.y),
            .y = (lhs.z * rhs.x) - (lhs.x * rhs.z),
            .z = (lhs.x * rhs.y) - (lhs.y * rhs.x)};
    }
    template <typename V>
    [[nodiscard]] constexpr double vec_length_squared(V value) noexcept {
        return vec_dot(value, value);
    }
    template <typename V>
    [[nodiscard]] inline double vec_length(V value) noexcept {
        if constexpr (requires { value.z; }) {
            return std::hypot(value.x, value.y, value.z);
        } else {
            return std::hypot(value.x, value.y);
        }
    }
    // Callers keep their own near-zero threshold and fallback: no single default fits both
    // the paper mesh (1e-15) and planet scene (1e-12) uses.
    template <typename V>
    [[nodiscard]] inline V vec_normalized(V value, double minimum_length, V fallback) noexcept {
        const double LENGTH = vec_length(value);
        return LENGTH > minimum_length ? vec_scale(value, 1 / LENGTH) : fallback;
    }
    template <typename V>
    [[nodiscard]] constexpr V vec_mix(V first, V second, double progress) noexcept {
        return vec_add(first, vec_scale(vec_subtract(second, first), progress));
    }
    template <typename V>
    [[nodiscard]] inline V vec_limit(V value, double maximum) noexcept {
        const double LENGTH = vec_length(value);
        return LENGTH > maximum ? vec_scale(value, maximum / LENGTH) : value;
    }

    enum class Transition { Open, Close };
    enum class Edge { Left, Right, Top, Bottom };

    // Any combination of the four screen edges.
    struct EdgeSet {
        std::uint8_t bits = 0;
        constexpr void add(Edge edge) noexcept {
            bits |= static_cast<std::uint8_t>(1U << static_cast<unsigned>(edge));
        }
        [[nodiscard]] constexpr bool has(Edge edge) const noexcept {
            return ((static_cast<unsigned>(bits) >> static_cast<unsigned>(edge)) & 1U) != 0;
        }
        [[nodiscard]] constexpr bool empty() const noexcept {
            return bits == 0;
        }
        constexpr bool operator==(const EdgeSet &) const = default;
    };

    // Logical pixels, y down. Member predicates (not free right()/bottom()/overlaps()) because
    // several construction headers already define free functions of those names for Box.
    struct Box {
        double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
        constexpr bool operator==(const Box &) const = default;
        [[nodiscard]] constexpr bool empty() const noexcept {
            return w == 0.0 || h == 0.0;
        }
        [[nodiscard]] constexpr double right() const noexcept {
            return x + w;
        }
        [[nodiscard]] constexpr double bottom() const noexcept {
            return y + h;
        }
        [[nodiscard]] constexpr Vec2 center() const noexcept {
            return {.x = x + (w * 0.5), .y = y + (h * 0.5)};
        }
        [[nodiscard]] constexpr double area() const noexcept {
            return w * h;
        }
        // Positive-area overlap only: touching edges does not count, matching the existing
        // local overlaps(Box, Box) copies this replaces.
        [[nodiscard]] constexpr bool overlaps(const Box &other) const noexcept {
            return x < other.right() && other.x < right() && y < other.bottom() &&
                   other.y < bottom();
        }
        // Half-open point containment: [x, right) x [y, bottom).
        [[nodiscard]] constexpr bool contains(Vec2 point) const noexcept {
            return point.x >= x && point.x < right() && point.y >= y && point.y < bottom();
        }
        [[nodiscard]] constexpr bool contains(const Box &other) const noexcept {
            return other.x >= x && other.y >= y && other.right() <= right() &&
                   other.bottom() <= bottom();
        }
        [[nodiscard]] inline bool has_finite_edges() const noexcept {
            return std::isfinite(right()) && std::isfinite(bottom());
        }
    };

    // True when every coordinate is finite and the box has positive extent.
    inline bool is_usable(const Box &box) noexcept {
        return std::isfinite(box.x) && std::isfinite(box.y) && std::isfinite(box.w) &&
               std::isfinite(box.h) && box.w > 0.0 && box.h > 0.0;
    }

    // A stall is a gap between frames longer than an animation can play through. The threshold is
    // defined here; each animation chooses its own response (abort, clamp or reset).
    inline constexpr double STALL_SECONDS = 0.25;
    // Stall recovery is bounded whatever the animation's own response: STALL_LIMIT stalls within
    // STALL_WINDOW_SECONDS, or any single gap longer than STALL_WINDOW_SECONDS, ends it cleanly.
    inline constexpr std::size_t STALL_LIMIT = 3;
    inline constexpr double STALL_WINDOW_SECONDS = 2.0;

    // splitmix64 step: equal seeds give equal streams; neighbouring seeds give unrelated ones.
    inline std::uint64_t splitmix64(std::uint64_t &state) noexcept {
        std::uint64_t mixed = (state += 0x9E3779B97F4A7C15ULL);
        mixed = (mixed ^ (mixed >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        mixed = (mixed ^ (mixed >> 27U)) * 0x94D049BB133111EBULL;
        return mixed ^ (mixed >> 31U);
    }

    // Uniform in [0, 1) from a splitmix64 stream: the top 53 bits.
    inline double unit_draw(std::uint64_t &state) noexcept {
        return static_cast<double>(splitmix64(state) >> 11U) * 0x1.0p-53;
    }

    // C1 smoothstep: 0 at lower_bound, 1 at upper_bound, clamped outside that interval.
    // Equal bounds form a step that is 1 at the threshold.
    inline double smoothstep(double lower_bound, double upper_bound, double value) noexcept {
        if (lower_bound == upper_bound) {
            return value < lower_bound ? 0.0 : 1.0;
        }
        const double FRACTION =
            std::clamp((value - lower_bound) / (upper_bound - lower_bound), 0.0, 1.0);
        return FRACTION * FRACTION * (3.0 - (2.0 * FRACTION));
    }

}  // namespace hyprimate
