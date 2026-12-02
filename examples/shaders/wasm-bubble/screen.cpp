// Numerical screen consumer. Presentation remains disabled until a Bubble screen
// package supplies compatible draw resources and passes.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <new>

#include "hyprimate_wasm_v1.h"
#include "hyprimate_continuation_v1.h"
#include "window/bubble/BubbleScreen.hpp"

namespace {
using namespace hyprimate::bubble_screen;
static_assert(sizeof(Record) == 100);
constexpr std::size_t MAX_PRODUCERS = 8;
struct Producer {
    alignas(Store) unsigned char storage[sizeof(Store)];
    Store *store = nullptr;
    std::uint64_t token = 0, event_seed = 0, notice_revision = 0, revision = 0;
    std::uint32_t scope = 0;
    float duration = 0, progress = 0;
    bool finished = false, event_known = false;
};
std::array<Producer, MAX_PRODUCERS> producers{};
View view{}, part{};
std::array<Record, MAX_RECORDS> records{}, batch{};
std::array<HyprimateContinuationRecordInfoV1, MAX_RECORDS> metadata{};
std::array<HyprimateContinuationNoticeV1, MAX_RECORDS> notices{};
std::uint64_t stream_seed = 0, last_tick = 0;
bool started = false, seen = false;

bool scope_valid(std::uint32_t scope, const HyprimateContinuationOutputV1 &output) {
    return scope ? scope == output.regular_scope || scope == output.special_scope :
        !output.regular_scope && !output.special_scope;
}
Producer *find(std::uint64_t token, std::uint32_t scope) {
    for (auto &p : producers) if (p.token == token) return p.scope == scope ? &p : nullptr;
    for (auto &p : producers) if (!p.token) {
        p.token = token; p.scope = scope;
        p.store = new(p.storage) Store(stream_seed);
        seen = true;
        return &p;
    }
    return nullptr;
}
void include(Lane &a, const Lane &b) {
    if (!(b[2] > 0 && b[3] > 0)) return;
    if (!(a[2] > 0 && a[3] > 0)) { a = b; return; }
    const float x = std::min(a[0], b[0]), y = std::min(a[1], b[1]);
    a[2] = std::max(a[0] + a[2], b[0] + b[2]) - x;
    a[3] = std::max(a[1] + a[3], b[1] + b[3]) - y;
    a[0] = x; a[1] = y;
}
bool publish_view() {
    view = {};
    // First determine the common wake centre; wake vertices are centre-relative.
    for (const auto &p : producers) if (p.store) {
        p.store->view(part);
        include(view.bounds, part.bounds);
        include(view.wake_bounds, part.wake_bounds);
    }
    std::size_t nodes = 0, segments = 0, bubbles = 0, beads = 0;
    bool material = false;
    for (const auto &p : producers) if (p.store) {
        p.store->view(part);
        const auto n = static_cast<std::size_t>(part.counts[0]);
        const auto s = static_cast<std::size_t>(part.counts[1]);
        const auto b = static_cast<std::size_t>(part.counts[2]);
        const auto d = static_cast<std::size_t>(part.counts[3]);
        if (n > hyprimate::K_BUBBLE_WAKE_NODES - nodes || s > hyprimate::K_BUBBLE_WAKE_SEGMENTS - segments ||
            b > hyprimate::K_BUBBLE_WAKE_BUBBLES - bubbles || d > MAX_BEADS - beads) return false;
        if (!material) { view.material = part.material; material = true; }
        const float dx = part.wake_bounds[0] + part.wake_bounds[2] * .5f -
            view.wake_bounds[0] - view.wake_bounds[2] * .5f;
        const float dy = part.wake_bounds[1] + part.wake_bounds[3] * .5f -
            view.wake_bounds[1] - view.wake_bounds[3] * .5f;
        for (std::size_t i = 0; i < n; ++i) {
            view.nodes[(nodes+i)*2] = part.nodes[i*2];
            view.nodes[(nodes+i)*2][0] += dx; view.nodes[(nodes+i)*2][1] += dy;
            view.nodes[(nodes+i)*2+1] = part.nodes[i*2+1];
        }
        for (std::size_t i = 0; i < s; ++i) {
            view.segments[segments+i] = part.segments[i];
            view.segments[segments+i][0] += static_cast<float>(nodes);
        }
        for (std::size_t i = 0; i < b; ++i) {
            view.bubbles[bubbles+i] = part.bubbles[i];
            auto &bubble = view.bubbles[bubbles+i];
            bubble[0][0] += dx; bubble[0][1] += dy;
            bubble[1][0] += dx; bubble[1][1] += dy;
        }
        for (std::size_t i = 0; i < d; ++i) view.beads[beads+i] = part.beads[i];
        nodes += n; segments += s; bubbles += b; beads += d;
    }
    view.counts = {float(nodes), float(segments), float(bubbles), float(beads)};
    return true;
}
}
extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    if (started) return -1;
    started = true;
    return 0;
}
extern "C" HYPRIMATE_ENTRY("step") std::int32_t step() {
    HyprimateContinuationScreenV1 clock{};
    HyprimateContinuationOutputV1 output{};
    if (!started || hyprimate_continuation_screen(&clock) || hyprimate_continuation_output(&output) ||
        !clock.tick || clock.tick <= last_tick || !std::isfinite(clock.delta_s) ||
        clock.delta_s < 0 || !output.stream_seed || !std::isfinite(output.logical[0]) ||
        !std::isfinite(output.logical[1])) return -1;
    if (!stream_seed) stream_seed = output.stream_seed;
    else if (stream_seed != output.stream_seed) return -1;
    const int count = hyprimate_continuation_record_count();
    if (count < 0 || count > static_cast<int>(records.size()) ||
        (count && (hyprimate_continuation_read_records(0, records.data(), count) ||
            hyprimate_continuation_record_info(0, metadata.data(), count)))) return -1;
    const int notice_count = hyprimate_continuation_notice_count();
    if (notice_count < 0 || notice_count > static_cast<int>(notices.size()) ||
        (notice_count && hyprimate_continuation_read_notices(0, notices.data(), notice_count))) return -1;
    for (int i = 0; i < count; ++i) {
        const auto &m = metadata[i];
        if (!m.producer_token || !scope_valid(m.scope_tag, output) || m.reserved[0] || m.reserved[1] ||
            !std::isfinite(m.progress) || m.progress < 0 || m.progress > 1 ||
            !std::isfinite(records[i].duration) || records[i].duration <= 0) return -1;
        auto *p = find(m.producer_token, m.scope_tag);
        if (!p || p->finished || m.progress < p->progress ||
            (p->duration && p->duration != records[i].duration)) return -1;
        p->duration = records[i].duration;
    }
    for (const auto &n : std::span(notices).first(notice_count)) {
        if (!n.producer_token || !scope_valid(n.scope_tag, output) || n.reserved || !n.revision ||
            n.kind > HYPRIMATE_CONTINUATION_INTERRUPTED || !std::isfinite(n.progress) ||
            n.progress < 0 || n.progress > 1 || !find(n.producer_token, n.scope_tag)) return -1;
    }
    for (auto &p : producers) if (p.store) {
        std::size_t size = 0;
        float progress = p.progress;
        double delta = clock.delta_s;
        const auto flush = [&]() {
            if (!p.store->advance({++p.revision, delta, double(progress)*p.duration, false, false},
                    std::span(batch).first(size))) return false;
            delta = 0; size = 0; p.progress = progress;
            return true;
        };
        for (int i = 0; i < count; ++i) if (metadata[i].producer_token == p.token) {
            if (metadata[i].progress < progress) return -1;
            if (size && metadata[i].progress != progress && !flush()) return -1;
            progress = metadata[i].progress;
            batch[size++] = records[i];
            batch[size-1].origin[0] = float(double(batch[size-1].origin[0]) - output.logical[0]);
            batch[size-1].origin[1] = float(double(batch[size-1].origin[1]) - output.logical[1]);
        }
        if (!flush()) return -1;
        for (const auto &n : std::span(notices).first(notice_count)) if (n.producer_token == p.token) {
            if (p.finished || n.scope_tag != p.scope || n.revision <= p.notice_revision ||
                (p.event_known && n.event_seed != p.event_seed) || n.progress < p.progress) return -1;
            p.event_seed = n.event_seed; p.event_known = true; p.notice_revision = n.revision;
            p.progress = n.progress;
            const bool ended = n.kind == HYPRIMATE_CONTINUATION_COMPLETED;
            const bool cancelled = n.kind == HYPRIMATE_CONTINUATION_INTERRUPTED;
            if (!p.store->advance({++p.revision, 0, double(p.progress)*p.duration, ended, cancelled}, {})) return -1;
            p.finished = ended || cancelled;
        }
    }
    if (!publish_view()) return -1;
    bool complete = seen;
    for (auto &p : producers) if (p.store) {
        if (p.finished && p.store->done()) {
            p.store->~Store(); p = {};
        } else complete = false;
    }
    last_tick = clock.tick;
    alignas(8) HyprimateContinuationFrameResultV1 result{};
    result.version = 1;
    result.status = complete ? HYPRIMATE_CONTINUATION_COMPLETE : HYPRIMATE_CONTINUATION_RUNNING;
    return hyprimate_upload(0, &view, sizeof(view)) || hyprimate_continuation_frame_result(&result);
}
