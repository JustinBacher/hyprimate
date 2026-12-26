#pragma once

#include "wasm/hm_math.h"
#include "window/swarm/Swarm.hpp"

namespace hyprimate::swarm_detail {

    inline constexpr double STEP = 1.0 / 120.0;
    inline constexpr double SPEED_CAP = 1.45;  // top speed over cruise
    inline constexpr double REST_RADIUS =
        0.7;  // spacings from home inside which an agent swings to its rest direction
    inline constexpr double MERGE_MIN = 0.18;  // s to merge into the window, by settling
    inline constexpr double SPLIT_TIME = 0.14;  // s to shrink from tile to creature
    inline constexpr double CORNER_TIME = 0.18;  // s for the global surface rounding to change

    inline constexpr Vec2 operator+(Vec2 lhs, Vec2 rhs) noexcept {
        return hyprimate::vec_add(lhs, rhs);
    }
    inline constexpr Vec2 operator-(Vec2 lhs, Vec2 rhs) noexcept {
        return hyprimate::vec_subtract(lhs, rhs);
    }
    inline constexpr Vec2 operator*(Vec2 vector, double factor) noexcept {
        return hyprimate::vec_scale(vector, factor);
    }
    // hm_hypot directly, not hyprimate::vec_length: Core.hpp std::hypot would resolve to the
    // platform libm, and guest and oracle must compute identical values.
    inline double length(Vec2 vector) noexcept {
        return hm_hypot(vector.x, vector.y);
    }
    inline double lerp(double start, double end, double fraction) noexcept {
        return start + ((end - start) * fraction);
    }

    inline void release_agent(SwarmAgent &agent) noexcept {
        agent.visible = true;
        if (agent.leaving && agent.docked) {
            agent.docked = false;
            agent.heading =
                hm_atan2(agent.exit.y - agent.position.y, agent.exit.x - agent.position.x);
        }
    }

}  // namespace hyprimate::swarm_detail
