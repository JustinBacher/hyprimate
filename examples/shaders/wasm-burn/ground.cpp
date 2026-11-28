#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <new>
#include "ground_model.hpp"
#include "hyprimate_continuation_v1.h"

namespace {
constexpr std::size_t MAX_RECORDS = 256;
constexpr std::size_t CELLS = CBurnGround::WIDTH * CBurnGround::HEIGHT;
struct Vertex { float x, y, r, g, b, a; };
std::array<Vertex, CELLS * 12> vertices{};
std::array<std::array<std::uint8_t, 4>, CELLS> atlas{}, field{};
std::array<BurnGroundRecord, MAX_RECORDS> records{};
std::array<HyprimateContinuationRecordInfoV1, MAX_RECORDS> metadata{};
std::array<HyprimateContinuationNoticeV1, MAX_RECORDS> notices{};
// Reserve zero-fill linear memory, not a static initializer in the module's data section.
alignas(BurnGroundModel) std::byte model_storage[sizeof(BurnGroundModel)];
BurnGroundModel *ground_model = nullptr;
std::uint64_t stream_seed = 0;
std::uint8_t byte(float f) { return static_cast<std::uint8_t>(std::lround(std::clamp(f, 0.F, 1.F) * 255)); }
}
extern "C" HYPRIMATE_ENTRY("ground_begin") std::int32_t ground_begin() {
    if (ground_model) return -1;
    ground_model = ::new (static_cast<void *>(model_storage)) BurnGroundModel;
    return 0;
}
extern "C" HYPRIMATE_ENTRY("ground_update") std::int32_t ground_update() {
    if (!ground_model) return -1;
    auto &model = *ground_model;
    HyprimateContinuationScreenV1 clock{};
    HyprimateContinuationOutputV1 output{};
    if (hyprimate_continuation_screen(&clock) || hyprimate_continuation_output(&output)) return -1;
    if (!stream_seed) {
        if (!model.ground.initialize_stream(output.stream_seed)) return -1;
        stream_seed = output.stream_seed;
    } else if (stream_seed != output.stream_seed) return -1;
    using namespace hyprimate;
    using namespace hyprimate::animation;
    const Box box{output.logical[0], output.logical[1], output.logical[2], output.logical[3]};
    if (!is_usable(box) || !(output.scale > 0) || !std::isfinite(output.scale)) return -1;
    ScreenFacts screen{}; screen.monitor = 1; screen.enabled = true; screen.screen = box;
    screen.scale = output.scale; screen.workspace = output.regular_scope;
    screen.special_workspace = output.special_scope;
    screen.now = Clock::time_point{} + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(clock.elapsed_s));
    model.tick(screen);
    const int count = hyprimate_continuation_record_count();
    if (count < 0 || count > static_cast<int>(MAX_RECORDS)) return -1;
    if (count && (hyprimate_continuation_read_records(0, records.data(), count) ||
            hyprimate_continuation_record_info(0, metadata.data(), count))) return -1;
    for (int i = 0; i < count; ++i)
        if (!model.apply(records[i], metadata[i].producer_token, metadata[i].scope_tag, screen)) return -1;
    const int notice_count = hyprimate_continuation_notice_count();
    if (notice_count < 0 || notice_count > static_cast<int>(MAX_RECORDS)) return -1;
    if (notice_count && hyprimate_continuation_read_notices(0, notices.data(), notice_count)) return -1;
    for (int i = 0; i < notice_count; ++i)
        if (notices[i].kind == HYPRIMATE_CONTINUATION_INTERRUPTED)
            model.ground.release_routed(notices[i].event_seed, notices[i].producer_token);
    // Lossless diagnostic atlas: one little-endian float per RGBA8 pixel.
    atlas.fill({});
    std::size_t opening_count = 0, particle_count = 0, at = 1;
    const auto word = [&](float f) {
        const auto bits = std::bit_cast<std::uint32_t>(f);
        for (unsigned i = 0; i < 4; ++i) atlas[at][i] = static_cast<std::uint8_t>(bits >> (i * 8));
        ++at;
    };
    for (const auto &area : model.ground.areas()) {
        if (area.monitor != 1 || (area.workspace && area.workspace != screen.workspace &&
                area.workspace != screen.special_workspace)) continue;
        for (std::size_t i = 0; i < area.opening_count && opening_count < 32; ++i) {
            const auto &opening = area.openings[i]; const auto &b = opening.front.capture;
            word(static_cast<float>((b.x-box.x)/box.w)); word(static_cast<float>((b.y-box.y)/box.h));
            word(static_cast<float>(b.w/box.w)); word(static_cast<float>(b.h/box.h));
            word(static_cast<float>(opening.front.progress)); word(burn_phase(opening.front.seed));
            word(static_cast<float>(opening.width)); word(static_cast<float>(opening.variation));
            ++opening_count;
        }
    }
    at = 1 + 32 * 8;
    for (const auto &area : model.ground.areas()) {
        if (area.monitor != 1 || (area.workspace && area.workspace != screen.workspace &&
                area.workspace != screen.special_workspace)) continue;
        for (std::size_t i = 0; i < area.particle_count && particle_count < 384; ++i) {
            const auto &p = area.particles[i]; const double radius = p.size * 1.1 + 2;
            if (p.position.x+radius < box.x || p.position.y+radius < box.y ||
                p.position.x-radius > box.x+box.w || p.position.y-radius > box.y+box.h) continue;
            word(static_cast<float>(p.position.x-box.x)); word(static_cast<float>(p.position.y-box.y));
            word(static_cast<float>(p.size)); word(static_cast<float>(p.angle));
            const bool paper = p.kind == CBurnGround::Particle::Kind::Paper;
            word(paper ? static_cast<float>((p.source.x-box.x)/box.w) : 0);
            word(paper ? static_cast<float>((p.source.y-box.y)/box.h) : 0);
            word(static_cast<float>(std::clamp(p.fold,-1.0,1.0)));
            word(static_cast<float>(std::clamp(p.age/p.lifetime,0.0,1.0)));
            word(static_cast<float>(std::clamp(p.char_depth,0.0,1.0)));
            word(static_cast<float>(std::clamp(p.shape,0.0,1.0)));
            word(static_cast<float>(p.kind)); ++particle_count;
        }
    }
    atlas[0] = {static_cast<std::uint8_t>(opening_count), static_cast<std::uint8_t>(particle_count),
        static_cast<std::uint8_t>(particle_count >> 8), 0};
    field.fill({});
    for (const auto &area : model.ground.areas()) {
        if (area.monitor != 1 || (area.workspace && area.workspace != screen.workspace &&
                area.workspace != screen.special_workspace)) continue;
        for (std::size_t i = 0; i < CELLS; ++i) {
            const auto &cell = area.cells[i];
            const auto d = cell.damage(), m = cell.movement_damage();
            if (d > 0) { field[i][0] = std::max(field[i][0], byte(d)); field[i][1] = std::max(field[i][1], byte(cell.heat())); }
            if (m > 0) { field[i][2] = std::max(field[i][2], byte(m)); field[i][3] = std::max(field[i][3], byte(cell.movement_heat())); }
        }
    }
    constexpr std::array<std::array<float, 2>, 6> corners{{{0,0},{1,0},{1,1},{0,0},{1,1},{0,1}}};
    for (std::size_t i = 0; i < CELLS; ++i) for (std::size_t j = 0; j < 6; ++j) {
        const auto &c = corners[j]; const auto &p = field[i];
        vertices[i*6+j] = {(float(i % CBurnGround::WIDTH)+c[0])/CBurnGround::WIDTH,
            (float(i / CBurnGround::WIDTH)+c[1])/CBurnGround::HEIGHT,
            p[0]/255.F,p[1]/255.F,p[2]/255.F,p[3]/255.F};
    }
    for (std::size_t i = 0; i < CELLS; ++i) for (std::size_t j = 0; j < 6; ++j) {
        const auto &c = corners[j]; const auto &p = atlas[i];
        vertices[CELLS*6+i*6+j] = {(float(i % CBurnGround::WIDTH)+c[0])/CBurnGround::WIDTH,
            (float(i / CBurnGround::WIDTH)+c[1])/CBurnGround::HEIGHT,
            p[0]/255.F,p[1]/255.F,p[2]/255.F,p[3]/255.F};
    }
    if (hyprimate_upload(0, vertices.data(), sizeof vertices)) return -1;
    struct Result { HyprimateContinuationFrameResultV1 header; HyprimateContinuationDrawV1 draw[2]; } result{};
    result.header.version = 1;
    result.header.status = model.ground.active(1) ? HYPRIMATE_CONTINUATION_RUNNING : HYPRIMATE_CONTINUATION_COMPLETE;
    if (result.header.status == HYPRIMATE_CONTINUATION_RUNNING) {
        result.header.draw_count = 2; result.header.footprint[2] = clock.width; result.header.footprint[3] = clock.height;
        for (unsigned i = 0; i < 2; ++i) {
            result.draw[i].placement = HYPRIMATE_CONTINUATION_POST_WALLPAPER;
            result.draw[i].first = i * CELLS * 6;
            result.draw[i].count = CELLS * 6;
            result.draw[i].clip[2] = clock.width; result.draw[i].clip[3] = clock.height;
        }
    }
    return hyprimate_continuation_frame_result(&result.header);
}
