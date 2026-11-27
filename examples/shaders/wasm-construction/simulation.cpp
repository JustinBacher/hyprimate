#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <new>
#include <optional>

#include "hyprimate_window_v1.h"
#include "window/WindowAnimationFacts.hpp"
#include "window/construction/ConstructionSite.hpp"
#include "window/construction/ConstructionMotionSite.hpp"

using namespace hyprimate;

namespace {
enum Parameter : std::uint32_t { Count, Geometry, WorkerSize };
struct Instance {
    std::array<float, 4> origin, u, v, uv, tint;
};
static_assert(sizeof(Instance) == 80);
struct State {
    ConstructionSite site;
    std::array<Instance, 512> instances;
    std::optional<construction::MotionSite> motion;
    animation::Frame motion_frame{};
    Box body{}, capture{}, screen{}, work_area{};
    double scale = 0;
    bool begun = false, driven = false;
    std::uint32_t event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
};
alignas(State) std::byte storage[sizeof(State)];
State *state;

Box box(const double (&a)[4]) { return {a[0], a[1], a[2], a[3]}; }
bool same(Box a, Box b) {
    constexpr double epsilon = 1e-7;
    return std::abs(a.x-b.x) <= epsilon && std::abs(a.y-b.y) <= epsilon &&
        std::abs(a.w-b.w) <= epsilon && std::abs(a.h-b.h) <= epsilon;
}
bool fixed(const HyprimateWindowObservationV1 &o, Box capture) {
    const double x = (capture.x - o.screen[0]) * o.scale;
    const double y = (capture.y - o.screen[1]) * o.scale;
    const double w = capture.w * o.scale, h = capture.h * o.scale;
    return std::isfinite(o.scale) && o.scale >= 1 && std::floor(o.scale) == o.scale &&
        is_usable(capture) && std::isfinite(x) && std::isfinite(y) &&
        std::isfinite(w) && std::isfinite(h) &&
        std::floor(x) == x && std::floor(y) == y && std::floor(w) == w && std::floor(h) == h;
}
bool identity(const ConstructionBatch &b, Box capture) {
    if (b.count != 1) return false;
    const auto &q = b.quads[0];
    const float w = static_cast<float>(capture.w), h = static_cast<float>(capture.h);
    return q.surface == ConstructionSurface::Client && q.origin == std::array{0.f, 0.f, 0.f} &&
        q.u == std::array{w, 0.f, 0.f} && q.v == std::array{0.f, h, 0.f} &&
        q.uv == std::array{0.f, 0.f, w, h} &&
        q.tint == std::array<unsigned char, 4>{255, 255, 255, 255};
}
bool same_size(Box a, Box b) { return a.w == b.w && a.h == b.h; }
bool same_insets(Box body, Box capture, Box old_body, Box old_capture) {
    return same_size(body, old_body) && same_size(capture, old_capture) &&
        std::abs((body.x - capture.x) - (old_body.x - old_capture.x)) <= 1e-7 &&
        std::abs((body.y - capture.y) - (old_body.y - old_capture.y)) <= 1e-7;
}
animation::Step motion_step(const HyprimateWindowObservationV1 &o) {
    animation::Step step{};
    step.elapsed = o.delta_s;
    step.body = box(o.body); step.capture = box(o.capture);
    step.screen = box(o.screen); step.work_area = box(o.work_area);
    step.movement_enabled = o.flags & HYPRIMATE_WINDOW_MOVEMENT_ENABLED;
    step.workspace_visible = o.flags & HYPRIMATE_WINDOW_WORKSPACE_VISIBLE;
    step.held = o.flags & HYPRIMATE_WINDOW_MOVE_HELD;
    step.resize_held = o.flags & HYPRIMATE_WINDOW_RESIZE_HELD;
    step.stalled = o.flags & HYPRIMATE_WINDOW_STALLED;
    step.dying = o.flags & HYPRIMATE_WINDOW_DYING;
    step.workspace_moving = o.flags & HYPRIMATE_WINDOW_WORKSPACE_MOVING;
    step.scale = o.scale;
    if (o.motion_flags & HYPRIMATE_WINDOW_MOTION_SAMPLE) {
        step.motion = animation::Motion{
            .from_body = box(o.motion_from_body), .from_capture = box(o.motion_from_capture),
            .body = box(o.motion_body), .capture = box(o.motion_capture),
            .translated = bool(o.motion_flags & HYPRIMATE_WINDOW_TRANSLATED),
            .resized = bool(o.motion_flags & HYPRIMATE_WINDOW_RESIZED),
            .capture_changed = bool(o.motion_flags & HYPRIMATE_WINDOW_CAPTURE_CHANGED),
            .layout_animated = bool(o.motion_flags & HYPRIMATE_WINDOW_LAYOUT_ANIMATED),
            .workspace_moving = step.workspace_moving,
            .workspace_shifted = bool(o.motion_flags & HYPRIMATE_WINDOW_WORKSPACE_SHIFTED),
            .sample_seconds = o.sample_s};
    }
    return step;
}
int set_int(std::uint32_t slot, std::uint32_t n) {
    const HyprimateParameterV1 value{HYPRIMATE_INT, 0, {n, 0, 0, 0}};
    return hyprimate_set_parameter(slot, &value);
}
int set_geometry(float x, float y, float focal) {
    const HyprimateParameterV1 value{HYPRIMATE_VEC4, 0,
        {std::bit_cast<std::uint32_t>(x), std::bit_cast<std::uint32_t>(y),
         std::bit_cast<std::uint32_t>(focal), 0}};
    return hyprimate_set_parameter(1, &value);
}
}

extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    state = new (storage) State{};
    return 0;
}

extern "C" HYPRIMATE_ENTRY("observe") std::int32_t observe() {
    HyprimateWindowObservationV1 o{};
    if (!state || hyprimate_window_observation(&o) != 0 ||
        (o.event != HYPRIMATE_OPEN && o.event != HYPRIMATE_MOVE && o.event != HYPRIMATE_RESIZE) ||
        (o.flags & (HYPRIMATE_WINDOW_DYING | HYPRIMATE_WINDOW_STALLED))) return -1;
    if (o.event == HYPRIMATE_MOVE || o.event == HYPRIMATE_RESIZE) {
        const bool entry = o.flags & HYPRIMATE_WINDOW_EVENT_ENTRY;
        const Box body = box(o.body), capture = box(o.capture);
        const bool resize = o.event == HYPRIMATE_RESIZE;
        if (!(o.flags & HYPRIMATE_WINDOW_MOVEMENT_ENABLED) ||
            !(o.flags & HYPRIMATE_WINDOW_WORKSPACE_VISIBLE) ||
            (o.flags & (HYPRIMATE_WINDOW_WORKSPACE_MOVING | HYPRIMATE_WINDOW_WORKSPACE_BYPASS)) ||
            (o.motion_flags & HYPRIMATE_WINDOW_WORKSPACE_SHIFTED) ||
            (!resize && ((o.flags & HYPRIMATE_WINDOW_RESIZE_HELD) ||
                (o.motion_flags & HYPRIMATE_WINDOW_RESIZED))) ||
            (resize && (o.flags & HYPRIMATE_WINDOW_MOVE_HELD) &&
                !(o.flags & HYPRIMATE_WINDOW_RESIZE_HELD)) ||
            !fixed(o, capture) || !is_usable(body) || !is_usable(box(o.screen)) ||
            !is_usable(box(o.work_area))) return -1;
        auto step = motion_step(o);
        if (!state->begun) {
            HyprimateParameterV1 worker{};
            if (!entry || (o.flags & HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY) || !step.motion ||
                (resize && o.previous_event != HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT) ||
                !construction::MotionSite::admits(*step.motion) ||
                (resize ? (!(o.motion_flags & HYPRIMATE_WINDOW_RESIZED) ||
                    same_size(step.motion->from_body, step.motion->body) ||
                    !fixed(o, step.motion->from_capture)) :
                    !same_insets(body, capture, step.motion->from_body, step.motion->from_capture)) ||
                hyprimate_parameter(WorkerSize, &worker) != 0 || worker.type != HYPRIMATE_FLOAT) return -1;
            const float size = std::bit_cast<float>(worker.words[0]);
            if (!std::isfinite(size) || size < 0 || size > 2) return -1;
            state->motion.emplace(o.acquisition_seed, construction::TransportVariant::CrewCarry, size);
            state->scale = o.scale; state->screen = box(o.screen); state->work_area = box(o.work_area);
            state->event = o.event; state->begun = true;
        } else if (entry || state->event != o.event || o.scale != state->scale ||
            !same(box(o.screen), state->screen) || !same(box(o.work_area), state->work_area) ||
            (!resize && !same_insets(body, capture, state->body, state->capture))) return -1;
        state->motion_frame = state->motion->advance(step);
        if (state->motion_frame.interrupted ||
            (state->motion_frame.running && state->motion->kind() !=
                (resize ? construction::MotionSite::Kind::Resize : construction::MotionSite::Kind::Carry)))
            return -1;
        state->body = body; state->capture = capture;
        HyprimateWindowStepResultV1 result{};
        result.status = !state->motion_frame.running ? HYPRIMATE_WINDOW_COMPLETE :
            state->motion_frame.native_presentation ? HYPRIMATE_WINDOW_NATIVE : HYPRIMATE_WINDOW_DRAW;
        return hyprimate_window_step_result(&result);
    }
    if (!(o.flags & HYPRIMATE_WINDOW_OPEN_ENABLED)) return -1;
    const bool entry = o.flags & HYPRIMATE_WINDOW_EVENT_ENTRY;
    if (!state->begun) {
        HyprimateParameterV1 worker{};
        if (!entry || (o.flags & HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY) ||
            !fixed(o, box(o.rest_capture)) || hyprimate_parameter(WorkerSize, &worker) != 0 ||
            worker.type != HYPRIMATE_FLOAT) return -1;
        const float size = std::bit_cast<float>(worker.words[0]);
        if (!std::isfinite(size) || size < 0 || size > 2) return -1;
        state->body = box(o.goal_body); state->capture = box(o.rest_capture);
        state->scale = o.scale;
        state->screen = box(o.screen); state->work_area = box(o.work_area);
        state->site.build(state->body, state->capture, state->work_area,
            o.event_seed, o.requested_duration_s, size);
        if (!state->site.active()) return -1;
        state->event = o.event;
        state->begun = true;
    } else if (state->event != o.event || entry || o.scale != state->scale || !fixed(o, box(o.capture)) || !same(box(o.body), state->body) ||
        !same(box(o.capture), state->capture) || !same(box(o.screen), state->screen) ||
        !same(box(o.work_area), state->work_area)) return -1;

    animation::Step step{};
    step.elapsed = o.delta_s;
    step.capture = state->capture;
    state->site.step(step);
    const auto &batch = state->site.batch();
    if (batch.overflow) return -1;
    HyprimateWindowStepResultV1 result{};
    result.status = !state->site.active() ? HYPRIMATE_WINDOW_COMPLETE :
        identity(batch, state->capture) ? HYPRIMATE_WINDOW_NATIVE : HYPRIMATE_WINDOW_DRAW;
    if (entry && state->site.active()) {
        result.action = HYPRIMATE_WINDOW_DRIVE;
        for (unsigned i = 0; i < 4; ++i) result.body[i] = o.goal_body[i];
        state->driven = true;
    } else if (state->driven) {
        result.action = HYPRIMATE_WINDOW_RELEASE;
        state->driven = false;
    }
    return hyprimate_window_step_result(&result);
}

