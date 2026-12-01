#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <optional>

#include "hyprimate_window_worker_v1.h"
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

struct Checkpoint {
    std::uint64_t serial = 0;
    PaperInteraction::Snapshot interaction{};
    paper_interaction_handoff::V3Buffer handoff{};
};
struct State {
    PaperInteraction interaction;
    PaperSurface surface;
    PaperInteractionParams params;
    double width = 0, height = 0;
    std::array<std::uint32_t, 6> parameter_words{};
    std::uint64_t serial = 0;
    std::array<Checkpoint, 8> checkpoints{};
};
alignas(State) std::byte storage[sizeof(State)];
State *state = nullptr;
std::array<Vertex, POINTS> vertices{};
std::array<Vec3, FACES> face_normals{};
std::array<std::array<std::size_t, 6>, POINTS> adjacent{};
std::array<std::size_t, POINTS> adjacent_count{};
Material material{};
alignas(8) paper_interaction_handoff::V3Buffer handoff{};

Box box(const double (&values)[4]) { return {values[0], values[1], values[2], values[3]}; }

// The manifest's parameter bank is ordered by name.
bool parameters(std::array<std::uint32_t, 6> &words) {
    for (std::uint32_t index = 0; index < words.size(); ++index) {
        HyprimateParameterV1 parameter{};
        const auto type = index == 4 ? HYPRIMATE_INT : HYPRIMATE_FLOAT;
        if (hyprimate_parameter(index, &parameter) != 0 || parameter.type != type)
            return false;
        words[index] = parameter.words[0];
        if (index == 4) {
            if (words[index] > 1) return false;
        } else {
            const float value = std::bit_cast<float>(words[index]);
            if (!std::isfinite(value) || value < 0 || value > 1) return false;
        }
    }
    return true;
}

void configure(State &value, const std::array<std::uint32_t, 6> &words) {
    value.parameter_words = words;
    // Native configuration stores these values as floats before preparing
    // the double-precision interaction parameters.
    value.params.stiffness = .75F;
    value.params.inertia = .45F;
    value.params.settle_damping = .8F;
    value.params.flutter = {.air_resistance = .65F, .intensity = .5F,
        .frequency = 1.2F, .lift = .3F, .torsion = .4F};
    value.params.glide.corner_lift = std::bit_cast<float>(words[0]);
    value.params.glide.edge_curl = std::bit_cast<float>(words[1]);
    value.params.glide.friction = std::bit_cast<float>(words[2]);
    value.params.glide.shadow_separation = std::bit_cast<float>(words[3]);
    value.params.style = words[4] == 0 ? PaperMoveStyle::Flutter : PaperMoveStyle::Glide;
    value.surface.shading = std::bit_cast<float>(words[5]);
}

