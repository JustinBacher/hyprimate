#include <algorithm>
#include <cmath>
#include <span>

#include "window/bubble/BubbleMotion.hpp"
#include "window/bubble/BubbleMotionPrivate.hpp"

namespace hyprimate {
    using namespace bubble_motion_detail;

    double BubbleMotion::trailing_angle() const noexcept {
        const Vec2 direction = vec_length(m_behind) > .5 ? m_behind : Vec2{.x = 1, .y = 0};
        return std::atan2(
            direction.y / std::max(m_body.h, 1.0), direction.x / std::max(m_body.w, 1.0));
    }
    bool BubbleMotion::start_strand(
        double angle, double half_width, double thickness, double reach) {
        for (auto &strand : m_strands) {
            if (strand.live) {
                continue;
            }
            strand = {};
            strand.id = m_next_strand++;
            strand.angle = angle;
            strand.half_width = half_width;
            strand.thickness = thickness;
            strand.reach = reach;
            strand.live = true;
            strand.thread = half_width < 6;
            return true;
        }
        return false;
    }

    void BubbleMotion::emit_trail(double elapsed, Vec2 acceleration) {
        const bool drawing = m_params.trail > 0 && m_params.strength > 0;
        const double travelValue = std::clamp((m_speed - TRAIL_SPEED) / 1100, 0.0, 1.5);
        const double limit = drag_limit();
        const double stretch = limit > 0 ? std::clamp(vec_length(m_lag) / limit, 0.0, 1.0) : 0;
        const double turn = turning(m_velocity, m_speed, acceleration);
        const double density =
            std::clamp(2 * m_params.trail *
                           std::pow(std::clamp((m_speed - TRAIL_SPEED) / 2200, 0.0, 1.0), .8) *
                           (.7 + (.5 * stretch) + (.6 * turn)),
                0.0,
                1.0);
        if (drawing && travelValue > 0) {
            const bool sheet = std::ranges::any_of(
                m_strands, [](const Strand &strand) { return strand.live && !strand.thread; });
            if (!sheet && density > .04 && draw01() < 12 * elapsed) {
                const Vec2 directionValue =
                    vec_length(m_behind) > .5 ? m_behind : Vec2{.x = 1, .y = 0};
                const Vec2 extent =
                    bubble_round_half({.x = m_size.x * .5, .y = m_size.y * .5}, m_shape);
                const double across =
                    std::abs(extent.x * directionValue.y) + std::abs(extent.y * directionValue.x);
                // Sequence draws explicitly in the shipping (WASI) order, half-width before
                // reach: unsequenced argument draws can swap fields between compilers.
                const double halfWidthDraw = draw01();
                const double reachDraw = draw01();
                start_strand(trailing_angle(),
                    std::max(6.0, across * (.03 + (.07 * density)) * (.7 + (.6 * halfWidthDraw))),
                    480 + (380 * density),
                    (260 + (420 * reachDraw)) * (.6 + (.8 * density)));
            }
            m_thread_hazard += m_params.trail * 2.4 * travelValue * (1 + turn) * elapsed;
            if (draw01() < m_thread_hazard * elapsed * 8) {
                m_thread_hazard = 0;
                const Vec2 directionValue =
                    vec_length(m_behind) > .5 ? m_behind : Vec2{.x = 1, .y = 0};
                const Vec2 unit{.x = directionValue.x / std::max(m_body.w, 1.0),
                    .y = directionValue.y / std::max(m_body.h, 1.0)};
                const double signX = unit.x >= 0 ? 1 : -1;
                const double signY = unit.y >= 0 ? 1 : -1;
                const bool flip = std::abs(unit.x) > std::abs(unit.y);
                const double pick = draw01() < .5 ? 1 : -1;
                const double cornerX = flip ? signX : pick;
                const double cornerY = flip ? pick : signY;
                // Sequence draws explicitly in the shipping (WASI) order: half-width, thickness,
                // then reach.
                const double halfWidthDraw = draw01();
                const double thicknessDraw = draw01();
                const double reachDraw = draw01();
                start_strand(std::atan2(cornerY, cornerX),
                    1.2 + (2.5 * halfWidthDraw),
                    350 + (400 * thicknessDraw),
                    50 + (200 * reachDraw));
            }
        }
        const double trailing = trailing_angle();
        for (auto &strand : m_strands) {
            if (!strand.live) {
                continue;
            }
            if (!strand.thread) {
                strand.angle +=
                    std::remainder(trailing - strand.angle, TAU) * (1 - std::exp(-elapsed / .15));
            }
            const auto outlineValue = outline(strand.angle);
            const double moved = m_speed * elapsed;
            strand.travel += moved;
            strand.length += moved;
            strand.slack = m_speed < .6 * TRAIL_SPEED ? strand.slack + elapsed : 0;
            const bool lastValue = !drawing || strand.length >= strand.reach ||
                                   strand.slack > .08 ||
                                   vec_dot(outlineValue.normal, m_behind) < .1;
            const double spacing = std::clamp(m_speed * .012, 6.0, 14.0);
            const bool fixed = strand.travel >= spacing || lastValue;
            if (fixed) {
                strand.travel = 0;
            }
            if (m_trail_count < m_trail.size()) {
                BubbleTrailPoint point;
                point.position = vec_subtract(outlineValue.point,
                    vec_scale(outlineValue.normal, std::min(2.0, strand.half_width)));
                point.velocity = vec_scale(m_velocity, FILM_INHERIT);
                point.half_width =
                    strand.half_width * (1 - ((strand.thread ? .2 : .45) *
                                                 std::min(1.0, strand.length / strand.reach)));
                point.thickness = strand.thickness;
                point.strand = strand.id;
                point.provisional = !fixed;
                point.last = lastValue;
                m_trail[m_trail_count++] = point;
            }
            if (lastValue) {
                strand.live = false;
            }
        }
    }

    std::span<const BubbleTrailPoint> BubbleMotion::trail() const noexcept {
        return std::span(m_trail).first(m_trail_count);
    }

    std::span<const BubbleRelease> BubbleMotion::releases() const noexcept {
        return std::span(m_releases).first(m_release_count);
    }

    void BubbleMotion::clear_emissions() noexcept {
        m_trail_count = m_release_count = 0;
    }
}  // namespace hyprimate
