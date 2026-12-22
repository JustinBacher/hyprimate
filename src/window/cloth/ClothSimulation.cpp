#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mdspan>
#include <new>
#include <numbers>
#include <optional>
#include <span>
#include <stop_token>

#include "perf/LiveProfiler.hpp"
#include "shared/Core.hpp"
#include "window/cloth/ClothPocket.hpp"
#include "window/cloth/ClothPrivate.hpp"
#include "window/cloth/ClothRecording.hpp"
#include "window/cloth/ClothSimulation.hpp"
#include "window/cloth/ClothSolver.hpp"
#include "window/cloth/ClothWorkers.hpp"
#include "window/shared/SheetFrame.hpp"

namespace hyprimate::cloth_detail {
    namespace {

        TerminalReason publish_movement(Run &run,
            double time,
            std::span<const cloth::Point> positions,
            std::span<const cloth::Point> velocities) {
            const unsigned head = run.output_head.load(std::memory_order_relaxed);
            if (head - run.output_tail.load(std::memory_order_acquire) == Run::OUTPUT_CAPACITY) {
                run.overflow.store(true, std::memory_order_release);
                return TerminalReason::QueueOverflow;
            }
            auto &snapshot = run.snapshots.at(run.output_write_index);
            snapshot.time = time;
            snapshot.rigid_velocity = run.snapshot_rigid_velocity;
            for (std::size_t i = 0; i < positions.size(); ++i) {
                const auto positionValue = positions[i];
                const auto velocityValue = velocities[i];
                // Header vertices follow the rod directly; only the free panel uses the partial
                // inertial rebase.
                const auto &frame_velocity =
                    i < GRID ? run.snapshot_rigid_velocity : run.publish_velocity;
                if (!std::isfinite(positionValue.x) || !std::isfinite(positionValue.y) ||
                    !std::isfinite(positionValue.z) || !std::isfinite(velocityValue.x) ||
                    !std::isfinite(velocityValue.y) || !std::isfinite(velocityValue.z)) {
                    return TerminalReason::RecordingFailure;
                }
                snapshot.values[i] = {
                    .position = {positionValue.x, positionValue.y, positionValue.z},
                    .velocity =
                        {
                            static_cast<float>(velocityValue.x + frame_velocity.x),
                            static_cast<float>(velocityValue.y + frame_velocity.y),
                            static_cast<float>(velocityValue.z + frame_velocity.z),
                        },
                };
            }
            run.output_write_index = (run.output_write_index + 1) % Run::OUTPUT_CAPACITY;
            run.output_head.store(head + 1, std::memory_order_release);
            run.recorded.fetch_add(1, std::memory_order_release);
            return TerminalReason::Running;
        }
    }  // namespace

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): Splitting risks publication
    // ordering.
    TerminalReason simulate_movement(Run &run, double phase) {
        std::optional<perf::CpuScope> setup_profile{
            std::in_place, perf::Key{perf::Domain::Window, "cloth", "move"}, perf::Phase::Worker};
        // Any stop_source request wakes epoch waiters: a direct request bypasses
        // Run::request_stop, so the worker's own stop_callback owns that wake.
        [[maybe_unused]] const std::stop_callback wakeOnStop{
            run.stop.get_token(), [] { wake_simulation_workers(); }};
        const auto stopped = [&] { return run.stop.stop_requested(); };
        if (stopped()) {
            return TerminalReason::Cancelled;
        }
        MovementStepper stepper(run.start, run.velocity, run.window, run.movement, phase);
        if (const auto first =
                publish_movement(run, -STEP_SECONDS, stepper.positions(), stepper.velocities());
            first != TerminalReason::Running) {
            return first;
        }
        if (const auto second = publish_movement(run, 0, stepper.positions(), stepper.velocities());
            second != TerminalReason::Running) {
            return second;
        }
        setup_profile.reset();
        while (!stopped()) {
            // Obtain the epoch before checking pause or the input queue: a publication after
            // this load changes the epoch, so the wait below returns at once rather than
            // sleeping through a wake that arrived just before it.
            const unsigned epoch = simulation_epoch();
            if (s_pause.load(std::memory_order_acquire) &&
                run.recorded.load(std::memory_order_relaxed) >=
                    s_pause_after.load(std::memory_order_relaxed)) {
                wait_for_simulation_epoch(epoch);
                continue;
            }
            const unsigned tail = run.input_tail.load(std::memory_order_relaxed);
            if (tail == run.input_head.load(std::memory_order_acquire)) {
                wait_for_simulation_epoch(epoch);
                continue;
            }
            const Run::Target target = run.targets.at(tail % Run::INPUT_CAPACITY);
            const perf::CpuScope profile{
                {perf::Domain::Window, "cloth", "move"}, perf::Phase::Worker};
            run.input_tail.store(tail + 1, std::memory_order_release);
            const auto result = stepper.advance_to(
                target,
                [&run](double time,
                    std::span<const cloth::Point> positions,
                    std::span<const cloth::Point> velocities,
                    Vec3 rigid_velocity,
                    Vec3 publish_velocity) {
                    run.snapshot_rigid_velocity = rigid_velocity;
                    run.publish_velocity = publish_velocity;
                    return publish_movement(run, time, positions, velocities);
                },
                stopped);
            if (result != TerminalReason::Running) {
                return result;
            }
        }
        return TerminalReason::Cancelled;
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): Splitting risks per-vertex
    // calls and neighbor update ordering.
    TerminalReason simulate(Run &run, const SimInput &input) {
        const perf::Key key{
            perf::Domain::Window, "cloth", run.kind == Transition::Close ? "close" : "open"};
        std::optional<perf::CpuScope> setup_profile{std::in_place, key, perf::Phase::Worker};
        const auto stopped = [&] { return run.stop.stop_requested(); };
        // See simulate_movement: the stop_callback owns the wake for any stop_source request.
        [[maybe_unused]] const std::stop_callback wakeOnStop{
            run.stop.get_token(), [] { wake_simulation_workers(); }};
        const auto waitPublication = [&] {
            while (!stopped()) {
                // Epoch before the pause predicate, as in simulate_movement.
                const unsigned epoch = simulation_epoch();
                if (!s_pause.load(std::memory_order_acquire) ||
                    run.recorded.load(std::memory_order_acquire) <
                        s_pause_after.load(std::memory_order_relaxed)) {
                    break;
                }
                wait_for_simulation_epoch(epoch);
            }
            return !stopped();
        };
        if (!waitPublication()) return TerminalReason::Cancelled;
        try {
            allocate_recording(run);
        } catch (const std::bad_alloc &) {
            return TerminalReason::RecordingAllocationFailure;
        }
        if (setup_profile->session() != 0)
            perf::resource_sample(key,
                sizeof(Run) + static_cast<std::uint64_t>(run.frames) * sizeof(Run::Frame) +
                    (run.solver_input ? sizeof(Run::SolverInput) : 0),
                0,
                setup_profile->session());
        if (stopped()) return TerminalReason::Cancelled;
        const SheetGrid &start = run.solver_input ? run.solver_input->start : run.start;
        const SheetGrid &velocity = run.solver_input ? run.solver_input->velocity : run.velocity;
        TransitionStepper stepper(run.kind,
            run.edge,
            start,
            velocity,
            run.gap,
            run.max_initial_speed,
            {input.flutter, input.phase_a, input.phase_b, input.freq_a},
            input.obstacles);
        setup_profile.reset();
        setup_profile.emplace(key, perf::Phase::Worker);
        if (!record(run, 0, stepper.positions(), stepper.velocities()))
            return TerminalReason::RecordingFailure;
        setup_profile.reset();
        for (int step = 1; step < run.frames; ++step) {
            if (!waitPublication()) return TerminalReason::Cancelled;
            const perf::CpuScope profile{key, perf::Phase::Worker};
            if (!stepper.step(step)) return TerminalReason::SolverFailure;
            if (!record(run, step, stepper.positions(), stepper.velocities()))
                return TerminalReason::RecordingFailure;
        }
        return TerminalReason::Completed;
    }
}  // namespace hyprimate::cloth_detail
