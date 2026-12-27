#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <new>
#include <optional>
#include <span>

#include "hyprimate_window_v1.h"
#include "parameter_indices.hpp"
#include "window/liquid/LiquidLifecycle.hpp"

using namespace hyprimate;

namespace {
    static_assert(LIQUID_LATTICE_VERTEX_COUNT == 1089);
    static_assert(LIQUID_RENDER_VERTEX_COUNT == 6144);
    static_assert(LIQUID_MENISCUS_VERTEX_COUNT == 576);
    static_assert(sizeof(LiquidVertex) == 16);
    static_assert(sizeof(std::array<LiquidVertex, LIQUID_LATTICE_VERTEX_COUNT>) == 17424);
    static_assert(sizeof(std::array<LiquidVertex, LIQUID_MENISCUS_VERTEX_COUNT>) == 9216);

    struct Tunings {
        LiquidParams movement{};
        TransitionParams open{}, close{};
        double movement_strength = 0.65, open_strength = 0.65, close_strength = 0.65;
        double emerge_drag = 0.5;
        bool splash = true;
        HyprimateParameterV1 open_color{}, close_color{};
    };
    alignas(LiquidLifecycle) std::byte lifecycle_storage[sizeof(LiquidLifecycle)];
    LiquidLifecycle *lifecycle = nullptr;
    Tunings tuning;
    std::array<LiquidVertex, LIQUID_LATTICE_VERTEX_COUNT> surface;
    std::array<LiquidVertex, LIQUID_MENISCUS_VERTEX_COUNT> meniscus;

    Box box(const double (&v)[4]) {
        return {v[0], v[1], v[2], v[3]};
    }
    void store_box(double (&out)[4], const Box &b) {
        out[0] = b.x;
        out[1] = b.y;
        out[2] = b.w;
        out[3] = b.h;
    }
    std::optional<EdgeFrame> frame(const HyprimateWindowObservationV1 &o) {
        Edge edge;
        switch (o.edge) {
            case HyprimateWindowEdgeTop:
                edge = Edge::Top;
                break;
            case HyprimateWindowEdgeBottom:
                edge = Edge::Bottom;
                break;
            case HyprimateWindowEdgeLeft:
                edge = Edge::Left;
                break;
            case HyprimateWindowEdgeRight:
                edge = Edge::Right;
                break;
            default:
                return std::nullopt;
        }
        return EdgeFrame{edge,
            o.edge_frame[0],
            o.edge_frame[1],
            o.edge_frame[2],
            o.edge_frame[3],
            o.edge_frame[4],
            o.edge_frame[5]};
    }
    bool get(std::uint32_t index, std::uint32_t type, HyprimateParameterV1 &value) {
        return hyprimate_parameter(index, &value) == 0 && value.type == type;
    }
    bool number(std::uint32_t index, double &value) {
        HyprimateParameterV1 wire{};
        if (!get(index, HyprimateFloat, wire)) return false;
        value = std::bit_cast<float>(wire.words[0]);
        return true;
    }
    bool boolean(std::uint32_t index, bool &value) {
        HyprimateParameterV1 wire{};
        if (!get(index, HyprimateBool, wire)) return false;
        value = wire.words[0] != 0;
        return true;
    }
    bool read_tunings(double duration_s) {
        bool natural;
        if (!get(PARAM_CLOSE_COLOR, HyprimateVeC4, tuning.close_color) ||
            !number(PARAM_CLOSE_ELASTICITY, tuning.close.elasticity) ||
            !number(PARAM_CLOSE_MOMENTUM, tuning.close.momentum) ||
            !boolean(PARAM_CLOSE_SPLASH, tuning.splash) ||
            !number(PARAM_CLOSE_STRENGTH, tuning.close_strength) ||
            !number(PARAM_EMERGE_DRAG, tuning.emerge_drag) ||
            !number(PARAM_MOVEMENT_ELASTICITY, tuning.movement.elasticity) ||
            !number(PARAM_MOVEMENT_MOMENTUM, tuning.movement.momentum) ||
            !number(PARAM_MOVEMENT_STRENGTH, tuning.movement_strength) ||
            !number(PARAM_MOVEMENT_VARIATION, tuning.movement.variation) ||
            !number(PARAM_MOVEMENT_VISCOSITY, tuning.movement.viscosity) ||
            !boolean(PARAM_NATURAL_TIMING, natural) ||
            !get(PARAM_OPEN_COLOR, HyprimateVeC4, tuning.open_color) ||
            !number(PARAM_OPEN_ELASTICITY, tuning.open.elasticity) ||
            !number(PARAM_OPEN_MOMENTUM, tuning.open.momentum) ||
            !number(PARAM_OPEN_STRENGTH, tuning.open_strength))
            return false;
        tuning.open.duration_ms = tuning.close.duration_ms = natural ? -1.0 : duration_s * 1000.0;
        return true;
    }
    int set_int(std::uint32_t slot, std::uint32_t count) {
        const HyprimateParameterV1 value{HyprimateInt, 0, {count, 0, 0, 0}};
        return hyprimate_set_parameter(slot, &value);
    }
}  // namespace

extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    HyprimateWindowObservationV1 o{};
    if (hyprimate_window_observation(&o) || !read_tunings(o.requested_duration_s)) return -1;
    lifecycle = new (lifecycle_storage) LiquidLifecycle(tuning.movement, o.acquisition_seed);
    return 0;
}

