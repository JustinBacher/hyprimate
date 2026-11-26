#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <new>
#include <numbers>
#include <vector>

#include "hyprimate_window_v1.h"
#include "window/swarm/SwarmGeometry.hpp"
#include "swarm-frames.hpp"

using namespace hyprimate;

namespace {
enum Parameter : std::uint32_t {
    BodyCount, Cohesion, ContentCount, CornerRadius, Count, CreatureCount, CutCount,
    LayerData, LoneWindowSides, MaskCount, PieceCount, Responsiveness, Separation,
    Settling, Speed, Stagger, Variation, Wander
};
struct Vertex { float x, y, u, v; };
static_assert(sizeof(Vertex) == 4 * sizeof(float));
struct State {
    Swarm swarm;
    SwarmParams params{};
    SwarmMeshes<Vertex> meshes;
    std::uint32_t lone_sides = 15;
    std::uint32_t event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
    double move_width = 0, move_height = 0;
    bool begun = false;
};
alignas(State) std::byte state_storage[sizeof(State)];
State *state;

Box box(const double (&values)[4]) { return {values[0], values[1], values[2], values[3]}; }
bool move_capture(const HyprimateWindowObservationV1 &observation, const double (&capture)[4]) {
    const double x = capture[0] - observation.screen[0];
    const double y = capture[1] - observation.screen[1];
    return observation.scale == 1.0 && is_usable(box(capture)) &&
        capture[2] == state->move_width && capture[3] == state->move_height &&
        std::isfinite(x) && std::isfinite(y) && std::floor(x) == x && std::floor(y) == y &&
        std::floor(capture[2]) == capture[2] && std::floor(capture[3]) == capture[3];
}
bool parameter(std::uint32_t index, std::uint32_t type, HyprimateParameterV1 &value) {
    return hyprimate_parameter(index, &value) == 0 && value.type == type;
}
bool number(std::uint32_t index, double &value) {
    HyprimateParameterV1 wire{};
    if (!parameter(index, HYPRIMATE_FLOAT, wire)) return false;
    value = std::bit_cast<float>(wire.words[0]);
    return std::isfinite(value);
}
bool integer(std::uint32_t index, std::uint32_t &value) {
    HyprimateParameterV1 wire{};
    if (!parameter(index, HYPRIMATE_INT, wire)) return false;
    value = wire.words[0];
    return true;
}
bool read_params() {
    std::uint32_t count = 0;
    auto &params = state->params;
    if (!integer(Count, count) || count < 1 || count > SWARM_MAX_AGENTS ||
        !integer(LoneWindowSides, state->lone_sides) || state->lone_sides > 15 ||
        !number(Cohesion, params.cohesion) || !number(Responsiveness, params.responsiveness) ||
        !number(Separation, params.separation) || !number(Settling, params.settling) ||
        !number(Speed, params.speed) || !number(Stagger, params.stagger) ||
        !number(Variation, params.variation) || !number(Wander, params.wander)) return false;
    params.count = static_cast<int>(count);
    return true;
}
EdgeSet allowed_sides(std::uint32_t wire, std::uint32_t lone_sides) {
    EdgeSet sides;
    if (wire & HYPRIMATE_WINDOW_EDGE_SIDES_ALONE) {
        if (lone_sides & (1u << 0)) sides.add(Edge::Top);
        if (lone_sides & (1u << 1)) sides.add(Edge::Bottom);
        if (lone_sides & (1u << 2)) sides.add(Edge::Left);
        if (lone_sides & (1u << 3)) sides.add(Edge::Right);
    } else {
        if (wire & HYPRIMATE_WINDOW_EDGE_SIDES_LEFT) sides.add(Edge::Left);
        if (wire & HYPRIMATE_WINDOW_EDGE_SIDES_RIGHT) sides.add(Edge::Right);
        if (wire & HYPRIMATE_WINDOW_EDGE_SIDES_TOP) sides.add(Edge::Top);
        if (wire & HYPRIMATE_WINDOW_EDGE_SIDES_BOTTOM) sides.add(Edge::Bottom);
    }
    return sides;
}
int set_int(std::uint32_t slot, std::uint32_t count) {
    const HyprimateParameterV1 value{HYPRIMATE_INT, 0, {count, 0, 0, 0}};
    return hyprimate_set_parameter(slot, &value);
}
int set_float(std::uint32_t slot, float value) {
    const HyprimateParameterV1 wire{HYPRIMATE_FLOAT, 0, {std::bit_cast<std::uint32_t>(value), 0, 0, 0}};
    return hyprimate_set_parameter(slot, &wire);
}
int set_layer(float width, float height, float standing, float radius) {
    const HyprimateParameterV1 wire{HYPRIMATE_VEC4, 0,
        {std::bit_cast<std::uint32_t>(width), std::bit_cast<std::uint32_t>(height),
         std::bit_cast<std::uint32_t>(standing), std::bit_cast<std::uint32_t>(radius)}};
    return hyprimate_set_parameter(5, &wire);
}
template <typename T>
int stage(std::uint32_t slot, const std::vector<T> &data) {
    return hyprimate_window_stage_output(slot, data.empty() ? nullptr : data.data(),
        static_cast<std::uint32_t>(data.size() * sizeof(T)));
}
} // namespace

extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    state = new (state_storage) State{};
    HyprimateWindowObservationV1 observation{};
    if (hyprimate_window_observation(&observation) != 0 || !read_params()) return -1;
    state->event = observation.event;
    if (observation.event == HYPRIMATE_MOVE) {
        state->move_width = observation.capture[2];
        state->move_height = observation.capture[3];
        constexpr auto translated = HYPRIMATE_WINDOW_MOTION_SAMPLE | HYPRIMATE_WINDOW_TRANSLATED;
        if ((observation.motion_flags & translated) != translated ||
            (observation.motion_flags & HYPRIMATE_WINDOW_RESIZED) ||
            !move_capture(observation, observation.capture) ||
            !move_capture(observation, observation.motion_from_capture) ||
            !move_capture(observation, observation.motion_capture)) return -1;
        state->swarm.begin_movement(state->params, observation.acquisition_seed,
            {.capture = box(observation.motion_from_capture), .body = box(observation.motion_from_body),
             .screen = box(observation.screen)});
        if (!state->swarm.active()) return -1;
        state->begun = true;
        return 0;
    }
    if (observation.event != HYPRIMATE_OPEN || !(observation.requested_duration_s > 0)) return -1;
    const auto reported = static_cast<std::uint32_t>(hyprimate_window_edge_sides());
    if (!(reported & HYPRIMATE_WINDOW_EDGE_SIDES_AVAILABLE)) return -1;
    const auto sides = allowed_sides(reported, state->lone_sides);
    if (sides.empty()) return -1;
    state->swarm.begin(Transition::Open, state->params, observation.event_seed,
        {.capture = box(observation.rest_capture), .body = box(observation.goal_body),
         .screen = box(observation.screen)}, sides, observation.requested_duration_s * 1000.0);
    if (!state->swarm.active()) return -1;
    state->begun = true;
    return 0;
}

