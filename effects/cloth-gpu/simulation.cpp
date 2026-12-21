// Synchronous lifecycle guest for GPU-resident Cloth Move.
//
// The sheet is solved on the GPU. This guest runs only the shared, cheap rules: the fixed
// 1/120 s timeline (at most two ticks per update), the Move box timeline and settle law from
// MovementStepper, the 57-column ClothPocket sleeve that drives the pinned top row, the
// fade to flat, the missed-owner reset, and a bounded capture-local pose envelope.
// No CPU sheet solver runs here.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

#include "hyprimate_wasm_v1.h"
#include "hyprimate_window_v1.h"
#include "hyprimate_window_worker_v3.h"
#include "parameter_indices.hpp"
#include "window/cloth/ClothCommon.hpp"
#include "window/cloth/ClothHandoff.hpp"
#include "window/cloth/ClothMovementStep.hpp"
#include "window/cloth/ClothPocket.hpp"

namespace {
    using namespace hyprimate;
    using namespace hyprimate::cloth_detail;

    constexpr std::size_t COLUMNS = SHEET_CELLS + 1;  // 57 pinned-row samples
    constexpr std::size_t ROW_VEC4 = 15;  // 60 floats per tick, 57 used, rest pad
    constexpr std::size_t PIN_VEC4 = 2 * ROW_VEC4;  // older then newer tick
    constexpr int MAX_STEPS = 2;  // per update; excess time is dropped

    struct Tick {
        std::array<float, 4> motion{};  // shift.xy, gravity, damping
        std::array<float, 4> flow{};  // publish velocity.xy, ripple, 0
        std::array<float, ROW_VEC4 * 4> row{};
    };

    double rest_x(std::size_t column) noexcept {
        return (static_cast<double>(column) / SHEET_CELLS) - 0.5;
    }

    struct State {
        bool begun = false;
        bool observed = false;
        bool reset_pending = true;
        bool phase_ready = false;
        double phase = 0;
        ClothMovementParams params{};

        // Current observation.
        std::uint64_t tick = 0;
        bool stall = false;

        Box capture{};

        // Fixed timeline. `now` is seconds of accepted observation time; `solved` is the
        // count of whole 1/120 s ticks already accounted for.
        double now = 0;
        std::int64_t solved = 0;
        int steps = 0;
        double blend = 0;
        double flat = 0;

        // MovementStepper's box timeline: `box` is the solved box, `previous` the last target.
        Box box{};
        MovementTarget previous{};
        double last_motion = 0;
        double prev_rod = 0;
        double rod_speed = 0;  // rigid speed of the latest step, normalized to the box
        std::optional<ClothPocket> pocket;

        Tick older{}, newer{};
        std::uint64_t last_projected = 0;
    };
    State s;

    HyprimateParameterV1 make_float(float value) noexcept {
        HyprimateParameterV1 p{};
        p.type = HYPRIMATE_FLOAT;
        std::memcpy(&p.words[0], &value, sizeof(value));
        return p;
    }
    HyprimateParameterV1 make_int(std::int32_t value) noexcept {
        HyprimateParameterV1 p{};
        p.type = HYPRIMATE_INT;
        std::memcpy(&p.words[0], &value, sizeof(value));
        return p;
    }
    HyprimateParameterV1 make_bool(bool value) noexcept {
        HyprimateParameterV1 p{};
        p.type = HYPRIMATE_BOOL;
        p.words[0] = value ? 1U : 0U;
        return p;
    }
    HyprimateParameterV1 make_vec4(const std::array<float, 4> &v) noexcept {
        HyprimateParameterV1 p{};
        p.type = HYPRIMATE_VEC4;
        std::memcpy(p.words, v.data(), sizeof(p.words));
        return p;
    }

