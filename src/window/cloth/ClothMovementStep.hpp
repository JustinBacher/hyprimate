#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <span>
#include <utility>

#include "shared/Core.hpp"
#include "window/cloth/ClothCommon.hpp"
#include "window/cloth/ClothPocket.hpp"
#include "window/cloth/ClothSolver.hpp"

namespace hyprimate::cloth_detail {
    // A timestamped capture target. The native worker consumes these from its queue; the
    // package guest builds one per published tick.
    struct MovementTarget {
        double time = 0;
        Box box{};
        ClothMovementParams movement{};
    };

    // Fixed component of the movement phase; the acquired external seed supplies the varied
    // component.
    inline constexpr std::uint64_t MOVEMENT_BASE_SEED = 0xC1074F1A77E2ULL;
    // Keep one 60 Hz frame of history so playback can use the previous target
    // even if the worker has not yet answered the current one. Slower publication
    // holds the latest solved pose instead of extrapolating through a reversal.
    inline constexpr double MOVEMENT_LATENCY = 2 * STEP_SECONDS;

    [[nodiscard]] double movement_phase(std::uint64_t seed, double variation) noexcept;
    [[nodiscard]] inline double wanted_movement_time(double time) noexcept {
        return std::max(0.0, time - MOVEMENT_LATENCY);
    }
    [[nodiscard]] inline double held_movement_time(double wanted, double newest_time) noexcept {
        return std::min(wanted, newest_time);
    }
    [[nodiscard]] inline Vec3 movement_rigid_velocity(
        const Box &previous, const Box &now, double elapsed) noexcept {
        return {.x = (now.x - previous.x) / elapsed / now.w,
            .y = -(now.y - previous.y) / elapsed / now.h,
            .z = 0};
    }
    [[nodiscard]] inline double fallback_progress(double fallback_time) noexcept {
        return std::clamp(fallback_time / FALLBACK_LENGTH, 0.0, 1.0);
    }
    [[nodiscard]] inline double movement_blend(
        double playback_time, double previous_time, double next_time) noexcept {
        const double interval = std::max(STEP_SECONDS, next_time - previous_time);
        return std::clamp((playback_time - previous_time) / interval, 0.0, 1.0);
    }

    struct MovementVertexSample {
        Vec3 position{};
        Vec3 velocity{};
    };
    // Snapshot velocities carry the rigid motion of their own steps; the displayed sheet moves
    // with the latest capture, which can already have started or stopped.
    [[nodiscard]] inline MovementVertexSample interpolate_movement_vertex(Vec3 previous_position,
        Vec3 next_position,
        Vec3 previous_velocity,
        Vec3 next_velocity,
        double blend,
        Vec3 snapshot_rigid_velocity,
        Vec3 rigid_velocity) noexcept {
        return {.position = lerp(previous_position, next_position, blend),
            .velocity =
                add(sub(lerp(previous_velocity, next_velocity, blend), snapshot_rigid_velocity),
                    rigid_velocity)};
    }
    // Exact-flat fallback vertex (movement/opening form). Callers add their display rigid velocity.
    [[nodiscard]] inline MovementVertexSample fallback_movement_vertex(
        Vec3 start, Vec3 speed, Vec3 rest, double progress, bool pinned) noexcept {
        const double squared = progress * progress;
        const double cubed = squared * progress;
        if (pinned) {
            return {.position = lerp(start, rest, squared * (3 - (2 * progress))),
                .velocity = mul(sub(rest, start), 6 * progress * (1 - progress) / FALLBACK_LENGTH)};
        }
        return {
            .position = add(add(mul(start, (2 * cubed) - (3 * squared) + 1),
                                mul(speed, (cubed - (2 * squared) + progress) * FALLBACK_LENGTH)),
                mul(rest, (-2 * cubed) + (3 * squared))),
            .velocity = add(add(mul(start, ((6 * squared) - (6 * progress)) / FALLBACK_LENGTH),
                                mul(speed, (3 * squared) - (4 * progress) + 1)),
                mul(rest, ((-6 * squared) + (6 * progress)) / FALLBACK_LENGTH))};
    }
    // How many queued snapshots (oldest first, via time_at(relative)) to consume until the pair
    // brackets wanted. Zero when the current newest snapshot is already at or past wanted.
    template <class TimeAt>
    [[nodiscard]] inline unsigned consumable_movement_snapshots(
        double newest_time, double wanted, unsigned available, TimeAt &&time_at) noexcept {
        unsigned consumed = 0;
        double time = newest_time;
        while (consumed < available && time < wanted) {
            time = time_at(consumed);
            ++consumed;
        }
        return consumed;
    }
    // Rotate/assign the two-snapshot pair from consumed snapshots addressed by at(relative).
    // Indexing pair directly makes an accidental copy impossible (previous is pair[1-newest],
    // newest is pair[newest]).
    template <class Snapshot, class At>
    inline void rotate_movement_pair(
        std::array<Snapshot, 2> &pair, unsigned &newest, unsigned consumed, At &&at) noexcept {
        if (consumed == 1) {
            newest = 1 - newest;
            pair[newest] = at(0);
        } else if (consumed > 1) {
            pair[1 - newest] = at(consumed - 2);
            pair[newest] = at(consumed - 1);
        }
    }

