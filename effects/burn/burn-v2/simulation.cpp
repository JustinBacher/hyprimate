#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>

#include "BurnChips.hpp"
#include "BurnMaps.hpp"
#include "BurnPieces.hpp"
#include "ground_record.hpp"
#include "hyprimate_continuation_v1.h"
#include "hyprimate_window_v1.h"
#include "parameter_indices.hpp"
#include "window/burn/BurnDynamics.hpp"  // BurnParams and BurnDirection types only.

using namespace hyprimate;
namespace {
    constexpr double OPEN_MAP_START = -2.54;
    constexpr double CLOSE_MAP_START =
        6.9;  // The first arrivals come .155 s later, beyond the scorch's reach.
    constexpr double OPEN_TAIL = .15;  // Opening completes at most this long after map time 0.
    constexpr double CLOSE_CRUMBLE = 1.1;  // Closing completes this long after the last loss.
    // Window margins of the pose: left, top, right, bottom (logical pixels).
    constexpr double MARGIN_LEFT = 60, MARGIN_TOP = 190, MARGIN_RIGHT = 60, MARGIN_BOTTOM = 60;
    constexpr std::size_t MAX_PIECES = 4096, MAX_CHIPS = 512, BITE_FLOATS = 256;
    static_assert(sizeof(PieceInstance) == 48 && sizeof(ChipInstance) == 64);