    bool read_float(std::uint32_t index, double &out) noexcept {
        HyprimateParameterV1 p{};
        if (hyprimate_parameter(index, &p) != 0 || p.type != HYPRIMATE_FLOAT) return false;
        float v = 0;
        std::memcpy(&v, &p.words[0], sizeof(v));
        out = v;
        return std::isfinite(out);
    }

    bool read_params(ClothMovementParams &p) noexcept {
        return read_float(PARAM_STRENGTH, p.strength) && read_float(PARAM_FLUTTER, p.flutter) &&
               read_float(PARAM_GRAVITY, p.gravity) && read_float(PARAM_VARIATION, p.variation) &&
               read_float(PARAM_SHADING, p.shading) && read_float(PARAM_SHINE, p.shine) &&
               read_float(PARAM_SPRINGINESS, p.springiness) && sanitize_movement(p);
    }

    // Rest sleeve and rest ticks, used on reset and before the first solved tick.
    void reset_sleeve(const Box &capture) noexcept {
        std::array<float, COLUMNS> x{}, v{};
        for (std::size_t i = 0; i < COLUMNS; ++i) x[i] = static_cast<float>(rest_x(i));
        s.pocket.reset();
        if (s.params.springiness > 0) s.pocket.emplace(x, v);
        Tick rest{};
        for (std::size_t i = 0; i < COLUMNS; ++i) rest.row[i] = x[i];
        s.older = rest;
        s.newer = rest;
        s.box = capture;
        s.previous = MovementTarget{.time = s.now, .box = capture, .movement = s.params};
        s.last_motion = s.now;
        s.prev_rod = 0;
        s.rod_speed = 0;
    }

    // One solved 1/120 s tick, following MovementStepper's box and settle rules exactly.
    // The sheet itself is not solved here; the pocket drives the pinned top row.
    void advance_tick(double tick_time, const MovementTarget &target) noexcept {
        const double gain = std::min(s.params.strength, 1.5);
        const double span = target.time - s.previous.time;
        const double frac =
            span > 0 ? std::clamp((tick_time - s.previous.time) / span, 0.0, 1.0) : 1.0;
        const Box next{
            .x = s.previous.box.x + (frac * (target.box.x - s.previous.box.x)),
            .y = s.previous.box.y + (frac * (target.box.y - s.previous.box.y)),
            .w = s.previous.box.w + (frac * (target.box.w - s.previous.box.w)),
            .h = s.previous.box.h + (frac * (target.box.h - s.previous.box.h)),
        };
        const double dx = next.x - s.box.x;
        const double dy = next.y - s.box.y;
        const double rod = dx / STEP_SECONDS / next.w;
        const double speed = std::hypot(dx, dy) / STEP_SECONDS / std::min(next.w, next.h);
        if (speed > 1e-5 || std::abs(next.w - s.box.w) + std::abs(next.h - s.box.h) > 1e-5) {
            s.last_motion = tick_time;
        }
        const double quiet = tick_time - s.last_motion;
        const double settle = smoothstep(0.05, 0.5, quiet);
        const double accel = gain * (rod - s.prev_rod) / STEP_SECONDS;
        s.prev_rod = rod;
        if (s.pocket && !s.pocket->update(accel, rod, settle, s.params.springiness)) {
            // Pocket divergence: hold the sleeve at rest rather than publish non-finite pins.
            reset_sleeve(target.box);
            return;
        }

        Tick next_tick{};
        next_tick.motion = {
            static_cast<float>(gain * dx / next.w),
            static_cast<float>(-gain * dy / next.h),
            static_cast<float>(-GRAVITY * s.params.gravity),
            static_cast<float>(2 + (9 * settle)),
        };
        next_tick.flow = {
            static_cast<float>((1 - gain) * dx / STEP_SECONDS / next.w),
            static_cast<float>(-(1 - gain) * dy / STEP_SECONDS / next.h),
            static_cast<float>((0.18 + (0.54 * s.params.flutter)) * gain),
            static_cast<float>(settle),
        };
        for (std::size_t i = 0; i < COLUMNS; ++i) {
            next_tick.row[i] =
                s.pocket ? s.pocket->position(static_cast<int>(i)) : static_cast<float>(rest_x(i));
        }
        s.older = s.newer;
        s.newer = next_tick;
        s.box = next;
        s.rod_speed = std::max(speed, s.rod_speed * .97);
    }

