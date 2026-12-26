#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>

#include "shared/Core.hpp"
#include "wasm/hm_math.h"
#include "window/swarm/Swarm.hpp"
#include "window/swarm/SwarmDetail.hpp"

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

        constexpr double ACCUMULATOR_TOLERANCE = 1e-9;
        // 20 steps (~167 ms) keeps a full in-guest musl crowd step inside the per-tick fuel budget;
        // longer frames take the skip path in advance().
        constexpr int MAX_STEPS_PER_ADVANCE = 20;

        // The route. An agent walks in the direction of its target turned by its approach arc and
        // its meander, so it comes in on a wandering curve; both fade out near home, where the turn
        // would otherwise become an orbit.
        constexpr double ARC_ANGLE = 0.9;  // rad either way, at full variation
        constexpr double WEAVE_RATE_MIN = 5.0, WEAVE_RATE_MAX = 11.0;  // rad/s

        // The gait. An agent hesitates for part of every gait cycle, so a column of them bunches
        // and strings out.
        constexpr double GAIT_RATE_MIN = 5.0, GAIT_RATE_MAX = 10.0;  // rad/s

        // Per-agent spread.
        constexpr double GRIP_MIN = 60.0, GRIP_MAX = 900.0;  // px/s by responsiveness
        constexpr double PACE_SPREAD = 0.7;  // total, at full variation
        constexpr double GRIP_SPREAD = 1.0;
        constexpr double WINDOW_SPEED_HOLD = 0.12;  // s the window speed estimate lingers

        // Departures, as shares of the stagger.
        constexpr double REACTION_SHARE =
            0.5;  // the longest an agent shaken loose by movement stays put
        constexpr double STAGGER_MAX = 5.0;  // s

        // Transitions.
        constexpr double ENTRY_DEPTH = 1.5;  // fits beyond the edge an agent starts
        constexpr double ENTRY_SPEED = 0.5;  // of cruise
        constexpr double LEAD =
            0.85;  // of the longest walk at cruise: when the first agents are due
        constexpr double EXIT_DEPTH = 3.0;  // fits beyond the edge an agent runs to
        constexpr double CLOSE_DEADLINE =
            6.0;  // s after the stagger at which a close ends regardless
        constexpr std::array<Edge, 4> EDGES{Edge::Left, Edge::Right, Edge::Top, Edge::Bottom};

        double unit(double value) noexcept {
            return std::clamp(value, 0.0, 1.0);
        }

        bool finite(const SwarmParams &params) noexcept {
            return std::isfinite(params.speed) && std::isfinite(params.stagger) &&
                   std::isfinite(params.cohesion) && std::isfinite(params.separation) &&
                   std::isfinite(params.responsiveness) && std::isfinite(params.settling) &&
                   std::isfinite(params.wander) && std::isfinite(params.variation);
        }

        SwarmParams sane(SwarmParams params) noexcept {
            params.count = std::clamp(params.count, 1, SWARM_MAX_AGENTS);
            params.speed = std::max(params.speed, 1.0);
            params.stagger = std::clamp(params.stagger, 0.0, STAGGER_MAX);
            params.cohesion = unit(params.cohesion);
            params.separation = unit(params.separation);
            params.responsiveness = unit(params.responsiveness);
            params.settling = unit(params.settling);
            params.wander = unit(params.wander);
            params.variation = unit(params.variation);
            return params;
        }

        bool horizontal(Edge edge) noexcept {
            return edge == Edge::Top || edge == Edge::Bottom;
        }

        // The point `depth` beyond the edge at coordinate `along` on it.
        Vec2 beyond(const Box &screen, Edge edge, double along, double depth) noexcept {
            switch (edge) {
                case Edge::Left:
                    return {.x = screen.x - depth, .y = along};
                case Edge::Right:
                    return {.x = screen.x + screen.w + depth, .y = along};
                case Edge::Top:
                    return {.x = along, .y = screen.y - depth};
                case Edge::Bottom:
                    return {.x = along, .y = screen.y + screen.h + depth};
            }
            return {};
        }

        // Preserve the usual arithmetic; only reorder products/sums that overflow.
        double partition(double extent, int part, int whole) noexcept {
            const double product = extent * part;
            return std::isfinite(product) ? product / whole
                                          : extent * (static_cast<double>(part) / whole);
        }

        double midpoint(double first, double last) noexcept {
            const double sum = first + last;
            return std::isfinite(sum) ? 0.5 * sum : (0.5 * first) + (0.5 * last);
        }

    }  // namespace

    void Swarm::layout(const SwarmPlacement &placement) {
        const Box &capture = placement.capture;
        m_origin = {.x = capture.x, .y = capture.y};
        m_size = {.x = capture.w, .y = capture.h};
        m_screen = {
            .x = placement.screen.x - capture.x,
            .y = placement.screen.y - capture.y,
            .w = placement.screen.w,
            .h = placement.screen.h,
        };

        // The body, clipped to the capture; a body that is unusable or outside it falls back to the
        // whole capture.
        const double bodyLeft = std::clamp(placement.body.x - capture.x, 0.0, capture.w);
        const double bodyTop = std::clamp(placement.body.y - capture.y, 0.0, capture.h);
        const double bodyRight =
            std::clamp(placement.body.x + placement.body.w - capture.x, 0.0, capture.w);
        const double bodyBottom =
            std::clamp(placement.body.y + placement.body.h - capture.y, 0.0, capture.h);
        m_body = is_usable(placement.body) && bodyRight - bodyLeft >= 1.0 &&
                         bodyBottom - bodyTop >= 1.0
                     ? Box{.x = bodyLeft,
                           .y = bodyTop,
                           .w = bodyRight - bodyLeft,
                           .h = bodyBottom - bodyTop,}
                     : Box{.x = 0.0, .y = 0.0, .w = capture.w, .h = capture.h};

        const auto count = static_cast<int>(m_agents.size());
        if (m_rows == 0) {
            // Clamp in floating point, before lround/int conversion (also on 32-bit long).
            const double rows =
                std::clamp(std::sqrt(count * m_body.h / m_body.w), 1.0, static_cast<double>(count));
            m_rows = static_cast<int>(std::lround(rows));
        }
        const int rowsValue = m_rows;
        const double area = m_body.w * m_body.h;
        m_spacing = std::isfinite(area) ? std::sqrt(area / count)
                                        : std::sqrt(m_body.w / count) * std::sqrt(m_body.h);

        // Rows share the agents as evenly as integers allow, so every row's tiles are near square.
        const auto columnsOf = [&](int row) {
            return ((row + 1) * count / rowsValue) - (row * count / rowsValue);
        };
        auto agent_it = m_agents.begin();
        for (int tile_row = 0; tile_row < rowsValue; ++tile_row) {
            const int columns = columnsOf(tile_row);
            const double top = m_body.y + partition(m_body.h, tile_row, rowsValue);
            const double bottom = m_body.y + partition(m_body.h, tile_row + 1, rowsValue);
            for (int col = 0; col < columns; ++col) {
                const double left = m_body.x + partition(m_body.w, col, columns);
                const double right = m_body.x + partition(m_body.w, col + 1, columns);
                SwarmAgent &agent = *agent_it++;
                // Outermost tiles extend over the decoration margin to the capture's edge.
                const double tX0 = col == 0 ? 0.0 : left;
                const double tX1 = col == columns - 1 ? m_size.x : right;
                const double tY0 = tile_row == 0 ? 0.0 : top;
                const double tY1 = tile_row == rowsValue - 1 ? m_size.y : bottom;
                agent.tile = {.x = tX0, .y = tY0, .w = tX1 - tX0, .h = tY1 - tY0};
                agent.home = {.x = midpoint(left, right), .y = midpoint(top, bottom)};
                agent.fit = 0.5 * std::min(right - left, bottom - top);
                agent.reach = hm_hypot(std::max(agent.home.x - tX0, tX1 - agent.home.x),
                    std::max(agent.home.y - tY0, tY1 - agent.home.y));
                if (agent.docked) {
                    agent.position = agent.home;
                }
            }
        }
    }

    void Swarm::build(
        const SwarmParams &params, std::uint64_t seed, const SwarmPlacement &placement) {
        m_params = sane(params);
        m_rng = seed ^ 0x5DEECE66D1CE4E5BULL;
        m_agents.assign(static_cast<std::size_t>(m_params.count), SwarmAgent{});
        m_rows = 0;
        for (SwarmAgent &agent : m_agents) {
            agent.docked = true;
            agent.lock = 1.0;
            agent.visible = true;
            agent.pace_draw = unit_draw(m_rng) - 0.5;
            agent.pace = 1.0 + (m_params.variation * PACE_SPREAD * agent.pace_draw);
            agent.grip_draw = unit_draw(m_rng) - 0.5;
            agent.grip = lerp(GRIP_MIN, GRIP_MAX, m_params.responsiveness) *
                         (1.0 + (m_params.variation * GRIP_SPREAD * agent.grip_draw));
            agent.rest = std::numbers::pi * ((2.0 * unit_draw(m_rng)) - 1.0);
            agent.reaction_draw = unit_draw(m_rng);
            agent.reaction = REACTION_SHARE * m_params.stagger * agent.reaction_draw;
            agent.arc_draw = (2.0 * unit_draw(m_rng)) - 1.0;
            agent.arc = ARC_ANGLE * m_params.variation * agent.arc_draw;
            agent.weave = 2.0 * std::numbers::pi * unit_draw(m_rng);
            agent.weave_rate = lerp(WEAVE_RATE_MIN, WEAVE_RATE_MAX, unit_draw(m_rng));
            agent.gait = 2.0 * std::numbers::pi * unit_draw(m_rng);
            agent.gait_rate = lerp(GAIT_RATE_MIN, GAIT_RATE_MAX, unit_draw(m_rng));
        }
        layout(placement);
        m_shift = {};
        m_window_speed = 0.0;
        m_still = 0.0;
        m_time = 0.0;
        m_accumulator = 0.0;
        m_requested_ms = 0.0;
        m_rounding = 0.0;
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): Preserve agent scheduling and RNG
    // draw order.
    void Swarm::begin(Transition kind,
        const SwarmParams &params,
        std::uint64_t seed,
        const SwarmPlacement &placement,
        EdgeSet sides,
        double duration_ms) {
        if (!is_usable(placement.capture) || !is_usable(placement.screen) || sides.empty() ||
            !finite(params) ||
            (duration_ms != -1.0 && (!std::isfinite(duration_ms) || duration_ms <= 0.0))) {
            return;
        }

        const bool closing = kind == Transition::Close;
        if (!closing || !active() || m_agents.empty()) {
            build(params, seed, placement);
        } else {
            // A close during an opening or a movement keeps the agents where they are.
            m_params = sane(params);
            m_params.count = static_cast<int>(m_agents.size());
            m_screen = {
                .x = placement.screen.x - m_origin.x,
                .y = placement.screen.y - m_origin.y,
                .w = placement.screen.w,
                .h = placement.screen.h,
            };
            m_shift = {};
            m_time = 0.0;
        }
        if (m_requested_ms > 0.0 || duration_ms > 0.0) {
            m_accumulator = 0.0;
        }
        m_requested_ms = duration_ms > 0.0 ? duration_ms : 0.0;
        m_elapsed_ms = 0.0;
        m_phase = closing ? Phase::Closing : Phase::Opening;
        if (!closing) {
            m_rounding = 1.0;
        }

        const double cruise = m_params.speed;
        std::array<Edge, 4> allowed{};
        std::size_t edges = 0;
        auto allowed_it = std::span(allowed).begin();
        for (const Edge candidateEdge : EDGES) {
            if (sides.has(candidateEdge)) {
                *allowed_it = candidateEdge;
                ++allowed_it;
                ++edges;
            }
        }

        double longest = 0.0;
        for (SwarmAgent &entering_agent : m_agents) {
            // A random point beyond a random one of the edges: where an agent comes from, or goes
            // to, says nothing about where its tile is.
            const Edge edge = allowed[std::min(edges - 1,
                static_cast<std::size_t>(unit_draw(m_rng) * static_cast<double>(edges)))];
            const bool horizontalValue = horizontal(edge);
            const double along = (horizontalValue ? m_screen.x : m_screen.y) +
                                 ((horizontalValue ? m_screen.w : m_screen.h) * unit_draw(m_rng));

            if (closing) {
                if (!entering_agent.visible) {
                    // Never entered: nothing of it is on screen to carry away.
                    entering_agent.gone = true;
                    continue;
                }
                entering_agent.leaving = true;
                entering_agent.due = 0.0;
                entering_agent.exit = beyond(m_screen,
                    edge,
                    along,
                    (EXIT_DEPTH * entering_agent.fit) + entering_agent.reach);
                // Agents let go in random order over the stagger; those already loose leave at
                // once.
                entering_agent.delay =
                    entering_agent.docked ? m_params.stagger * unit_draw(m_rng) : 0.0;
                continue;
            }

            entering_agent.position =
                beyond(m_screen, edge, along, ENTRY_DEPTH * entering_agent.fit);
            const Vec2 toHome = entering_agent.home - entering_agent.position;
            const double distanceHome = length(toHome);
            entering_agent.velocity =
                distanceHome > 0.0
                    ? toHome * (ENTRY_SPEED * cruise * entering_agent.pace / distanceHome)
                    : Vec2{};
            entering_agent.heading = hm_atan2(toHome.y, toHome.x);
            entering_agent.turn = 1.0;
            entering_agent.lock = 0.0;
            entering_agent.docked = false;
            entering_agent.visible = false;
            // How long its walk takes, straight and at its cruise; turned into a departure below.
            entering_agent.due = distanceHome / (cruise * entering_agent.pace);
            longest = std::max(longest, entering_agent.due);
        }

        // An opening agent is due home at a random moment of the stagger, counted from when the one
        // with the longest walk can be there, and sets off as late as its own walk allows. Tiles
        // therefore fill in no order, whether they are near an edge or far from it.
        double first = std::numeric_limits<double>::infinity();
        for (SwarmAgent &waiting_agent : m_agents) {
            if (waiting_agent.gone) {
                continue;
            }
            if (!closing) {
                const double walk = waiting_agent.due;
                waiting_agent.due = (LEAD * longest) + (m_params.stagger * unit_draw(m_rng));
                waiting_agent.delay = std::max(0.0, waiting_agent.due - walk);
            }
            first = std::min(first, waiting_agent.delay);
        }
        // The first to go goes now, so the animation never opens on a wait.
        double route_seconds = 0.0;
        for (SwarmAgent &scheduled_agent : m_agents) {
            if (scheduled_agent.gone) {
                continue;
            }
            scheduled_agent.delay -= first;
            if (!closing) {
                scheduled_agent.due -= first;
            }
            if (m_requested_ms > 0.0) {
                const double walkValue =
                    length((closing ? scheduled_agent.exit : scheduled_agent.home) -
                           scheduled_agent.position) /
                    (cruise * scheduled_agent.pace);
                const double finish = scheduled_agent.delay + (walkValue / SPEED_CAP) +
                                      (closing ? SPLIT_TIME : MERGE_MIN + CORNER_TIME);
                route_seconds = std::max(route_seconds, finish);
            }
        }
        if (m_requested_ms > 0.0) {
            // Use a short route estimate for the physics clock. Agents still react to crowds and
            // moving homes, so it is not an endpoint prediction; a timed finish closes the gap.
            m_simulation_seconds =
                std::clamp(route_seconds, STEP, m_params.stagger + CLOSE_DEADLINE);
            if (closing && route_seconds == 0.0) {
                m_phase = Phase::Closed;  // an interrupted open whose agents never entered
            }
        }
    }

    void Swarm::begin_movement(
        const SwarmParams &params, std::uint64_t seed, const SwarmPlacement &placement) {
        if (m_phase != Phase::Idle || !is_usable(placement.capture) ||
            !is_usable(placement.screen) || !finite(params)) {
            return;
        }
        build(params, seed, placement);
        m_phase = Phase::Movement;
    }

    void Swarm::update_movement(const SwarmPlacement &placement) {
        if ((m_phase != Phase::Opening && m_phase != Phase::Movement) ||
            !is_usable(placement.capture) || !is_usable(placement.screen)) {
            return;
        }
        m_shift = m_shift + (Vec2{.x = placement.capture.x, .y = placement.capture.y} - m_origin);
        layout(placement);
    }

    void Swarm::set_movement_params(const SwarmParams &params) noexcept {
        if (m_phase != Phase::Movement || !finite(params)) {
            return;
        }
        SwarmParams next = sane(params);
        next.count = m_params.count;
        if (next == m_params) {
            return;
        }
        m_params = next;
        for (auto &agent : m_agents) {
            agent.pace = 1.0 + (m_params.variation * PACE_SPREAD * agent.pace_draw);
            agent.grip = lerp(GRIP_MIN, GRIP_MAX, m_params.responsiveness) *
                         (1.0 + (m_params.variation * GRIP_SPREAD * agent.grip_draw));
            agent.reaction = REACTION_SHARE * m_params.stagger * agent.reaction_draw;
            agent.arc = ARC_ANGLE * m_params.variation * agent.arc_draw;
        }
    }

    void Swarm::reset() noexcept {
        m_phase = Phase::Idle;
        m_agents.clear();
        m_shift = {};
        m_window_speed = 0.0;
        m_rounding = 0.0;
        m_accumulator = 0.0;
        m_requested_ms = 0.0;
    }

    Box Swarm::bounds() const noexcept {
        const double screenRight = m_screen.x + m_screen.w;
        const double screenBottom = m_screen.y + m_screen.h;
        if (!is_usable(m_screen) || !std::isfinite(screenRight) || !std::isfinite(screenBottom)) {
            return {};
        }
        double min_x = std::numeric_limits<double>::infinity();
        double min_y = min_x;
        double max_x = -min_x;
        double max_y = -min_x;
        for (const SwarmAgent &agent : m_agents) {
            if (!agent.visible) {
                continue;
            }
            const double left = agent.position.x - agent.reach;
            const double top = agent.position.y - agent.reach;
            const double right = agent.position.x + agent.reach;
            const double bottom = agent.position.y + agent.reach;
            if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(right) ||
                !std::isfinite(bottom)) {
                continue;
            }
            min_x = std::min(min_x, left);
            min_y = std::min(min_y, top);
            max_x = std::max(max_x, right);
            max_y = std::max(max_y, bottom);
        }
        min_x = std::max(min_x, m_screen.x);
        min_y = std::max(min_y, m_screen.y);
        max_x = std::min(max_x, screenRight);
        max_y = std::min(max_y, screenBottom);
        if (!(max_x > min_x) || !(max_y > min_y)) {
            return {};
        }
        const Box result{.x = min_x, .y = min_y, .w = max_x - min_x, .h = max_y - min_y};
        return is_usable(result) ? result : Box{};
    }

    bool Swarm::advance(double elapsed_seconds, bool movement_held) {
        if (!active()) {
            return false;
        }
        const double elapsed = std::isfinite(elapsed_seconds) && elapsed_seconds > 0.0
                                   ? std::min(elapsed_seconds, STALL_SECONDS)
                                   : 0.0;
        const bool timed = m_requested_ms > 0.0;
        double delta_time = elapsed;
        if (timed) {
            const double before = m_elapsed_ms;
            m_elapsed_ms = std::min(m_requested_ms, m_elapsed_ms + (elapsed * 1000.0));
            if (m_elapsed_ms == m_requested_ms) {
                guide_transition(1.0);
                m_phase = opening() ? Phase::Idle : Phase::Closed;
                return false;
            }
            delta_time = ((m_elapsed_ms - before) / m_requested_ms) * m_simulation_seconds;
        }
        const double deltaTime = delta_time;
        if (!(deltaTime > 0.0)) {
            return true;
        }
        const bool wandering = moving() && movement_held && m_params.wander > 0.0;
        if (wandering) {
            for (SwarmAgent &wandering_agent : m_agents) {
                wandering_agent.docked = false;
                wandering_agent.pause = 0.0;
                wandering_agent.settle_wait = -1.0;
            }
        }

        const double speed = length(m_shift) / elapsed;
        if (speed > 0.0) {
            // Agents live in the window's frame. Loose agents remain in screen space when their
            // home moves, whether that motion comes from a drag or a workspace slide.
            for (SwarmAgent &agent : m_agents) {
                if (agent.gone || (agent.docked && speed <= agent.grip)) {
                    continue;
                }
                agent.position = agent.position - m_shift;
                if (agent.docked) {
                    // It was riding the window. It stays put for its reaction time, then sets off
                    // after the window.
                    agent.docked = false;
                    agent.velocity = {};
                    agent.heading = hm_atan2(m_shift.y, m_shift.x);
                    agent.pause = agent.reaction;
                    agent.settle_wait = -1.0;
                }
            }
            m_still = 0.0;
        } else if (!wandering && !timed) {
            m_still += deltaTime;
        }
        if (wandering) {
            m_still = 0.0;
        }
        m_window_speed = std::max(speed, m_window_speed * hm_exp(-elapsed / WINDOW_SPEED_HOLD));
        m_shift = {};

        m_accumulator += deltaTime;
        int steps = 0;
        while (steps < MAX_STEPS_PER_ADVANCE && m_accumulator >= STEP - ACCUMULATOR_TOLERANCE) {
            if (timed) {
                m_still += STEP;
            }
            step(wandering);
            ++steps;
            if (timed) {
                const double beforeValue =
                    smoothstep(0.5, 1.0, (m_time - STEP) / m_simulation_seconds);
                const double now = smoothstep(0.5, 1.0, m_time / m_simulation_seconds);
                if (now > beforeValue && now < 1.0) {
                    guide_transition((now - beforeValue) / (1.0 - beforeValue));
                }
            }
            m_accumulator = std::max(0.0, m_accumulator - STEP);
        }
        if (steps == MAX_STEPS_PER_ADVANCE && m_accumulator >= STEP - ACCUMULATOR_TOLERANCE) {
            if (timed) {
                // Skipped time advances delay gates only; due and steering still reflect actual
                // steps. Newly released agents join absolute guidance below.
                const double scheduled = (m_elapsed_ms / m_requested_ms) * m_simulation_seconds;
                const double skippedTime = std::max(0.0, scheduled - m_time);
                for (SwarmAgent &agent : m_agents) {
                    if (agent.gone || agent.delay <= 0.0) {
                        continue;
                    }
                    if (agent.delay > skippedTime) {
                        agent.delay -= skippedTime;
                    } else {
                        agent.delay = 0.0;
                        release_agent(agent);
                    }
                }
                const double beforeValue2 = smoothstep(0.5, 1.0, m_time / m_simulation_seconds);
                const double nowValue = std::min(
                    smoothstep(0.5, 1.0, m_elapsed_ms / m_requested_ms), std::nextafter(1.0, 0.0));
                if (nowValue > beforeValue2 && beforeValue2 < 1.0) {
                    guide_transition(std::min((nowValue - beforeValue2) / (1.0 - beforeValue2),
                        std::nextafter(1.0, 0.0)));
                }
                m_time = scheduled;
                m_accumulator = 0.0;
            } else {
                // Untimed transitions have no absolute schedule to guide toward; keep only the
                // fractional remainder so discarded complete steps cannot become a backlog.
                const double remainder = std::fmod(m_accumulator, STEP);
                m_accumulator = remainder >= STEP - ACCUMULATOR_TOLERANCE ? 0.0 : remainder;
            }
        }
        if (timed) {
            if (opening()) {
                // Do not hand off a square window early if every agent happened to dock.
                m_rounding =
                    std::max(m_rounding, 1.0 - smoothstep(0.5, 1.0, m_elapsed_ms / m_requested_ms));
            }
            return true;
        }

        if (m_phase == Phase::Closing) {
            if (m_time > m_params.stagger + CLOSE_DEADLINE ||
                std::ranges::all_of(m_agents, [](const SwarmAgent &agent) { return agent.gone; })) {
                m_phase = Phase::Closed;
            }
        } else if (!wandering && m_rounding <= 0.0 &&
                   std::ranges::all_of(m_agents, [](const SwarmAgent &agent) {
                       return agent.docked && agent.lock >= 1.0 && agent.turn <= 0.0;
                   })) {
            m_phase = Phase::Idle;
        }
        return active();
    }

    void Swarm::guide_transition(double fraction) {
        // Ease toward the endpoint over the second half, rather than snapping agents that
        // haven't arrived or left by the deadline. The ordinary steering remains live.
        const bool openingValue = opening();
        const bool finished = fraction == 1.0;
        for (auto &agent : m_agents) {
            if (agent.gone) {
                continue;
            }
            if (openingValue && finished) {
                agent.position = agent.home;
                agent.visible = true;
                agent.docked = true;
                agent.velocity = {};
                agent.turn = 0.0;
                agent.lock = 1.0;
            } else if (finished) {
                agent.gone = true;
                agent.visible = false;
            } else if (agent.delay <= 0.0) {
                const Vec2 destination = openingValue ? agent.home : agent.exit;
                agent.position = {.x = std::lerp(agent.position.x, destination.x, fraction),
                    .y = std::lerp(agent.position.y, destination.y, fraction)};
                if (openingValue && length(agent.position - agent.home) < REST_RADIUS * m_spacing) {
                    agent.turn *= 1.0 - fraction;
                    agent.lock = std::lerp(agent.lock, 1.0, fraction);
                }
            }
        }
        if (openingValue) {
            m_rounding *= 1.0 - fraction;
        }
    }

}  // namespace hyprimate