    struct Timeline {
        bool initialized = false, closing = false;
        double duration = 1.5;
        double elapsed = 0;  // Real seconds since this stage began.
        double total = 0;  // Real seconds since the event began.
        double step =
            0;  // Seconds covered by the current tick; Project itself always sees a zero delta.
        double map_time = OPEN_MAP_START;
        double progress = 1, close_from = 1;
        double unit =
            1;  // Logical px per study px: the opening burns at the study's scale on any window.
        std::uint64_t seed = 0;
        std::array<float, 4> seed4{};
        BurnMapPlan plan{};
        Box capture;
    };
    Timeline timeline;
    BurnMaps maps;
    BurnPieces pieces;
    BurnChips chips;
    bool chipsStarted = false;
    std::array<PieceInstance, MAX_PIECES> pieceBuffer{};
    std::array<ChipInstance, MAX_CHIPS> chipBuffer{};
    BurnParams params;
    double fire_size = 1;  // Plume height and embers, relative to the study.
    Box original, screen;
    double acquisition_scale = 0;
    Box movement_capture;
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
    int set_int(std::uint32_t slot, std::uint32_t value) {
        const HyprimateParameterV1 wire{HyprimateInt, 0, {value, 0, 0, 0}};
        return hyprimate_set_parameter(slot, &wire);
    }
    int set_bool(std::uint32_t slot, bool value) {
        const HyprimateParameterV1 wire{HyprimateBool, 0, {value ? 1U : 0U, 0, 0, 0}};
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
    // Room for the flames grows with them; a smaller fire keeps the study's margins.
    double plume_room() {
        return std::max(1., fire_size);
    }
    bool read_params(double duration) {
        std::uint32_t consume, direction;
        if (!(duration > 0) || !std::isfinite(duration) || !integer(PARAM_CONSUME, consume) ||
            consume > 1 || !integer(PARAM_DEBRIS_DIRECTION, direction) || direction > 3 ||
            !number(PARAM_CURL, params.curl) ||
            !number(PARAM_EMBER_DENSITY, params.ember_density) ||
            !number(PARAM_FIRE_SIZE, fire_size) ||
            !number(PARAM_FRAGMENT_DENSITY, params.fragment_density) ||
            !number(PARAM_GRAVITY_STRENGTH, params.gravity_strength) ||
            !number(PARAM_HEALING_DURATION, params.healing_duration) ||
            !number(PARAM_SCORCH_LIFETIME, params.scorch_lifetime) ||
            !number(PARAM_SMOKE_DENSITY, params.smoke_density) ||
            !number(PARAM_VARIATION, params.variation) ||
            !number(PARAM_WIND_DIRECTION, params.wind_direction) ||
            !number(PARAM_WIND_STRENGTH, params.wind_strength))
            return false;
        params.ember_density = std::min(2., params.ember_density * fire_size);
        params.duration = duration;
        params.consume = consume != 0;
        params.direction = static_cast<BurnDirection>(direction);
        return true;
    }

    // Four uniform values in [0,1) from the event seed (splitmix64, top 24 bits).
    std::array<float, 4> seed_values(std::uint64_t seed) {
        std::array<float, 4> out{};
        for (unsigned k = 0; k < out.size(); ++k) {
            std::uint64_t z = seed + 0x9E3779B97F4A7C15ULL * (k + 1);
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
            z ^= z >> 31;
            out[k] = static_cast<float>(z >> 40) * (1.F / 16777216.F);
        }
        return out;
    }
    // Domain at least 60 px left and right, 190 px above and 60 px below the window, centred.
    // The room for flames grows with plume_room().
    std::array<float, 4> gas_map(double w, double h) {
        const double room = plume_room();
        const double cell =
            std::max({1., (w + 140. + 120. * room) / 1152., (h + 70. + 190. * room) / 768.});
        return {static_cast<float>((w - 1152. * cell) / 2),
            static_cast<float>(-190. * room),
            static_cast<float>(cell),
            0.F};
    }
    void ensure_chips(std::uint64_t seed) {
        if (chipsStarted) return;
        chips.reset(seed);
        chipsStarted = true;
    }
    void start_open(Box window, std::uint64_t seed) {
        timeline = {};
        timeline.unit = std::clamp(std::sqrt(window.w * window.h / (680. * 384.)), .5, 3.);
        timeline.duration = params.duration;
        timeline.capture = window;
        timeline.seed = seed;
        timeline.seed4 = seed_values(seed);
        timeline.plan =
            plan_opening(window.w / timeline.unit, window.h / timeline.unit, timeline.seed4);
        timeline.map_time = OPEN_MAP_START;
        timeline.progress = 0;
        maps.build_opening(window.w / timeline.unit, window.h / timeline.unit, timeline.plan);
        pieces.reset(seed);
        pieces.opening(maps, window.w / timeline.unit, window.h / timeline.unit, params);
        ensure_chips(seed);
        timeline.initialized = true;
    }
    void start_close(Box window, std::uint64_t seed) {
        // An open still playing is interrupted: the closing map starts at once from its progress.
        const bool interrupt = timeline.initialized;
        const double from = interrupt ? timeline.progress : 1;
        const double total = timeline.total;
        const double unit = interrupt ? timeline.unit : 1.;  // Living debris keeps its scale.
        timeline = {};
        timeline.total = total;
        timeline.unit = unit;
        timeline.closing = true;
        timeline.duration = params.duration;
        timeline.capture = window;
        timeline.seed = seed;
        timeline.seed4 = seed_values(seed);
        timeline.plan =
            plan_closing(window.w / unit, window.h / unit, timeline.seed4, params.duration);
        timeline.map_time = CLOSE_MAP_START;
        timeline.progress = from;
        timeline.close_from = from;
        maps.build_closing(window.w / unit, window.h / unit, timeline.plan);
        if (!interrupt) pieces.reset(seed);
        pieces.closing(maps, window.w / unit, window.h / unit, params);
        ensure_chips(seed);
        chips.closing(maps, window.w / unit, window.h / unit, params);
        timeline.initialized = true;
    }
    void advance_timeline(double seconds, Box window) {
        timeline.step = seconds;
        timeline.capture = window;
        timeline.elapsed += seconds;
        timeline.total += seconds;
        const double e = timeline.elapsed / timeline.duration;
        if (timeline.closing) {
            // norm[1] already scales the arrivals to the configured duration.
            timeline.map_time = CLOSE_MAP_START + timeline.elapsed;
            timeline.progress = timeline.close_from * std::clamp(1. - e, 0., 1.);
        } else {
            timeline.map_time = std::min(0., OPEN_MAP_START * (1. - e));
            timeline.progress = std::clamp(e, 0., 1.);
        }
        pieces.advance(timeline.map_time, seconds);
        chips.advance(timeline.map_time, seconds);
    }
    bool complete() {
        if (!timeline.initialized) return true;
        const bool debrisGone = pieces.empty() && chips.empty();
        if (timeline.closing)
            return timeline.elapsed >= timeline.duration + CLOSE_CRUMBLE && debrisGone;
        return timeline.elapsed >= timeline.duration &&
               (timeline.elapsed >= timeline.duration + OPEN_TAIL || debrisGone);
    }
    bool live() {
        return timeline.initialized && !complete();
    }
    // An opening keeps burning when the layout slides or resizes its window meanwhile.
    bool opening() {
        return live() && !timeline.closing;
    }
    bool stage_ground(
        const HyprimateWindowObservationV1 &o, Box window, double progress, std::uint64_t seed) {
        if (!hyprimate_continuation_can_stage(0)) return true;
        if ((o.flags & (HyprimateWindowWorkspaceBypass | HyprimateWindowWorkspaceMoving)) ||
            !(o.flags & HyprimateWindowWorkspaceVisible))
            return true;  // Continue the window timeline, but stage no observation.
        HyprimateContinuationObserveGeometryV1 geometry{};
        if (hyprimate_continuation_observe_geometry(&geometry)) return false;
        BurnV2GroundRecord r{};
        HyprimateParameterV1 color{};
        if (hyprimate_parameter(PARAM_FIRE_COLOR, &color) || color.type != HyprimateVeC4)
            return false;
        r.fire_color = std::bit_cast<std::array<float, 4>>(color.words);
        std::uint32_t finish;
        if (!integer(PARAM_FINISH, finish) || finish > 2) return false;
        r.finish = finish;
        if (hyprimate_parameter(PARAM_CHAR_COLOR, &color) || color.type != HyprimateVeC4)
            return false;
        r.char_color = std::bit_cast<std::array<float, 4>>(color.words);
        double char_opacity;
        if (!number(PARAM_CHAR_OPACITY, char_opacity)) return false;
        r.char_opacity = static_cast<float>(char_opacity);
        double fire_distance;
        if (!number(PARAM_FIRE_DISTANCE, fire_distance)) return false;
        r.fire_distance = static_cast<float>(fire_distance);
        r.fire_size = static_cast<float>(fire_size);
        r.event = o.event;
        r.flags = o.flags;
        r.motion_flags = o.motion_flags;
        if (opening()) {
            // A window still burning open leaves no trail; the ground only keeps clear of it.
            r.event = HyprimateOpen;
            r.motion_flags = 0;
        }
        r.seed_lo = static_cast<std::uint32_t>(seed);
        r.seed_hi = static_cast<std::uint32_t>(seed >> 32);
        const auto copy = [&](float *to, const double *from) {
            for (unsigned i = 0; i < 4; ++i)
                to[i] = static_cast<float>(from[i] + (i < 2 ? geometry.presentation_offset[i] : 0));
        };
        const double capture[] = {window.x, window.y, window.w, window.h};
        copy(r.capture, capture);
        if (r.motion_flags & HyprimateWindowMotionSample) {
            copy(r.from_capture, o.motion_from_body);
            copy(r.to_capture, o.motion_body);
        }
        r.progress = static_cast<float>(progress);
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
        double fire_lifetime, char_lifetime;
        if (!number(PARAM_FIRE_LIFETIME, fire_lifetime) ||
            !number(PARAM_CHAR_LIFETIME, char_lifetime))
            return false;
        r.fire_lifetime = static_cast<float>(fire_lifetime);
        r.char_lifetime = static_cast<float>(char_lifetime);
        return hyprimate_continuation_stage_records(0, &r, 1) == 0;
    }
}  // namespace

extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    timeline = {};
    pieces.reset(0);
    chips.reset(0);
    chipsStarted = false;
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
        // A late frame is no reason to stop: the movement carries on from the newest geometry.
        if (!(o.flags & HyprimateWindowMovementEnabled) ||
            (o.flags & (HyprimateWindowDying | HyprimateWindowWorkspaceBypass |
                           HyprimateWindowWorkspaceMoving)) ||
            !(o.flags & HyprimateWindowWorkspaceVisible) ||
            (o.motion_flags & HyprimateWindowWorkspaceShifted) || !is_usable(box(o.capture))) {
            HyprimateWindowStepResultV1 result{};
            result.status = HyprimateWindowDecline;
            return hyprimate_window_step_result(&result);
        }
        const double step = std::min(o.delta_s, .1);
        movement_capture = box(o.capture);
        movement_frame = true;
        moved_capture_valid = true;
        movement_event = o.event;
        if (!begun) event = o.event;
        if (timeline.initialized) {
            advance_timeline(step, movement_capture);
            movement_seed = timeline.seed;
            if (!stage_ground(o, movement_capture, timeline.progress, timeline.seed)) return -1;
        } else {
            if (!read_params(o.requested_duration_s)) return -1;
            movement_seed = o.acquisition_seed;
            if (!stage_ground(o, movement_capture, 1, movement_seed)) return -1;
        }
        ensure_chips(movement_seed);
        if (!timeline.initialized) {
            timeline.step = step;
            timeline.total += step;
            chips.advance(0, step);
        }
        const bool translated =
            o.motion_flags & (HyprimateWindowTranslated | HyprimateWindowResized);
        if (translated && (!timeline.initialized || timeline.progress >= 1))
            chips.sweep(
                box(o.motion_from_body), box(o.motion_body), o.sample_s, params.fragment_density);
        const bool idle = (o.motion_flags & HyprimateWindowPresentedGeometry) &&
                          !(o.motion_flags & HyprimateWindowSelectedMotionActive) && !translated &&
                          !live() && chips.empty();
        HyprimateWindowStepResultV1 result{};
        result.status = idle ? HyprimateWindowComplete : HyprimateWindowDraw;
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
                start_open(original, o.event_seed);
            } else {
                if (o.motion_flags & HyprimateWindowMotionSample) return -1;
                start_close(original, o.event_seed);
            }
            begun = timeline.initialized;
            if (!begun) return -35;
        } else {
            std::uint64_t promoted = 0;
            if (!retained || event != HyprimateOpen || o.event != HyprimateClose ||
                o.previous_event != HyprimateOpen || !positive_open ||
                hyprimate_window_last_promoted_tick(&promoted) != 0 || promoted != last_open_tick ||
                !same(original, box(o.capture)) || !same(screen, box(o.screen)) ||
                !fixed(o, box(o.capture)) || (o.motion_flags & HyprimateWindowMotionSample))
                return -1;
            start_close(original, o.event_seed);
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
    advance_timeline(o.delta_s, open_sliding ? original : box(o.capture));
    if (event == HyprimateOpen) {
        last_open_tick = o.tick;
        positive_open |= o.delta_s > 0;
    }
    HyprimateWindowStepResultV1 result{};
    result.status = live() ? HyprimateWindowDraw : HyprimateWindowComplete;
    if (event == HyprimateOpen && result.status == HyprimateWindowDraw && entry) {
        result.action = HyprimateWindowDrive;
        std::copy(std::begin(o.goal_body), std::end(o.goal_body), result.body);
    }
    if (!stage_ground(o, timeline.capture, timeline.progress, timeline.seed)) return -37;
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
    const Box poseOrigin = movement_frame || (event == HyprimateOpen && moved_capture_valid &&
                                                 same(movement_capture, box(o.capture)))
                               ? movement_capture
                               : original;
    const bool moving = movement_frame && !opening();
    const double fire_unit = timeline.initialized ? timeline.unit : 1.;
    const double unit = moving ? 1. : fire_unit;  // Of every length handed to the shaders.
    const std::size_t written = timeline.initialized ? pieces.write(std::span{pieceBuffer}) : 0;
    std::size_t pieceCount = written;
    std::size_t chipCount = chips.write(std::span{chipBuffer});
    const std::array<float, BITE_FLOATS> bites = chips.bites();

    if (moving && fire_unit != 1)
        for (std::size_t i = 0; i < pieceCount; ++i) {
            auto &p = pieceBuffer[i];
            for (float *v : {&p.x, &p.y, &p.radius}) *v *= static_cast<float>(fire_unit);
        }
    if (unit != 1)
        for (std::size_t i = 0; i < chipCount; ++i) {
            auto &c = chipBuffer[i];
            if (c.kind > 3.5F) continue;  // Movement scraps are kept in logical px.
            for (float *v : {&c.x, &c.y, &c.u, &c.v, &c.rx, &c.ry, &c.vx, &c.vy})
                *v /= static_cast<float>(unit);
        }

    // Pose bounds: the window padded by the margins, plus the reach of living debris.
    // While moving they cover the window and its living chips only.
    const double w = poseOrigin.w / unit, h = poseOrigin.h / unit;
    const double room = plume_room();
    double x0 = moving ? 0. : -MARGIN_LEFT * room, y0 = moving ? 0. : -MARGIN_TOP * room;
    double x1 = moving ? w : w + MARGIN_RIGHT * room, y1 = moving ? h : h + MARGIN_BOTTOM;
    const auto reach = [&](double x, double y, double rx, double ry) {
        x0 = std::min(x0, x - rx);
        y0 = std::min(y0, y - ry);
        x1 = std::max(x1, x + rx);
        y1 = std::max(y1, y + ry);
    };
    if (!moving)
        for (std::size_t i = 0; i < pieceCount; ++i) {
            const PieceReach r = piece_reach(pieceBuffer[i]);
            x0 = std::min(x0, double(r.left));
            y0 = std::min(y0, double(r.top));
            x1 = std::max(x1, double(r.right));
            y1 = std::max(y1, double(r.bottom));
        }
    for (std::size_t i = 0; i < chipCount; ++i) {
        // ChipInstance loc0: age, x, y, kind; loc1: u, v, rx, ry.
        const ChipInstance &c = chipBuffer[i];
        const double spread =
            450. * c.born + 1.6 * std::hypot(c.rx, c.ry) + 40.;  // born carries the age here.
        reach(c.x, c.y, spread, spread);
    }
    Box bounds{
        x0 * unit + poseOrigin.x, y0 * unit + poseOrigin.y, (x1 - x0) * unit, (y1 - y0) * unit};
    if (timeline.initialized && timeline.closing && is_usable(screen)) {
        const double right = std::min(bounds.x + bounds.w, screen.x + screen.w);
        const double bottom = std::min(bounds.y + bounds.h, screen.y + screen.h);
        bounds.x = std::max(bounds.x, screen.x);
        bounds.y = std::max(bounds.y, screen.y);
        bounds.w = std::max(0.0, right - bounds.x);
        bounds.h = std::max(0.0, bottom - bounds.y);
        // A zero-area offscreen pose is not representable in the lifecycle ABI.
        // Clear one screen pixel, without projecting offscreen debris, until it finishes.
        if (bounds.w == 0 || bounds.h == 0) {
            bounds = {screen.x, screen.y, 1, 1};
            pieceCount = chipCount = 0;
        }
    }
    bounds.x -= poseOrigin.x;
    bounds.y -= poseOrigin.y;
    HyprimateWindowPoseResultV1 pose{};
    pose.bounds[0] = bounds.x;
    pose.bounds[1] = bounds.y;
    pose.bounds[2] = bounds.w;
    pose.bounds[3] = bounds.h;

    const bool haveMap = timeline.initialized;
    const std::array<float, 4> win{static_cast<float>(w),
        static_cast<float>(h),
        0.F,
        static_cast<float>(o.scale)};  // Corner rounding is not reported by the observation.
    const std::array<float, 4> clock{static_cast<float>(haveMap ? timeline.map_time : 0.),
        static_cast<float>(timeline.total),
        static_cast<float>(timeline.step),
        static_cast<float>(moving             ? 2
                           : timeline.closing ? 1
                                              : 0)};
    const bool fire = !moving || live();  // A plain drag burns only the trail.
    std::array<float, 4> norm = haveMap ? timeline.plan.norm : std::array<float, 4>{};
    norm[2] = haveMap && timeline.elapsed <= timeline.step
                  ? 1.F
                  : 0.F;  // First tick of an event resets the map.
    // Smoke and glow outlive the front; clear them before the last frame of either event.
    const double remaining =
        timeline.duration + (timeline.closing ? CLOSE_CRUMBLE : 0.) - timeline.elapsed;
    const double fade = std::clamp((remaining - .03) / (timeline.closing ? .5 : .32), 0., 1.);
    norm[3] = haveMap ? static_cast<float>(fade * fade * (3. - 2. * fade)) : 1.F;
    if (!fire) norm[3] = 0.F;
    const std::array<float, 4> edgeDelay =
        haveMap ? timeline.plan.edge_delay : std::array<float, 4>{};
    const std::array<float, 4> edgeStart =
        haveMap ? timeline.plan.edge_start : std::array<float, 4>{};
    const std::array<float, 4> edgePull = chips.edge_pull();
    const std::array<float, 4> seed4 = seed_values(haveMap ? timeline.seed : movement_seed);
    const std::array<float, 4> tuning{static_cast<float>(params.ember_density),
        static_cast<float>(params.smoke_density),
        static_cast<float>(params.curl),
        static_cast<float>(params.variation)};
    std::array<float, 4> gas = gas_map(poseOrigin.w / fire_unit, poseOrigin.h / fire_unit);
    for (float &v : gas) v *= static_cast<float>(fire_unit / unit);
    return hyprimate_window_stage_output(0,
               pieceCount ? pieceBuffer.data() : nullptr,
               static_cast<std::uint32_t>(pieceCount * sizeof(PieceInstance))) ||
           hyprimate_window_stage_output(1,
               chipCount ? chipBuffer.data() : nullptr,
               static_cast<std::uint32_t>(chipCount * sizeof(ChipInstance))) ||
           hyprimate_window_stage_output(
               2, bites.data(), static_cast<std::uint32_t>(BITE_FLOATS * sizeof(float))) ||
           set_vec4(PASS_PROJECT_WIN, win) || set_vec4(PASS_PROJECT_CLOCK, clock) ||
           set_vec4(PASS_PROJECT_GAS_MAP, gas) || set_vec4(PASS_PROJECT_MAP_NORM, norm) ||
           set_vec4(PASS_PROJECT_SEED4, seed4) || set_vec4(PASS_PROJECT_EDGE_DELAY, edgeDelay) ||
           set_vec4(PASS_PROJECT_EDGE_START, edgeStart) ||
           set_vec4(PASS_PROJECT_EDGE_PULL, edgePull) || set_vec4(PASS_PROJECT_TUNING, tuning) ||
           set_int(PASS_PROJECT_CHIP_COUNT, static_cast<std::uint32_t>(chipCount)) ||
           set_bool(PASS_PROJECT_WINDOW_FIRE, fire) ||
           set_int(PASS_PROJECT_PIECE_COUNT, static_cast<std::uint32_t>(pieceCount)) ||
           hyprimate_window_pose_result(&pose);
}
