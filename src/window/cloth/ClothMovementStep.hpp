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

#include "window/cloth/ClothCommon.hpp"
#include "window/cloth/ClothFlutter.hpp"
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
    // Live movement displays this far behind the latest target. The worker answers a target only
    // after the compositor posts it, so the snapshot pair around the displayed time must already
    // exist one 60 Hz frame plus one step later; displaying later alternates interpolation with
    // extrapolation from whichever snapshots happen to be ready.
    inline constexpr double MOVEMENT_LATENCY = 4 * STEP_SECONDS;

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
        const double INTERVAL = std::max(STEP_SECONDS, next_time - previous_time);
        return std::clamp((playback_time - previous_time) / INTERVAL, 0.0, 1.0);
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
        const double SQUARED = progress * progress;
        const double CUBED = SQUARED * progress;
        if (pinned) {
            return {.position = lerp(start, rest, SQUARED * (3 - (2 * progress))),
                .velocity = mul(sub(rest, start), 6 * progress * (1 - progress) / FALLBACK_LENGTH)};
        }
        return {
            .position = add(add(mul(start, (2 * CUBED) - (3 * SQUARED) + 1),
                                mul(speed, (CUBED - (2 * SQUARED) + progress) * FALLBACK_LENGTH)),
                mul(rest, (-2 * CUBED) + (3 * SQUARED))),
            .velocity = add(add(mul(start, ((6 * SQUARED) - (6 * progress)) / FALLBACK_LENGTH),
                                mul(speed, (3 * SQUARED) - (4 * progress) + 1)),
                mul(rest, ((-6 * SQUARED) + (6 * progress)) / FALLBACK_LENGTH))};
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
            auto velocities = m_solver.velocities();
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
                const double NEXT_TIME = m_time + STEP_SECONDS;
                const double BLEND = std::clamp(
                    (NEXT_TIME - m_previous.time) / (target.time - m_previous.time), 0.0, 1.0);
                const Box NEXT{
                    .x = m_previous.box.x + (BLEND * (target.box.x - m_previous.box.x)),
                    .y = m_previous.box.y + (BLEND * (target.box.y - m_previous.box.y)),
                    .w = m_previous.box.w + (BLEND * (target.box.w - m_previous.box.w)),
                    .h = m_previous.box.h + (BLEND * (target.box.h - m_previous.box.h)),
                };
                const double DELTA_X = NEXT.x - m_box.x;
                const double DELTA_Y = NEXT.y - m_box.y;
                m_rigid_velocity = {
                    .x = DELTA_X / STEP_SECONDS / NEXT.w,
                    .y = -DELTA_Y / STEP_SECONDS / NEXT.h,
                    .z = 0,
                };
                const double GAIN = std::min(movement.strength, 1.5);
                m_publish_velocity = {
                    .x = (1 - GAIN) * DELTA_X / STEP_SECONDS / NEXT.w,
                    .y = -(1 - GAIN) * DELTA_Y / STEP_SECONDS / NEXT.h,
                    .z = 0,
                };
                const double SPEED =
                    std::hypot(DELTA_X, DELTA_Y) / STEP_SECONDS / std::min(NEXT.w, NEXT.h);
                if (SPEED > 1e-5 ||
                    std::abs(NEXT.w - m_box.w) + std::abs(NEXT.h - m_box.h) > 1e-5) {
                    m_last_motion = NEXT_TIME;
                }
                const double QUIET = NEXT_TIME - m_last_motion;
                const double SETTLE = smoothstep(0.05, 0.5, QUIET);
                const double INHERITED = std::exp(-6 * NEXT_TIME);
                const double ROD_VELOCITY = DELTA_X / STEP_SECONDS / NEXT.w;
                const double ACCELERATION =
                    GAIN * (ROD_VELOCITY - m_previous_rod_velocity) / STEP_SECONDS;
                m_previous_rod_velocity = ROD_VELOCITY;
                if (m_pocket &&
                    !m_pocket->update(ACCELERATION, ROD_VELOCITY, SETTLE, movement.springiness)) {
                    return TerminalReason::SolverFailure;
                }
                const double OLD_DEPTH = std::sqrt(m_box.w * m_box.h);
                const double NEW_DEPTH = std::sqrt(NEXT.w * NEXT.h);
                m_settings.damping = static_cast<float>(2 + (9 * SETTLE));
                const double GUST = std::sin(m_phase + (NEXT_TIME * 7));
                const auto *rest_position = m_rest.data();
                const auto *start_position = m_start.data();
                for (int j = 0; j < GRID; ++j) {
                    const double DOWN = static_cast<double>(j) / SHEET_CELLS;
                    const double RESPONSE = cloth_inverse_mass(j) / CLOTH_INV_MASS;
                    const double SPRING = 4 + (30 * (1 - DOWN) * (1 - DOWN)) + (120 * SETTLE);
                    const auto *pleat = m_pleats.data();
                    for (int i = 0; i < GRID; ++i) {
                        const auto VERTEX = index(i, j);
                        auto &position = positions[VERTEX];
                        auto &velocity = velocities[VERTEX];
                        if (j != 0) {
                            position = {
                                static_cast<float>(
                                    (m_box.x + (m_box.w / 2) + (position.x * m_box.w) - NEXT.x -
                                        (NEXT.w / 2) + ((1 - GAIN) * DELTA_X)) /
                                    NEXT.w),
                                static_cast<float>(
                                    ((GAIN * DELTA_Y) + (position.y * m_box.h)) / NEXT.h),
                                static_cast<float>(position.z * OLD_DEPTH / NEW_DEPTH),
                            };
                        }
                        velocity = {
                            static_cast<float>(velocity.x * m_box.w / NEXT.w),
                            static_cast<float>(velocity.y * m_box.h / NEXT.h),
                            static_cast<float>(velocity.z * OLD_DEPTH / NEW_DEPTH),
                        };
                        const auto REST_POS = *rest_position++;
                        const Vec3 OLD_OFFSET = sub(*start_position++, REST_POS);
                        const auto DESIRED = to_point(add(REST_POS, mul(OLD_OFFSET, INHERITED)));
                        if (pinned_row(j)) {
                            const float POS_X = m_pocket ? m_pocket->position(i) : DESIRED.x;
                            velocity =
                                (cloth::Point{POS_X, 0, 0} - position) / cloth::Solver::kTick;
                        } else {
                            velocity += (DESIRED - position) *
                                        static_cast<float>(SPRING * RESPONSE * STEP_SECONDS);
                            const double DRIVE = std::min(SPEED, 3.0) * movement.strength;
                            // Alternating pressure excites long folds instead of inflating the
                            // entire sheet forward.
                            const double PRESSURE =
                                *pleat * (16 + (8 * movement.flutter * GUST)) * (.3 + (.7 * DOWN));
                            velocity.z +=
                                static_cast<float>(RESPONSE * DRIVE * PRESSURE * STEP_SECONDS);
                        }
                        ++pleat;
                    }
                }
                m_solver.step(m_settings);
                // Preserve the solved pose and velocity together to retain upward folds.
                m_box = NEXT;
                m_time = NEXT_TIME;
                if (const auto PUBLISHED = publish(m_time,
                        std::as_const(m_solver).positions(),
                        std::as_const(m_solver).velocities(),
                        m_rigid_velocity,
                        m_publish_velocity);
                    PUBLISHED != TerminalReason::Running) {
                    return PUBLISHED;
                }
            }
            m_previous = target;
            return TerminalReason::Running;
        }

      private:
        [[nodiscard]] ClothPocket pocket_from(std::span<const cloth::Point> positions,
            std::span<const cloth::Point> velocities) const noexcept;

        const SheetGrid &m_start;
        SheetGrid m_rest;
        cloth::Solver m_solver;
        cloth::StepSettings m_settings{.speedCap = 20};
        std::array<double, GRID> m_pleats{};
        std::optional<ClothPocket> m_pocket;
        MovementTarget m_previous;
        Box m_box;
        double m_phase;
        double m_time = 0;
        double m_last_motion = 0;
        double m_previous_rod_velocity = 0;
        Vec3 m_rigid_velocity{};
        Vec3 m_publish_velocity{};
    };
}  // namespace hyprimate::cloth_detail
