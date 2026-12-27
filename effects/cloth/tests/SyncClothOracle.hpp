#pragma once

// Synchronous, thread-free Cloth test oracle built directly on cloth-oracle
// (TransitionStepper, MovementStepper, and SheetFrame). Used by Cloth unit
// tests and GLES package replay tests without requiring a native worker pool.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "shared/Core.hpp"
#include "window/cloth/ClothCommon.hpp"
#include "window/cloth/ClothMovementStep.hpp"
#include "window/cloth/ClothTransitionStep.hpp"
#include "window/shared/SheetFrame.hpp"

namespace hyprimate {
    struct ClothCloseGeometry {
        Edge edge = Edge::Bottom;
        Box screen{};
    };

    class SyncClothOracle {
      public:
        SyncClothOracle() = default;
        SyncClothOracle(const SyncClothOracle &other)
            : m_phase(other.m_phase),
              m_params(other.m_params),
              m_t(other.m_t),
              m_rate(other.m_rate),
              m_initial_opacity(other.m_initial_opacity),
              m_fallback_time(other.m_fallback_time),
              m_seed(other.m_seed),
              m_transition(other.m_transition),
              m_fallback(other.m_fallback),
              m_movement(other.m_movement) {
            if (m_movement) {
                m_movement->producer = false;
            }
        }
        SyncClothOracle &operator=(const SyncClothOracle &other) {
            if (this != &other) {
                SyncClothOracle copy(other);
                *this = std::move(copy);
            }
            return *this;
        }
        SyncClothOracle(SyncClothOracle &&) noexcept = default;
        SyncClothOracle &operator=(SyncClothOracle &&) noexcept = default;
        ~SyncClothOracle() = default;

        static bool can_begin(Transition kind,
            const ClothParams &params,
            const Box &window,
            std::optional<ClothCloseGeometry> geometry = std::nullopt) noexcept {
            auto checked = params;
            return valid_transition(kind, checked, window, geometry);
        }

        static bool can_begin_movement(
            const ClothMovementParams &params, const Box &capture) noexcept {
            auto checked = params;
            return valid_movement(checked, capture);
        }

        static bool can_update_movement(const Box &capture, double elapsed_seconds) noexcept {
            return cloth_detail::valid_box(capture) && std::isfinite(elapsed_seconds) &&
                   elapsed_seconds >= 0 && elapsed_seconds <= STALL_SECONDS;
        }

        void begin(Transition kind,
            const ClothParams &params,
            std::uint64_t seed,
            const Box &window,
            std::span<const Box> obstacles,
            std::optional<ClothCloseGeometry> geometry = std::nullopt) noexcept try {
            ClothParams cloth_params = params;
            if (!valid_transition(kind, cloth_params, window, geometry)) {
                reset();
                return;
            }
            auto run = std::make_shared<TransitionRun>();
            run->kind = kind;
            const Box screen = geometry ? geometry->screen : window;
            const Edge edge = geometry ? geometry->edge : Edge::Bottom;
            const double old_opacity = opacity();

            SheetGrid solver_start{};
            SheetGrid solver_velocity{};
            if (kind == Transition::Close && active() && m_phase != Phase::Closing) {
                sample_vertices(run->start, run->velocity);
                run->inherited = true;
                solver_start = run->start;
                solver_velocity = run->velocity;
                const auto quantize = [](double value) {
                    return std::abs(value) <= std::numeric_limits<float>::max()
                               ? static_cast<double>(static_cast<float>(value))
                               : value;
                };
                for (std::size_t i = 0; i < run->start.size(); ++i) {
                    solver_start[i] = {quantize(solver_start[i].x),
                        quantize(solver_start[i].y),
                        quantize(solver_start[i].z)};
                    solver_velocity[i] = {quantize(solver_velocity[i].x),
                        quantize(solver_velocity[i].y),
                        quantize(solver_velocity[i].z)};
                }
            } else {
                run->start = cloth_detail::rest_grid();
                solver_start = run->start;
            }

            const double gap = cloth_detail::edge_gap(window, screen, edge);
            if (kind == Transition::Open) {
                cloth_detail::open_start(edge, gap, run->start, run->velocity);
                solver_start = run->start;
                solver_velocity = run->velocity;
            }
            run->frames = cloth_detail::transition_frames(kind);
            run->length = (run->frames - 1) * cloth_detail::STEP_SECONDS;
            const double rate = run->length / cloth_params.duration;

            double max_initial_speed = 0;
            if (kind == Transition::Open) {
                for (const auto &v : run->velocity) {
                    max_initial_speed =
                        std::max(max_initial_speed, std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z));
                }
            } else {
                max_initial_speed = cloth_detail::scale_inherited_velocity(run->velocity, rate);
                if (run->inherited) {
                    max_initial_speed =
                        cloth_detail::scale_inherited_velocity(solver_velocity, rate);
                }
            }

