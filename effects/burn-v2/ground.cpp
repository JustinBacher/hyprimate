#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

#include "BurnPieces.hpp"
#include "BurnTrail.hpp"
#include "ground_record.hpp"
#include "hyprimate_continuation_v1.h"
#include "hyprimate_wasm_v1.h"
#include "hyprimate_window_v1.h"
#include "parameter_indices.hpp"

namespace {
    using hyprimate::BurnTrail;
    using hyprimate::BurnTrailBox;
    using hyprimate::BurnTrailDensity;
    using hyprimate::BurnTrailSweep;
    using hyprimate::PieceInstance;
    using hyprimate::trail_union;

    constexpr std::size_t MAX_RECORDS = 256;
    constexpr int MAX_OUTPUT_W = 4096, MAX_OUTPUT_H = 2304;
    constexpr std::size_t SWEEP_SLOTS = BurnTrail::MAX_SWEEPS;
    constexpr float TEAR_INSET = 36.F;  // Deepest torn edge of a moving window, px.
    constexpr float TEAR_CLOSE = .2F;  // Seconds its edge needs to close after it stops.
    constexpr float BURN_TIME = 1.5F;  // Seconds an unstretched sheet takes to burn away.
    constexpr float SLOWEST = 150.F;  // px/s; slower drags do not stretch the fire further.

    BurnTrail trail;
    // Where each window that left a trail is now. The paper below it stays covered.
    struct Resting {
        BurnTrailBox box;
        std::uint64_t producer = 0;
        float still = 0;  // Seconds since it last moved.
        bool opening = false;  // Only hides the trail; it never pressed on the paper.
        float speed = 0;  // px/s, smoothed over the drag.
    };
    std::array<Resting, SWEEP_SLOTS> resting{};
    std::size_t resting_count = 0;
    bool begun = false;
    std::uint32_t regular_scope = ~0U, special_scope = ~0U;
    std::array<float, 4> last_fire{};
    std::array<float, 4> last_char{};
    float last_char_opacity = 1.F;
    float fire_distance = 0.F, fire_size = 1.F;
    float fire_lifetime = 0.F, char_lifetime = 0.F;
    float since_sweep = 1.F;  // Seconds without motion; a pause starts a new drag.
    std::array<BurnV2GroundRecord, MAX_RECORDS> records{};
    std::array<HyprimateContinuationRecordInfoV1, MAX_RECORDS> metadata{};
    std::array<HyprimateContinuationNoticeV1, MAX_RECORDS> notices{};
    std::array<PieceInstance, BurnTrail::MAX_PIECES> pieces{};

    bool usable_rect(const float (&r)[4]) {
        return std::isfinite(r[0]) && std::isfinite(r[1]) && std::isfinite(r[2]) &&
               std::isfinite(r[3]) && r[2] >= 0 && r[3] >= 0;
    }
    BurnTrailBox to_box(const float (&r)[4]) {
        return {r[0], r[1], r[2], r[3]};
    }
    std::array<float, 4> as_array(BurnTrailBox r) {
        return {r.x, r.y, r.w, r.h};
    }

    HyprimateParameterV1 vec4_parameter(const std::array<float, 4> &v) {
        HyprimateParameterV1 p{HyprimateVeC4, 0, {}};
        for (unsigned i = 0; i < 4; ++i) p.words[i] = std::bit_cast<std::uint32_t>(v[i]);
        return p;
    }
}  // namespace

extern "C" HYPRIMATE_ENTRY("ground_begin") std::int32_t ground_begin() {
    if (begun) return -1;
    begun = true;
    trail.reset();
    return 0;
}

