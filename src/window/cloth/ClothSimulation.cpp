#include "window/cloth/ClothSimulation.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mdspan>
#include <new>
#include <numbers>
#include <optional>
#include <span>
#include <thread>

#include "perf/LiveProfiler.hpp"
#include "shared/Core.hpp"
#include "window/cloth/ClothPocket.hpp"
#include "window/cloth/ClothPrivate.hpp"
#include "window/cloth/ClothRecording.hpp"
#include "window/cloth/ClothSolver.hpp"
#include "window/cloth/ClothWorkers.hpp"
#include "window/shared/SheetFrame.hpp"

namespace hyprimate::cloth_detail {
    namespace {
        constexpr double RADIUS = 0.002;
        // Air resists fabric across its face, damping the opening folds as the gathered header
        // spreads. Closes move their sheets in plane, so their gusts stay undamped.
        constexpr double OPEN_AIR_DRAG =
            4.0;  // per simulated second, on the velocity along the local normal

        cloth::Solver make_solver(const Run &run, const SheetGrid &rest) {
            std::array<cloth::Point, SHEET_GRID_VERTICES> positions, velocities;
            std::array<float, SHEET_GRID_VERTICES> inverse_masses;
            for (int j = 0; j < GRID; ++j) {
                const float INV_MASS = Run::pinned(j) ? 0 : cloth_inverse_mass(j);
                for (int i = 0; i < GRID; ++i) {
                    const auto VERTEX = index(i, j);
                    positions[VERTEX] = to_point(run.start[VERTEX]);
                    velocities[VERTEX] = to_point(run.velocity[VERTEX]);
                    inverse_masses[VERTEX] = INV_MASS;
                }
            }
            return cloth::Solver(rest, positions, velocities, inverse_masses);
        }

        ClothPocket make_pocket(const Run &run,
            std::span<const cloth::Point> positions = {},
            std::span<const cloth::Point> velocities = {}) noexcept {
            ClothPocket::Samples x, vx;
            for (std::size_t i = 0; i < x.size(); ++i) {
                x[i] = positions.empty() ? static_cast<float>(run.start[i].x) : positions[i].x;
                vx[i] = velocities.empty()
                            ? static_cast<float>(run.velocity[i].x * run.movement.springiness)
                            : velocities[i].x;
            }
            return ClothPocket{x, vx};
        }