            const auto drive = cloth_detail::transition_drive(cloth_params, seed);
            std::vector<Box> filtered_obstacles;
            cloth_detail::collect_obstacles(filtered_obstacles, obstacles, window, edge);

            cloth_detail::TransitionStepper stepper(kind,
                edge,
                solver_start,
                solver_velocity,
                gap,
                max_initial_speed,
                drive,
                filtered_obstacles);

            run->samples.resize(static_cast<std::size_t>(run->frames));
            run->outside_frame = run->frames;
            auto record_frame = [&](int frame_index) {
                if (!stepper.record(run->samples[static_cast<std::size_t>(frame_index)])) {
                    return false;
                }
                if (kind == Transition::Close && run->outside_frame == run->frames &&
                    stepper.outside(window, screen, edge)) {
                    run->outside_frame = frame_index;
                }
                return true;
            };
            if (!record_frame(0)) {
                reset();
                return;
            }
            for (int step = 1; step < run->frames; ++step) {
                if (!stepper.step(step) || !record_frame(step)) {
                    reset();
                    return;
                }
            }

            m_transition = std::move(run);
            m_movement.reset();
            m_movement_runner.reset();
            m_fallback.reset();
            m_seed = seed;
            m_params = cloth_params;
            m_rate = rate;
            m_t = 0;
            m_fallback_time = 0;
            m_initial_opacity = kind == Transition::Close ? old_opacity : 1.0;
            m_phase = kind == Transition::Open ? Phase::Opening : Phase::Closing;
        } catch (...) {
            reset();
        }

        void begin_movement(
            const ClothMovementParams &params, std::uint64_t seed, const Box &capture) noexcept
            try {
            auto movement = params;
            if (!valid_movement(movement, capture)) {
                reset();
                return;
            }
            const double alpha = opacity();
            auto runner = std::make_shared<MovementRunner>();
            sample_vertices(runner->start, runner->velocity);

            MovementPlayback playback;
            playback.target = playback.previous = capture;
            playback.params = movement;
            cloth_detail::seed_movement_pair(
                playback.snapshots, playback.newest, runner->start, runner->velocity);

            const double phase = cloth_detail::movement_phase(seed, movement.variation);
            runner->stepper.emplace(runner->start, runner->velocity, capture, movement, phase);
            if (!publish_snapshot(*runner,
                    -cloth_detail::STEP_SECONDS,
                    runner->stepper->positions(),
                    runner->stepper->velocities(),
                    {},
                    {}) ||
                !publish_snapshot(*runner,
                    0.0,
                    runner->stepper->positions(),
                    runner->stepper->velocities(),
                    {},
                    {})) {
                reset();
                return;
            }

            m_transition.reset();
            m_fallback.reset();
            m_movement_runner = std::move(runner);
            m_movement = std::move(playback);
            m_seed = seed;
            m_params = {
                .duration = 1,
                .flutter = movement.flutter,
                .shading = movement.shading,
                .variation = movement.variation,
                .shine = movement.shine,
            };
            m_initial_opacity = alpha;
            m_t = 0;
            m_rate = 1;
            m_fallback_time = 0;
            m_phase = Phase::Movement;
        } catch (...) {
            reset();
        }

