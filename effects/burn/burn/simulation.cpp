#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>

#include "ground_record.hpp"
#include "hyprimate_continuation_v1.h"
#include "hyprimate_window_v1.h"
#include "parameter_indices.hpp"
#include "window/burn/BurnDynamics.hpp"
#include "window/burn/BurnParticleGeometry.hpp"

using namespace hyprimate;
namespace {
    struct Vertex {
        float x, y, z, u, v, local_u, local_v, nx, ny, nz, kind, heat, opacity, age;
    };
    // The flat quad and the 96x96 sheet grid are immutable GPU data (sheet-vertices.f32le); only
    // the detached debris is staged each frame.
    constexpr std::size_t GRID = 96;
    constexpr std::size_t SHEET_INDICES = GRID * GRID * 6;
    constexpr std::size_t MAX_DEBRIS =
        BurnSimulation::MAX_FRAGMENTS * 24 + BurnSimulation::MAX_PARTICLES * 6;
    constexpr std::size_t MAX_VERTICES = MAX_DEBRIS;
    static_assert(MAX_DEBRIS == 9216 && sizeof(Vertex) * MAX_VERTICES == 516096);
    BurnSimulation simulation;
    BurnParams params;
    std::array<Vertex, MAX_VERTICES> vertices;
    Box original, screen;
    double acquisition_scale = 0;
    Box movement_capture;
    std::array<float, 4> motion_heat{};  // left, top, right, bottom
    std::uint64_t movement_seed = 0;
    std::uint32_t movement_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
    bool movement_frame = false, moved_capture_valid = false;
    std::uint64_t last_open_tick = 0;
    std::uint32_t event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
    bool begun = false, positive_open = false;
    bool open_sliding = false;  // Open frames while the layout slides the window between pixels.

