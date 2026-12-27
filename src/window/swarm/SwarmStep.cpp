#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <numbers>
#include <ranges>
#include <span>

#include "shared/Core.hpp"
#include "wasm/hm_math.h"
#include "window/swarm/Swarm.hpp"
#include "window/swarm/SwarmDetail.hpp"

#if defined(__wasi__) && (HYPRIMATE_SWARM_MATH_MODE == 2 || HYPRIMATE_SWARM_MATH_MODE == 5)
extern "C" void hyprimate_swarm_hypot_batch(
    const double *inputs, double *outputs, std::uint32_t count);
#endif

namespace hyprimate {
    using swarm_detail::CORNER_TIME;
    using swarm_detail::length;
    using swarm_detail::lerp;
    using swarm_detail::MERGE_MIN;
    using swarm_detail::REST_RADIUS;
    using swarm_detail::SPEED_CAP;
    using swarm_detail::SPLIT_TIME;
    using swarm_detail::STEP;
    using swarm_detail::operator+;
    using swarm_detail::operator-;
    using swarm_detail::operator*;
    using swarm_detail::release_agent;

    namespace {

        // Steering. Accelerations are multiples of an agent's cruise speed per second.
        constexpr double FORCE_MIN = 4.0, FORCE_MAX = 14.0;  // by responsiveness
        constexpr double STEER_TIME = 0.07;  // s to close a velocity error, before the force limit
        constexpr double SLOW_MARGIN = 1.5;  // braking distance margin for arriving
        constexpr double TURN_RATE = 14.0;  // rad/s the heading can swing
        constexpr double HEADING_SPEED = 0.04;  // of cruise: slower than this keeps the old heading

        // The route. An agent walks in the direction of its target turned by its approach arc and
        // its meander, so it comes in on a wandering curve; both fade out near home, where the turn
        // would otherwise become an orbit.
        constexpr double MEANDER_ANGLE = 0.9;  // rad either way, at full wander
        constexpr double ROUTE_LIMIT =
            1.15;  // rad: it is never turned further than this off its target
        constexpr double ROUTE_NEAR = 0.5,
                         ROUTE_FAR = 2.0;  // spacings from home over which route and crowd fade in
        constexpr double
            DAWDLE = 0.7,
            HURRY = 1.3;  // of cruise: how far an opening agent bends its speed to be on time

        // The gait. An agent hesitates for part of every gait cycle, so a column of them bunches
        // and strings out.
        constexpr double GAIT_DEPTH = 0.85;  // share of cruise lost in a hesitation, at full wander
        constexpr double GAIT_FROM = 0.45,
                         GAIT_FULL = 0.95;  // sine of the gait phase over which it slows

        // The crowd. Radii in tile spacings; force shares of the steering limit.
        constexpr double NEIGHBOUR_RADIUS = 3.0;
        constexpr double SEPARATION_RADIUS = 0.8;  // soft push inside this
        constexpr double SEPARATION_FORCE = 1.2;
        constexpr double AVOID_RADIUS = 2.4;  // how far ahead an agent looks for others in its way
        constexpr double AVOID_FORCE = 1.8;
        constexpr double AVOID_SPEED = 0.35;  // of cruise: closing this fast draws a full sidestep
        constexpr double CONTACT_FULL = 0.5;  // separation at which bodies are fully solid
        constexpr double TRANSIT_NEAR = 1.0,
                         TRANSIT_FAR = 5.0;  // spacings from home over which a body becomes solid
        constexpr double ALIGN_RATE = 3.0;  // 1/s velocity matching at full cohesion
        constexpr double COHESION_FORCE = 0.35;

        // Settling: a critically damped spring takes over near home, and everywhere once patience
        // runs out.
        constexpr double SPRING_NEAR = 0.25, SPRING_FAR = 1.25;  // spacings
        constexpr double SPRING_MIN = 9.0, SPRING_MAX = 26.0;  // rad/s by settling
        constexpr double SPRING_FORCE = 3.0;  // spring force limit over the steering limit
        constexpr double PATIENCE_MAX = 2.4,
                         PATIENCE_MIN =
                             0.5;  // s of a still window, after the stagger, before hurrying
        constexpr double PATIENCE_RAMP = 0.8;
        constexpr double PATIENCE_DEADLINE =
            4.0;  // s after patience at which every agent is placed
        constexpr double DOCK_DISTANCE = 1.5;  // px
        constexpr double DOCK_SPEED = 60.0;  // px/s
        constexpr double DOCK_WINDOW_SPEED =
            0.5;  // of grip: the window must be slower than this to dock on it