        void set_movement_params(const ClothMovementParams &params) noexcept {
            auto movement = params;
            if (!moving() || !m_movement || !m_movement->producer ||
                !cloth_detail::sanitize_movement(movement)) {
                return;
            }
            m_movement->params = movement;
            m_params.shading = movement.shading;
            m_params.shine = movement.shine;
        }

        void update_movement(const Box &capture, double elapsed_seconds) noexcept {
            if (!moving() || !m_movement || !m_movement->producer) {
                return;
            }
            if (!can_update_movement(capture, elapsed_seconds)) {
                reset();
                return;
            }
            const Box old = m_movement->target;
            if (capture.x != old.x || capture.y != old.y || capture.w != old.w ||
                capture.h != old.h) {
                if (m_fallback && m_movement->settling) {
                    const auto params_value = m_movement->params;
                    const std::uint64_t seed = m_seed;
                    begin_movement(params_value, seed, old);
                }
                if (!m_movement) {
                    return;
                }
                m_movement->last_motion = m_t;
                m_movement->target = capture;
            }
        }

        bool advance(double elapsed_seconds) noexcept {
            if (!active()) {
                return false;
            }
            if (!std::isfinite(elapsed_seconds) || elapsed_seconds < 0 || elapsed_seconds > 0.25) {
                if (m_phase != Phase::Closing) {
                    reset();
                } else {
                    m_phase = Phase::Closed;
                    m_transition.reset();
                }
                return false;
            }
            if (moving() && m_movement && elapsed_seconds > 0) {
                const Box old = m_movement->previous;
                const Box now = m_movement->target;
                m_movement->rigid_velocity =
                    cloth_detail::movement_rigid_velocity(old, now, elapsed_seconds);
                m_movement->previous = now;
            }
            if (m_fallback) {
                m_fallback_time += elapsed_seconds;
                if (m_fallback_time >= cloth_detail::FALLBACK_LENGTH) {
                    if (m_phase != Phase::Closing) {
                        reset();
                    } else {
                        m_phase = Phase::Closed;
                        m_transition.reset();
                        m_fallback.reset();
                    }
                }
                return active();
            }
            if (moving() && m_movement) {
                auto &playback = *m_movement;
                if (!playback.producer || !m_movement_runner) {
                    start_fallback();
                    return active();
                }
                if (elapsed_seconds > 0) {
                    m_t += elapsed_seconds;
                    const cloth_detail::MovementTarget target{
                        .time = m_t, .box = playback.target, .movement = playback.params};
                    const auto result = m_movement_runner->stepper->advance_to(
                        target,
                        [&](double time,
                            std::span<const cloth::Point> positions,
                            std::span<const cloth::Point> velocities,
                            Vec3 rigid_velocity,
                            Vec3 publish_velocity) {
                            return publish_snapshot(*m_movement_runner,
                                       time,
                                       positions,
                                       velocities,
                                       rigid_velocity,
                                       publish_velocity)
                                       ? cloth_detail::TerminalReason::Running
                                       : cloth_detail::TerminalReason::RecordingFailure;
                        },
                        [] { return false; });
                    if (result != cloth_detail::TerminalReason::Running) {
                        m_movement_runner->finished = true;
                    }
                }
                const double wanted = cloth_detail::wanted_movement_time(m_t);
                auto &queue = m_movement_runner->queue;
                cloth_detail::consume_movement_pair(
                    playback.snapshots,
                    playback.newest,
                    playback.time,
                    playback.b().time,
                    wanted,
                    static_cast<unsigned>(queue.size()),
                    [&](unsigned relative) { return queue[relative].time; },
                    [&](unsigned relative) -> const Snapshot & { return queue[relative]; },
                    [&](unsigned consumed) {
                        queue.erase(
                            queue.begin(), queue.begin() + static_cast<std::ptrdiff_t>(consumed));
                    });
                playback.settling = cloth_detail::movement_settled(m_t, playback.last_motion);
                if (m_movement_runner->finished || playback.settling) {
                    start_fallback();
                }
                return active();
            }

            m_t = std::min(m_t + (elapsed_seconds * m_rate), m_transition->length);
            if (m_t >= m_transition->length - 1e-10) {
                if (m_phase == Phase::Opening) {
                    reset();
                } else {
                    m_phase = Phase::Closed;
                    m_transition.reset();
                }
            }
            return active();
        }

