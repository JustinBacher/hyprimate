#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <new>
#include <numbers>
#include <vector>

#include "hyprimate_window_v1.h"
#include "parameter_indices.hpp"
#include "projection.hpp"

using namespace hyprimate;

namespace {
    // Guest policy rejections are distinct from -1 (failed imports or output publication).
    // These statuses identify the unsupported contract at the failing observation.
    enum Rejection : std::int32_t {
        TransitionMode = -10,
        Continuity = -11,
        CaptureChanged = -12,
        BodyChanged = -13,
        ScreenChanged = -14,
        CaptureGeometry = -15,
        EdgeUnavailable = -17,
        EdgeEmpty = -18,
        Duration = -22,
        ModelInactive = -23
    };
    struct State {
        Swarm swarm;
        SwarmParams params{};
        std::array<SpriteFrame, 8> frames{};
        double core_share = 0;
        swarm_projection::Projection meshes;
        std::uint32_t lone_sides = 15;
        std::uint32_t event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
        double scale = 0;
        Box placement_capture{}, placement_body{}, placement_screen{};
        bool begun = false;
    };
    alignas(State) std::byte state_storage[sizeof(State)];
    State *state;

    Box box(const double (&values)[4]) {
        return {values[0], values[1], values[2], values[3]};
    }
    bool same_box(const Box &a, const Box &b) {
        return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
    }
    bool fixed_capture(
        const HyprimateWindowObservationV1 &observation, const double (&capture)[4]) {
        const double scale = observation.scale;
        const double x = (capture[0] - observation.screen[0]) * scale;
        const double y = (capture[1] - observation.screen[1]) * scale;
        const double width = capture[2] * scale;
        const double height = capture[3] * scale;
        return std::isfinite(scale) && scale > 0 && is_usable(box(capture)) && width > 0 &&
               height > 0 && std::isfinite(x) && std::isfinite(y) && std::isfinite(width) &&
               std::isfinite(height);
    }
    void remember_placement(
        const double (&capture)[4], const double (&body)[4], const double (&screen)[4]) {
        state->placement_capture = box(capture);
        state->placement_body = box(body);
        state->placement_screen = box(screen);
    }
    std::int32_t placement_error(const HyprimateWindowObservationV1 &observation) {
        if (!same_box(box(observation.capture), state->placement_capture)) return CaptureChanged;
        if (!same_box(box(observation.body), state->placement_body)) return BodyChanged;
        if (!same_box(box(observation.screen), state->placement_screen)) return ScreenChanged;
        return 0;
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
    bool encoded_double(std::uint32_t index, double &result) {
        HyprimateParameterV1 wire{};
        if (!parameter(index, HYPRIMATE_VEC4, wire)) return false;
        std::uint64_t bits = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const float chunk = std::bit_cast<float>(wire.words[i]);
            if (!std::isfinite(chunk) || chunk < 0 || chunk > 65535 || std::floor(chunk) != chunk)
                return false;
            bits |= std::uint64_t(static_cast<std::uint32_t>(chunk)) << (16 * i);
        }
        result = std::bit_cast<double>(bits);
        return std::isfinite(result);
    }
    bool read_sprite() {
        if (!encoded_double(PARAM_SPRITE_CORE_SHARE, state->core_share)) return false;
        constexpr std::array frame_slots{std::array{PARAM_SPRITE_FRAME_0_CENTRE_X,
                                             PARAM_SPRITE_FRAME_0_CENTRE_Y,
                                             PARAM_SPRITE_FRAME_0_CORE,
                                             PARAM_SPRITE_FRAME_0_REACH},
            std::array{PARAM_SPRITE_FRAME_1_CENTRE_X,
                PARAM_SPRITE_FRAME_1_CENTRE_Y,
                PARAM_SPRITE_FRAME_1_CORE,
                PARAM_SPRITE_FRAME_1_REACH},
            std::array{PARAM_SPRITE_FRAME_2_CENTRE_X,
                PARAM_SPRITE_FRAME_2_CENTRE_Y,
                PARAM_SPRITE_FRAME_2_CORE,
                PARAM_SPRITE_FRAME_2_REACH},
            std::array{PARAM_SPRITE_FRAME_3_CENTRE_X,
                PARAM_SPRITE_FRAME_3_CENTRE_Y,
                PARAM_SPRITE_FRAME_3_CORE,
                PARAM_SPRITE_FRAME_3_REACH},
            std::array{PARAM_SPRITE_FRAME_4_CENTRE_X,
                PARAM_SPRITE_FRAME_4_CENTRE_Y,
                PARAM_SPRITE_FRAME_4_CORE,
                PARAM_SPRITE_FRAME_4_REACH},
            std::array{PARAM_SPRITE_FRAME_5_CENTRE_X,
                PARAM_SPRITE_FRAME_5_CENTRE_Y,
                PARAM_SPRITE_FRAME_5_CORE,
                PARAM_SPRITE_FRAME_5_REACH},
            std::array{PARAM_SPRITE_FRAME_6_CENTRE_X,
                PARAM_SPRITE_FRAME_6_CENTRE_Y,
                PARAM_SPRITE_FRAME_6_CORE,
                PARAM_SPRITE_FRAME_6_REACH},
            std::array{PARAM_SPRITE_FRAME_7_CENTRE_X,
                PARAM_SPRITE_FRAME_7_CENTRE_Y,
                PARAM_SPRITE_FRAME_7_CORE,
                PARAM_SPRITE_FRAME_7_REACH}};
        static_assert(frame_slots.size() == std::tuple_size_v<decltype(state->frames)>);
        for (std::uint32_t i = 0; i < state->frames.size(); ++i) {
            auto &frame = state->frames[i];
            const auto [x, y, core, reach] = frame_slots[i];
            if (!encoded_double(x, frame.centre.x) || !encoded_double(y, frame.centre.y) ||
                !encoded_double(core, frame.core) || !encoded_double(reach, frame.reach))
                return false;
        }
        return true;
    }
    bool read_params() {
        std::uint32_t count = 0;
        auto &params = state->params;
        if (!integer(PARAM_COUNT, count) || count < 1 || count > SWARM_MAX_AGENTS ||
            !integer(PARAM_LONE_WINDOW_SIDES, state->lone_sides) || state->lone_sides > 15 ||
            !number(PARAM_COHESION, params.cohesion) ||
            !number(PARAM_RESPONSIVENESS, params.responsiveness) ||
            !number(PARAM_SEPARATION, params.separation) ||
            !number(PARAM_SETTLING, params.settling) || !number(PARAM_SPEED, params.speed) ||
            !number(PARAM_STAGGER, params.stagger) || !number(PARAM_VARIATION, params.variation) ||
            !number(PARAM_WANDER, params.wander))
            return false;
        params.count = static_cast<int>(count);
        return true;
    }
    EdgeSet allowed_sides(std::uint32_t wire, std::uint32_t lone_sides) {
        EdgeSet sides;
        if (wire & HYPRIMATE_WINDOW_EDGE_SIDES_ALONE) {
            if (lone_sides & (1U << 0)) sides.add(Edge::Top);
            if (lone_sides & (1U << 1)) sides.add(Edge::Bottom);
            if (lone_sides & (1U << 2)) sides.add(Edge::Left);
            if (lone_sides & (1U << 3)) sides.add(Edge::Right);
        } else {
            if (wire & HYPRIMATE_WINDOW_EDGE_SIDES_LEFT) sides.add(Edge::Left);
            if (wire & HYPRIMATE_WINDOW_EDGE_SIDES_RIGHT) sides.add(Edge::Right);
            if (wire & HYPRIMATE_WINDOW_EDGE_SIDES_TOP) sides.add(Edge::Top);
            if (wire & HYPRIMATE_WINDOW_EDGE_SIDES_BOTTOM) sides.add(Edge::Bottom);
        }
        return sides;
    }
    std::uint32_t float_word(float value) {
        return std::bit_cast<std::uint32_t>(value);
    }
    HyprimateParameterV1 int_value(std::uint32_t value) {
        return {HYPRIMATE_INT, 0, {value, 0, 0, 0}};
    }
    template <typename T>
    int stage(std::uint32_t slot, const std::vector<T> &data) {
        return hyprimate_window_stage_output(slot,
            data.empty() ? nullptr : data.data(),
            static_cast<std::uint32_t>(data.size() * sizeof(T)));
    }
}  // namespace

extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    state = new (state_storage) State{};
    return 0;
}

std::int32_t begin_event(const HyprimateWindowObservationV1 &observation) {
    const bool retained = observation.flags & HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY;
    if (!(observation.flags & HYPRIMATE_WINDOW_EVENT_ENTRY)) return TransitionMode;
    if ((state->begun && (!retained || observation.previous_event != state->event)) ||
        (!state->begun && retained))
        return Continuity;
    if (!read_params()) return -1;
    if (!state->begun && !read_sprite()) return -1;
    if (observation.event == HYPRIMATE_MOVE) {
        // A retained Open-to-Move changes the native routing, not just the event label.
        if (state->begun) return TransitionMode;
        constexpr auto translated = HYPRIMATE_WINDOW_MOTION_SAMPLE | HYPRIMATE_WINDOW_TRANSLATED;
        if ((observation.motion_flags & translated) != translated) return TransitionMode;
        if (!fixed_capture(observation, observation.capture) ||
            !fixed_capture(observation, observation.motion_from_capture) ||
            !fixed_capture(observation, observation.motion_capture))
            return CaptureGeometry;
        state->swarm.begin_movement(state->params,
            observation.acquisition_seed,
            {.capture = box(observation.motion_from_capture),
                .body = box(observation.motion_from_body),
                .screen = box(observation.screen)});
        remember_placement(
            observation.motion_from_capture, observation.motion_from_body, observation.screen);
    } else if (observation.event == HYPRIMATE_OPEN || observation.event == HYPRIMATE_CLOSE) {
        const bool closing = observation.event == HYPRIMATE_CLOSE;
        if (state->begun) {
            if (!closing || (state->event != HYPRIMATE_OPEN && state->event != HYPRIMATE_MOVE))
                return TransitionMode;
            // Tiling can resize a window after Open placed its creatures. The
            // model continues loose agents from where they are toward the new
            // Close geometry, which begin() records as the placement below.
        }
        if (observation.requested_duration_s == 0 ||
            (observation.requested_duration_s < 0 && observation.requested_duration_s != -0.001))
            return Duration;
        if (!fixed_capture(observation, closing ? observation.capture : observation.rest_capture))
            return CaptureGeometry;
        const auto reported = hyprimate_window_edge_sides();
        if (reported < 0) return -1;
        if (!(reported & HYPRIMATE_WINDOW_EDGE_SIDES_AVAILABLE)) return EdgeUnavailable;
        const auto sides = allowed_sides(static_cast<std::uint32_t>(reported), state->lone_sides);
        if (sides.empty()) return EdgeEmpty;
        const auto &capture = closing ? observation.capture : observation.rest_capture;
        const auto &body = closing ? observation.body : observation.goal_body;
        state->swarm.begin(closing ? Transition::Close : Transition::Open,
            state->params,
            observation.event_seed,
            {.capture = box(capture), .body = box(body), .screen = box(observation.screen)},
            sides,
            observation.requested_duration_s == -0.001 ? -1.0
                                                       : observation.requested_duration_s * 1000.0);
        remember_placement(capture, body, observation.screen);
    } else
        return TransitionMode;
    if (!state->swarm.active()) return ModelInactive;
    state->scale = observation.scale;
    state->event = observation.event;
    state->begun = true;
    return 0;
}