extern "C" HYPRIMATE_ENTRY("project") std::int32_t project() {
    HyprimateWindowObservationV1 o{};
    if (!state || !state->begun || hyprimate_window_observation(&o) != 0 ||
        o.event != state->event || o.scale != state->scale || !fixed(o, box(o.capture)) ||
        !same(box(o.body), state->body) || !same(box(o.capture), state->capture) ||
        !same(box(o.screen), state->screen) || !same(box(o.work_area), state->work_area)) return -1;
    const auto &batch = o.event == HYPRIMATE_OPEN ? state->site.batch() : state->motion->batch();
    if (batch.overflow || batch.count > state->instances.size()) return -1;
    for (std::size_t i = 0; i < batch.count; ++i) {
        const auto &q = batch.quads[i]; auto &v = state->instances[i];
        v.origin = {q.origin[0], q.origin[1], q.origin[2], static_cast<float>(q.surface)};
        v.u = {q.u[0], q.u[1], q.u[2], 0};
        v.v = {q.v[0], q.v[1], q.v[2], 0};
        v.uv = q.uv;
        for (unsigned c = 0; c < 4; ++c) v.tint[c] = q.tint[c] / 255.f;
    }
    const auto bounds = o.event == HYPRIMATE_OPEN ? state->site.bounds() : state->motion_frame.bounds;
    HyprimateWindowPoseResultV1 pose{};
    pose.bounds[0] = bounds.x; pose.bounds[1] = bounds.y;
    pose.bounds[2] = bounds.w; pose.bounds[3] = bounds.h;
    const float px = static_cast<float>(state->body.x - state->capture.x + state->body.w * .5);
    const float py = static_cast<float>(state->body.y - state->capture.y + state->body.h * .5);
    const float focal = static_cast<float>(1.0 / (4 * std::max({state->body.w, state->body.h, 64.0})));
    return hyprimate_window_stage_output(0, batch.count ? state->instances.data() : nullptr,
            static_cast<std::uint32_t>(batch.count * sizeof(Instance))) ||
        set_int(0, static_cast<std::uint32_t>(batch.count)) || set_geometry(px, py, focal) ||
        hyprimate_window_pose_result(&pose);
}