        void reset() noexcept {
            m_phase = Phase::Idle;
            m_t = 0;
            m_seed = 0;
            m_transition.reset();
            m_movement_runner.reset();
            m_fallback.reset();
            m_movement.reset();
        }

        [[nodiscard]] bool active() const noexcept {
            if (moving()) {
                return m_movement.has_value();
            }
            return (m_phase == Phase::Opening || m_phase == Phase::Closing) &&
                   (m_transition || m_fallback);
        }
        [[nodiscard]] bool moving() const noexcept {
            return m_phase == Phase::Movement;
        }
        [[nodiscard]] bool closed() const noexcept {
            return m_phase == Phase::Closed;
        }
        [[nodiscard]] bool shaded() const noexcept {
            return m_params.shading > 0;
        }

        [[nodiscard]] double opacity() const noexcept {
            if (m_phase == Phase::Idle) return 1.0;
            if (m_phase == Phase::Closed) return 0.0;
            if (m_fallback) {
                if (m_phase != Phase::Closing) {
                    return cloth_detail::movement_fallback_opacity(
                        m_fallback->alpha, m_fallback_time);
                }
                const double progress = cloth_detail::fallback_progress(m_fallback_time);
                const double ramp = progress * progress * (3.0 - (2.0 * progress));
                return m_fallback->alpha * (1.0 - ramp);
            }
            if (m_phase == Phase::Opening) {
                return cloth_detail::transition_opacity(
                    Transition::Open, m_t, m_transition->length, 1.0, 0);
            }
            if (m_phase == Phase::Movement) {
                return cloth_detail::movement_opacity(m_initial_opacity, m_t);
            }
            return cloth_detail::transition_opacity(Transition::Close,
                m_t,
                m_transition->length,
                m_initial_opacity,
                m_transition->outside_frame);
        }

        void sample_vertices(SheetGrid &positions, SheetGrid &velocities) const noexcept {
            if (!active()) {
                cloth_detail::sample_rest_grid(positions, velocities);
                return;
            }
            if (m_fallback) {
                if (m_phase != Phase::Closing) {
                    const bool apply_rigid = m_phase == Phase::Movement && m_movement;
                    cloth_detail::sample_movement_fallback(positions,
                        velocities,
                        m_fallback->positions,
                        m_fallback->velocities,
                        m_fallback_time,
                        apply_rigid ? m_movement->rigid_velocity : Vec3{},
                        apply_rigid);
                    return;
                }
                const double progress = cloth_detail::fallback_progress(m_fallback_time);
                const double progress_squared = progress * progress;
                for (std::size_t i = 0; i < positions.size(); ++i) {
                    positions[i] = cloth_detail::add(m_fallback->positions[i],
                        cloth_detail::mul(m_fallback->velocities[i],
                            cloth_detail::FALLBACK_LENGTH * (progress - (0.5 * progress_squared))));
                    velocities[i] = cloth_detail::mul(m_fallback->velocities[i], 1.0 - progress);
                }
                return;
            }
            if (m_phase == Phase::Movement && m_movement) {
                cloth_detail::sample_movement_snapshots(positions,
                    velocities,
                    m_movement->a(),
                    m_movement->b(),
                    m_movement->time,
                    m_movement->rigid_velocity);
                return;
            }
            if (m_transition->inherited && m_t <= 0.0) {
                positions = m_transition->start;
                velocities = m_transition->velocity;
            } else {
                cloth_detail::sample_transition(m_transition->samples, m_t, positions, velocities);
            }
            if (m_phase == Phase::Opening) {
                cloth_detail::settle_open(positions, velocities, m_t, m_transition->length);
            }
            for (auto &speed : velocities) {
                speed = cloth_detail::mul(speed, m_rate);
            }
        }

