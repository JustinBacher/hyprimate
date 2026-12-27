#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

#include "hyprimate_window_v1.h"
#include "parameter_indices.hpp"
#include "window/smoke/Smoke.hpp"
#include "window/smoke/SmokeDetail.hpp"

using namespace hyprimate;
namespace {
    constexpr auto CFG_COLOR = PARAM_CFG_COLOR, CFG_DENSITY = PARAM_CFG_DENSITY,
                   CFG_DRAG = PARAM_CFG_DRAG_FOLLOW, CFG_MASS = PARAM_CFG_MASS,
                   CFG_REFORM = PARAM_CFG_REFORM, CFG_ROUNDNESS = PARAM_CFG_ROUNDNESS,
                   CFG_SETTLE_SPEED = PARAM_CFG_SETTLE_SPEED, CFG_STRENGTH = PARAM_CFG_STRENGTH,
                   CFG_TRAIL = PARAM_CFG_TRAIL, CFG_TRAIL_LENGTH = PARAM_CFG_TRAIL_LENGTH,
                   CFG_LIFETIME = PARAM_CFG_TRAIL_LIFETIME,
                   CFG_THICKNESS = PARAM_CFG_TRAIL_THICKNESS,
                   CFG_TRANSIT_TURBULENCE = PARAM_CFG_TRANSIT_TURBULENCE,
                   CFG_TURBULENCE = PARAM_CFG_TURBULENCE, CFG_VARIATION = PARAM_CFG_VARIATION,
                   CFG_DIRECTION = PARAM_DIRECTION;
    struct Config {
        SmokeParams movement{};
        double transit_turbulence = 0.65;
        std::int32_t direction = -1;
    };
    struct FluidHistory {
        SmokeFrame frame{};
        Vec2 domain{}, centre{}, resize_rate{};
        std::uint32_t width = 0, height = 0;
        bool primed = false;
    };
    enum class PendingKind : std::uint32_t { None, Prime, Step, Keep };
    struct Pending {
        std::uint64_t tick = 0;
        PendingKind kind = PendingKind::None;
        FluidHistory history{};
    };
    Smoke model;
    Config cfg;
    double opening_turbulence = 0.65;
    FluidHistory acknowledged;
    Pending pending;
    bool begun = false;