        // Formation lock.
        constexpr double MERGE_MAX = 0.5;
        constexpr double TURN_TIME = 0.16;  // s to swing between rest direction and heading
        constexpr double HOLD_LOCK = 0.35;  // a leaving agent waits until its lock is below this
        constexpr double GONE_MARGIN = 1.2;  // fits beyond the edge at which it has left

        constexpr int HASH_SIDE =
            32;  // buckets per axis; positions wrap and the distance check rejects aliases
        constexpr int HASH_CELLS = HASH_SIDE * HASH_SIDE;
        static_assert(HASH_SIDE >= 3,
            "the 3x3 neighbour scan must visit distinct buckets, so no agent is counted twice");
        static_assert(
            (HASH_SIDE & (HASH_SIDE - 1)) == 0, "bucket() masks cells with HASH_SIDE - 1");
        constexpr std::uint32_t NO_CELL = std::numeric_limits<std::uint32_t>::max();

        double dot(Vec2 lhs, Vec2 rhs) noexcept {
            return (lhs.x * rhs.x) + (lhs.y * rhs.y);
        }

        // Exact IEEE-754 sqrt(x*x + y*y) when overflow/underflow is impossible; falls back to
        // hm_hypot for extreme magnitudes or non-finite inputs. With -ffp-contract=off on both
        // native and WASM, this is bit-for-bit identical across host and guest.
        double fast_length(Vec2 vector) noexcept {
            constexpr double low = 1e-100;
            constexpr double high = 1e100;
            const double big = std::max(std::abs(vector.x), std::abs(vector.y));
            if (big == 0.0) {
                return 0.0;
            }
            if (big >= low && big <= high) {
                return std::sqrt((vector.x * vector.x) + (vector.y * vector.y));
            }
            return length(vector);
        }

        double agent_transit(const SwarmAgent &agent, double spacing) noexcept {
            return agent.leaving ? 1.0
                                 : smoothstep(TRANSIT_NEAR * spacing,
                                       TRANSIT_FAR * spacing,
                                       fast_length(agent.home - agent.position));
        }

        Vec2 clamp_length(Vec2 vector, double limit) noexcept {
            const double lengthValue = fast_length(vector);
            return lengthValue > limit && lengthValue > 0.0 ? vector * (limit / lengthValue)
                                                            : vector;
        }

        // `vector` turned clockwise on screen (y down) by `angle`.
        Vec2 turned(Vec2 vector, double angle) noexcept {
            const double cosine = hm_cos(angle);
            const double sine = hm_sin(angle);
            return {
                .x = (vector.x * cosine) - (vector.y * sine),
                .y = (vector.x * sine) + (vector.y * cosine),
            };
        }

        double wrap_angle(double angle) noexcept {
            return std::remainder(angle, 2.0 * std::numbers::pi);
        }

        double approach(double value, double target, double step) noexcept {
            return value < target ? std::min(target, value + step) : std::max(target, value - step);
        }

        std::uint32_t bucket(Vec2 position, double cell) noexcept {
            if (!(cell > 0.0) || !std::isfinite(cell)) {
                return NO_CELL;
            }
            const double xValue = std::floor(position.x / cell);
            const double yValue = std::floor(position.y / cell);
            // int64_t's upper bound rounds to 2^63 in double: use an exclusive bound.
            constexpr double low = static_cast<double>(std::numeric_limits<std::int64_t>::min());
            constexpr double high = -low;
            if (!(xValue >= low && xValue < high && yValue >= low && yValue < high)) {
                return NO_CELL;
            }
            const auto cellX = static_cast<std::uint64_t>(static_cast<std::int64_t>(xValue)) &
                               static_cast<std::uint64_t>(HASH_SIDE - 1);
            const auto cellY = static_cast<std::uint64_t>(static_cast<std::int64_t>(yValue)) &
                               static_cast<std::uint64_t>(HASH_SIDE - 1);
            return static_cast<std::uint32_t>((cellY * HASH_SIDE) + cellX);
        }
#if HYPRIMATE_SWARM_MATH_MODE == 2 || HYPRIMATE_SWARM_MATH_MODE == 5
        // The sole backend split: guests batch through the package-local musl helper defined in
        // effects/swarm/swarm/math.cpp; native computes the identical hm_hypot values element-wise,
        // so no hyprimate_swarm_hypot_batch symbol is referenced on native.
        void hypot_batch(const double *inputs, double *outputs, std::uint32_t count) {
#if defined(__wasi__)
            hyprimate_swarm_hypot_batch(inputs, outputs, count);
#else
            for (std::uint32_t i = 0; i < count; ++i) {
                outputs[i] = hm_hypot(inputs[2 * i], inputs[(2 * i) + 1]);
            }
#endif
        }
#endif

    }  // namespace