    Box box(const double (&v)[4]) {
        return {v[0], v[1], v[2], v[3]};
    }
    void update_motion_heat(const HyprimateWindowObservationV1 &o) {
        // The ground burns only where a receding edge reveals wallpaper. Heat the
        // moving edges too, including an expanding resize over other windows.
        for (auto &heat : motion_heat) heat = std::max(0.F, heat - float(o.delta_s / .18));
        if (!(o.motion_flags & HyprimateWindowMotionSample)) return;
        const auto from = box(o.motion_from_body), to = box(o.motion_body);
        const double dx = to.x - from.x, dy = to.y - from.y;
        const std::array travel{dx, dy, dx + to.w - from.w, dy + to.h - from.h};
        const double fullHeat = std::max(1., 320. * o.sample_s);
        const bool resize = o.event == HyprimateResize;
        for (unsigned i = 0; i < travel.size(); ++i) {
            // Left/top edges recede when they move inward (positive travel);
            // right/bottom when they move inward (negative travel). Growing
            // edges only heat on resize, where expansion also reveals ground.
            const bool receding = i < 2 ? travel[i] > 0 : travel[i] < 0;
            const bool growing = i < 2 ? travel[i] < 0 : travel[i] > 0;
            if (!receding && !(resize && growing)) continue;
            const auto speed = std::abs(travel[i]) / fullHeat;
            motion_heat[i] = std::max(motion_heat[i], float(std::min(1., std::sqrt(speed))));
        }
    }
    bool same(Box a, Box b) {
        return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
    }
    bool fixed(const HyprimateWindowObservationV1 &o, Box b) {
        const auto aligned = [](double value) {
            return std::isfinite(value) && std::abs(value - std::round(value)) < 1e-7;
        };
        return std::isfinite(o.scale) && o.scale > 0 && is_usable(b) &&
               aligned((b.x - o.screen[0]) * o.scale) && aligned((b.y - o.screen[1]) * o.scale) &&
               aligned(b.w * o.scale) && aligned(b.h * o.scale);
    }
    bool number(std::uint32_t slot, double &out) {
        HyprimateParameterV1 value{};
        if (hyprimate_parameter(slot, &value) != 0 || value.type != HyprimateFloat) return false;
        out = std::bit_cast<float>(value.words[0]);
        return std::isfinite(out);
    }
    bool integer(std::uint32_t slot, std::uint32_t &out) {
        HyprimateParameterV1 value{};
        if (hyprimate_parameter(slot, &value) != 0 || value.type != HyprimateInt) return false;
        out = value.words[0];
        return true;
    }
    int set_float(std::uint32_t slot, float value) {
        const HyprimateParameterV1 wire{
            HyprimateFloat, 0, {std::bit_cast<std::uint32_t>(value), 0, 0, 0}};
        return hyprimate_set_parameter(slot, &wire);
    }
    int set_int(std::uint32_t slot, std::uint32_t value) {
        const HyprimateParameterV1 wire{HyprimateInt, 0, {value, 0, 0, 0}};
        return hyprimate_set_parameter(slot, &wire);
    }
    int set_vec4(std::uint32_t slot, const std::array<float, 4> &value) {
        const HyprimateParameterV1 wire{HyprimateVeC4,
            0,
            {std::bit_cast<std::uint32_t>(value[0]),
                std::bit_cast<std::uint32_t>(value[1]),
                std::bit_cast<std::uint32_t>(value[2]),
                std::bit_cast<std::uint32_t>(value[3])}};
        return hyprimate_set_parameter(slot, &wire);
    }
    bool read_params(double duration) {
        std::uint32_t consume, direction;
        if (!(duration > 0) || !std::isfinite(duration) || !integer(PARAM_CONSUME, consume) ||
            consume > 1 || !integer(PARAM_DEBRIS_DIRECTION, direction) || direction > 3 ||
            !number(PARAM_CURL, params.curl) ||
            !number(PARAM_EMBER_DENSITY, params.ember_density) ||
            !number(PARAM_FRAGMENT_DENSITY, params.fragment_density) ||
            !number(PARAM_GRAVITY_STRENGTH, params.gravity_strength) ||
            !number(PARAM_HEALING_DURATION, params.healing_duration) ||
            !number(PARAM_SCORCH_LIFETIME, params.scorch_lifetime) ||
            !number(PARAM_SMOKE_DENSITY, params.smoke_density) ||
            !number(PARAM_VARIATION, params.variation) ||
            !number(PARAM_WIND_DIRECTION, params.wind_direction) ||
            !number(PARAM_WIND_STRENGTH, params.wind_strength))
            return false;
        params.duration = duration;
        params.consume = consume != 0;
        params.direction = static_cast<BurnDirection>(direction);
        return true;
    }
    bool stage_ground(const HyprimateWindowObservationV1 &o, const BurnFront &front) {
        const bool oracle = hyprimate_continuation_can_stage(0);
        const bool visual = o.event != HyprimateOpen && hyprimate_continuation_can_stage(1);
        if (!oracle && !visual) return true;
        if ((o.flags & (HyprimateWindowStalled | HyprimateWindowWorkspaceBypass |
                           HyprimateWindowWorkspaceMoving)) ||
            !(o.flags & HyprimateWindowWorkspaceVisible))
            return true;  // Continue the window timeline, but stage no observation.
        HyprimateContinuationObserveGeometryV1 geometry{};
        if (hyprimate_continuation_observe_geometry(&geometry)) return false;
        BurnGroundRecord r{};
        HyprimateParameterV1 color{};
        if (hyprimate_parameter(PARAM_FIRE_COLOR, &color) || color.type != HyprimateVeC4)
            return false;
        r.fire_color = std::bit_cast<std::array<float, 4>>(color.words);
        std::uint32_t finish;
        if (!integer(PARAM_FINISH, finish) || finish > 2) return false;
        r.finish = finish;
        r.event = o.event;
        r.flags = o.flags;
        r.motion_flags = o.motion_flags;
        r.seed_lo = static_cast<std::uint32_t>(front.seed);
        r.seed_hi = static_cast<std::uint32_t>(front.seed >> 32);
        const auto copy = [&](float *to, const double *from) {
            for (unsigned i = 0; i < 4; ++i)
                to[i] = static_cast<float>(from[i] + (i < 2 ? geometry.presentation_offset[i] : 0));
        };
        const double capture[] = {
            front.capture.x, front.capture.y, front.capture.w, front.capture.h};
        copy(r.capture, capture);
        if (o.motion_flags & HyprimateWindowMotionSample) {
            copy(r.from_capture, o.motion_from_body);
            copy(r.to_capture, o.motion_body);
        }
        r.progress = static_cast<float>(front.progress);
        r.sample_s = static_cast<float>(o.sample_s);
        r.elapsed_s = static_cast<float>(o.delta_s);
        r.variation = static_cast<float>(params.variation);
        r.front_width = static_cast<float>(params.front_width);
        r.fragment_density = static_cast<float>(params.fragment_density);
        r.smoke_density = static_cast<float>(params.smoke_density);
        r.ember_density = static_cast<float>(params.ember_density);
        r.wind_direction = static_cast<float>(params.wind_direction);
        r.wind_strength = static_cast<float>(params.wind_strength);
        r.gravity_strength = static_cast<float>(params.gravity_strength);
        r.scorch_lifetime = static_cast<float>(params.scorch_lifetime);
        r.healing_duration = static_cast<float>(params.healing_duration);
        return (!oracle || hyprimate_continuation_stage_records(0, &r, 1) == 0) &&
               (!visual || hyprimate_continuation_stage_records(1, &r, 1) == 0);
    }
}  // namespace

extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    simulation.reset();
    motion_heat = {};
    begun = false;
    positive_open = false;
    last_open_tick = 0;
    open_sliding = false;
    movement_frame = false;
    moved_capture_valid = false;
    event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
    return 0;
}
extern "C" HYPRIMATE_ENTRY("observe") std::int32_t observe() {
    HyprimateWindowObservationV1 o{};
    if (hyprimate_window_observation(&o) != 0 || o.event > HyprimateResize) return -1;
    if (begun && o.scale != acquisition_scale) return -1;
    movement_frame = false;
    if (o.event == HyprimateMove || o.event == HyprimateResize) {
        if (!(o.flags & HyprimateWindowMovementEnabled) ||
            (o.flags & (HyprimateWindowDying | HyprimateWindowStalled |
                           HyprimateWindowWorkspaceBypass | HyprimateWindowWorkspaceMoving)) ||
            !(o.flags & HyprimateWindowWorkspaceVisible) ||
            (o.motion_flags & HyprimateWindowWorkspaceShifted) || !is_usable(box(o.capture))) {
            HyprimateWindowStepResultV1 result{};
            result.status = HyprimateWindowDecline;
            return hyprimate_window_step_result(&result);
        }
        update_motion_heat(o);
        movement_capture = box(o.capture);
        movement_frame = true;
        moved_capture_valid = true;
        movement_event = o.event;
        if (!begun) event = o.event;
        if (simulation.initialized()) {
            simulation.advance(o.delta_s, movement_capture);
            movement_seed = simulation.front().seed;
            if (!stage_ground(o, simulation.front())) return -1;
        } else {
            if (!read_params(o.requested_duration_s)) return -1;
            movement_seed = o.acquisition_seed;
            const BurnFront front{movement_capture, 1, false, movement_seed};
            if (!stage_ground(o, front)) return -1;
        }
        HyprimateWindowStepResultV1 result{};
        result.status = HyprimateWindowDraw;
        return hyprimate_window_step_result(&result);
    }
    if (o.event == HyprimateOpen && !(o.flags & HyprimateWindowOpenEnabled)) {
        HyprimateWindowStepResultV1 result{};
        result.status = HyprimateWindowDecline;
        return hyprimate_window_step_result(&result);
    }
    const bool entry = o.flags & HyprimateWindowEventEntry;
    const bool retained = o.flags & HyprimateWindowRetainedEventEntry;
    if (entry || retained || o.event != HyprimateOpen) open_sliding = false;
    if (!begun || o.event != event) {
        if (!entry) return -31;
        if (!read_params(o.requested_duration_s)) return -32;
        if (!begun) {
            if (retained && (o.event != HyprimateClose ||
                                (event != HyprimateMove && event != HyprimateResize) ||
                                o.previous_event != event))
                return -33;
            original = o.event == HyprimateOpen ? box(o.rest_capture) : box(o.capture);
            screen = box(o.screen);
            if (!fixed(o, original)) return -34;
            acquisition_scale = o.scale;
            if (o.event == HyprimateOpen) {
                // Native Open never uses the close-only style or debris direction.
                params.consume = false;
                params.direction = BurnDirection::Natural;
                simulation.open(original, params, o.event_seed);
            } else {
                if (o.motion_flags & HyprimateWindowMotionSample) return -1;
                simulation.close(original, params, o.event_seed);
            }
            begun = simulation.initialized();
            if (!begun) return -35;
        } else {
            std::uint64_t promoted = 0;
            if (!retained || event != HyprimateOpen || o.event != HyprimateClose ||
                o.previous_event != HyprimateOpen || !positive_open ||
                hyprimate_window_last_promoted_tick(&promoted) != 0 || promoted != last_open_tick ||
                !same(original, box(o.capture)) || !same(screen, box(o.screen)) ||
                !fixed(o, box(o.capture)) || (o.motion_flags & HyprimateWindowMotionSample))
                return -1;
            simulation.close(original, params, o.event_seed);
        }
        event = o.event;
    } else if (event == HyprimateOpen && !entry && !retained && same(screen, box(o.screen)) &&
               is_usable(box(o.capture)) &&
               !(moved_capture_valid && same(movement_capture, box(o.capture)))) {
        // A tiling layout can slide the opening window. Mid-slide its capture
        // sits between pixels: keep burning at the last pixel-aligned geometry
        // (the pose is capture-relative, so it travels with the window). Once
        // it settles somewhere new, carry on there without restarting.
        open_sliding = !fixed(o, box(o.capture));
        if (!open_sliding) original = box(o.capture);
    } else if (entry || retained ||
               (!same(original, box(o.capture)) &&
                   !(event == HyprimateOpen && moved_capture_valid &&
                       same(movement_capture, box(o.capture)))) ||
               !same(screen, box(o.screen)) || !fixed(o, box(o.capture)) ||
               (o.motion_flags & HyprimateWindowMotionSample))
        return -36;
    simulation.advance(o.delta_s, open_sliding ? original : box(o.capture));
    if (event == HyprimateOpen) {
        last_open_tick = o.tick;
        positive_open |= o.delta_s > 0;
    }
    HyprimateWindowStepResultV1 result{};
    result.status = simulation.active() ? HyprimateWindowDraw : HyprimateWindowComplete;
    if (event == HyprimateOpen && result.status == HyprimateWindowDraw && entry) {
        result.action = HyprimateWindowDrive;
        std::copy(std::begin(o.goal_body), std::end(o.goal_body), result.body);
    }
    if (!stage_ground(o, simulation.front())) return -37;
    return hyprimate_window_step_result(&result);
}
extern "C" HYPRIMATE_ENTRY("project") std::int32_t project() {
    HyprimateWindowObservationV1 o{};
    if (hyprimate_window_observation(&o) != 0) return -1;
    if (begun && o.scale != acquisition_scale) return -1;
    if (movement_frame) {
        if (o.event != movement_event || !same(movement_capture, box(o.capture))) return -1;
    } else if (!begun || o.event != event || !same(screen, box(o.screen)) ||
               (!(event == HyprimateOpen && open_sliding) &&
                   ((!same(original, box(o.capture)) &&
                        !(event == HyprimateOpen && moved_capture_valid &&
                            same(movement_capture, box(o.capture)))) ||
                       !fixed(o, box(o.capture)))))
        return -1;
    const Box capture = box(o.capture), body = box(o.body);
    if (!is_usable(capture) || !is_usable(body)) return -1;
    const std::array<float, 4> bodyCapture{static_cast<float>((body.x - capture.x) / capture.w),
        static_cast<float>((body.y - capture.y) / capture.h),
        static_cast<float>(body.w / capture.w),
        static_cast<float>(body.h / capture.h)};
    if (set_vec4(PASS_PROJECT_MOTION_HEAT, motion_heat)) return -1;
    const Box poseOrigin = movement_frame || (event == HyprimateOpen && moved_capture_valid &&
                                                 same(movement_capture, box(o.capture)))
                               ? movement_capture
                               : original;
    if (movement_frame && !simulation.initialized()) {
        HyprimateWindowPoseResultV1 pose{};
        pose.bounds[2] = movement_capture.w;
        pose.bounds[3] = movement_capture.h;
        return hyprimate_window_stage_output(0, nullptr, 0) ||
               set_vec4(PASS_PROJECT_BODY_CAPTURE, bodyCapture) ||
               set_int(PASS_PROJECT_CLOSING, 0) || set_float(PASS_PROJECT_MATERIAL_CURL, 0) ||
               set_int(PASS_PROJECT_FLAT_COUNT, 6) || set_int(PASS_PROJECT_GRID_COUNT, 0) ||
               set_int(PASS_PROJECT_OPEN_FLAT_COUNT, 0) ||
               set_int(PASS_PROJECT_OPEN_PARTICLE_COUNT, 0) ||
               set_int(PASS_PROJECT_OPEN_PRESENT_COUNT, 0) ||
               set_int(PASS_PROJECT_PARTICLE_COUNT, 0) ||
               set_float(PASS_PROJECT_SEED_PHASE, burn_phase(movement_seed)) ||
               set_float(PASS_PROJECT_THRESHOLD, 1) || hyprimate_window_pose_result(&pose);
    }
    std::size_t flat_count = 0, grid_count = 0;
    if (simulation.front().progress > 0) {
        const bool grid = simulation.front().closing && !params.consume && params.curl > 0 &&
                          simulation.front().progress < 1;
        if (grid)
            grid_count = SHEET_INDICES;
        else
            flat_count = 6;
    }
    std::size_t count = burn_fragment_vertices<Vertex>(std::span{vertices},
        simulation.fragments(),
        poseOrigin,
        {0, 0, poseOrigin.w, poseOrigin.h},
        {0, 0},
        simulation.params().curl);
    count += burn_particle_vertices<Vertex>(std::span{vertices}.subspan(count),
        simulation.particles(),
        poseOrigin,
        {0, 0, poseOrigin.w, poseOrigin.h},
        {0, 0});
    auto bounds = simulation.bounds();
    if ((o.flags & HyprimateWindowDying) && is_usable(screen)) {
        const double right = std::min(bounds.x + bounds.w, screen.x + screen.w);
        const double bottom = std::min(bounds.y + bounds.h, screen.y + screen.h);
        bounds.x = std::max(bounds.x, screen.x);
        bounds.y = std::max(bounds.y, screen.y);
        bounds.w = std::max(0.0, right - bounds.x);
        bounds.h = std::max(0.0, bottom - bounds.y);
        // A zero-area offscreen pose is not representable in the lifecycle ABI.
        // Clear one screen pixel, without projecting offscreen geometry through
        // the tiny placeholder canvas, until native dynamics actually finish.
        if (bounds.w == 0 || bounds.h == 0) {
            bounds = {screen.x, screen.y, 1, 1};
            count = 0;
            flat_count = grid_count = 0;
        }
    }
    bounds.x -= poseOrigin.x;
    bounds.y -= poseOrigin.y;
    HyprimateWindowPoseResultV1 pose{};
    pose.bounds[0] = bounds.x;
    pose.bounds[1] = bounds.y;
    pose.bounds[2] = bounds.w;
    pose.bounds[3] = bounds.h;
    const bool openEvent = o.event == HyprimateOpen;
    return hyprimate_window_stage_output(0,
               count ? vertices.data() : nullptr,
               static_cast<std::uint32_t>(count * sizeof(Vertex))) ||
           set_vec4(PASS_PROJECT_BODY_CAPTURE, bodyCapture) ||
           set_int(PASS_PROJECT_CLOSING, simulation.front().closing ? 1 : 0) ||
           set_float(PASS_PROJECT_MATERIAL_CURL,
               params.consume ? 0.F : static_cast<float>(params.curl)) ||
           set_int(PASS_PROJECT_FLAT_COUNT, static_cast<std::uint32_t>(flat_count)) ||
           set_int(PASS_PROJECT_GRID_COUNT, static_cast<std::uint32_t>(grid_count)) ||
           set_int(PASS_PROJECT_OPEN_FLAT_COUNT,
               openEvent ? static_cast<std::uint32_t>(flat_count) : 0U) ||
           set_int(PASS_PROJECT_OPEN_PARTICLE_COUNT,
               openEvent ? static_cast<std::uint32_t>(count) : 0U) ||
           set_int(PASS_PROJECT_OPEN_PRESENT_COUNT, openEvent && (flat_count || count) ? 6U : 0U) ||
           set_int(PASS_PROJECT_PARTICLE_COUNT, static_cast<std::uint32_t>(count)) ||
           set_float(PASS_PROJECT_SEED_PHASE, burn_phase(simulation.front().seed)) ||
           set_float(PASS_PROJECT_THRESHOLD, static_cast<float>(simulation.front().progress)) ||
           hyprimate_window_pose_result(&pose);
}
