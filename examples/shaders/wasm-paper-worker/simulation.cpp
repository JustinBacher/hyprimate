#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <new>

#include "hyprimate_window_worker_v1.h"
#include "window/paper/PaperBounds.hpp"
#include "window/paper/PaperInteraction.hpp"

namespace {
using namespace hyprimate;
constexpr std::size_t POINTS = std::size_t{25} * 25;
struct Vertex { float x, y, z; };
static_assert(sizeof(Vertex) * POINTS == 7500);

// Construct on BEGIN: no C++ static constructors need to run in the reactor.
struct State {
    PaperInteraction interaction;
    PaperSurface surface;
    PaperInteractionParams params;
    double width = 0, height = 0;
    std::uint64_t serial = 0;
};
alignas(State) std::byte storage[sizeof(State)];
State *state = nullptr;
std::array<Vertex, POINTS> vertices{};

Box box(const double (&values)[4]) { return {values[0], values[1], values[2], values[3]}; }

bool project(const HyprimateWindowObservationV1 &observation) {
    const Box capture = box(observation.capture);
    if (!is_usable(capture) || capture.w != state->width || capture.h != state->height ||
        state->surface.points.size() != POINTS) {
        return false;
    }
    const double unit = std::sqrt(capture.w) * std::sqrt(capture.h);
    for (std::size_t i = 0; i < POINTS; ++i) {
        const auto position = state->surface.points[i].position;
        const double perspective = 3.0 / std::max(0.25, 3.0 - position.z);
        vertices[i] = {static_cast<float>(capture.w * 0.5 + (position.x * unit * perspective)),
            static_cast<float>(capture.h * 0.5 + (position.y * unit * perspective)),
            static_cast<float>(position.z)};
    }
    const Box bounds = paper_bounds(state->surface, capture);
    if (!is_usable(bounds)) {
        return false;
    }
    HyprimateWindowPoseResultV1 pose{};
    pose.bounds[0] = bounds.x;
    pose.bounds[1] = bounds.y;
    pose.bounds[2] = bounds.w;
    pose.bounds[3] = bounds.h;
    return hyprimate_window_stage_output(0, vertices.data(), sizeof(vertices)) == 0 &&
           hyprimate_window_pose_result(&pose) == 0;
}

animation::Step step(const HyprimateWindowObservationV1 &observation, double seconds) {
    animation::Step result{};
    result.elapsed = seconds;
    result.stalled = (observation.flags & HYPRIMATE_WINDOW_STALLED) != 0;
    result.body = box(observation.body);
    result.capture = box(observation.capture);
    if (observation.motion_flags & HYPRIMATE_WINDOW_MOTION_SAMPLE) {
        animation::Motion motion{};
        motion.from_body = box(observation.motion_from_body);
        motion.from_capture = box(observation.motion_from_capture);
        motion.body = box(observation.motion_body);
        motion.capture = box(observation.motion_capture);
        motion.translated = (observation.motion_flags & HYPRIMATE_WINDOW_TRANSLATED) != 0;
        motion.resized = (observation.motion_flags & HYPRIMATE_WINDOW_RESIZED) != 0;
        motion.capture_changed =
            (observation.motion_flags & HYPRIMATE_WINDOW_CAPTURE_CHANGED) != 0;
        motion.sample_seconds = observation.sample_s;
        result.motion = motion;
    }
    return result;
}
} // namespace

extern "C" HYPRIMATE_ENTRY("simulate") std::int32_t simulate() {
    HyprimateWindowWorkerJobV1 job{};
    if (hyprimate_worker_job(&job) != 0 || job.reserved != 0 ||
        !std::isfinite(job.advance_s) || job.advance_s < 0 || job.advance_s > 0.05 ||
        job.observation.delta_s != 0) {
        return -1;
    }
    const auto &observation = job.observation;
    if (job.op == HYPRIMATE_WINDOW_WORKER_BEGIN) {
        if (state || job.advance_s != 0 || !is_usable(box(observation.capture))) {
            return -1;
        }
        state = new (storage) State{};
        state->width = observation.capture[2];
        state->height = observation.capture[3];
        state->serial = job.serial;
        // Seed the grid without consuming the first motion sample or advancing time.
        auto initial = step(observation, 0);
        initial.motion.reset();
        state->interaction.advance(state->surface, state->params, initial);
    } else if (job.op == HYPRIMATE_WINDOW_WORKER_ADVANCE) {
        if (!state || job.serial <= state->serial || job.advance_s < 0 ||
            observation.capture[2] != state->width || observation.capture[3] != state->height ||
            (observation.motion_flags & HYPRIMATE_WINDOW_RESIZED)) {
            return -1;
        }
        state->serial = job.serial;
        if (!state->interaction.advance(
                state->surface, state->params, step(observation, job.advance_s))) {
            const HyprimateWindowWorkerResultV1 result{HYPRIMATE_WINDOW_WORKER_COMPLETE, 0};
            return hyprimate_worker_result(&result);
        }
    } else {
        return -1;
    }
    if (!project(observation)) {
        return -1;
    }
    const HyprimateWindowWorkerResultV1 result{HYPRIMATE_WINDOW_WORKER_POSE, 0};
    return hyprimate_worker_result(&result);
}