        void frame(Vec2 size, SheetFrame &out) const noexcept {
            if (!active()) {
                flat_sheet(out);
                return;
            }
            SheetGrid world{};
            SheetGrid velocity{};
            sample_vertices(world, velocity);
            const double width = std::isfinite(size.x) && size.x > 0 ? size.x : 1.0;
            const double height = std::isfinite(size.y) && size.y > 0 ? size.y : 1.0;
            const double length_scale = std::sqrt(width * height);
            for (auto &position : world) {
                position = {static_cast<float>(position.x),
                    static_cast<float>(position.y),
                    static_cast<float>(position.z)};
                position = {
                    .x = position.x * width,
                    .y = (-position.y * height) - (height / 2.0),
                    .z = position.z * length_scale,
                };
            }
            project_sheet(world, {.x = width, .y = height}, m_params.shading, out, m_params.shine);
        }

        [[nodiscard]] bool wait_for_recording(double timeout_seconds = 10.0) const noexcept {
            return m_transition != nullptr && std::isfinite(timeout_seconds) &&
                   timeout_seconds >= 0.0;
        }

        [[nodiscard]] bool wait_for_snapshots(
            int count, double timeout_seconds = 10.0) const noexcept {
            if (!std::isfinite(timeout_seconds) || timeout_seconds < 0.0 || count < 0) {
                return false;
            }
            if (m_movement_runner) {
                return m_movement_runner->recorded >= count;
            }
            if (m_transition) {
                return count <= m_transition->frames;
            }
            return false;
        }

      private:
        enum class Phase : std::uint8_t { Idle, Opening, Closing, Movement, Closed };

        struct Snapshot {
            double time = 0;
            Vec3 rigid_velocity{};
            std::array<cloth_detail::TransitionSample, SHEET_GRID_VERTICES> values{};
        };

        struct TransitionRun {
            Transition kind = Transition::Open;
            double length = 0;
            int frames = 0;
            int outside_frame = 0;
            SheetGrid start{}, velocity{};
            bool inherited = false;
            std::vector<cloth_detail::TransitionFrame> samples;
        };

        struct MovementPlayback {
            Box target{}, previous{};
            ClothMovementParams params{};
            std::array<Snapshot, 2> snapshots{};
            unsigned newest = 1;
            double time = 0;
            Vec3 rigid_velocity{};
            double last_motion = 0;
            bool settling = false;
            bool producer = true;

            [[nodiscard]] const Snapshot &a() const noexcept {
                return snapshots[1 - newest];
            }
            [[nodiscard]] const Snapshot &b() const noexcept {
                return snapshots[newest];
            }
        };

        struct MovementRunner {
            SheetGrid start{}, velocity{};
            std::optional<cloth_detail::MovementStepper> stepper;
            std::deque<Snapshot> queue;
            int recorded = 0;
            bool finished = false;
        };

        struct Fallback {
            SheetGrid positions{}, velocities{};
            double alpha = 1.0;
        };

        static bool valid_close_geometry(
            const std::optional<ClothCloseGeometry> &geometry) noexcept {
            return !geometry ||
                   (cloth_detail::valid_box(geometry->screen) &&
                       (geometry->edge == Edge::Top || geometry->edge == Edge::Bottom ||
                           geometry->edge == Edge::Left || geometry->edge == Edge::Right));
        }