extern "C" HYPRIMATE_ENTRY("observe") std::int32_t observe() {
    HyprimateWindowObservationV1 observation{};
    if (!state || hyprimate_window_observation(&observation) != 0) return -1;
    const bool entering = !state->begun || observation.event != state->event;
    if (entering) {
        if (const auto error = begin_event(observation)) return error;
    }
    if (!std::isfinite(observation.scale) || observation.scale <= 0) return CaptureGeometry;
    state->scale = observation.scale;
    if (observation.event == HYPRIMATE_CLOSE) {
        if (!fixed_capture(observation, observation.capture)) return CaptureGeometry;
        if (const auto error = placement_error(observation)) return error;
    }
    if (observation.event == HYPRIMATE_OPEN) {
        // Native keeps the Open solver while motion re-cuts its tile homes.
        // Rest-only updates do not move it. Close latches its own capture placement.
        if (observation.motion_flags & HYPRIMATE_WINDOW_MOTION_SAMPLE) {
            if (!fixed_capture(observation, observation.motion_capture)) return CaptureGeometry;
            state->swarm.update_movement({.capture = box(observation.motion_capture),
                .body = box(observation.motion_body),
                .screen = box(observation.screen)});
            remember_placement(
                observation.motion_capture, observation.motion_body, observation.screen);
        }
    }
    if (observation.event == HYPRIMATE_MOVE) {
        // begin_event already read this immutable observation's parameter bank.
        if (!entering && !read_params()) return -1;
        if (!(observation.flags & HYPRIMATE_WINDOW_MOVEMENT_ENABLED)) {
            HyprimateWindowStepResultV1 result{};
            result.status = HYPRIMATE_WINDOW_COMPLETE;
            return hyprimate_window_step_result(&result);
        }
        if (!fixed_capture(observation, observation.capture)) return CaptureGeometry;
        if (observation.motion_flags & HYPRIMATE_WINDOW_MOTION_SAMPLE) {
            if (!fixed_capture(observation, observation.motion_from_capture) ||
                !fixed_capture(observation, observation.motion_capture))
                return CaptureGeometry;
            state->swarm.update_movement({.capture = box(observation.motion_capture),
                .body = box(observation.motion_body),
                .screen = box(observation.screen)});
            remember_placement(
                observation.motion_capture, observation.motion_body, observation.screen);
        }
        state->swarm.set_movement_params(state->params);
    }
    const bool active = state->swarm.advance(observation.delta_s,
        (observation.flags & HYPRIMATE_WINDOW_MOVEMENT_ENABLED) &&
            (observation.flags & HYPRIMATE_WINDOW_MOVE_HELD));
    HyprimateWindowStepResultV1 result{};
    result.status = active ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE;
    if (active && observation.event == HYPRIMATE_OPEN &&
        (observation.flags & HYPRIMATE_WINDOW_EVENT_ENTRY)) {
        result.action = HYPRIMATE_WINDOW_DRIVE;
        for (unsigned i = 0; i < 4; ++i) result.body[i] = observation.goal_body[i];
    }
    return hyprimate_window_step_result(&result);
}