    // Largest pinned-row deviation from rest, in sheet units (0 without a sleeve).
    double sleeve_amplitude() noexcept {
        if (!s.pocket) return 0;
        double amplitude = 0;
        for (std::size_t i = 0; i < COLUMNS; ++i) {
            amplitude = std::max(amplitude,
                std::abs(static_cast<double>(s.pocket->position(static_cast<int>(i))) - rest_x(i)));
        }
        return amplitude;
    }

    // Capture-local raster envelope. The sheet is solved on the GPU, so the guest cannot see its
    // extent; this bound is measured instead. Swept over drag speeds up to 240 px/tick and
    // flutter, springiness and gravity settings, the sheet reaches at most ~1.1 widths beyond the
    // window horizontally and ~0.9 heights above it, independent of the flutter parameter.
    // The envelope scales with the rigid speed (saturating at 4 box sizes/s) and fades with the
    // settle, and holds a margin over the measured extents. Anything outside it is clipped.
    HyprimateWindowPoseResultV1 pose_for(double flat) noexcept {
        const double norm = (1 - flat) * std::min(s.rod_speed, 4.0) / 4.0;
        const double mx = s.capture.w * (0.08 + sleeve_amplitude() + (1.25 * norm));
        const double my = s.capture.h * (0.08 + (1.4 * norm));
        HyprimateWindowPoseResultV1 pose{};
        pose.bounds[0] = -mx;
        pose.bounds[1] = -my;
        pose.bounds[2] = s.capture.w + (2 * mx);
        pose.bounds[3] = s.capture.h + (2 * my);
        pose.progress = static_cast<float>(flat);
        pose.flags = 0;  // no clip present
        return pose;
    }
}  // namespace

