#include <algorithm>
#include <cmath>
#include <numbers>

#include "window/smoke/Smoke.hpp"
#include "window/smoke/SmokeDetail.hpp"

namespace hyprimate {
    using namespace smoke_detail;

    namespace {
        constexpr double PI = std::numbers::pi;

        double dot(Vec2 a, Vec2 b) noexcept {
            return (a.x * b.x) + (a.y * b.y);
        }
        double centred(double draw) noexcept {
            return (2.0 * draw) - 1.0;
        }
    }  // namespace

    void Smoke::begin(Transition direction, double duration, Vec2 size, SmokeRoute route) noexcept {
        m_frame.size = safe_size(size);
        if (direction != Transition::Close || m_frame.transit >= 1.0) {
            m_frame.close_source_body.reset();
        } else if (!m_frame.close_source_body) {
            m_frame.close_source_body = smoke_body(frame(size));
        }
        m_frame.drag_follow = 0;
        m_frame.trail_length = 0;
        m_frame.trail_thickness = 1;
        m_duration = std::isfinite(duration) && duration > 0.0
                         ? duration
                         : (direction == Transition::Open ? 1.4 : 1.6);
        m_elapsed = 0;
        if (direction == Transition::Open && (!active() || m_closed)) {
            m_frame.smoke = 1;
            m_frame.presence = 0;
            m_frame.transit = 0;
            m_frame.order = -0.8;
        }
        m_start_smoke = m_frame.smoke;
        m_start_presence = m_frame.presence;
        // An interrupted transition hands its head over to the new one.
        m_from_transit = m_frame.transit;
        m_from_head = m_frame.head;
        m_from_half = m_frame.head_half;
        m_from_radius = m_frame.head_radius;
        const double directionValue = length(route.direction);
        m_route = route;
        if (!route.edge || !(directionValue > 0.5) || !std::isfinite(route.reach)) {
            m_route = {};
        } else {
            m_route.direction = mul(route.direction, 1.0 / directionValue);
            m_route.reach = std::max(route.reach, 0.0);
        }
        for (auto &draw : m_draw) {
            draw = unit_draw(m_rng);
        }
        m_opening = direction == Transition::Open;
        m_closing = direction == Transition::Close;
        m_closed = false;
    }