    void Swarm::hash() {
        const double cellValue = NEIGHBOUR_RADIUS * m_spacing;
        m_cell_start.assign(HASH_CELLS + 1, 0);
        m_cell_of.assign(m_agents.size(), NO_CELL);
        m_positions.resize(m_agents.size());
        m_transit.resize(m_agents.size());
        auto cell = m_cell_of.begin();
        auto position_out = m_positions.begin();
        auto transit_out = m_transit.begin();
        for (const SwarmAgent &agent : m_agents) {
            auto &agent_cell = *cell++;
            *position_out++ = agent.position;
            *transit_out++ = agent_transit(agent, m_spacing);
            if (agent.docked || agent.gone || !agent.visible) {
                continue;
            }
            agent_cell = bucket(agent.position, cellValue);
            if (agent_cell != NO_CELL) {
                ++m_cell_start[agent_cell + 1];
            }
        }
        auto previous = m_cell_start.begin();
        auto current = std::next(previous);
        for (int bucket_index = 0; bucket_index < HASH_CELLS;
            ++bucket_index, ++previous, ++current) {
            *current += *previous;
        }
        m_cell_items.resize(m_cell_start.back());
        // Filling from each bucket's end leaves m_cell_start pointing at the bucket starts again.
        auto reverse_cell = m_cell_of.rbegin();
        for (std::size_t i = m_agents.size(); i-- > 0; ++reverse_cell) {
            if (*reverse_cell != NO_CELL) {
                m_cell_items[--m_cell_start[*reverse_cell + 1]] = static_cast<std::uint32_t>(i);
            }
        }
        // Each start slid down one bucket; shift them back.
        auto destination = m_cell_start.begin();
        auto source = std::next(destination);
        for (int cell_index = 0; cell_index < HASH_CELLS; ++cell_index, ++destination, ++source) {
            *destination = *source;
        }
        m_cell_start.back() = static_cast<std::uint32_t>(m_cell_items.size());
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): Preserve hot neighbor traversal
    // and FP accumulation order.
    Swarm::Crowd Swarm::crowd(std::size_t index, Vec2 forward, double force) const {
        const SwarmAgent &subject_agent = m_agents[index];
        const double cell = NEIGHBOUR_RADIUS * m_spacing;
        // Most queries reuse hash()'s cell. Newly visible/undocked agents were not inserted,
        // but still query their neighbours just as before.
        const std::uint32_t cellIndex =
            m_cell_of[index] != NO_CELL ? m_cell_of[index] : bucket(subject_agent.position, cell);
        if (cellIndex == NO_CELL) {
            return {};
        }
        const double near = SEPARATION_RADIUS * m_spacing;
        const double look = AVOID_RADIUS * m_spacing;
        const double body = K_SWARM_BODY_SHARE * subject_agent.fit;
        const double own = m_transit[index];
        const Vec2 subjectPos = m_positions[index];
        const Vec2 right{.x = -forward.y, .y = forward.x};  // its right-hand side on screen
        const auto cellX = static_cast<int>(cellIndex % HASH_SIDE);
        const auto cellY = static_cast<int>(cellIndex / HASH_SIDE);
        const double invNear = 1.0 / near;
        const double invLook = 1.0 / look;
        const double invAvoidSpeed = 1.0 / (AVOID_SPEED * m_params.speed);

        Crowd out;
        Vec2 push{};
        Vec2 dodge{};
        Vec2 velocity{};
        Vec2 centre{};
        int neighbours = 0;
        const auto accumulate =
            [&](std::uint32_t neighbour_index, Vec2 away, double distance_value) {
                const SwarmAgent &neighbour = m_agents[neighbour_index];
                if (distance_value > cell) {
                    return;
                }
                // Coincident agents part along a direction fixed by their order.
                const Vec2 normal = distance_value > 1e-6
                                        ? away * (1.0 / distance_value)
                                        : Vec2{.x = index < neighbour_index ? 1.0 : -1.0, .y = 0.0};
                const double closing = -dot(subject_agent.velocity - neighbour.velocity, normal);
                const double overlap = body + (K_SWARM_BODY_SHARE * neighbour.fit) - distance_value;
                const double ahead = -dot(normal, forward);
                const bool inWay = distance_value < look && ahead > 0.0 && closing > 0.0;
                const double solid = (overlap > 0.0 || inWay) && own > 0.0
                                         ? std::min(own, m_transit[neighbour_index])
                                         : 0.0;
                if (overlap > 0.0) {
                    out.shove = out.shove + normal * (0.5 * overlap * solid);
                    if (closing > 0.0) {
                        out.check = out.check + normal * (0.5 * closing * solid);
                    }
                }
                if (distance_value < near) {
                    const double separationWeight = 1.0 - (distance_value * invNear);
                    push = push + normal * (separationWeight * separationWeight);
                }
                if (inWay) {
                    const double dodgeWeight = solid * (1.0 - (distance_value * invLook)) * ahead *
                                               std::min(1.0, closing * invAvoidSpeed);
                    dodge = dodge + right * (dot(normal, right) > 0.0 ? dodgeWeight : -dodgeWeight);
                }
                velocity = velocity + neighbour.velocity;
                centre = centre + neighbour.position;
                ++neighbours;
            };
        if (cell >= 1e-100 && cell <= 1e100) {
            const double cellSq = cell * cell;
            const Vec2 *const positions = m_positions.data();
            const std::uint32_t *const items = m_cell_items.data();
            for (int dy = -1; dy <= 1; ++dy) {
                const int row = ((cellY + HASH_SIDE + dy) & (HASH_SIDE - 1)) * HASH_SIDE;
                for (int dx = -1; dx <= 1; ++dx) {
                    const auto bucketIndex = static_cast<std::size_t>(
                        row + ((cellX + HASH_SIDE + dx) & (HASH_SIDE - 1)));
                    const std::uint32_t begin = m_cell_start[bucketIndex];
                    const std::uint32_t end = m_cell_start[bucketIndex + 1];
                    for (std::uint32_t cursor = begin; cursor < end; ++cursor) {
                        const std::uint32_t neighbourIndex = items[cursor];
                        if (neighbourIndex == index) {
                            continue;
                        }
                        const Vec2 pos = positions[neighbourIndex];
                        const double awayX = subjectPos.x - pos.x;
                        if (std::abs(awayX) > cell) {
                            continue;
                        }
                        const double awayY = subjectPos.y - pos.y;
                        if (std::abs(awayY) > cell) {
                            continue;
                        }
                        const double distSq = (awayX * awayX) + (awayY * awayY);
                        if (distSq > cellSq) {
                            continue;
                        }
                        accumulate(neighbourIndex, Vec2{.x = awayX, .y = awayY}, std::sqrt(distSq));
                    }
                }
            }
        } else {
#if HYPRIMATE_SWARM_MATH_MODE == 2 || HYPRIMATE_SWARM_MATH_MODE == 5
            std::array<double, 2 * SWARM_MAX_AGENTS> inputs;
            std::array<double, SWARM_MAX_AGENTS> distances;
            std::array<std::uint32_t, SWARM_MAX_AGENTS> indices;
            std::uint32_t count = 0;
#endif
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    // Add offsets only to bounded wrapped coordinates, never int64_t endpoints.
                    const auto bucketIndex = static_cast<std::size_t>(
                        (((cellY + HASH_SIDE + dy) & (HASH_SIDE - 1)) * HASH_SIDE) +
                        ((cellX + HASH_SIDE + dx) & (HASH_SIDE - 1)));
                    const std::uint32_t begin = m_cell_start[bucketIndex];
                    const std::uint32_t end = m_cell_start[bucketIndex + 1];
                    for (const std::uint32_t neighbourIndexValue :
                        std::span(m_cell_items).subspan(begin, end - begin)) {
                        if (neighbourIndexValue == index) {
                            continue;
                        }
                        const Vec2 awayValue = subjectPos - m_positions[neighbourIndexValue];
#if HYPRIMATE_SWARM_MATH_MODE == 4 || HYPRIMATE_SWARM_MATH_MODE == 5
                        constexpr double safe = std::numeric_limits<double>::max() / 2.0;
                        if (std::abs(awayValue.x) <= safe && std::abs(awayValue.y) <= safe &&
                            (std::abs(awayValue.x) > cell || std::abs(awayValue.y) > cell)) {
                            continue;
                        }
#endif
#if HYPRIMATE_SWARM_MATH_MODE == 2 || HYPRIMATE_SWARM_MATH_MODE == 5
                        indices[count] = neighbourIndexValue;
                        inputs[2 * count] = awayValue.x;
                        inputs[(2 * count) + 1] = awayValue.y;
                        ++count;
#else
                        accumulate(neighbourIndexValue, awayValue, length(awayValue));
#endif
                    }
                }
            }
#if HYPRIMATE_SWARM_MATH_MODE == 2 || HYPRIMATE_SWARM_MATH_MODE == 5
            if (count != 0) {
                hypot_batch(inputs.data(), distances.data(), count);
                for (std::uint32_t i = 0; i < count; ++i) {
                    accumulate(indices[i],
                        Vec2{.x = inputs[2 * i], .y = inputs[(2 * i) + 1]},
                        distances[i]);
                }
            }
#endif
        }

        out.steer = (push * SEPARATION_FORCE + dodge * AVOID_FORCE) * (force * m_params.separation);
        if (neighbours > 0) {
            const double share = 1.0 / neighbours;
            out.steer = out.steer + (velocity * share - subject_agent.velocity) *
                                        (ALIGN_RATE * m_params.cohesion);
            out.steer = out.steer + (centre * share - subject_agent.position) *
                                        (COHESION_FORCE * force * m_params.cohesion / cell);
        }
        return out;
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): Preserve per-agent mutation, RNG
    // and FP order.
    void Swarm::step(bool wandering) {
        m_time += STEP;
        hash();

        const bool closing = m_phase == Phase::Closing;
        const double force = lerp(FORCE_MIN, FORCE_MAX, m_params.responsiveness);
        const double omega = lerp(SPRING_MIN, SPRING_MAX, m_params.settling);
        const double merge = lerp(MERGE_MAX, MERGE_MIN, m_params.settling);
        // Patience starts once the last agent has had its turn to set off.
        const double patience =
            m_params.stagger + lerp(PATIENCE_MAX, PATIENCE_MIN, m_params.settling);
        const double urgency =
            closing || wandering ? 0.0 : smoothstep(patience, patience + PATIENCE_RAMP, m_still);
        const bool overdue = !closing && !wandering && m_still > patience + PATIENCE_DEADLINE;
        const double solid = std::min(1.0, m_params.separation / CONTACT_FULL) * (1.0 - urgency);

        std::size_t agent_counter = 0;
        for (SwarmAgent &moving_agent : m_agents) {
            const std::size_t agentIndex = agent_counter++;
            if (moving_agent.gone) {
                continue;
            }
            moving_agent.due -= STEP;
            if (moving_agent.delay > 0.0) {
                moving_agent.delay -= STEP;
                if (moving_agent.delay > 0.0) {
                    continue;
                }
                moving_agent.delay = 0.0;
            }
            // Past its delay an opening agent is on its way in, and a closing one lets go of the
            // window.
            release_agent(moving_agent);
            if (overdue && !moving_agent.docked) {
                moving_agent.docked = true;
                moving_agent.visible = true;
                moving_agent.position = moving_agent.home;
                moving_agent.velocity = {};
                m_positions[agentIndex] = moving_agent.position;
                m_transit[agentIndex] = moving_agent.leaving ? 1.0 : 0.0;
            }
            if (moving_agent.docked) {
                // Keep the creature alive while its carried tile straightens and fills in.
                if (moving_agent.lock < 1.0) {
                    moving_agent.walk += 4.0 * moving_agent.fit * STEP;
                }
                if (moving_agent.turn > 0.0) {
                    moving_agent.turn = std::max(0.0, moving_agent.turn - (STEP / TURN_TIME));
                } else {
                    moving_agent.lock = std::min(1.0, moving_agent.lock + (STEP / merge));
                }
                continue;
            }

            moving_agent.lock = std::max(0.0, moving_agent.lock - (STEP / SPLIT_TIME));
            if (moving_agent.leaving && moving_agent.lock > HOLD_LOCK) {
                continue;
            }

            const double cruise = m_params.speed * moving_agent.pace;
            const double limit = cruise * force;
            const double paceValue = fast_length(moving_agent.velocity);
            const Vec2 forward = paceValue > HEADING_SPEED * cruise
                                     ? moving_agent.velocity * (1.0 / paceValue)
                                     : Vec2{
                                           .x = hm_cos(moving_agent.heading),
                                           .y = hm_sin(moving_agent.heading),
                                       };
            const Crowd crowdValue = this->crowd(agentIndex, forward, limit);
            moving_agent.position = moving_agent.position + crowdValue.shove * solid;
            if (crowdValue.shove.x != 0.0 || crowdValue.shove.y != 0.0) {
                m_positions[agentIndex] = moving_agent.position;
                if (!moving_agent.leaving) {
                    m_transit[agentIndex] = agent_transit(moving_agent, m_spacing);
                }
            }
            if (moving_agent.pause > 0.0) {
                // Shaken loose and not yet giving chase: the window leaves it behind, and
                // passers-by jostle it.
                moving_agent.pause -= STEP;
                continue;
            }
            moving_agent.velocity = moving_agent.velocity + crowdValue.check * solid;

            moving_agent.weave += moving_agent.weave_rate * STEP;
            moving_agent.gait += moving_agent.gait_rate * STEP;
            // A moving home keeps the spring walking around the tile throughout a held drag.
            // Its radius scales with wander; the real home is restored immediately on release.
            const double radius = wandering ? m_params.wander * m_spacing : 0.0;
            const Vec2 target =
                moving_agent.leaving
                    ? moving_agent.exit
                    : moving_agent.home +
                          Vec2{
                              .x = radius * hm_cos(moving_agent.weave),
                              .y = radius * hm_sin((0.73 * moving_agent.weave) + moving_agent.gait),
                          };
            const Vec2 offset = target - moving_agent.position;
            const double distance = fast_length(offset);
            const Vec2 toward = distance > 1e-9 ? offset * (1.0 / distance) : Vec2{};

            // Route, gait and crowd act on the way and fade out near home and as patience runs out.
            const double fade =
                moving_agent.leaving
                    ? 1.0
                    : smoothstep(ROUTE_NEAR * m_spacing, ROUTE_FAR * m_spacing, distance) *
                          (1.0 - urgency);
            const double sway =
                (hm_sin(moving_agent.weave) + (0.5 * hm_sin((2.3 * moving_agent.weave) + 1.7))) /
                1.5;
            const double offsetValue =
                std::clamp((moving_agent.arc + (MEANDER_ANGLE * m_params.wander * sway)) * fade,
                    -ROUTE_LIMIT,
                    ROUTE_LIMIT);
            const double hesitation = smoothstep(GAIT_FROM, GAIT_FULL, hm_sin(moving_agent.gait));

            // Walk the route at the gait's speed; arriving agents brake over their stopping
            // distance.
            double want = cruise * (1.0 - (GAIT_DEPTH * m_params.wander * hesitation * fade));
            if (m_phase ==
                Phase::Opening) {  // on a schedule: hurry or dawdle towards being home when due
                want *= moving_agent.due > STEP
                            ? std::clamp(distance / (moving_agent.due * cruise), DAWDLE, HURRY)
                            : HURRY;
            }
            if (!moving_agent.leaving) {
                want *= std::min(1.0,
                    distance /
                        ((SLOW_MARGIN * cruise * cruise / (2.0 * limit)) + (0.5 * m_spacing)));
            }
            Vec2 accel = clamp_length(
                (turned(toward, offsetValue) * want - moving_agent.velocity) * (1.0 / STEER_TIME),
                limit);
            accel = accel + crowdValue.steer * fade;

            if (!moving_agent.leaving) {
                const double settle = std::max(
                    1.0 - smoothstep(SPRING_NEAR * m_spacing, SPRING_FAR * m_spacing, distance),
                    urgency);
                if (settle > 0.0) {
                    const Vec2 spring = clamp_length(
                        offset * (omega * omega) - moving_agent.velocity * (2.0 * omega),
                        SPRING_FORCE * limit);
                    accel = accel * (1.0 - settle) + spring * settle;
                }
            }

            moving_agent.velocity =
                clamp_length(moving_agent.velocity + accel * STEP, SPEED_CAP * cruise);
            moving_agent.position = moving_agent.position + moving_agent.velocity * STEP;
            m_positions[agentIndex] = moving_agent.position;
            const double speedValue = fast_length(moving_agent.velocity);
            moving_agent.travel += speedValue * STEP;
            // Keep the gait readable even when small agents travel many body lengths per display
            // frame.
            const bool settlingValue =
                !wandering && !moving_agent.leaving && distance < REST_RADIUS * m_spacing;
            moving_agent.walk += (settlingValue ? 4.0 * moving_agent.fit
                                                : std::min(speedValue, 4.0 * moving_agent.fit)) *
                                 STEP;
            if (speedValue > HEADING_SPEED * cruise) {
                const double swing =
                    wrap_angle(hm_atan2(moving_agent.velocity.y, moving_agent.velocity.x) -
                               moving_agent.heading);
                moving_agent.heading = wrap_angle(
                    moving_agent.heading + std::clamp(swing, -TURN_RATE * STEP, TURN_RATE * STEP));
            }

            if (moving_agent.leaving) {
                moving_agent.turn = approach(moving_agent.turn, 1.0, STEP / TURN_TIME);
                const double margin = GONE_MARGIN * moving_agent.fit;
                if (moving_agent.position.x < m_screen.x - margin ||
                    moving_agent.position.x > m_screen.x + m_screen.w + margin ||
                    moving_agent.position.y < m_screen.y - margin ||
                    moving_agent.position.y > m_screen.y + m_screen.h + margin) {
                    moving_agent.gone = true;
                    moving_agent.visible = false;
                }
                continue;
            }

            const double left = fast_length(moving_agent.home - moving_agent.position);
            m_transit[agentIndex] =
                smoothstep(TRANSIT_NEAR * m_spacing, TRANSIT_FAR * m_spacing, left);
            moving_agent.turn = approach(moving_agent.turn,
                !wandering && left < REST_RADIUS * m_spacing ? 0.0 : 1.0,
                STEP / TURN_TIME);
            if (!wandering && left < DOCK_DISTANCE && speedValue < DOCK_SPEED &&
                m_window_speed <= DOCK_WINDOW_SPEED * moving_agent.grip) {
                if (m_phase == Phase::Movement && moving_agent.settle_wait < 0.0) {
                    moving_agent.settle_wait = m_params.stagger * unit_draw(m_rng);
                }
                if (m_phase == Phase::Movement) {
                    moving_agent.settle_wait -= STEP;
                }
                if (m_phase != Phase::Movement || moving_agent.settle_wait <= 0.0) {
                    moving_agent.docked = true;
                    moving_agent.position = moving_agent.home;
                    moving_agent.velocity = {};
                    m_positions[agentIndex] = moving_agent.position;
                    m_transit[agentIndex] = 0.0;
                }
            }
        }
        const bool whole = std::ranges::all_of(m_agents, [](const SwarmAgent &agent) {
            return agent.docked && agent.lock >= 1.0 && agent.turn <= 0.0;
        });
        if (closing) {
            // Preserve an interrupted opening's surface until the first piece leaves.
            if (!whole) {
                m_rounding = approach(m_rounding, 1.0, STEP / CORNER_TIME);
            }
        } else if (whole && !wandering) {
            m_rounding = approach(m_rounding, 0.0, STEP / CORNER_TIME);
        } else if (m_phase == Phase::Opening) {
            m_rounding = 1.0;
        } else {
            m_rounding = approach(m_rounding, 1.0, STEP / CORNER_TIME);
        }
    }

}  // namespace hyprimate