extern "C" {
HYPRIMATE_ENTRY("begin")
int32_t begin() {
    ClothMovementParams params{};
    if (!read_params(params)) return 1;
    s = State{};
    s.params = params;
    s.begun = true;
    return 0;
}

HYPRIMATE_ENTRY("observe")
int32_t observe() {
    if (!s.begun) return 1;
    if (!read_params(s.params)) return 1;

    HyprimateWindowObservationV1 obs{};
    if (hyprimate_window_observation(&obs) != 0) return 1;
    if (!std::isfinite(obs.delta_s) || obs.delta_s < 0) return 1;
    const Box body{obs.body[0], obs.body[1], obs.body[2], obs.body[3]};
    const Box capture{obs.capture[0], obs.capture[1], obs.capture[2], obs.capture[3]};
    if (!valid_box(body) || !valid_box(capture)) return 1;

    if (!s.phase_ready) {
        s.phase = movement_phase(obs.acquisition_seed, s.params.variation);
        s.phase_ready = true;
    }
    s.tick = obs.tick;
    s.capture = capture;
    s.stall = (obs.flags & HYPRIMATE_WINDOW_STALLED) || obs.delta_s > STALL_SECONDS;
    s.now += s.stall ? 0 : std::min(obs.delta_s, MAX_STEPS * STEP_SECONDS);
    s.observed = true;
    const bool translating = (obs.motion_flags & HYPRIMATE_WINDOW_TRANSLATED) ||
                             capture.x != s.previous.box.x || capture.y != s.previous.box.y;
    HyprimateWindowStepResultV1 step{};
    step.status = !translating && s.flat >= 1 && !(obs.flags & HYPRIMATE_WINDOW_MOVE_HELD)
                      ? HYPRIMATE_WINDOW_COMPLETE
                      : HYPRIMATE_WINDOW_DRAW;
    return hyprimate_window_step_result(&step) == 0 ? 0 : 1;
}

HYPRIMATE_ENTRY("project")
int32_t project() {
    if (!s.observed) return 1;

    std::uint64_t promoted = 0;
    if (hyprimate_window_last_promoted_tick(&promoted) != 0) return 1;

    // A missed owner draw leaves the host behind our last proposal. Restart from rest.
    const bool missed = s.last_projected != 0 && promoted != s.last_projected;
    const bool reset = s.reset_pending || s.stall || missed;
    const double target_ticks = s.now * (1.0 / STEP_SECONDS);
    const auto whole = static_cast<std::int64_t>(std::floor(target_ticks + 1e-9));
    if (reset) {
        reset_sleeve(s.capture);
        s.solved = whole;
        s.steps = 0;
        s.reset_pending = false;
    } else {
        s.steps = static_cast<int>(std::min<std::int64_t>(MAX_STEPS, whole - s.solved));
        const MovementTarget target{.time = s.now, .box = s.capture, .movement = s.params};
        for (int k = 0; k < s.steps; ++k) {
            const double tick_time = static_cast<double>(s.solved + k + 1) * STEP_SECONDS;
            advance_tick(tick_time, target);
        }
        s.solved = whole;  // time beyond the cap is dropped, not replayed
        s.previous = target;
    }
    s.blend = std::clamp(target_ticks - static_cast<double>(whole), 0.0, 1.0);
    s.flat = smoothstep(
        MOVEMENT_SETTLE_DELAY, MOVEMENT_SETTLE_DELAY + FALLBACK_LENGTH, s.now - s.last_motion);

    // Writes are pass-local slots; reads above use the global parameter indices.
    std::array<HyprimateParameterV1, PASS_PROJECT_PARAMETER_COUNT> controls{};
    controls[PASS_PROJECT_STEPS] = make_int(s.steps);
    controls[PASS_PROJECT_RESET_SIM] = make_bool(reset);
    controls[PASS_PROJECT_PHASE_SEED] = make_float(static_cast<float>(s.phase));
    controls[PASS_PROJECT_BLEND_TICK] = make_float(static_cast<float>(s.blend));
    controls[PASS_PROJECT_FLAT_MIX] = make_float(static_cast<float>(s.flat));
    const Tick &first = s.steps == 2 ? s.older : s.newer;
    controls[PASS_PROJECT_MOTION0] = make_vec4(first.motion);
    controls[PASS_PROJECT_MOTION1] = make_vec4(s.newer.motion);
    controls[PASS_PROJECT_FLOW0] = make_vec4(first.flow);
    controls[PASS_PROJECT_FLOW1] = make_vec4(s.newer.flow);
    static_assert(PASS_PROJECT_PINS29 == PASS_PROJECT_PINS00 + PIN_VEC4 - 1);
    unsigned slot = PASS_PROJECT_PINS00;
    for (const Tick *t : std::array<const Tick *, 2>{&first, &s.newer}) {
        for (std::size_t v = 0; v < ROW_VEC4; ++v) {
            std::array<float, 4> quad{};
            std::copy_n(t->row.data() + (4 * v), 4, quad.data());
            controls[slot++] = make_vec4(quad);
        }
    }
    if (hyprimate_set_parameters(0, controls.data(), controls.size())) return 1;

    const HyprimateWindowPoseResultV1 pose = pose_for(s.flat);
    if (hyprimate_window_pose_result(&pose) != 0) return 1;

    // The runtime appends the GPU snapshot only when the committed handoff is taken.
    if (s.tick == 0) return 1;
    handoff::Header header;
    header.serial = s.tick;
    header.opacity = 1.F;
    header.springiness = static_cast<float>(s.params.springiness);
    if (hyprimate_worker_stage_handoff(&header, sizeof(header))) return 1;

    s.last_projected = s.tick;
    return 0;
}
}  // extern "C"
