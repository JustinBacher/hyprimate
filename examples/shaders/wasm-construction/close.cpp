#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <new>

#include "hyprimate_window_v1.h"
#include "window/construction/ConstructionCloseSite.hpp"

using namespace hyprimate;
namespace {
enum Parameter : std::uint32_t { Count, Geometry, Identity, MeshCount, WorkerSize };
struct Instance { std::array<float, 4> origin, u, v, uv, tint; };
struct Vertex { std::array<float, 3> position; std::array<float, 2> source; };
static_assert(sizeof(Instance) == 80 && sizeof(Vertex) == 20);
constexpr std::size_t MAX_MESH_VERTICES = 28 * 8 * 2 * 3;
struct State {
    construction::CloseSite site;
    construction::studies::RegionalClose::Frame mesh;
    ConstructionBatch effects;
    std::array<Instance, 512> instances;
    std::array<Vertex, MAX_MESH_VERTICES> vertices;
    animation::Frame frame{};
    Box body{}, capture{}, screen{}, work_area{};
    bool begun = false;
};
alignas(State) std::byte storage[sizeof(State)];
State *state;
Box box(const double (&a)[4]) { return {a[0], a[1], a[2], a[3]}; }
bool same(Box a, Box b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; }
bool admissible(const HyprimateWindowObservationV1 &o) {
    const Box c = box(o.capture), s = box(o.screen);
    return o.event == HYPRIMATE_CLOSE && o.previous_event == HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT &&
        (o.flags & HYPRIMATE_WINDOW_DYING) &&
        !(o.flags & (HYPRIMATE_WINDOW_STALLED | HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY |
            HYPRIMATE_WINDOW_WORKSPACE_MOVING | HYPRIMATE_WINDOW_WORKSPACE_BYPASS)) &&
        o.scale == 1 && is_usable(box(o.body)) && is_usable(c) && is_usable(s) &&
        is_usable(box(o.work_area)) && std::floor(c.x - s.x) == c.x - s.x &&
        std::floor(c.y - s.y) == c.y - s.y && std::floor(c.w) == c.w && std::floor(c.h) == c.h &&
        c.x >= s.x && c.y >= s.y && c.x + c.w <= s.x + s.w && c.y + c.h <= s.y + s.h;
}
bool unchanged(const HyprimateWindowObservationV1 &o) {
    return same(box(o.body), state->body) && same(box(o.capture), state->capture) &&
        same(box(o.screen), state->screen) && same(box(o.work_area), state->work_area);
}
int set_int(std::uint32_t slot, std::uint32_t n) {
    const HyprimateParameterV1 value{HYPRIMATE_INT, 0, {n, 0, 0, 0}};
    return hyprimate_set_parameter(slot, &value);
}
int set_geometry() {
    const float x = static_cast<float>(state->body.x - state->capture.x + state->body.w * .5);
    const float y = static_cast<float>(state->body.y - state->capture.y + state->body.h * .5);
    const float focal = static_cast<float>(1.0 / (4 * std::max({state->body.w, state->body.h, 64.0})));
    const HyprimateParameterV1 value{HYPRIMATE_VEC4, 0,
        {std::bit_cast<std::uint32_t>(x), std::bit_cast<std::uint32_t>(y), std::bit_cast<std::uint32_t>(focal), 0}};
    return hyprimate_set_parameter(Geometry, &value);
}
}

extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    state = new (storage) State{};
    return 0;
}
extern "C" HYPRIMATE_ENTRY("observe") std::int32_t observe() {
    HyprimateWindowObservationV1 o{};
    if (!state || hyprimate_window_observation(&o) != 0 || !admissible(o)) return -1;
    const bool entry = o.flags & HYPRIMATE_WINDOW_EVENT_ENTRY;
    if (!state->begun) {
        HyprimateParameterV1 worker{};
        if (!entry || hyprimate_parameter(WorkerSize, &worker) != 0 || worker.type != HYPRIMATE_FLOAT) return -1;
        const float size = std::bit_cast<float>(worker.words[0]);
        if (!std::isfinite(size) || size < 0 || size > 2) return -1;
        state->body = box(o.body); state->capture = box(o.capture);
        state->screen = box(o.screen); state->work_area = box(o.work_area);
        if (!state->site.start(state->body, state->capture, std::nullopt, o.event_seed,
                o.requested_duration_s, size) ||
            !state->site.can_capture({0, 0, state->capture.w, state->capture.h}, 1)) return -1;
        state->begun = true;
    } else if (entry || !unchanged(o)) return -1;
    animation::Step step{};
    step.elapsed = o.delta_s; step.body = state->body; step.capture = state->capture;
    step.screen = state->screen; step.dying = true;
    state->frame = state->site.advance(step);
    if (state->frame.interrupted) return -1;
    HyprimateWindowStepResultV1 result{};
    result.status = state->frame.running ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE;
    return hyprimate_window_step_result(&result);
}
extern "C" HYPRIMATE_ENTRY("project") std::int32_t project() {
    HyprimateWindowObservationV1 o{};
    if (!state || !state->begun || !state->frame.running || hyprimate_window_observation(&o) != 0 ||
        !admissible(o) || !unchanged(o) ||
        !state->site.emit({0, 0, state->capture.w, state->capture.h}, state->mesh, state->effects) ||
        state->effects.overflow || state->effects.count > state->instances.size()) return -1;
    const auto faces = state->mesh.source_faces();
    const auto vertices = state->mesh.source_vertices();
    if (faces.size() * 3 > state->vertices.size()) return -1;
    bool identity = true;
    for (const auto &v : vertices)
        identity = identity && v.position.x == v.source.x && v.position.y == v.source.y && v.position.z == 0;
    std::size_t n = 0;
    for (const auto &face : faces) for (auto index : face) {
        if (index >= vertices.size()) return -1;
        const auto &v = vertices[index];
        state->vertices[n++] = {{float(v.position.x), float(v.position.y), float(v.position.z)},
            {float(v.source.x), float(v.source.y)}};
    }
    for (std::size_t i = 0; i < state->effects.count; ++i) {
        const auto &q = state->effects.quads[i]; auto &v = state->instances[i];
        v.origin = {q.origin[0], q.origin[1], q.origin[2], float(q.surface)};
        v.u = {q.u[0], q.u[1], q.u[2], 0}; v.v = {q.v[0], q.v[1], q.v[2], 0}; v.uv = q.uv;
        for (unsigned c = 0; c < 4; ++c) v.tint[c] = q.tint[c] / 255.f;
    }
    HyprimateWindowPoseResultV1 pose{};
    pose.bounds[0] = state->frame.bounds.x; pose.bounds[1] = state->frame.bounds.y;
    pose.bounds[2] = state->frame.bounds.w; pose.bounds[3] = state->frame.bounds.h;
    return hyprimate_window_stage_output(0, n ? state->vertices.data() : nullptr, std::uint32_t(n * sizeof(Vertex))) ||
        hyprimate_window_stage_output(1, state->effects.count ? state->instances.data() : nullptr,
            std::uint32_t(state->effects.count * sizeof(Instance))) ||
        set_int(Count, std::uint32_t(state->effects.count)) || set_geometry() || set_int(Identity, identity) ||
        set_int(MeshCount, std::uint32_t(n)) || hyprimate_window_pose_result(&pose);
}