    void Smoke::plan_transit(double progress) noexcept {
        const double p = std::clamp(progress, 0.0, 1.0);
        const double variationValue = m_params.variation;
        const Vec2 window{.x = m_frame.size.x * 0.5, .y = m_frame.size.y * 0.5};
        const double shortest = std::min(window.x, window.y);
        const auto massValue = contracted(window, m_params.mass, m_params.roundness);
        const double tiny = std::max(3.0, 0.02 * shortest);
        // A random point well inside the window; the centre without variation.
        const Vec2 inside{.x = centred(m_draw[0]) *
                               std::max(window.x - (0.6 * massValue.half.x), 0.0) * variationValue,
            .y = centred(m_draw[1]) * std::max(window.y - (0.6 * massValue.half.y), 0.0) *
                 variationValue};
        // Slow, seeded drift of a head that is otherwise holding its place.
        const Vec2 wander{.x = std::sin((m_elapsed * 1.1) + (6.28 * m_draw[2] * variationValue)),
            .y = std::cos((m_elapsed * 0.8) + (6.28 * m_draw[3] * variationValue))};
        const double spin = m_draw[4] < 0.5 * variationValue ? -1.0 : 1.0;

        Vec2 head;
        Vec2 half;
        double radius = 0;
        double transit = 1;
        double smoke = 1;
        double presence = 1;
        double cohesion = 0;
        double follow = 0;  // how far the fluid domain travels with the head
        m_frame.attract = 0;
        m_frame.wind = 0;
        m_frame.gather = 0;
        m_frame.dispersal = 0;
        m_frame.order = 0;
        m_frame.edge_point = {};
        m_frame.edge_dir = {};
        const Vec2 d = m_route.direction;
        const Vec2 side{.x = -d.y, .y = d.x};
        const double span = (std::abs(side.x) * window.x) + (std::abs(side.y) * window.y);
        const double depth = (std::abs(d.x) * window.x) + (std::abs(d.y) * window.y);
        const double along = centred(m_draw[0]) * 0.75 * span * variationValue;
        const auto uv = [&](Vec2 point) {
            return Vec2{.x = std::clamp((point.x / m_frame.size.x) + 0.5, 0.0, 1.0),
                .y = std::clamp((point.y / m_frame.size.y) + 0.5, 0.0, 1.0)};
        };

        if (m_opening && !m_route.edge) {
            // Gather a visible head before its density starts resolving into the window.
            const double grow = smoothstep(0.0, 0.6, p);
            const double FILL = smoothstep(0.30, 0.94, p);
            half = blend(blend(Vec2{.x = tiny, .y = tiny}, massValue.half, grow), window, FILL);
            radius = std::min(half.x, half.y) * (1.0 - smoothstep(0.5, 0.95, p));
            head = add(blend(inside, {}, FILL), mul(wander, 0.05 * shortest * (1.0 - FILL)));
            transit = 1.0 - smoothstep(0.9, 1.0, p);
            smoke = blend(m_start_smoke, 0.0, std::clamp((p - 0.35) / 0.65, 0.0, 1.0));
            presence = blend(m_start_presence, 1.0, smoothstep(0.0, 0.40, p));
            cohesion = 1;
            m_frame.order = -0.8;
            m_frame.origin_uv = uv(inside);
            m_frame.wind =
                spin * 0.55 * smoothstep(0.0, 0.15, p) * (1.0 - smoothstep(0.62, 0.99, p));
        } else if (m_opening) {
            // Streams start along the screen edge, gather into a head that travels in along a
            // slight bow, then the head fills out into the window from its arrival side.
            const Vec2 entry = add(mul(d, m_route.reach), mul(side, along));
            m_frame.edge_point = entry;
            m_frame.edge_dir = d;
            m_frame.gather = smoothstep(0.0, 0.05, p) * (1.0 - smoothstep(0.15, 0.42, p));
            const double travel = smoothstep(0.1, 0.6, p);
            const double bow =
                centred(m_draw[1]) * 0.18 * std::min(m_route.reach, 900.0) * variationValue;
            head = add(blend(entry, {}, travel), mul(side, std::sin(PI * travel) * bow));
            const double FILL = smoothstep(0.46, 0.94, p);
            half = blend(blend(mul(massValue.half, 0.5), massValue.half, smoothstep(0.05, 0.5, p)),
                window,
                FILL);
            radius = std::min(half.x, half.y) * (1.0 - smoothstep(0.6, 0.95, p));
            transit = 1.0 - smoothstep(0.9, 1.0, p);
            smoke = blend(m_start_smoke, 0.0, std::clamp((p - 0.42) / 0.58, 0.0, 1.0));
            presence = blend(m_start_presence, 1.0, smoothstep(0.0, 0.32, p));
            cohesion = 1;
            follow = 1.0 - smoothstep(0.45, 0.85, p);
            m_frame.order = -0.8;
            m_frame.origin_uv = uv(add(mul(d, 0.9 * depth), mul(side, along)));
            m_frame.wind = (bow < 0 ? -spin : spin) * 0.5 * smoothstep(0.2, 0.45, p) *
                           (1.0 - smoothstep(0.72, 0.99, p));
        } else if (!m_route.edge) {
            // The window breaks down from its rim into a swirling mass at a random point, which
            // contracts and thins away.
            half = blend(blend(mul(massValue.half, 0.3), massValue.half, smoothstep(0.0, 0.4, p)),
                mul(massValue.half, 0.12),
                smoothstep(0.55, 1.0, p));
            radius = std::min(half.x, half.y);
            head = add(inside, mul(wander, 0.04 * shortest));
            smoke = blend(m_start_smoke, 1.0, smoothstep(0.0, 0.6, p));
            presence = blend(m_start_presence, 0.0, smoothstep(0.55, 1.0, p));
            m_frame.attract = smoothstep(0.0, 0.2, p) * (1.0 - (0.5 * smoothstep(0.8, 1.0, p)));
            m_frame.wind =
                spin * 0.9 * smoothstep(0.1, 0.4, p) * (1.0 - (0.6 * smoothstep(0.7, 1.0, p)));
            m_frame.dispersal = 0.8 * smoothstep(0.65, 1.0, p);
            m_frame.origin_uv = uv(inside);
        } else {
            // A head gathers on the side opposite the exit, facing away from it. It rears back
            // round a loop to face the exit, pauses, then leaves through the edge with the rest
            // of the window converting behind it and pulled along after it.
            Vec2 turn = std::abs(d.x) > 0.5 ? Vec2{.x = 0, .y = -1}
                                            : (along > 1e-6 ? mul(side, -1.0) : side);
            if (m_draw[5] < 0.5 * variationValue) {
                turn = mul(turn, -1.0);
            }
            const Vec2 origin = add(mul(d, -0.82 * depth), mul(side, along));
            const double loop = std::max(20.0,
                std::min(span, depth) * (0.45 + (0.12 * centred(m_draw[2]) * variationValue)));
            const double back = -0.3 * loop * smoothstep(0.0, 0.2, p);
            const double angle = (-0.5 * PI) - (PI * smoothstep(0.18, 0.5, p));
            const double depart = std::clamp((p - 0.44) / 0.56, 0.0, 1.0);
            const double exit =
                m_route.reach + (1.2 * std::max(massValue.half.x, massValue.half.y)) + 40.0;
            const double distance = (exit - dot(origin, d) - back) * std::pow(depart, 1.7);
            const double serpent =
                loop * 0.35 *
                std::sin((depart * 2.0 * PI * 1.2) + (6.28 * m_draw[3] * variationValue)) *
                (1.0 - depart) * smoothstep(0.0, 0.15, depart) * (0.4 + (0.6 * variationValue));
            head = add(origin,
                add(mul(d, back + (loop * std::cos(angle)) + distance),
                    mul(turn, loop + (loop * std::sin(angle)) + serpent)));
            half = blend(
                blend(
                    Vec2{.x = tiny, .y = tiny}, mul(massValue.half, 0.6), smoothstep(0.0, 0.22, p)),
                massValue.half,
                smoothstep(0.44, 0.7, p));
            radius = std::min(half.x, half.y);
            smoke = blend(m_start_smoke, 1.0, smoothstep(0.03, 0.78, p));
            presence = blend(m_start_presence, 0.0, smoothstep(0.8, 1.0, p));
            follow = smoothstep(0.4, 0.75, p);
            m_frame.attract = smoothstep(0.06, 0.25, p) * (1.0 - smoothstep(0.9, 1.0, p));
            // The air turns with the head's loop: the sense of rotation from D toward turn.
            const double sense = ((d.x * turn.y) - (d.y * turn.x)) > 0 ? -1.0 : 1.0;
            m_frame.wind = sense * (0.9 + (0.3 * centred(m_draw[4]) * variationValue)) *
                           smoothstep(0.1, 0.3, p) * (1.0 - smoothstep(0.6, 1.0, p));
            m_frame.dispersal = 0.7 * smoothstep(0.85, 1.0, p);
            m_frame.order = 1;
            m_frame.origin_uv = uv(origin);
        }

        // A transition interrupting another continues from where its head was.
        const double handover = m_from_transit > 0.01 ? smoothstep(0.0, 0.2, p) : 1.0;
        head = blend(m_from_head, head, handover);
        half = blend(m_from_half, half, handover);
        radius = blend(m_from_radius, radius, handover);
        transit = blend(m_from_transit, transit, smoothstep(0.0, 0.08, p));
        if (m_frame.close_source_body && transit >= 1.0) {
            m_frame.close_source_body.reset();
        }
        const Vec2 velocity = m_frame.transit > 0.0 || m_from_transit > 0.01
                                  ? limit(mul(sub(head, m_frame.head), 1.0 / STEP), 2.0 * MAX_SPEED)
                                  : Vec2{};
        m_frame.head_velocity =
            blend(m_frame.head_velocity, velocity, 1.0 - std::exp(-STEP / 0.03));
        m_frame.head_lag =
            blend(m_frame.head_lag, m_frame.head_velocity, 1.0 - std::exp(-STEP / 0.2));
        m_frame.head = head;
        m_frame.head_half = half;
        m_frame.head_radius = radius;
        m_frame.transit = transit;
        m_frame.smoke = smoke;
        m_frame.presence = presence;
        m_frame.cohesion = blend(m_frame.cohesion, cohesion, 1.0 - std::exp(-STEP / 0.12));
        m_frame.offset = add(m_frame.offset, mul(head, follow * transit));
    }
}  // namespace hyprimate