    // Playback settling: live movement displays this long after the last capture change
    // before the exact-flat fallback takes over. This is the display flag only; the
    // stepper internal quiet/settle ramp in MovementStepper is a different rule.
    inline constexpr double MOVEMENT_SETTLE_DELAY = 0.5;
    [[nodiscard]] inline bool movement_settled(double time, double last_motion) noexcept {
        return time - last_motion >= MOVEMENT_SETTLE_DELAY;
    }
    // Movement opacity ramp and its exact-flat fallback form: clamped cubic over
    // FALLBACK_LENGTH, matching fallback_progress.
    [[nodiscard]] inline double movement_opacity(double initial_opacity, double time) noexcept {
        return initial_opacity + ((1 - initial_opacity) * smoothstep(0, 0.08, time));
    }
    [[nodiscard]] inline double movement_fallback_opacity(
        double fallback_alpha, double fallback_time) noexcept {
        const double progress = fallback_progress(fallback_time);
        const double ramp = progress * progress * (3 - (2 * progress));
        return fallback_alpha + ((1 - fallback_alpha) * ramp);
    }

    // Thread-free movement playback shared by the native playback adapter and the package
    // guest. Adapters retain queue atomics, worker scheduling, guest fuel and debt; the
    // rules that turn snapshots into displayed positions and velocities live here once.
    // Snapshots are duck-typed: time, rigid_velocity, and values[i].position / .velocity
    // as float triples (native Run::Snapshot and the guest snapshot alike).
    inline void sample_rest_grid(SheetGrid &positions, SheetGrid &velocities) noexcept {
        positions = rest_grid();
        velocities = {};
    }
    // Exact-flat movement/opening fallback for the whole sheet. Pinned vertices are the
    // first GRID vertices (the top row). A live movement adds its display rigid velocity
    // to the sampled velocity; other phases pass apply_rigid_velocity == false.
    inline void sample_movement_fallback(SheetGrid &positions,
        SheetGrid &velocities,
        const SheetGrid &start,
        const SheetGrid &speed,
        double fallback_time,
        Vec3 rigid_velocity,
        bool apply_rigid_velocity) noexcept {
        const double progress = fallback_progress(fallback_time);
        const SheetGrid &rest = rest_grid();
        std::size_t vertex_index = 0;
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const auto sample = fallback_movement_vertex(start[i],
                speed[i],
                rest[i],
                progress,
                vertex_index < static_cast<std::size_t>(GRID));
            positions[i] = sample.position;
            velocities[i] = sample.velocity;
            if (apply_rigid_velocity) {
                velocities[i] = add(velocities[i], rigid_velocity);
            }
            ++vertex_index;
        }
    }
    template <class Snapshot>
    inline void sample_movement_snapshots(SheetGrid &positions,
        SheetGrid &velocities,
        const Snapshot &previous,
        const Snapshot &next,
        double playback_time,
        Vec3 rigid_velocity) noexcept {
        const double blend = movement_blend(playback_time, previous.time, next.time);
        const Vec3 snapshotRigid = lerp(previous.rigid_velocity, next.rigid_velocity, blend);
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const Vec3 previousPos{previous.values[i].position.x,
                previous.values[i].position.y,
                previous.values[i].position.z};
            const Vec3 nextPos{
                next.values[i].position.x, next.values[i].position.y, next.values[i].position.z};
            const Vec3 previousVel{previous.values[i].velocity.x,
                previous.values[i].velocity.y,
                previous.values[i].velocity.z};
            const Vec3 nextVel{
                next.values[i].velocity.x, next.values[i].velocity.y, next.values[i].velocity.z};
            const auto sample = interpolate_movement_vertex(
                previousPos, nextPos, previousVel, nextVel, blend, snapshotRigid, rigid_velocity);
            positions[i] = sample.position;
            velocities[i] = sample.velocity;
        }
    }
    // Both pair slots start from the displayed pose as binary32: previous one step behind
    // at -STEP_SECONDS, newest at time 0, rigid velocities at rest.
    template <class Snapshot>
    inline void seed_movement_pair(std::array<Snapshot, 2> &pair,
        unsigned &newest,
        const SheetGrid &start,
        const SheetGrid &velocity) noexcept {
        newest = 1;
        pair[1 - newest].rigid_velocity = {};
        pair[newest].rigid_velocity = {};
        for (std::size_t i = 0; i < start.size(); ++i) {
            auto &previous_value = pair[1 - newest].values[i];
            previous_value.position = {static_cast<float>(start[i].x),
                static_cast<float>(start[i].y),
                static_cast<float>(start[i].z)};
            previous_value.velocity = {static_cast<float>(velocity[i].x),
                static_cast<float>(velocity[i].y),
                static_cast<float>(velocity[i].z)};
            pair[newest].values[i] = previous_value;
        }
        pair[1 - newest].time = -STEP_SECONDS;
        pair[newest].time = 0;
    }
    // Consume queued snapshots into the pair until it brackets wanted, then hold playback
    // at wanted or the newest snapshot time. commit(consumed) runs after the pair copy and
    // before the held-time store, preserving each adapter queue-cursor publication order.
    template <class Snapshot, class TimeAt, class At, class Commit>
    inline unsigned consume_movement_pair(std::array<Snapshot, 2> &pair,
        unsigned &newest,
        double &playback_time,
        double newest_time,
        double wanted,
        unsigned available,
        TimeAt &&time_at,
        At &&at,
        Commit &&commit) noexcept {
        const unsigned consumed =
            consumable_movement_snapshots(newest_time, wanted, available, time_at);
        rotate_movement_pair(pair, newest, consumed, at);
        commit(consumed);
        playback_time = held_movement_time(wanted, pair[newest].time);
        return consumed;
    }
    // Fallback adoption drops the display rigid velocity from sampled velocities.
    inline void subtract_movement_rigid_velocity(
        SheetGrid &velocities, Vec3 rigid_velocity) noexcept {
        for (auto &velocity : velocities) {
            velocity = sub(velocity, rigid_velocity);
        }
    }

    // The resumable Move integration: no threads, no queue, no clock. It owns the solver state
    // and steps it to each target at the fixed 1/120 s cadence, reporting every solved step.
    // The native worker and the WASM guest both drive it, so they share one implementation.
    class MovementStepper {
      public:
        // `start` must outlive the stepper: its offsets from rest decay as the move continues.
        MovementStepper(const SheetGrid &start,
            const SheetGrid &velocity,
            const Box &window,
            const ClothMovementParams &movement,
            double phase);

        [[nodiscard]] std::span<const cloth::Point> positions() const noexcept {
            return std::as_const(m_solver).positions();
        }
        [[nodiscard]] std::span<const cloth::Point> velocities() const noexcept {
            return std::as_const(m_solver).velocities();
        }
        [[nodiscard]] double time() const noexcept {
            return m_time;
        }
        [[nodiscard]] const Box &box() const noexcept {
            return m_box;
        }
        [[nodiscard]] double last_motion() const noexcept {
            return m_last_motion;
        }
        // The last target a call completed; the next call blends its boxes from here.
        [[nodiscard]] const MovementTarget &previous() const noexcept {
            return m_previous;
        }

        // Steps while time + 1/120 s fits within target.time. After each solved step,
        // `publish(time, positions, velocities, rigid_velocity, publish_velocity)` returns
        // Running to continue; any other reason ends this call and is returned.
        // `stopped()` is polled between steps. Returns SolverFailure if the pocket diverges.
        template <class Publish, class Stopped>
        TerminalReason advance_to(const MovementTarget &target,
            Publish &&publish,
            Stopped &&stopped,
            unsigned step_budget = std::numeric_limits<unsigned>::max()) {
            const ClothMovementParams &movement = target.movement;
            m_settings.gravity = static_cast<float>(-GRAVITY * movement.gravity);
            auto positions = m_solver.positions();
            const auto velocities = m_solver.velocities();
            if (movement.springiness <= 0) {
                m_pocket.reset();
            } else if (!m_pocket) {
                m_pocket.emplace(pocket_from(positions, velocities));
            }
            while (m_time + STEP_SECONDS <= target.time + 1e-10 && !stopped()) {
                // A bounded caller can resume this exact segment next quantum. Do not
                // replace its interpolation origin with a synthetic target at the cutoff.
                if (step_budget == 0) return TerminalReason::Running;
                --step_budget;
                const double nextTime = m_time + STEP_SECONDS;
                const double blend = std::clamp(
                    (nextTime - m_previous.time) / (target.time - m_previous.time), 0.0, 1.0);
                const Box next{
                    .x = m_previous.box.x + (blend * (target.box.x - m_previous.box.x)),
                    .y = m_previous.box.y + (blend * (target.box.y - m_previous.box.y)),
                    .w = m_previous.box.w + (blend * (target.box.w - m_previous.box.w)),
                    .h = m_previous.box.h + (blend * (target.box.h - m_previous.box.h)),
                };
                const double deltaX = next.x - m_box.x;
                const double deltaY = next.y - m_box.y;
                m_rigid_velocity = {
                    .x = deltaX / STEP_SECONDS / next.w,
                    .y = -deltaY / STEP_SECONDS / next.h,
                    .z = 0,
                };
                const double gain = std::min(movement.strength, 1.5);
                m_publish_velocity = {
                    .x = (1 - gain) * deltaX / STEP_SECONDS / next.w,
                    .y = -(1 - gain) * deltaY / STEP_SECONDS / next.h,
                    .z = 0,
                };
                const double speed =
                    std::hypot(deltaX, deltaY) / STEP_SECONDS / std::min(next.w, next.h);
                if (speed > 1e-5 ||
                    std::abs(next.w - m_box.w) + std::abs(next.h - m_box.h) > 1e-5) {
                    m_last_motion = nextTime;
                }
                const double quiet = nextTime - m_last_motion;
                const double settle = smoothstep(0.05, 0.5, quiet);
                const double inherited = std::exp(-6 * nextTime);
                const double rodVelocity = deltaX / STEP_SECONDS / next.w;
                const double acceleration =
                    gain * (rodVelocity - m_previous_rod_velocity) / STEP_SECONDS;
                m_previous_rod_velocity = rodVelocity;
                if (m_pocket &&
                    !m_pocket->update(acceleration, rodVelocity, settle, movement.springiness)) {
                    return TerminalReason::SolverFailure;
                }
                const double oldDepth = std::sqrt(m_box.w * m_box.h);
                const double newDepth = std::sqrt(next.w * next.h);
                m_settings.damping = static_cast<float>(2 + (9 * settle));
                // Solve in the previous origin: move the rod continuously through all
                // substeps instead of teleporting the free panel relative to the pins.
                const cloth::Point shift{static_cast<float>(gain * deltaX / next.w),
                    static_cast<float>(-gain * deltaY / next.h),
                    0};
                apply_air_drag(to_point(m_publish_velocity),
                    static_cast<float>((.18 + .54 * movement.flutter) * gain));
                // Damping sees only the simulated velocity. Include the remaining
                // capture motion once, fading it out for near-rigid drags.
                const auto resistance =
                    to_point(m_publish_velocity) *
                    static_cast<float>(m_settings.damping * STEP_SECONDS * smoothstep(0, .5, gain));
                const auto *rest_position = m_rest.data();
                const auto *start_position = m_start.data();
                for (int j = 0; j < GRID; ++j) {
                    const double down = static_cast<double>(j) / SHEET_CELLS;
                    const double response = cloth_inverse_mass(j) / CLOTH_INV_MASS;
                    const double spring = 4 + (30 * (1 - down) * (1 - down)) + (120 * settle);
                    for (int i = 0; i < GRID; ++i) {
                        const auto vertex = index(i, j);
                        auto &position = positions[vertex];
                        auto &velocity = velocities[vertex];
                        if (j != 0) {
                            position = {
                                static_cast<float>(((position.x + .5) * m_box.w / next.w) - .5),
                                static_cast<float>(position.y * m_box.h / next.h),
                                static_cast<float>(position.z * oldDepth / newDepth),
                            };
                        }
                        velocity = {
                            static_cast<float>(velocity.x * m_box.w / next.w),
                            static_cast<float>(velocity.y * m_box.h / next.h),
                            static_cast<float>(velocity.z * oldDepth / newDepth),
                        };
                        const auto restPos = *rest_position++;
                        const Vec3 oldOffset = sub(*start_position++, restPos);
                        const auto desired = to_point(add(restPos, mul(oldOffset, inherited)));
                        if (pinned_row(j)) {
                            const float posX = m_pocket ? m_pocket->position(i) : desired.x;
                            velocity = (cloth::Point{posX, 0, 0} + shift - position) /
                                       cloth::Solver::K_TICK;
                        } else {
                            velocity -= resistance;
                            velocity += (desired + shift - position) *
                                        static_cast<float>(spring * response * STEP_SECONDS);
                        }
                    }
                }
                m_solver.step(m_settings);
                for (auto &p : positions) p -= shift;
                // Publication adds the full rigid velocity to pins, not the free panel's
                // partial velocity. Remove the component already integrated above.
                const auto rodSpeed = shift / cloth::Solver::K_TICK;
                for (auto &v : velocities.first(GRID)) v -= rodSpeed;
                m_box = next;
                m_time = nextTime;
                if (const auto published = publish(m_time,
                        std::as_const(m_solver).positions(),
                        std::as_const(m_solver).velocities(),
                        m_rigid_velocity,
                        m_publish_velocity);
                    published != TerminalReason::Running) {
                    return published;
                }
            }
            m_previous = target;
            return TerminalReason::Running;
        }

      private:
        void apply_air_drag(cloth::Point flow, float ripple) noexcept;
        [[nodiscard]] ClothPocket pocket_from(std::span<const cloth::Point> positions,
            std::span<const cloth::Point> velocities) const noexcept;

        const SheetGrid &m_start;
        SheetGrid m_rest;
        cloth::Solver m_solver;
        cloth::StepSettings m_settings{.speed_cap = 20};
        std::array<float, GRID> m_pleats, m_weft, m_bias;
        std::optional<ClothPocket> m_pocket;
        MovementTarget m_previous;
        Box m_box;
        double m_time = 0;
        double m_last_motion = 0;
        double m_previous_rod_velocity = 0;
        Vec3 m_rigid_velocity{};
        Vec3 m_publish_velocity{};
    };
}  // namespace hyprimate::cloth_detail