        static bool sanitize(ClothParams &params) noexcept {
            if (!std::isfinite(params.duration) || params.duration <= 0 ||
                !std::isfinite(params.flutter) || !std::isfinite(params.shading) ||
                !std::isfinite(params.variation) || !std::isfinite(params.shine)) {
                return false;
            }
            params.flutter = std::clamp(params.flutter, 0.0, 1.0);
            params.shading = std::clamp(params.shading, 0.0, 1.0);
            params.shine = std::clamp(params.shine, 0.0, 1.0);
            params.variation = std::clamp(params.variation, 0.0, 1.0);
            return true;
        }

        static bool finite_playback_rate(const ClothParams &params) noexcept {
            for (const Transition kind : {Transition::Open, Transition::Close}) {
                const double length =
                    (cloth_detail::transition_frames(kind) - 1) * cloth_detail::STEP_SECONDS;
                const double rate = length / params.duration;
                if (!std::isfinite(rate) || rate <= 0.0) {
                    return false;
                }
            }
            return true;
        }

        static bool valid_transition(Transition kind,
            ClothParams &params,
            const Box &window,
            const std::optional<ClothCloseGeometry> &geometry) noexcept {
            return (kind == Transition::Open || kind == Transition::Close) &&
                   cloth_detail::valid_box(window) && sanitize(params) &&
                   finite_playback_rate(params) && valid_close_geometry(geometry);
        }

        static bool valid_movement(ClothMovementParams &params, const Box &capture) noexcept {
            return cloth_detail::valid_box(capture) && cloth_detail::sanitize_movement(params) &&
                   params.strength > 0.0;
        }

        static bool publish_snapshot(MovementRunner &runner,
            double time,
            std::span<const cloth::Point> positions,
            std::span<const cloth::Point> velocities,
            Vec3 rigid_velocity,
            Vec3 publish_velocity) {
            Snapshot snapshot;
            snapshot.time = time;
            snapshot.rigid_velocity = rigid_velocity;
            for (std::size_t i = 0; i < positions.size(); ++i) {
                const auto p = positions[i];
                const auto v = velocities[i];
                const Vec3 &frame_vel = i < static_cast<std::size_t>(cloth_detail::GRID)
                                            ? rigid_velocity
                                            : publish_velocity;
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
                    !std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
                    return false;
                }
                snapshot.values[i] = {
                    .position = {p.x, p.y, p.z},
                    .velocity = {static_cast<float>(v.x + frame_vel.x),
                        static_cast<float>(v.y + frame_vel.y),
                        static_cast<float>(v.z + frame_vel.z)},
                };
            }
            runner.queue.push_back(snapshot);
            ++runner.recorded;
            return true;
        }

        void start_fallback() noexcept {
            try {
                auto fallback = std::make_shared<Fallback>();
                sample_vertices(fallback->positions, fallback->velocities);
                if (m_phase == Phase::Movement && m_movement) {
                    cloth_detail::subtract_movement_rigid_velocity(
                        fallback->velocities, m_movement->rigid_velocity);
                }
                fallback->alpha = opacity();
                m_fallback = std::move(fallback);
                m_fallback_time = 0;
                m_transition.reset();
                m_movement_runner.reset();
            } catch (...) {
                reset();
            }
        }

        Phase m_phase = Phase::Idle;
        ClothParams m_params{};
        double m_t = 0;
        double m_rate = 1;
        double m_initial_opacity = 1;
        double m_fallback_time = 0;
        std::uint64_t m_seed = 0;
        std::shared_ptr<const TransitionRun> m_transition;
        std::shared_ptr<MovementRunner> m_movement_runner;
        std::shared_ptr<const Fallback> m_fallback;
        std::optional<MovementPlayback> m_movement;
    };
}  // namespace hyprimate