        TerminalReason publish_movement(Run &run,
            double time,
            std::span<const cloth::Point> positions,
            std::span<const cloth::Point> velocities) {
            const unsigned HEAD = run.output_head.load(std::memory_order_relaxed);
            if (HEAD - run.output_tail.load(std::memory_order_acquire) == Run::OUTPUT_CAPACITY) {
                run.overflow.store(true, std::memory_order_release);
                return TerminalReason::QueueOverflow;
            }
            auto &snapshot = run.snapshots.at(HEAD % Run::OUTPUT_CAPACITY);
            snapshot.time = time;
            snapshot.rigid_velocity = run.snapshot_rigid_velocity;
            for (std::size_t i = 0; i < positions.size(); ++i) {
                const auto POSITION = positions[i];
                const auto VELOCITY = velocities[i];
                // Header vertices follow the rod directly; only the free panel uses the partial
                // inertial rebase.
                const auto &frame_velocity =
                    i < GRID ? run.snapshot_rigid_velocity : run.publish_velocity;
                if (!std::isfinite(POSITION.x) || !std::isfinite(POSITION.y) ||
                    !std::isfinite(POSITION.z) || !std::isfinite(VELOCITY.x) ||
                    !std::isfinite(VELOCITY.y) || !std::isfinite(VELOCITY.z)) {
                    return TerminalReason::RecordingFailure;
                }
                snapshot.values[i] = {
                    .position = {POSITION.x, POSITION.y, POSITION.z},
                    .velocity =
                        {
                            static_cast<float>(VELOCITY.x + frame_velocity.x),
                            static_cast<float>(VELOCITY.y + frame_velocity.y),
                            static_cast<float>(VELOCITY.z + frame_velocity.z),
                        },
                };
            }
            run.output_head.store(HEAD + 1, std::memory_order_release);
            run.recorded.fetch_add(1, std::memory_order_release);
            return TerminalReason::Running;
        }
    }  // namespace

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): Splitting risks publication
    // ordering.
    TerminalReason simulate_movement(Run &run, double phase) {
        std::optional<perf::CpuScope> setup_profile{std::in_place,
            perf::Key{perf::Domain::Window, "cloth", "move"},
            perf::Phase::Worker};
        const auto STOPPED = [&] { return run.stop.stop_requested(); };
        if (STOPPED()) {
            return TerminalReason::Cancelled;
        }
        MovementStepper stepper(run.start, run.velocity, run.window, run.movement, phase);
        if (const auto FIRST =
                publish_movement(run, -STEP_SECONDS, stepper.positions(), stepper.velocities());
            FIRST != TerminalReason::Running) {
            return FIRST;
        }
        if (const auto SECOND = publish_movement(run, 0, stepper.positions(), stepper.velocities());
            SECOND != TerminalReason::Running) {
            return SECOND;
        }
        setup_profile.reset();
        while (!STOPPED()) {
            if (s_pause.load(std::memory_order_acquire) &&
                run.recorded.load(std::memory_order_relaxed) >=
                    s_pause_after.load(std::memory_order_relaxed)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            const unsigned TAIL = run.input_tail.load(std::memory_order_relaxed);
            if (TAIL == run.input_head.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            const Run::Target TARGET = run.targets.at(TAIL % Run::INPUT_CAPACITY);
            const perf::CpuScope PROFILE{
                {perf::Domain::Window, "cloth", "move"}, perf::Phase::Worker};
            run.input_tail.store(TAIL + 1, std::memory_order_release);
            const auto RESULT = stepper.advance_to(
                TARGET,
                [&run](double time,
                    std::span<const cloth::Point> positions,
                    std::span<const cloth::Point> velocities,
                    Vec3 rigid_velocity,
                    Vec3 publish_velocity) {
                    run.snapshot_rigid_velocity = rigid_velocity;
                    run.publish_velocity = publish_velocity;
                    return publish_movement(run, time, positions, velocities);
                },
                STOPPED);
            if (RESULT != TerminalReason::Running) {
                return RESULT;
            }
        }
        return TerminalReason::Cancelled;
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): Splitting risks per-vertex
    // calls and neighbor update ordering.
    TerminalReason simulate(Run &run, const SimInput &input) {
        const perf::Key KEY{
            perf::Domain::Window, "cloth", run.kind == Transition::Close ? "close" : "open"};
        std::optional<perf::CpuScope> setup_profile{std::in_place, KEY, perf::Phase::Worker};
        const auto STOPPED = [&] { return run.stop.stop_requested(); };
        const auto WAIT_PUBLICATION = [&] {
            while (s_pause.load(std::memory_order_acquire) &&
                   run.recorded.load(std::memory_order_acquire) >=
                       s_pause_after.load(std::memory_order_relaxed) &&
                   !STOPPED()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return !STOPPED();
        };
        if (!WAIT_PUBLICATION()) {
            return TerminalReason::Cancelled;
        }
        try {
            allocate_recording(run);
        } catch (const std::bad_alloc &) {
            return TerminalReason::RecordingAllocationFailure;
        }
        if (setup_profile->session() != 0) {
            perf::resource_sample(KEY,
                sizeof(Run) + static_cast<std::uint64_t>(run.frames) * sizeof(Run::Frame),
                0,
                setup_profile->session());
        }
        if (STOPPED()) {
            return TerminalReason::Cancelled;
        }
        std::array<cloth::Obstacle, MAX_OBSTACLES> boxes;
        for (std::size_t i = 0; i < input.obstacles.size(); ++i) {
            const auto &obstacle = input.obstacles[i];
            boxes[i] = {
                to_point(
                    {obstacle.x + (obstacle.w / 2), obstacle.y + (obstacle.h / 2), -.485F}),
                to_point({obstacle.w / 2, obstacle.h / 2, .515F})};
        }
        cloth::StepSettings settings{
            .gravity = static_cast<float>(-GRAVITY),
            .damping = 1.5F,
            .speedCap = static_cast<float>(std::max(500.0,
                (1.5 * run.max_initial_speed) +
                    (8 * std::hypot(run.travel.x, run.travel.y) / run.length))),
            .boxes = std::span(boxes).first(input.obstacles.size()),
            // The initially flat sheet must not start embedded by its radius.
            .backing = {{0, 0, 1}, 1.F + static_cast<float>(-1 - (2 * RADIUS))},
            .radius = static_cast<float>(RADIUS),
            .friction = std::sqrt(0.3F * 0.2F),
        };
        const SheetGrid REST = rest_grid();
        auto solver = make_solver(run, REST);
        const auto positions = solver.positions();
        const auto velocities = solver.velocities();
        std::array<double, GRID> gust_columns{};
        if (input.flutter > 0) {
            int column = 0;
            for (auto &gust : gust_columns) {
                gust =
                    std::sin((8 * std::numbers::pi * column++ / SHEET_CELLS) + input.phase_a);
            }
        }
        if (STOPPED()) {
            return TerminalReason::Cancelled;
        }
        setup_profile.reset();
        if (run.kind == Transition::Open) {
            // A level, gathered sleeve compresses the first material rows. Relax that sewn
            // pocket on the worker before publishing frame zero, instead of displaying its
            // initial constraint correction.
            settings.damping = 8;
            for (int step = 0; step < 24; ++step) {
                const perf::CpuScope PROFILE{
                    {perf::Domain::Window, "cloth", "open"}, perf::Phase::Worker};
                if (!WAIT_PUBLICATION()) {
                    return TerminalReason::Cancelled;
                }
                solver.step(settings);
            }
            std::ranges::fill(velocities, cloth::Point{});
            settings.damping = 1.5F;
        }
        setup_profile.emplace(KEY, perf::Phase::Worker);
        std::optional<ClothPocket> pocket;
        if (run.kind == Transition::Close && run.movement.springiness > 0) {
            pocket.emplace(make_pocket(run));
        }
        if (!record(run, 0, positions, velocities)) {
            return TerminalReason::RecordingFailure;
        }
        const auto OPEN_AIR_DRAG_FACTOR =
            static_cast<float>(1 - std::exp(-OPEN_AIR_DRAG * STEP_SECONDS));
        setup_profile.reset();
        for (int step = 1; step < run.frames; ++step) {
            if (!WAIT_PUBLICATION()) {
                return TerminalReason::Cancelled;
            }
            const perf::CpuScope PROFILE{{perf::Domain::Window,
                                             "cloth",
                                             run.kind == Transition::Close ? "close" : "open"},
                perf::Phase::Worker};
            const double TIME = (step - 1) * STEP_SECONDS;
            if (pocket) {
                const double PROGRESS =
                    std::clamp((TIME + STEP_SECONDS) / run.length, 0.0, 1.0);
                const double ROD_VELOCITY = run.travel.x * 30 * PROGRESS * PROGRESS *
                                            (1 - PROGRESS) * (1 - PROGRESS) / run.length;
                if (!pocket->update(0, ROD_VELOCITY, 0, run.movement.springiness)) {
                    return TerminalReason::SolverFailure;
                }
            }
            if (run.kind == Transition::Open) {
                settings.damping =
                    static_cast<float>(1.5 + (8 * smoothstep(0.65, 0.95, TIME / run.length)));
            }
            const double HEADER_SPREAD =
                run.kind == Transition::Open
                    ? smoothstep(0, .72, (TIME + STEP_SECONDS) / run.length)
                    : 0;
            const std::mdspan<const cloth::Point, std::extents<std::size_t, GRID, GRID>>
                GRID_POS{positions.data()};
            const auto *step_start = run.start.begin();
            const auto *step_rest = REST.begin();
            for (int j = 0; j < GRID; ++j) {
                const double ROW_GUST =
                    input.flutter > 0
                        ? std::sin((input.freq_a * TIME) +
                                   (.8 * static_cast<double>(j) / SHEET_CELLS) + input.phase_b)
                        : 0;
                const auto *gust = gust_columns.begin();
                for (int i = 0; i < GRID; ++i) {
                    const auto VERTEX = index(i, j);
                    auto &velocity = velocities[VERTEX];
                    const Vec3 &start = *step_start++;
                    const Vec3 &rest = *step_rest++;
                    if (Run::pinned(j)) {
                        Vec3 target = start;
                        if (run.kind == Transition::Open) {
                            target = lerp(target, rest, HEADER_SPREAD);
                        }
                        if (run.kind == Transition::Close) {
                            const double CLOSE_PROGRESS =
                                std::clamp((TIME + STEP_SECONDS) / run.length, 0.0, 1.0);
                            const double DISTANCE =
                                CLOSE_PROGRESS * CLOSE_PROGRESS * CLOSE_PROGRESS *
                                (10 + (CLOSE_PROGRESS * (-15 + (6 * CLOSE_PROGRESS))));
                            const double INHERITED_TIME = (TIME + STEP_SECONDS) *
                                                          (1 - CLOSE_PROGRESS) *
                                                          (1 - CLOSE_PROGRESS);
                            target.x = (pocket ? pocket->position(i) : target.x) +
                                       (run.travel.x * DISTANCE);
                            target.y += (run.travel.y * DISTANCE) +
                                        (run.velocity.front().y * INHERITED_TIME);
                            target.z = 0;
                        }
                        velocity =
                            (to_point(target) - positions[VERTEX]) / cloth::Solver::kTick;
                    } else if (run.kind == Transition::Open || input.flutter > 0) {
                        const auto VERTEX_AT = [&](int column, int row) {
                            return GRID_POS[row, column];
                        };
                        const auto TANGENT_X = VERTEX_AT(std::min(i + 1, SHEET_CELLS), j) -
                                               VERTEX_AT(std::max(i - 1, 0), j);
                        const auto TANGENT_Y = VERTEX_AT(i, std::min(j + 1, SHEET_CELLS)) -
                                               VERTEX_AT(i, std::max(j - 1, 0));
                        const auto CROSS = cloth::cross(TANGENT_X, TANGENT_Y);
                        const float LENGTH_SQUARED = cloth::lengthSquared(CROSS);
                        const auto NORMAL = LENGTH_SQUARED > 0
                                                ? CROSS / std::sqrt(LENGTH_SQUARED)
                                                : cloth::Point{0, 0, 1};
                        if (run.kind == Transition::Open) {
                            velocity -=
                                NORMAL * (cloth::dot(velocity, NORMAL) * OPEN_AIR_DRAG_FACTOR);
                        }
                        if (input.flutter > 0) {
                            const double WAVE = *gust * ROW_GUST;
                            velocity += NORMAL *
                                        static_cast<float>(
                                            5 * input.flutter * WAVE * STEP_SECONDS * NORMAL.z *
                                            (cloth_inverse_mass(j) / CLOTH_INV_MASS));
                        }
                    }
                    ++gust;
                }
            }
            solver.step(settings);
            if (!record(run, step, positions, velocities)) {
                return TerminalReason::RecordingFailure;
            }
        }
        return TerminalReason::Completed;
    }
}  // namespace hyprimate::cloth_detail