bool project(const HyprimateWindowObservationV1 &observation) {
    const Box capture = box(observation.capture);
    const Box body = box(observation.body);
    const double target_width = capture.w + 64, target_height = capture.h + 64;
    if (!is_usable(capture) || capture.w != state->width || capture.h != state->height ||
        state->surface.points.size() != POINTS || state->surface.faces.size() != FACES ||
        observation.scale != 1.0 || std::floor(capture.w) != capture.w ||
        std::floor(capture.h) != capture.h || !is_usable(body) ||
        std::floor(body.x) != body.x || std::floor(body.y) != body.y ||
        std::floor(body.w) != body.w || std::floor(body.h) != body.h ||
        target_width > 1024 || target_height > 1024) {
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
    if (!is_usable(bounds)) return false;
    HyprimateWindowPoseResultV1 pose{};
    pose.bounds[0] = bounds.x; pose.bounds[1] = bounds.y;
    pose.bounds[2] = bounds.w; pose.bounds[3] = bounds.h;
    return hyprimate_window_stage_output(0, vertices.data(), sizeof(vertices)) == 0 &&
           hyprimate_window_stage_output(1, &material, sizeof(material)) == 0 &&
           hyprimate_window_pose_result(&pose) == 0 &&
           paper_interaction_handoff::encode(state->surface, state->serial, state->interaction.snapshot(), handoff) &&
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

extern "C" HYPRIMATE_ENTRY("simulate") std::int32_t simulate() {
    HyprimateWindowWorkerJobV1 job{};
    if (hyprimate_worker_job(&job) != 0 || job.reserved != 0 ||
        !std::isfinite(job.advance_s) || job.advance_s < 0 || job.advance_s > 0.05 ||
        job.observation.delta_s != 0) {
        return -1;
    }
    HyprimateWindowWorkerPublicationV3 publication{};
    if (hyprimate_worker_publication(&publication) != 0 || publication.reserved ||
        publication.open_to_close || publication.publish_eligible > 1) return -1;
    const auto &observation = job.observation;
    if (job.op == HYPRIMATE_WINDOW_WORKER_BEGIN) {
        std::array<std::uint32_t, 6> words{};
        if (state || job.advance_s != 0 || !is_usable(box(observation.capture)) ||
            !parameters(words)) return -1;
        state = new (storage) State{};
        state->width = observation.capture[2];
        state->height = observation.capture[3];
        configure(*state, words);
        state->serial = job.serial;
        const auto received = hyprimate_worker_read_handoff(handoff.data(), handoff.size());
        std::uint64_t serial = 0;
        if (hyprimate_worker_scene_serial(&serial) != 0 || received < 0 || received > 1 ||
            (received == 1 && serial)) return -1;
        if (received == 0) {
            std::optional<PaperInteraction::Snapshot> snapshot;
            if (!serial || !paper_interaction_handoff::decode(handoff, serial, state->surface, snapshot) ||
                !snapshot || !state->interaction.restore(*snapshot)) return -1;
        } else {
            auto initial = step(observation, 0);
            initial.motion.reset();
            state->interaction.advance(state->surface, state->params, initial);
        }
    } else if (job.op == HYPRIMATE_WINDOW_WORKER_ADVANCE) {
        std::array<std::uint32_t, 6> words{};
        if (!state || job.serial <= state->serial || job.advance_s < 0 ||
            observation.capture[2] != state->width || observation.capture[3] != state->height ||
            (observation.motion_flags & HYPRIMATE_WINDOW_RESIZED) ||
            !parameters(words) || words != state->parameter_words) return -1;
        if (publication.rollback_serial) {
            Checkpoint *checkpoint = nullptr;
            for (auto &entry : state->checkpoints)
                if (entry.serial == publication.rollback_serial) { checkpoint = &entry; break; }
            if (!checkpoint) return -1;
            PaperSurface restored;
            std::optional<PaperInteraction::Snapshot> decoded;
            if (!paper_interaction_handoff::decode(checkpoint->handoff, checkpoint->serial,
                    restored, decoded) || !decoded ||
                !state->interaction.restore(checkpoint->interaction)) return -1;
            state->surface = std::move(restored);
            handoff = checkpoint->handoff;
            state->serial = checkpoint->serial;
        }
        for (auto &entry : state->checkpoints)
            if (entry.serial && publication.retain_from_serial &&
                entry.serial < publication.retain_from_serial) entry.serial = 0;
        state->serial = job.serial;
        if (!state->interaction.advance(
                state->surface, state->params, step(observation, job.advance_s))) {
            const HyprimateWindowWorkerResultV1 result{HYPRIMATE_WINDOW_WORKER_COMPLETE, 0};
            return hyprimate_worker_result(&result);
        }
    } else {
        return -1;
    }
    if (!project(observation)) return -1;
    if (publication.publish_eligible) {
        for (auto &entry : state->checkpoints)
            if (entry.serial == job.serial) {
                entry.interaction = state->interaction.snapshot();
                entry.handoff = handoff;
                break;
            } else if (!entry.serial) {
                entry.serial = job.serial;
                entry.interaction = state->interaction.snapshot();
                entry.handoff = handoff;
                break;
            }
    }
    const HyprimateWindowWorkerResultV1 result{HYPRIMATE_WINDOW_WORKER_POSE, 0};
    return hyprimate_worker_result(&result);
}