extern "C" HYPRIMATE_ENTRY("project") std::int32_t project() {
    HyprimateWindowObservationV1 observation{};
    if (!state || !state->begun || hyprimate_window_observation(&observation) != 0 ||
        observation.event != state->event)
        return -1;
    // Native projects the current painted capture, not a later rest-only update.
    const auto &capture = observation.capture;
    if (observation.scale != state->scale || !fixed_capture(observation, capture))
        return CaptureGeometry;
    const double width = capture[2] * observation.scale;
    const double height = capture[3] * observation.scale;
    const Box source{0, 0, width, height};
    auto &meshes = state->meshes;
    constexpr double forward = -0.5 * std::numbers::pi;
    swarm_projection::fill(state->swarm,
        state->frames,
        forward,
        1.0,
        state->core_share,
        source,
        source,
        {0, 0},
        {width, height},
        meshes);
    if (meshes.mask.size() > 400 || meshes.creatures.size() > 400 ||
        meshes.walking_cut.size() > 1600 || meshes.content.size() > 12 ||
        meshes.pieces.size() > 401 || meshes.bodies.size() > SWARM_MAX_AGENTS)
        return -1;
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
    const bool standing_present =
        std::ranges::any_of(state->swarm.agents(), swarm_geometry::visible_standing);
    // Publish the same ordered values with one bounded SDK crossing, not eleven.
    std::array<HyprimateParameterV1, PASS_PROJECT_PARAMETER_COUNT> values{};
    values[PASS_PROJECT_BODY_COUNT] = int_value(meshes.bodies.size());
    values[PASS_PROJECT_CONTENT_COUNT] = int_value(meshes.content.size());
    values[PASS_PROJECT_CREATURE_COUNT] = int_value(meshes.creatures.size());
    values[PASS_PROJECT_CUT_COUNT] = int_value(meshes.walking_cut.size());
    values[PASS_PROJECT_CORNER_RADIUS] = {
        HYPRIMATE_FLOAT, 0, {float_word(meshes.corner_radius), 0, 0, 0}};
    values[PASS_PROJECT_LAYER_DATA] = {HYPRIMATE_VEC4,
        0,
        {float_word(size.x),
            float_word(size.y),
            float_word(meshes.standing_at),
            float_word(meshes.smoothing_radius)}};
    values[PASS_PROJECT_MASK_COUNT] = int_value(meshes.mask.size());
    values[PASS_PROJECT_PIECE_COUNT] = int_value(meshes.pieces.size());
    values[PASS_PROJECT_STANDING_PRESENT] = int_value(standing_present ? 1 : 0);
    values[PASS_PROJECT_SMOOTHING_PRESENT] = int_value(meshes.smoothing_radius > 0.0 ? 1 : 0);
    values[PASS_PROJECT_OUTPUT_INVERSE_SIZE] = {
        HYPRIMATE_VEC2, 0, {float_word(1.0 / source.w), float_word(1.0 / source.h), 0, 0}};
    return stage(0, meshes.mask) || stage(1, meshes.walking_cut) || stage(2, meshes.creatures) ||
           stage(3, meshes.content) || stage(4, meshes.pieces) || stage(5, meshes.bodies) ||
           hyprimate_set_parameters(0, values.data(), static_cast<std::uint32_t>(values.size())) ||
           hyprimate_window_pose_result(&pose);
}