extern "C" HYPRIMATE_ENTRY("observe") std::int32_t observe() {
    HyprimateWindowObservationV1 observation{};
    if (!state || !state->begun || hyprimate_window_observation(&observation) != 0 ||
        observation.event != state->event) return -1;
    if (observation.event == HYPRIMATE_MOVE) {
        if (!(observation.flags & HYPRIMATE_WINDOW_MOVEMENT_ENABLED)) {
            HyprimateWindowStepResultV1 result{};
            result.status = HYPRIMATE_WINDOW_COMPLETE;
            return hyprimate_window_step_result(&result);
        }
        if (!move_capture(observation, observation.capture)) return -1;
        if (observation.motion_flags & HYPRIMATE_WINDOW_MOTION_SAMPLE) {
            if ((observation.motion_flags & HYPRIMATE_WINDOW_RESIZED) ||
                !move_capture(observation, observation.motion_from_capture) ||
                !move_capture(observation, observation.motion_capture)) return -1;
            state->swarm.update_movement(
                {.capture = box(observation.motion_capture), .body = box(observation.motion_body),
                 .screen = box(observation.screen)});
        }
        state->swarm.set_movement_params(state->params);
    }
    const bool active = state->swarm.advance(observation.delta_s,
        observation.event == HYPRIMATE_MOVE && (observation.flags & HYPRIMATE_WINDOW_MOVE_HELD));
    HyprimateWindowStepResultV1 result{};
    result.status = active ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE;
    if (active && observation.event == HYPRIMATE_OPEN && (observation.flags & HYPRIMATE_WINDOW_EVENT_ENTRY)) {
        result.action = HYPRIMATE_WINDOW_DRIVE;
        for (unsigned i = 0; i < 4; ++i) result.body[i] = observation.goal_body[i];
    }
    return hyprimate_window_step_result(&result);
}

extern "C" HYPRIMATE_ENTRY("project") std::int32_t project() {
    HyprimateWindowObservationV1 observation{};
    if (!state || !state->begun || hyprimate_window_observation(&observation) != 0 ||
        observation.event != state->event) return -1;
    const auto &capture = observation.event == HYPRIMATE_MOVE
        ? observation.capture : observation.rest_capture;
    if (observation.event == HYPRIMATE_MOVE && !move_capture(observation, capture)) return -1;
    const double scale = observation.scale;
    const double x = (capture[0] - observation.screen[0]) * scale;
    const double y = (capture[1] - observation.screen[1]) * scale;
    const double width = capture[2] * scale;
    const double height = capture[3] * scale;
    // The authorized source lease does not expose native outward-rounded edge pixels.
    if (!(scale > 0) || !(width > 0) || !(height > 0) ||
        !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height) ||
        std::floor(x) != x || std::floor(y) != y ||
        std::floor(width) != width || std::floor(height) != height) return -1;
    const swarm_geometry::Box source{0, 0, width, height};
    auto &meshes = state->meshes;
    swarm_geometry::fill(state->swarm, swarm_frames, -0.5 * std::numbers::pi, 1.0,
        swarm_core_share, source, source, {0, 0}, {width, height}, meshes);
    if (meshes.mask.size() > 7200 || meshes.creatures.size() > 7200 ||
        meshes.walking_cut.size() > 9600 || meshes.content.size() > 12 ||
        meshes.pieces.size() > 2406 || meshes.bodies.size() > SWARM_MAX_AGENTS) return -1;
    Box bounds = state->swarm.bounds();
    if (bounds.w > 0 && bounds.h > 0) {
        bounds.x -= 2;
        bounds.y -= 2;
        bounds.w += 4;
        bounds.h += 4;
    } else {
        // The first simulation tick can be invisible. Keep ownership with an
        // empty draw over the ordinary capture instead of publishing a zero-size pose.
        bounds = {0, 0, observation.capture[2], observation.capture[3]};
    }
    HyprimateWindowPoseResultV1 pose{};
    pose.bounds[0] = bounds.x;
    pose.bounds[1] = bounds.y;
    pose.bounds[2] = bounds.w;
    pose.bounds[3] = bounds.h;
    const auto size = swarm_geometry::layer_size(source);
    return stage(0, meshes.mask) || stage(1, meshes.walking_cut) ||
        stage(2, meshes.creatures) || stage(3, meshes.content) ||
        stage(4, meshes.pieces) || stage(5, meshes.bodies) ||
        set_int(0, meshes.bodies.size()) || set_int(1, meshes.content.size()) ||
        set_int(2, meshes.creatures.size()) || set_int(3, meshes.walking_cut.size()) ||
        set_float(4, meshes.corner_radius) ||
        set_layer(size.x, size.y, meshes.standing_at, meshes.smoothing_radius) ||
        set_int(6, meshes.mask.size()) || set_int(7, meshes.pieces.size()) ||
        hyprimate_window_pose_result(&pose);
}