    Box box(const double (&v)[4]) {
        return {v[0], v[1], v[2], v[3]};
    }
    bool parameter(std::uint32_t i, std::uint32_t type, HyprimateParameterV1 &v) {
        return hyprimate_parameter(i, &v) == 0 && v.type == type;
    }
    bool scalar(std::uint32_t i, double &v) {
        HyprimateParameterV1 p{};
        if (!parameter(i, HyprimateFloat, p)) return false;
        v = std::bit_cast<float>(p.words[0]);
        return std::isfinite(v);
    }
    bool integer(std::uint32_t i, std::int32_t &v) {
        HyprimateParameterV1 p{};
        if (!parameter(i, HyprimateInt, p)) return false;
        v = std::bit_cast<std::int32_t>(p.words[0]);
        return true;
    }
    bool color(std::uint32_t i, std::uint32_t &v) {
        HyprimateParameterV1 p{};
        if (!parameter(i, HyprimateVeC4, p)) return false;
        v = (static_cast<std::uint32_t>(
                 std::clamp(std::lround(std::bit_cast<float>(p.words[3]) * 255), 0L, 255L))
                << 24) |
            (static_cast<std::uint32_t>(
                 std::clamp(std::lround(std::bit_cast<float>(p.words[0]) * 255), 0L, 255L))
                << 16) |
            (static_cast<std::uint32_t>(
                 std::clamp(std::lround(std::bit_cast<float>(p.words[1]) * 255), 0L, 255L))
                << 8) |
            static_cast<std::uint32_t>(
                std::clamp(std::lround(std::bit_cast<float>(p.words[2]) * 255), 0L, 255L));
        return true;
    }
    bool read_config() {
        if (!scalar(CFG_STRENGTH, cfg.movement.strength) ||
            !scalar(CFG_TURBULENCE, cfg.movement.turbulence) ||
            !scalar(CFG_TRAIL, cfg.movement.trail) ||
            !scalar(CFG_TRAIL_LENGTH, cfg.movement.trail_length) ||
            !scalar(CFG_LIFETIME, cfg.movement.trail_lifetime) ||
            !scalar(CFG_THICKNESS, cfg.movement.trail_thickness) ||
            !scalar(CFG_REFORM, cfg.movement.reform) ||
            !scalar(CFG_SETTLE_SPEED, cfg.movement.settle_speed) ||
            !scalar(CFG_MASS, cfg.movement.mass) ||
            !scalar(CFG_ROUNDNESS, cfg.movement.roundness) ||
            !scalar(CFG_DENSITY, cfg.movement.density) ||
            !scalar(CFG_VARIATION, cfg.movement.variation) ||
            !scalar(CFG_DRAG, cfg.movement.drag_follow) || !color(CFG_COLOR, cfg.movement.color) ||
            !scalar(CFG_TRANSIT_TURBULENCE, cfg.transit_turbulence) ||
            !integer(CFG_DIRECTION, cfg.direction))
            return false;
        cfg.movement.trail_lifetime /= 1000.0;
        return true;
    }
    int put_bool(std::uint32_t i, bool v) {
        HyprimateParameterV1 p{HyprimateBool, 0, {v ? 1U : 0U, 0, 0, 0}};
        return hyprimate_set_parameter(i, &p);
    }
    int put_int(std::uint32_t i, std::uint32_t v) {
        HyprimateParameterV1 p{HyprimateInt, 0, {v, 0, 0, 0}};
        return hyprimate_set_parameter(i, &p);
    }
    SmokeRoute edge_route(const HyprimateWindowObservationV1 &o) {
        if (!(o.edge_frame[0] > 0) || !std::isfinite(o.edge_frame[0])) return {};
        Vec2 direction{};
        switch (o.edge) {
            case HyprimateWindowEdgeLeft:
                direction = {-1, 0};
                break;
            case HyprimateWindowEdgeRight:
                direction = {1, 0};
                break;
            case HyprimateWindowEdgeTop:
                direction = {0, -1};
                break;
            case HyprimateWindowEdgeBottom:
                direction = {0, 1};
                break;
            default:
                return {};
        }
        return {.edge = true, .direction = direction, .reach = o.edge_frame[0]};
    }
    SmokeRoute resolve_route(const HyprimateWindowObservationV1 &o, std::int32_t directionParam) {
        if (directionParam == 0) return {};
        const bool hasScreen = o.screen[2] > 0.0 && o.screen[3] > 0.0 &&
                               std::isfinite(o.screen[0]) && std::isfinite(o.screen[1]) &&
                               std::isfinite(o.screen[2]) && std::isfinite(o.screen[3]);
        const double cx = o.capture[0] + (o.capture[2] * 0.5);
        const double cy = o.capture[1] + (o.capture[3] * 0.5);
        const double fallbackH = std::max(o.capture[3], 240.0);
        const double fallbackW = std::max(o.capture[2], 240.0);
        switch (directionParam) {
            case 1:
                return {.edge = true,
                    .direction = {0, -1},
                    .reach =
                        hasScreen ? std::max(cy - o.screen[1], o.capture[3] * 0.75) : fallbackH};
            case 2:
                return {.edge = true,
                    .direction = {0, 1},
                    .reach = hasScreen
                                 ? std::max((o.screen[1] + o.screen[3]) - cy, o.capture[3] * 0.75)
                                 : fallbackH};
            case 3:
                return {.edge = true,
                    .direction = {-1, 0},
                    .reach =
                        hasScreen ? std::max(cx - o.screen[0], o.capture[2] * 0.75) : fallbackW};
            case 4:
                return {.edge = true,
                    .direction = {1, 0},
                    .reach = hasScreen
                                 ? std::max((o.screen[0] + o.screen[2]) - cx, o.capture[2] * 0.75)
                                 : fallbackW};
            default:
                return edge_route(o);
        }
    }
    std::optional<Vec2> close_cursor_uv(const HyprimateWindowObservationV1 &o) {
        if (!(o.flags & HyprimateWindowPointerValid)) return std::nullopt;
        if (!(o.capture[2] > 0.0) || !(o.capture[3] > 0.0)) return std::nullopt;
        const double u = (o.pointer[0] - o.capture[0]) / o.capture[2];
        const double v = (o.pointer[1] - o.capture[1]) / o.capture[3];
        if (!std::isfinite(u) || !std::isfinite(v)) return std::nullopt;
        return Vec2{.x = std::clamp(u, 0.0, 1.0), .y = std::clamp(v, 0.0, 1.0)};
    }
    bool reconcile() {
        std::uint64_t ack = 0;
        if (hyprimate_window_last_promoted_tick(&ack) != 0) return false;
        if (pending.kind != PendingKind::None && pending.tick == ack)
            acknowledged = pending.history;
        pending = {};
        return true;
    }
    Vec2 domain(const SmokeFrame &f) {
        return smoke_domain(f.size, f.trail_length);
    }
    int pack(const SmokeFrame &f,
        const FluidHistory &old,
        const FluidHistory &presented,
        double dt,
        Vec2 shift,
        Vec2 rate,
        Vec2 domain_now,
        std::uint32_t width,
        std::uint32_t height,
        bool advance) {
        const auto body = smoke_body(f);
        const auto compositeBody = f.close_source_body.value_or(body);
        Vec2 drift{0.0, -1.0};
        if ((f.edge_dir.x * f.edge_dir.x) + (f.edge_dir.y * f.edge_dir.y) > 0.25) {
            if (f.order > 0.0) {
                drift = f.edge_dir;
            } else if (f.order < 0.0) {
                drift = {-f.edge_dir.x, -f.edge_dir.y};
            }
        }
        const std::uint32_t tint = f.color;
        const std::array<std::array<float, 4>, 22> p{{
            {float(width), float(height), float(domain_now.x), float(domain_now.y)},
            {float(shift.x), float(shift.y), float(old.domain.x), float(old.domain.y)},
            {float(domain_now.x / std::max(old.domain.x, 1.0)),
                float(domain_now.y / std::max(old.domain.y, 1.0)),
                float(rate.x),
                float(rate.y)},
            {float(f.size.x * .5), float(f.size.y * .5), float(f.carry.x), float(f.carry.y)},
            {float(f.velocity.x), float(f.velocity.y), float(f.lag.x), float(f.lag.y)},
            {float(f.position.x), float(f.position.y), float(f.offset.x), float(f.offset.y)},
            {float(body.half.x), float(body.half.y), float(body.offset.x), float(body.offset.y)},
            {float(body.stretch.x), float(body.stretch.y), float(body.radius), float(f.mass)},
            {0, 0, 0, float(f.contraction)},
            {float(f.settle), float(f.transit), float(f.order), float(f.attract)},
            {float(f.head_velocity.x),
                float(f.head_velocity.y),
                float(f.origin_uv.x),
                float(f.origin_uv.y)},
            {float(f.edge_point.x),
                float(f.edge_point.y),
                float(f.edge_dir.x),
                float(f.edge_dir.y)},
            {float(dt), float(f.time), float(f.seed), float(f.smoke)},
            {float(old.frame.smoke), float(f.presence), float(f.cohesion), float(f.dispersal)},
            {float(f.turbulence), float(f.trail), float(f.trail_length), float(f.trail_thickness)},
            {float(std::max(f.life, .05)), float(f.gather), float(f.fade), float(f.wind)},
            {float(f.density), float(f.variation), float(drift.x), float(drift.y)},
            {float((tint >> 16) & 255) / 255.F,
                float((tint >> 8) & 255) / 255.F,
                float(tint & 255) / 255.F,
                float((tint >> 24) & 255) / 255.F},
            {float(compositeBody.half.x),
                float(compositeBody.half.y),
                float(compositeBody.offset.x),
                float(compositeBody.offset.y)},
            {float(compositeBody.stretch.x),
                float(compositeBody.stretch.y),
                float(compositeBody.radius),
                0},
            {float(presented.centre.x - f.position.x),
                float(presented.centre.y - f.position.y),
                float(f.size.x),
                float(f.size.y)},
            {float(presented.domain.x), float(presented.domain.y), 0, 0},
        }};
        if (put_bool(WRITE_PROJECT_ADVANCE_FLUID, advance) ||
            put_int(WRITE_PROJECT_GRID_WIDTH, width) || put_int(WRITE_PROJECT_GRID_HEIGHT, height))
            return -1;
        std::array<HyprimateParameterV1, 22> values{};
        for (std::size_t i = 0; i < p.size(); ++i) {
            values[i].type = HyprimateVeC4;
            for (unsigned j = 0; j < 4; ++j)
                values[i].words[j] = std::bit_cast<std::uint32_t>(p[i][j]);
        }
        if (hyprimate_set_parameters(WRITE_PROJECT_P00, values.data(), values.size())) return -1;
        return 0;
    }
    void store(FluidHistory &h,
        const SmokeFrame &f,
        Vec2 d,
        Vec2 rate,
        std::uint32_t width,
        std::uint32_t height) {
        h.frame = f;
        h.domain = d;
        h.centre = {f.position.x + f.offset.x, f.position.y + f.offset.y};
        h.resize_rate = rate;
        h.width = width;
        h.height = height;
        h.primed = true;
    }
#ifdef HYPRIMATE_CAPTURE_STATE
#include "capture_state.hpp"
#endif
}  // namespace

extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    HyprimateWindowObservationV1 o{};
    if (hyprimate_window_observation(&o) != 0 || !read_config()) return -1;
    model.seed(o.acquisition_seed);
    begun = true;
    return 0;
}
extern "C" HYPRIMATE_ENTRY("observe") std::int32_t observe() {
    HyprimateWindowObservationV1 o{};
    if (!begun || hyprimate_window_observation(&o) != 0 || !reconcile()) return -1;
#ifdef HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP
    if (o.delta_s > 0) __builtin_trap();
#endif
    const Vec2 size{o.capture[2], o.capture[3]};
    if (o.flags & HyprimateWindowEventEntry) {
        if (!read_config()) return -1;
        if (o.event == HyprimateOpen) {
            if (!(o.requested_duration_s > 0)) return -1;
            opening_turbulence = cfg.transit_turbulence;
            model.begin(Transition::Open,
                o.requested_duration_s,
                {o.rest_capture[2], o.rest_capture[3]},
                resolve_route(o, cfg.direction));
        } else if (o.event == HyprimateClose) {
            if (!(o.requested_duration_s > 0)) return -1;
            model.begin(Transition::Close,
                o.requested_duration_s,
                size,
                resolve_route(o, cfg.direction),
                close_cursor_uv(o));
        }
    }
    const bool dying = o.flags & HyprimateWindowDying;
    const bool movement = o.flags & HyprimateWindowMovementEnabled;
    const bool pointerDrag = !dying && movement && (o.flags & HyprimateWindowMoveHeld);
    if (!dying && !(o.flags & HyprimateWindowOpenEnabled) && model.opening()) model.reset();
    if (!dying && !movement) model.stop_motion();
    if (!dying && movement && cfg.movement.strength > 0 &&
        (o.motion_flags & HyprimateWindowMotionSample) &&
        (o.motion_flags & (HyprimateWindowTranslated | HyprimateWindowResized))) {
        const auto a = box(o.motion_from_capture), b = box(o.motion_capture);
        model.drive({b.x + b.w * .5 - a.x - a.w * .5, b.y + b.h * .5 - a.y - a.h * .5},
            (o.motion_flags & HyprimateWindowLayoutAnimated) &&
                !(o.flags & HyprimateWindowWorkspaceMoving) &&
                !(pointerDrag && cfg.movement.drag_follow == 1.0),
            {b.w - a.w, b.h - a.h});
    }
    auto params = cfg.movement;
    if (dying) {
        params.turbulence = cfg.transit_turbulence;
        params.settle_speed = SmokeParams{}.settle_speed;
    } else if (model.opening()) {
        params.turbulence = opening_turbulence;
    }
    if (!dying && !movement) params.strength = 0;
    model.advance(std::min(o.delta_s, STALL_SECONDS), size, params, pointerDrag);
    HyprimateWindowStepResultV1 result{};
    result.status = model.active() ? HyprimateWindowDraw : HyprimateWindowComplete;
    if (result.status == HyprimateWindowDraw && (o.flags & HyprimateWindowEventEntry) &&
        o.event == HyprimateOpen) {
        result.action = HyprimateWindowDrive;
        std::copy(std::begin(o.goal_body), std::end(o.goal_body), result.body);
    }
#ifdef HYPRIMATE_CAPTURE_STATE
    if (publish_model(model.frame(size))) return -1;
#endif
    return hyprimate_window_step_result(&result);
}
namespace {
    int project_frame(const HyprimateWindowObservationV1 &o,
        const SmokeFrame &f,
        FluidHistory &history,
        bool capture) {
        const auto &acknowledged = history;
        const auto d = domain(f);
        const bool first = !acknowledged.primed;
        const bool positive = !first && f.time > acknowledged.frame.time;
        const auto kind =
            first ? PendingKind::Prime : (positive ? PendingKind::Step : PendingKind::Keep);
        const double dt = positive ? std::min(f.time - acknowledged.frame.time, .05) : 0;
        Vec2 shift{}, rate = acknowledged.resize_rate;
        if (acknowledged.primed) {
            const Vec2 centre{f.position.x + f.offset.x, f.position.y + f.offset.y};
            shift = {(centre.x - acknowledged.centre.x) / acknowledged.domain.x,
                (centre.y - acknowledged.centre.y) / acknowledged.domain.y};
            const double elapsed = f.time - acknowledged.frame.time;
            if (positive && elapsed > 0) {
                const double blend = 1 - std::exp(-dt / .09);
                const auto update = [&](double now, double before, double old) {
                    const double target =
                        std::clamp((now - before) / (before * elapsed), -6.0, 6.0);
                    return old + (target - old) * blend;
                };
                rate = {update(f.size.x, acknowledged.frame.size.x, rate.x),
                    update(f.size.y, acknowledged.frame.size.y, rate.y)};
            }
        }
        std::uint32_t width, height;
        if (acknowledged.primed) {
            width = acknowledged.width;
            height = acknowledged.height;
        } else {
            const auto grid = smoke_grid(d);
            width = static_cast<std::uint32_t>(grid.width);
            height = static_cast<std::uint32_t>(grid.height);
        }
        FluidHistory staged = acknowledged;
        if (kind == PendingKind::Prime || kind == PendingKind::Step)
            store(staged, f, d, rate, width, height);
        if (pack(f,
                acknowledged,
                staged,
                dt,
                shift,
                rate,
                d,
                width,
                height,
                kind == PendingKind::Step))
            return -1;
        HyprimateWindowPoseResultV1 pose{};
        const Box bounds{
            (f.size.x - d.x) * .5 + f.offset.x, (f.size.y - d.y) * .5 + f.offset.y, d.x, d.y};
        pose.bounds[0] = bounds.x - 2;
        pose.bounds[1] = bounds.y - 2;
        pose.bounds[2] = bounds.w + 4;
        pose.bounds[3] = bounds.h + 4;
        if (capture) {
#ifdef HYPRIMATE_CAPTURE_STATE
            if (publish_history(staged)) return -1;
#endif
        } else {
            pending = {o.tick, kind, staged};
        }
        return hyprimate_window_pose_result(&pose);
    }
}  // namespace

extern "C" HYPRIMATE_ENTRY("project") std::int32_t project() {
    HyprimateWindowObservationV1 o{};
    if (!begun || hyprimate_window_observation(&o) != 0) return -1;
    return project_frame(o, model.frame({o.capture[2], o.capture[3]}), acknowledged, false);
}

#ifdef HYPRIMATE_CAPTURE_STATE
extern "C" HYPRIMATE_ENTRY("capture_project") std::int32_t capture_project() {
    HyprimateWindowObservationV1 o{};
    SmokeFrame f{};
    FluidHistory history{};
    if (hyprimate_window_observation(&o) != 0 || !read_model(f) || !read_history(history))
        return -1;
    f.size = smoke_detail::safe_size({o.capture[2], o.capture[3]});
    return project_frame(o, f, history, true);
}
#endif