extern "C" HYPRIMATE_ENTRY("observe") std::int32_t observe() {
    HyprimateWindowObservationV1 o{};
    if (!lifecycle || hyprimate_window_observation(&o)) return -1;
    HyprimateWindowStepResultV1 result{};
    if (o.flags & HyprimateWindowEventEntry) {
        if (!read_tunings(o.requested_duration_s)) return -1;
        if (o.event == HyprimateOpen) {
            const auto edge = frame(o);
            if (!edge || !lifecycle->begin_open(*edge, tuning.open, tuning.open_strength))
                return hyprimate_window_step_result(&result);
        } else if (o.event == HyprimateClose) {
            const auto close = lifecycle->begin_close(box(o.body),
                box(o.goal_body),
                frame(o),
                tuning.close,
                tuning.close_strength,
                tuning.splash);
            if (close != LiquidClose::Owned) {
                result.status =
                    close == LiquidClose::Native ? HyprimateWindowNative : HyprimateWindowDecline;
                return hyprimate_window_step_result(&result);
            }
        } else {
            constexpr auto translatedSample =
                HyprimateWindowMotionSample | HyprimateWindowTranslated;
            const bool translated = (o.motion_flags & translatedSample) == translatedSample;
            if (!liquid_starts_motion(translated && (o.flags & HyprimateWindowMovementEnabled),
                    {tuning.movement_strength}) &&
                !lifecycle->transition.active() && lifecycle->mesh.settled())
                return hyprimate_window_step_result(&result);
        }
    }
    const Box body = box(o.body), capture = box(o.capture), rest = box(o.rest_capture);
    const Box fromBody = box(o.motion_from_body), motionBody = box(o.motion_body);
    std::optional<LiquidTranslation> translation;
    if ((o.motion_flags & (HyprimateWindowMotionSample | HyprimateWindowTranslated)) ==
        (HyprimateWindowMotionSample | HyprimateWindowTranslated))
        translation.emplace(fromBody, motionBody);
    const auto step = lifecycle->advance({o.delta_s,
                                             body,
                                             capture,
                                             rest,
                                             translation,
                                             bool(o.flags & HyprimateWindowMovementEnabled),
                                             bool(o.flags & HyprimateWindowOpenEnabled)},
        tuning.movement,
        {tuning.movement_strength},
        {tuning.emerge_drag});
    result.status = step.running ? HyprimateWindowDraw : HyprimateWindowComplete;
    if (step.placement == LiquidPlacement::Drive) {
        result.action = HyprimateWindowDrive;
        store_box(result.body, step.body);
    } else if (step.placement == LiquidPlacement::Release) {
        result.action = HyprimateWindowRelease;
    }
    return hyprimate_window_step_result(&result);
}

extern "C" HYPRIMATE_ENTRY("project") std::int32_t project() {
    HyprimateWindowObservationV1 o{};
    if (!lifecycle || hyprimate_window_observation(&o)) return -1;
    const Box local{0, 0, o.capture[2], o.capture[3]};
    if (!is_usable(local)) return -1;
    const auto pose = lifecycle->fit_pose({local.w, local.h});
    const auto geometry = liquid_mesh_geometry(pose, local);
    const auto &visible = geometry.visible;
    const auto &under = geometry.meniscus;
    Box surface_extents;
    Box bounds = liquid_render_extents(pose, local, lifecycle->grid, geometry, &surface_extents);
    const bool drawSurface = !visible || !empty_box(intersect_boxes(surface_extents, *visible));
    const bool drawMeniscus = under && (!visible || !empty_box(intersect_boxes(*under, *visible)));
    expand_box(bounds, lifecycle->dying ? 16.0 : 4.0);
    if (visible) bounds = intersect_boxes(bounds, *visible);
    if (!is_usable(bounds)) return -1;
    HyprimateWindowPoseResultV1 result{};
    store_box(result.bounds, bounds);
    if (visible) {
        store_box(result.clip, bounds);
        result.flags = HyprimateWindowClipPresent;
    }
    if (drawSurface)
        write_liquid_render_lattice(pose,
            local,
            1.0,
            local,
            {0, 0},
            {local.w, local.h},
            lifecycle->grid,
            std::span<LiquidVertex, LIQUID_LATTICE_VERTEX_COUNT>{surface});
    if (drawMeniscus)
        write_liquid_meniscus_mesh(pose,
            local,
            1.0,
            local,
            std::span<LiquidVertex, LIQUID_MENISCUS_VERTEX_COUNT>{meniscus});
    HyprimateParameterV1 color = lifecycle->dying ? tuning.close_color : tuning.open_color;
    color.type = HyprimateVeC4;
    return hyprimate_window_stage_output(
               0, drawSurface ? surface.data() : nullptr, drawSurface ? sizeof(surface) : 0) ||
           hyprimate_window_stage_output(
               1, drawMeniscus ? meniscus.data() : nullptr, drawMeniscus ? sizeof(meniscus) : 0) ||
           set_int(PASS_PROJECT_SURFACE_COUNT, drawSurface ? LIQUID_RENDER_VERTEX_COUNT : 0) ||
           set_int(PASS_PROJECT_MENISCUS_COUNT, drawMeniscus ? LIQUID_MENISCUS_VERTEX_COUNT : 0) ||
           hyprimate_set_parameter(PASS_PROJECT_MENISCUS_COLOR, &color) ||
           hyprimate_window_pose_result(&result);
}
