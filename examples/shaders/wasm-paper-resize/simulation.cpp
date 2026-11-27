#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>

#include "hyprimate_window_v1.h"
#include "hyprimate_window_worker_v3.h"
#include "hyprimate_wasm_v1.h"
#include "window/paper/PaperBounds.hpp"
#include "window/paper/PaperInteraction.hpp"
#include "window/paper/PaperInteractionHandoff.hpp"
#include "window/paper/PaperRenderMeshMath.hpp"

namespace {
using namespace hyprimate;
constexpr std::size_t SIDE = 25;
constexpr std::size_t POINTS = SIDE * SIDE;
constexpr std::size_t FACES = 24 * 24 * 2;
struct Vertex { float x, y, z, nx, ny, nz; };
static_assert(sizeof(Vertex) * POINTS == 15000);
struct Material { std::array<float, 24> words{}; };
static_assert(sizeof(Material) == 96);

struct State {
    PaperInteraction interaction;
    PaperSurface surface;
    PaperInteractionParams params;
    bool active = false;
};
alignas(State) std::byte storage[sizeof(State)];
State *state = nullptr;
std::array<Vertex, POINTS> vertices{};
std::array<Vec3, FACES> face_normals{};
std::array<std::array<std::size_t, 6>, POINTS> adjacent{};
std::array<std::size_t, POINTS> adjacent_count{};
Material material{};
alignas(8) paper_interaction_handoff::Buffer handoff{};

Box box(const double (&values)[4]) { return {values[0], values[1], values[2], values[3]}; }

// Parameters are sorted by name in the host bank; defaults mirror native floats.
bool configure(State &value) {
    std::array<float, 17> p{};
    for (std::uint32_t i = 0; i < p.size(); ++i) {
        if (i == 10) continue;
        HyprimateParameterV1 word{};
        if (hyprimate_parameter(i, &word) != 0 || word.type != HYPRIMATE_FLOAT) return false;
        p[i] = std::bit_cast<float>(word.words[0]);
        const float lo = i == 1 ? .1F : 0.F;
        const float hi = i == 1 ? 4.F : 1.F;
        if (!std::isfinite(p[i]) || p[i] < lo || p[i] > hi) return false;
    }
    value.params.resize = {.fold_intensity=p[13], .curl_intensity=p[12], .crease_density=p[11]};
    value.params.flutter = {.air_resistance=p[0], .intensity=p[2], .frequency=p[1],
        .lift=p[3], .torsion=p[4]};
    value.params.glide = {.friction=p[7], .corner_lift=p[5], .edge_curl=p[6],
        .shadow_separation=p[8]};
    value.params.inertia=p[9]; value.params.settle_damping=p[14];
    value.params.stiffness=p[16]; value.surface.shading=p[15];
    HyprimateParameterV1 style{};
    if (hyprimate_parameter(10, &style) != 0 || style.type != HYPRIMATE_INT || style.words[0] > 1)
        return false;
    value.params.style = style.words[0] ? PaperMoveStyle::Glide : PaperMoveStyle::Flutter;
    return true;
}
bool valid_box(Box b) {
    return is_usable(b) && std::abs(b.x) <= 1000000 && std::abs(b.y) <= 1000000 &&
        b.w >= 1 && b.h >= 1 && b.w <= 960 && b.h <= 960 &&
        std::floor(b.x) == b.x && std::floor(b.y) == b.y &&
        std::floor(b.w) == b.w && std::floor(b.h) == b.h;
}
bool geometry(const HyprimateWindowObservationV1 &o) {
    if (o.event != HYPRIMATE_RESIZE || o.scale != 1 || !valid_box(box(o.body)) ||
        !valid_box(box(o.capture))) return false;
    if (o.motion_flags & HYPRIMATE_WINDOW_MOTION_SAMPLE)
        return valid_box(box(o.motion_from_body)) && valid_box(box(o.motion_from_capture)) &&
            valid_box(box(o.motion_body)) && valid_box(box(o.motion_capture)) &&
            std::isfinite(o.sample_s) && o.sample_s >= 0;
    return true;
}

bool project(const HyprimateWindowObservationV1 &observation) {
    const Box capture = box(observation.capture);
    if (!geometry(observation) || state->surface.points.size() != POINTS ||
        state->surface.faces.size() != FACES) {
        return false;
    }
    for (auto &count : adjacent_count) count = 0;
    for (std::size_t face = 0; face < FACES; ++face)
        face_normals[face] = paper_render_mesh_math::face_normal(state->surface, face);
    for (std::size_t face = FACES; face-- > 0;)
        for (std::size_t corner = 3; corner-- > 0;) {
            const auto vertex = state->surface.faces[face].vertex[corner];
            if (vertex >= POINTS || adjacent_count[vertex] == adjacent[vertex].size())
                return false;
            adjacent[vertex][adjacent_count[vertex]++] = face * 3 + corner;
        }
    const Vec3 light = paper_render_mesh_math::normalized({-.32, -.42, 1});
    const Vec3 right = paper_render_mesh_math::normalized({light.z, 0, -light.x});
    const Vec3 up = paper_render_mesh_math::cross(light, right);
    const double shape = std::sqrt(capture.w / capture.h) /
        std::sqrt(state->surface.size.x / state->surface.size.y);
    Vec3 low{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity()};
    Vec3 high{-low.x, -low.y, -low.z};
    for (std::size_t i = 0; i < POINTS; ++i) {
        const auto position = state->surface.points[i].position;
        const Vec3 point{static_cast<float>(position.x), static_cast<float>(position.y),
            static_cast<float>(position.z)};
        const Vec3 projected{paper_render_mesh_math::dot(right, {point.x * shape, point.y / shape, point.z}),
            paper_render_mesh_math::dot(up, {point.x * shape, point.y / shape, point.z}),
            paper_render_mesh_math::dot(light, {point.x * shape, point.y / shape, point.z})};
        low.x = std::min(low.x, projected.x); low.y = std::min(low.y, projected.y);
        low.z = std::min(low.z, projected.z); high.x = std::max(high.x, projected.x);
        high.y = std::max(high.y, projected.y); high.z = std::max(high.z, projected.z);
        const auto normal = paper_render_mesh_math::area_weighted_normal(
            std::span<const std::size_t>(adjacent[i].data(), adjacent_count[i]), face_normals);
        vertices[i] = {static_cast<float>(position.x), static_cast<float>(position.y),
            static_cast<float>(position.z), static_cast<float>(normal.x),
            static_cast<float>(normal.y), static_cast<float>(normal.z)};
    }
    const double pad = std::max(.01, static_cast<double>(state->surface.thickness) * 4);
    const std::array<float, 24> block{
        static_cast<float>(right.x), static_cast<float>(right.y), static_cast<float>(right.z), 0,
        static_cast<float>(up.x), static_cast<float>(up.y), static_cast<float>(up.z), 0,
        static_cast<float>(light.x), static_cast<float>(light.y), static_cast<float>(light.z), 0,
        static_cast<float>((low.x + high.x) * .5), static_cast<float>((low.y + high.y) * .5),
        static_cast<float>((high.x - low.x) * .5 + pad), static_cast<float>((high.y - low.y) * .5 + pad),
        static_cast<float>(low.z - pad), static_cast<float>(high.z + pad),
        std::max(.0001F, state->surface.thickness),
        static_cast<float>(std::clamp(state->surface.shadow_strength, 0.0, 1.0)) * .18F,
        std::clamp(state->surface.shading, 0.F, 1.F),
        std::clamp(state->surface.opacity, 0.F, 1.F),
        static_cast<float>(shape), static_cast<float>(1 / shape)};
    material.words = block;
    const Box bounds = paper_bounds(state->surface, capture);
    if (!is_usable(bounds) || bounds.x < -32 || bounds.y < -32 ||
        bounds.x + bounds.w > capture.w + 32 || bounds.y + bounds.h > capture.h + 32)
        return false;
    HyprimateWindowPoseResultV1 pose{};
    pose.bounds[0] = bounds.x; pose.bounds[1] = bounds.y;
    pose.bounds[2] = bounds.w; pose.bounds[3] = bounds.h;
    return hyprimate_window_stage_output(0, vertices.data(), sizeof(vertices)) == 0 &&
           hyprimate_window_stage_output(1, &material, sizeof(material)) == 0 &&
           hyprimate_window_pose_result(&pose) == 0 &&
           paper_interaction_handoff::encode(state->surface, observation.tick, handoff) &&
           hyprimate_worker_stage_handoff(handoff.data(), handoff.size()) == 0;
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

extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    state = new (storage) State{};
    return 0;
}
extern "C" HYPRIMATE_ENTRY("observe") std::int32_t observe() {
    HyprimateWindowObservationV1 o{};
    if (!state || hyprimate_window_observation(&o) != 0 || !geometry(o) ||
        !std::isfinite(o.delta_s) || o.delta_s < 0 || !configure(*state)) return -1;
    HyprimateWindowStepResultV1 result{};
    if ((o.flags & HYPRIMATE_WINDOW_DYING) || !(o.flags & HYPRIMATE_WINDOW_MOVEMENT_ENABLED)) {
        result.status = HYPRIMATE_WINDOW_DECLINE;
    } else {
        state->active = state->interaction.advance(state->surface, state->params, step(o, o.delta_s));
        result.status = state->active ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE;
    }
    return hyprimate_window_step_result(&result);
}
extern "C" HYPRIMATE_ENTRY("project") std::int32_t project_window() {
    HyprimateWindowObservationV1 o{};
    if (!state || !state->active || hyprimate_window_observation(&o) != 0 || !geometry(o)) return -1;
    return project(o) ? 0 : -1;
}