extern "C" HYPRIMATE_ENTRY("visual_update") std::int32_t visual_update() {
    if (!begun) return -1;
    HyprimateContinuationScreenV1 clock{};
    HyprimateContinuationOutputV1 output{};
    if (hyprimate_continuation_screen(&clock) || hyprimate_continuation_output(&output)) return -1;
    for (const double v : output.logical)
        if (!std::isfinite(v)) return -1;
    if (!(output.scale > 0) || !std::isfinite(output.scale)) return -1;
    const BurnTrailBox screen{float(output.logical[0]),
        float(output.logical[1]),
        float(output.logical[2]),
        float(output.logical[3])};
    if (screen.empty()) return -1;
    if (clock.width == 0 || clock.height == 0 || int(clock.width) > MAX_OUTPUT_W ||
        int(clock.height) > MAX_OUTPUT_H)
        return -1;
    const float pixel_w = float(clock.width), pixel_h = float(clock.height);

    if (output.regular_scope != regular_scope || output.special_scope != special_scope) {
        regular_scope = output.regular_scope;
        special_scope = output.special_scope;
        trail.reset();
        resting_count = 0;
    }

    const int count = hyprimate_continuation_record_count();
    if (count < 0 || count > int(MAX_RECORDS)) return -1;
    if (count && (hyprimate_continuation_read_records(0, records.data(), std::uint32_t(count)) ||
                     hyprimate_continuation_record_info(0, metadata.data(), std::uint32_t(count))))
        return -1;

    // The host accepts a result only after every notice was read. An interrupted window
    // needs nothing here: its sweeps stop and the paper behind it burns out on its own.
    const int notice_count = hyprimate_continuation_notice_count();
    if (notice_count < 0 || notice_count > int(MAX_RECORDS)) return -1;
    if (notice_count &&
        hyprimate_continuation_read_notices(0, notices.data(), std::uint32_t(notice_count)))
        return -1;

    // Open and Close draw in the window half; here they only keep the scope alive.
    // Motion samples become sweeps. More than four producers merge into slot 3.
    bool keep_alive = false;
    BurnTrailDensity density{};
    std::uint64_t seed = 0;
    std::array<BurnTrailSweep, SWEEP_SLOTS> sweeps{};
    std::array<std::uint64_t, SWEEP_SLOTS> producers{};
    std::size_t sweep_count = 0;
    std::array<Resting, SWEEP_SLOTS> events{};  // Windows opening or closing this tick.
    std::size_t event_count = 0;
    for (int i = 0; i < count; ++i) {
        const auto &r = records[std::size_t(i)];
        last_fire = r.fire_color;
        last_char = r.char_color;
        last_char_opacity = r.char_opacity;
        fire_distance = r.fire_distance;
        fire_size = r.fire_size;
        fire_lifetime = r.fire_lifetime;
        char_lifetime = r.char_lifetime;
        seed = std::uint64_t(r.seed_hi) << 32 | r.seed_lo;
        if (r.event == std::uint32_t(HyprimateOpen) || r.event == std::uint32_t(HyprimateClose)) {
            keep_alive = true;
            if (usable_rect(r.capture) && event_count < SWEEP_SLOTS)
                events[event_count++] = {to_box(r.capture),
                    metadata[std::size_t(i)].producer_token,
                    TEAR_CLOSE,
                    r.event == std::uint32_t(HyprimateOpen)};
            continue;
        }
        if (!(r.motion_flags & HyprimateWindowMotionSample)) continue;
        if (!usable_rect(r.from_capture) || !usable_rect(r.to_capture)) return -1;
        density = {std::max(0.F, r.ember_density), std::max(0.F, r.fragment_density)};
        const BurnTrailSweep sweep{to_box(r.from_capture), to_box(r.to_capture)};
        const std::uint64_t producer = metadata[std::size_t(i)].producer_token;
        std::size_t slot = sweep_count;
        for (std::size_t s = 0; s < sweep_count; ++s)
            if (producers[s] == producer) {
                slot = s;
                break;
            }
        if (slot == sweep_count && sweep_count < SWEEP_SLOTS) {
            producers[sweep_count] = producer;
            sweeps[sweep_count++] = sweep;
            continue;
        }
        if (slot < sweep_count) {
            sweeps[slot].to = sweep.to;
            continue;
        }
        slot = SWEEP_SLOTS - 1;
        sweeps[slot].from = trail_union(sweeps[slot].from, sweep.from);
        sweeps[slot].to = trail_union(sweeps[slot].to, sweep.to);
    }

    if (!trail.live()) resting_count = 0;
    for (std::size_t i = 0; i < resting_count; ++i) resting[i].still += float(clock.delta_s);
    // fire_distance holds at the window's speed: the paper it bares must be gone that far behind.
    std::array<float, SWEEP_SLOTS> stretch{1.F, 1.F, 1.F, 1.F};
    const float tick = std::max(float(clock.delta_s), .001F);
    for (std::size_t s = 0; s < sweep_count; ++s) {
        // A new drag of a window has a new producer but starts where that window rests.
        const auto &from = sweeps[s].from;
        const auto &to = sweeps[s].to;
        std::size_t k = 0;
        while (
            k < resting_count && resting[k].producer != producers[s] &&
            !(std::abs(resting[k].box.x - from.x) < 2 && std::abs(resting[k].box.y - from.y) < 2 &&
                std::abs(resting[k].box.w - from.w) < 2 && std::abs(resting[k].box.h - from.h) < 2))
            ++k;
        const bool known = k < resting_count;
        if (k == resting_count) {
            if (resting_count < SWEEP_SLOTS)
                ++resting_count;
            else  // Forget the window that has been still the longest.
                k = std::size_t(
                    std::max_element(resting.begin(),
                        resting.end(),
                        [](const Resting &a, const Resting &b) { return a.still < b.still; }) -
                    resting.begin());
        }
        const float speed =
            std::max(std::hypot(to.x - from.x, to.y - from.y),
                std::hypot(to.right() - from.right(), to.bottom() - from.bottom())) /
            tick;
        const bool dragged = known && resting[k].speed > 0 && resting[k].still < .2F;
        const float smooth =
            dragged ? resting[k].speed + (speed - resting[k].speed) * std::min(1.F, tick / .15F)
                    : speed;
        resting[k] = {to, producers[s], 0.F, false, smooth};
        // Explicit duration overrides speed-based timing, not the shader's distance cutoff.
        if (fire_lifetime > 0)
            stretch[s] = std::max(.001F, fire_lifetime) / BURN_TIME;
        else if (fire_distance > 0)
            stretch[s] = std::clamp(fire_distance / (std::max(smooth, SLOWEST) * BURN_TIME),
                .1F,
                BurnTrail::MAX_STRETCH);
    }

    for (std::size_t e = 0; e < event_count; ++e) {
        std::size_t k = 0;
        while (k < resting_count && resting[k].producer != events[e].producer &&
               !(std::abs(resting[k].box.x - events[e].box.x) < 2 &&
                   std::abs(resting[k].box.y - events[e].box.y) < 2))
            ++k;
        if (events[e].opening) {
            if (k == resting_count) {
                if (resting_count == SWEEP_SLOTS) continue;
                ++resting_count;
            }
            resting[k] = events[e];
        } else if (k < resting_count) {
            resting[k] = resting[--resting_count];  // A closing window covers nothing.
        }
    }

    seed ^= clock.tick;
    trail.step(
        sweeps.data(), sweep_count, float(clock.delta_s), seed, density, stretch, char_lifetime);

    const std::size_t piece_count = trail.write(std::span<PieceInstance>(pieces));
    if (hyprimate_upload(0, pieces.data(), std::uint32_t(piece_count * sizeof(PieceInstance))))
        return -1;

    const bool drag_start = sweep_count && since_sweep > .1F;
    since_sweep = sweep_count ? 0.F : since_sweep + float(clock.delta_s);
    // Windows at rest join the sweeps in place, so the paper below them does not ignite.
    std::array<float, 4> inset{};
    std::size_t covered = sweep_count;
    for (std::size_t s = 0; s < sweep_count; ++s) inset[s] = TEAR_INSET;
    for (std::size_t i = 0; i < resting_count && covered < SWEEP_SLOTS; ++i) {
        if (resting[i].still <= 0) continue;  // Moved this tick; its sweep is already there.
        sweeps[covered] = {resting[i].box, resting[i].box};
        inset[covered++] = resting[i].opening
                               ? -1.F
                               : TEAR_INSET * std::max(0.F, 1.F - resting[i].still / TEAR_CLOSE);
    }
    const std::array<float, 4> clockValue{
        trail.clock(), trail.dt(), float(covered), drag_start ? 1.F : 0.F};
    const HyprimateParameterV1 clockParameter = vec4_parameter(clockValue);
    if (hyprimate_set_parameter(PASS_VISUAL_UPDATE_TRAIL_CLOCK, &clockParameter)) return -1;
    const std::array<std::uint32_t, SWEEP_SLOTS> fromSlots{PASS_VISUAL_UPDATE_SWEEP_FROM0,
        PASS_VISUAL_UPDATE_SWEEP_FROM1,
        PASS_VISUAL_UPDATE_SWEEP_FROM2,
        PASS_VISUAL_UPDATE_SWEEP_FROM3};
    const std::array<std::uint32_t, SWEEP_SLOTS> toSlots{PASS_VISUAL_UPDATE_SWEEP_TO0,
        PASS_VISUAL_UPDATE_SWEEP_TO1,
        PASS_VISUAL_UPDATE_SWEEP_TO2,
        PASS_VISUAL_UPDATE_SWEEP_TO3};
    for (std::size_t i = 0; i < SWEEP_SLOTS; ++i) {
        const BurnTrailSweep sweep = i < covered ? sweeps[i] : BurnTrailSweep{};
        const auto from = vec4_parameter(as_array(sweep.from));
        const auto to = vec4_parameter(as_array(sweep.to));
        if (hyprimate_set_parameter(fromSlots[i], &from) ||
            hyprimate_set_parameter(toSlots[i], &to))
            return -1;
    }
    const auto insetParameter = vec4_parameter(inset);
    if (hyprimate_set_parameter(PASS_VISUAL_UPDATE_TRAIL_INSET, &insetParameter)) return -1;
    const auto stretchParameter = vec4_parameter(stretch);
    if (hyprimate_set_parameter(PASS_VISUAL_UPDATE_TRAIL_STRETCH, &stretchParameter)) return -1;
    const HyprimateParameterV1 logicalScreenParameter = vec4_parameter(as_array(screen));
    if (hyprimate_set_parameter(PASS_VISUAL_UPDATE_VISUAL_LOGICAL_SCREEN, &logicalScreenParameter))
        return -1;
    const HyprimateParameterV1 fireParameter = vec4_parameter(last_fire);
    if (hyprimate_set_parameter(PASS_VISUAL_UPDATE_FIRE_COLOR, &fireParameter)) return -1;
    const HyprimateParameterV1 charParameter = vec4_parameter(last_char);
    if (hyprimate_set_parameter(PASS_VISUAL_UPDATE_CHAR_COLOR, &charParameter)) return -1;
    for (const auto &[slot, value] : {std::pair{PASS_VISUAL_UPDATE_CHAR_OPACITY, last_char_opacity},
             std::pair{PASS_VISUAL_UPDATE_CHAR_LIFETIME, char_lifetime},
             std::pair{PASS_VISUAL_UPDATE_FIRE_DISTANCE, fire_distance},
             std::pair{PASS_VISUAL_UPDATE_FIRE_SIZE, fire_size}}) {
        const HyprimateParameterV1 parameter{
            HyprimateFloat, 0, {std::bit_cast<std::uint32_t>(value), 0, 0, 0}};
        if (hyprimate_set_parameter(slot, &parameter)) return -1;
    }
    const HyprimateParameterV1 pieceCountParameter{
        HyprimateInt, 0, {std::uint32_t(piece_count), 0, 0, 0}};
    if (hyprimate_set_parameter(PASS_VISUAL_UPDATE_TRAIL_PIECE_COUNT, &pieceCountParameter))
        return -1;

    const bool running = trail.live() || keep_alive;
    struct Result {
        HyprimateContinuationFrameResultV1 header;
        HyprimateContinuationDrawV1 draw;
    } result{};
    result.header.version = 1;
    result.header.status = running ? HyprimateContinuationRunning : HyprimateContinuationComplete;
    BurnTrailBox fp{};
    if (trail.live() && trail.footprint(fp, std::max(1.F, fire_size))) {
        const float x0 =
            std::clamp(std::floor((fp.x - screen.x) * pixel_w / screen.w), 0.F, pixel_w);
        const float y0 =
            std::clamp(std::floor((fp.y - screen.y) * pixel_h / screen.h), 0.F, pixel_h);
        const float x1 =
            std::clamp(std::ceil((fp.right() - screen.x) * pixel_w / screen.w), 0.F, pixel_w);
        const float y1 =
            std::clamp(std::ceil((fp.bottom() - screen.y) * pixel_h / screen.h), 0.F, pixel_h);
        if (x1 > x0 && y1 > y0) {
            result.header.draw_count = 1;
            result.draw.placement = HyprimateContinuationPostWallpaper;
            result.draw.count = 4;
            result.header.footprint[0] = result.draw.clip[0] = x0;
            result.header.footprint[1] = result.draw.clip[1] = y0;
            result.header.footprint[2] = result.draw.clip[2] = x1 - x0;
            result.header.footprint[3] = result.draw.clip[3] = y1 - y0;
        }
    }
    return hyprimate_continuation_frame_result(&result.header);
}
