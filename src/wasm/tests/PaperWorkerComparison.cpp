// Standalone numerical witness for the staged paper worker module.
// CMake integration: link `shader-wasm` and `hyprimate-core` (native
// PaperInteraction oracle), with `src` and `examples/shaders` include paths;
// pass staged `simulation.wasm` as the test executable's sole argument.
// This proves only the fixed-sized mapping mesh (625 xyz vertices), not paper
// lighting, material/shadow parity, or nested frames.
#include "wasm/WasmRuntime.hpp"
#include "window/paper/PaperBounds.hpp"
#include "window/paper/PaperInteraction.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <vector>

namespace {
using namespace hyprimate;
using namespace hyprimate::wasm;

constexpr std::size_t Side = 25;
constexpr std::size_t PointCount = Side * Side;
constexpr std::size_t VertexBytes = PointCount * 3 * sizeof(float);
constexpr double AdvanceSeconds = 1.0 / 60.0;
constexpr double PositionTolerance = 2.0e-5;
constexpr double BoundsTolerance = 2.0e-4;
constexpr std::array<std::uint32_t, 1> OutputCapacities{static_cast<std::uint32_t>(VertexBytes)};
constexpr std::array<std::string_view, 1> Exports{"simulate"};

int failures = 0;
void require(bool condition, const char *message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

std::vector<std::byte> read_module(const char *path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    std::vector<char> chars((std::istreambuf_iterator<char>(file)), {});
    std::vector<std::byte> bytes(chars.size());
    if (!chars.empty()) std::memcpy(bytes.data(), chars.data(), chars.size());
    return bytes;
}

Box box(const double (&values)[4]) { return {values[0], values[1], values[2], values[3]}; }
void set_box(double (&values)[4], Box value) {
    values[0] = value.x; values[1] = value.y; values[2] = value.w; values[3] = value.h;
}

struct TraceSample {
    std::uint64_t serial;
    Box from_body;
    Box body;
    bool has_motion;
};

// Canonicalized trace.json input; the measured sample interval is kept
// independent of the fixed integration quantum, just as the package ABI does.
HyprimateWindowWorkerJobV1 make_job(const TraceSample &sample, Box capture, bool begin) {
    HyprimateWindowWorkerJobV1 job{};
    job.op = begin ? HYPRIMATE_WINDOW_WORKER_BEGIN : HYPRIMATE_WINDOW_WORKER_ADVANCE;
    job.serial = sample.serial;
    job.advance_s = begin ? 0.0 : AdvanceSeconds;
    auto &observation = job.observation;
    observation.tick = sample.serial;
    observation.event = HYPRIMATE_MOVE;
    observation.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
    observation.phase = HYPRIMATE_WINDOW_PROJECT;
    observation.scale = 1.0;
    set_box(observation.body, sample.body);
    set_box(observation.capture, capture);
    set_box(observation.goal_body, sample.body);
    set_box(observation.rest_capture, capture);
    set_box(observation.screen, {0, 0, 1920, 1080});
    set_box(observation.work_area, {0, 0, 1920, 1080});
    if (sample.has_motion) {
        observation.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE | HYPRIMATE_WINDOW_TRANSLATED;
        observation.sample_s = AdvanceSeconds;
        set_box(observation.motion_from_body, sample.from_body);
        set_box(observation.motion_from_capture, capture);
        set_box(observation.motion_body, sample.body);
        set_box(observation.motion_capture, capture);
    }
    return job;
}

animation::Step native_step(const HyprimateWindowObservationV1 &observation, double elapsed) {
    animation::Step step{};
    step.elapsed = elapsed;
    step.stalled = (observation.flags & HYPRIMATE_WINDOW_STALLED) != 0;
    step.body = box(observation.body);
    step.capture = box(observation.capture);
    if (observation.motion_flags & HYPRIMATE_WINDOW_MOTION_SAMPLE) {
        animation::Motion motion{};
        motion.from_body = box(observation.motion_from_body);
        motion.from_capture = box(observation.motion_from_capture);
        motion.body = box(observation.motion_body);
        motion.capture = box(observation.motion_capture);
        motion.translated = (observation.motion_flags & HYPRIMATE_WINDOW_TRANSLATED) != 0;
        motion.resized = (observation.motion_flags & HYPRIMATE_WINDOW_RESIZED) != 0;
        motion.capture_changed = (observation.motion_flags & HYPRIMATE_WINDOW_CAPTURE_CHANGED) != 0;
        motion.sample_seconds = observation.sample_s;
        step.motion = motion;
    }
    return step;
}

struct Projection {
    std::array<float, PointCount * 3> vertices{};
    Box bounds{};
};
Projection project_native(const PaperSurface &surface, Box capture) {
    Projection projection{};
    const double unit = std::sqrt(capture.w) * std::sqrt(capture.h);
    for (std::size_t i = 0; i < PointCount; ++i) {
        const auto position = surface.points[i].position;
        const double perspective = 3.0 / std::max(0.25, 3.0 - position.z);
        projection.vertices[i * 3] = static_cast<float>(capture.w * 0.5 + position.x * unit * perspective);
        projection.vertices[i * 3 + 1] = static_cast<float>(capture.h * 0.5 + position.y * unit * perspective);
        projection.vertices[i * 3 + 2] = static_cast<float>(position.z);
    }
    projection.bounds = paper_bounds(surface, capture);
    return projection;
}

void compare_pose(const WorkerPacket &packet, std::span<const std::byte> storage,
                  const Projection &expected, std::size_t step_index,
                  double &maximum_position_error, double &maximum_bounds_error,
                  double &maximum_abs_z) {
    require(packet.output_count == 1, "POSE publishes exactly one vertex output");
    if (packet.output_count != 1) return;
    const auto output = packet.outputs[0];
    require(output.size == VertexBytes && output.offset <= storage.size() &&
            output.size <= storage.size() - output.offset, "POSE output is the copied 625 xyz mapping mesh");
    if (output.size != VertexBytes || output.offset > storage.size() ||
        output.size > storage.size() - output.offset) return;
    std::array<float, PointCount * 3> actual{};
    std::memcpy(actual.data(), storage.data() + output.offset, VertexBytes);
    bool position_mismatch = false;
    for (std::size_t lane = 0; lane < actual.size(); ++lane) {
        const double error = std::abs(static_cast<double>(actual[lane]) - expected.vertices[lane]);
        if (lane % 3 == 2)
            maximum_abs_z = std::max(maximum_abs_z, std::abs(static_cast<double>(actual[lane])));
        maximum_position_error = std::max(maximum_position_error, error);
        position_mismatch |= !(error <= PositionTolerance);
    }
    if (position_mismatch) {
        std::cerr << "FAIL: step " << step_index << " mapping mesh exceeds xyz tolerance "
                  << PositionTolerance << '\n';
        ++failures;
    }
    const auto &pose = packet.pose;
    require(pose.flags == 0 && pose.clip[0] == 0 && pose.clip[1] == 0 &&
            pose.clip[2] == 0 && pose.clip[3] == 0,
            "unclipped trace returns no clip rectangle");
    require(pose.progress == 0.0F, "movement pose has canonical zero progress");
    const std::array actual_bounds{pose.bounds[0], pose.bounds[1], pose.bounds[2], pose.bounds[3]};
    const std::array expected_bounds{expected.bounds.x, expected.bounds.y,
                                     expected.bounds.w, expected.bounds.h};
    bool bounds_mismatch = false;
    for (std::size_t lane = 0; lane < actual_bounds.size(); ++lane) {
        const double error = std::abs(actual_bounds[lane] - expected_bounds[lane]);
        maximum_bounds_error = std::max(maximum_bounds_error, error);
        bounds_mismatch |= !(error <= BoundsTolerance);
    }
    if (bounds_mismatch) {
        std::cerr << "FAIL: step " << step_index << " projected bounds exceed tolerance "
                  << BoundsTolerance << '\n';
        ++failures;
    }
}

bool execute_and_compare(Instance &instance, PaperInteraction &interaction, PaperSurface &surface,
                         const PaperInteractionParams &params, const TraceSample &sample, Box capture,
                         bool begin, std::span<std::byte> storage, WorkerPacket &packet,
                         std::size_t step_index, double &maximum_position_error,
                         double &maximum_bounds_error, double &maximum_abs_z) {
    const auto job = make_job(sample, capture, begin);
    bool native_active = true;
    if (begin) {
        auto initial = native_step(job.observation, 0.0);
        initial.motion.reset(); // BEGIN seeds the mesh; the first motion remains for ADVANCE.
        (void)interaction.advance(surface, params, initial);
    } else {
        native_active = interaction.advance(surface, params, native_step(job.observation, job.advance_s));
    }
    const auto result = instance.run_worker(job, {}, OutputCapacities, packet, storage);
    require(result.has_value(), "worker accepts canonical ordered trace packet");
    if (!result) return native_active;
    require(*result == (native_active ? WorkerStatus::Pose : WorkerStatus::Complete),
            "worker status agrees with native PaperInteraction completion");
    if (native_active) {
        const auto expected = project_native(surface, capture);
        compare_pose(packet, storage, expected, step_index, maximum_position_error,
                     maximum_bounds_error, maximum_abs_z);
    } else {
        require(packet.output_count == 0, "COMPLETE publishes no stale pose output");
    }
    return native_active;
}

int run(const char *module_path) {
    const auto bytes = read_module(module_path);
    require(!bytes.empty(), "staged simulation.wasm is readable");
    if (bytes.empty()) return 2;

    Module module;
    const auto prepared = module.prepare(bytes, Exports, ImportProfile::WindowWorkerV1);
    require(prepared.has_value(), "strict worker admission accepts simulation.wasm without WASI imports");
    if (!prepared) {
        std::cerr << "admission: " << prepared.error() << '\n';
        return 1;
    }
    auto reservation = StoreReservation::try_acquire();
    require(static_cast<bool>(reservation), "worker store reservation is available");
    if (!reservation) return 1;
    Instance instance;
    const auto initialized = instance.initialize_worker(module, std::move(reservation));
    require(initialized.has_value(), "worker instance initializes");
    if (!initialized) return 1;

    constexpr Box capture{0, 0, 800, 600};
    constexpr std::array trace{
        TraceSample{1, {100, 100, 800, 600}, {100, 100, 800, 600}, false},
        TraceSample{2, {100, 100, 800, 600}, {112, 104, 800, 600}, true},
        TraceSample{3, {112, 104, 800, 600}, {132, 112, 800, 600}, true},
        TraceSample{4, {132, 112, 800, 600}, {146, 118, 800, 600}, true},
        TraceSample{5, {146, 118, 800, 600}, {134, 112, 800, 600}, true},
        TraceSample{6, {134, 112, 800, 600}, {114, 103, 800, 600}, true},
        TraceSample{7, {114, 103, 800, 600}, {114, 103, 800, 600}, false},
    };
    PaperInteraction interaction;
    PaperSurface surface;
    const PaperInteractionParams params{};
    std::array<std::byte, VertexBytes> storage{};
    WorkerPacket packet{};
    double maximum_position_error = 0;
    double maximum_bounds_error = 0;
    double maximum_abs_z = 0;
    std::size_t pose_steps = 0;
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const bool active = execute_and_compare(instance, interaction, surface, params, trace[i], capture,
            i == 0, storage, packet, i, maximum_position_error, maximum_bounds_error, maximum_abs_z);
        if (active) ++pose_steps;
    }

    // The published trace ends at the release sample; deterministic idle quanta
    // drive the native solver to its real COMPLETE boundary (return to native).
    bool completed = false;
    for (std::uint64_t serial = 8; serial < 1000 && !completed; ++serial) {
        const TraceSample idle{serial, {114, 103, 800, 600}, {114, 103, 800, 600}, false};
        completed = !execute_and_compare(instance, interaction, surface, params, idle, capture,
            false, storage, packet, static_cast<std::size_t>(serial - 1),
            maximum_position_error, maximum_bounds_error, maximum_abs_z);
        if (!completed) ++pose_steps;
    }
    require(maximum_abs_z > PositionTolerance, "trace exercises a non-flat paper mapping");
    require(completed, "released paper settles and returns to native completion");

    // A wrong capture size must be rejected terminally, with no previous mesh
    // packet exposed as a stale result. Use a fresh worker because faults are final.
    auto invalid_reservation = StoreReservation::try_acquire();
    require(static_cast<bool>(invalid_reservation), "invalid-case worker reservation is available");
    if (invalid_reservation) {
        Instance invalid_instance;
        require(invalid_instance.initialize_worker(module, std::move(invalid_reservation)).has_value(),
                "invalid-case worker initializes");
        WorkerPacket invalid_packet{};
        std::array<std::byte, VertexBytes> invalid_storage{};
        auto begin_job = make_job(trace[0], capture, true);
        const auto begin_result = invalid_instance.run_worker(begin_job, {}, OutputCapacities,
                                                              invalid_packet, invalid_storage);
        require(begin_result.has_value() && *begin_result == WorkerStatus::Pose,
                "invalid-case worker produces initial pose");
        auto resized = make_job(trace[1], capture, false);
        resized.observation.capture[2] += 1.0;
        const auto invalid_result = invalid_instance.run_worker(resized, {}, OutputCapacities,
                                                               invalid_packet, invalid_storage);
        require(!invalid_result && invalid_packet.output_count == 0,
                "capture resize is rejected and clears the would-be stale packet");
    }

    std::cout << "paper-worker comparison: poses=" << pose_steps
              << " vertices-per-pose=" << PointCount
              << " max_xyz_error=" << maximum_position_error
              << " tolerance=" << PositionTolerance
              << " max_bounds_error=" << maximum_bounds_error
              << " max_abs_z=" << maximum_abs_z
              << " bounds_tolerance=" << BoundsTolerance
              << " completion=" << (completed ? "native" : "not-reached") << '\n';
    return failures == 0 ? 0 : 1;
}
} // namespace

int main(int argc, char **argv) {
    if (argc != 2) {
        std::cerr << "usage: paper-worker-comparison simulation.wasm\n";
        return 2;
    }
    return run(argv[1]);
}
