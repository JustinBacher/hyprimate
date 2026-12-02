// Private, single-producer numerical continuation probe; not a presentation route.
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
alignas(Store) unsigned char storage[sizeof(Store)];
Store *store = nullptr;
View view{};
std::array<Record, MAX_RECORDS> records{};
std::array<HyprimateContinuationRecordInfoV1, MAX_RECORDS> metadata{};
std::array<HyprimateContinuationNoticeV1, MAX_RECORDS> notices{};
std::uint64_t stream_seed = 0, producer = 0, event_seed = 0, revision = 0, last_tick = 0;
float duration = 0, progress = 0;
bool finished = false, event_known = false;
}
extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    if (store) return -1;
    return 0;
}
extern "C" HYPRIMATE_ENTRY("step") std::int32_t step() {
    HyprimateContinuationScreenV1 clock{};
    HyprimateContinuationOutputV1 output{};
    if (hyprimate_continuation_screen(&clock) || hyprimate_continuation_output(&output) ||
        !clock.tick || clock.tick <= last_tick || !std::isfinite(clock.delta_s) ||
        clock.delta_s < 0 || !output.stream_seed) return -1;
    if (!store) {
        stream_seed = output.stream_seed;
        store = new(storage) Store(stream_seed);
    } else if (stream_seed != output.stream_seed) return -1;
    const int count = hyprimate_continuation_record_count();
    if (count < 0 || count > static_cast<int>(records.size())) return -1;
    if (count && (hyprimate_continuation_read_records(0, records.data(), count) ||
        hyprimate_continuation_record_info(0, metadata.data(), count))) return -1;
    const auto scope = output.regular_scope ? output.regular_scope : output.special_scope;
    for (int i = 0; i < count; ++i) {
        const auto &info = metadata[i];
        if (finished || !info.producer_token || info.scope_tag != scope ||
            !std::isfinite(info.progress) || info.progress < progress || info.progress > 1 ||
            !std::isfinite(records[i].duration) || records[i].duration <= 0 ||
            (producer && info.producer_token != producer) ||
            (duration && duration != records[i].duration) ||
            (i && info.progress != metadata[0].progress)) return -1;
        producer = info.producer_token;
        duration = records[i].duration;
    }
    if (count) progress = metadata[0].progress;
    const int notice_count = hyprimate_continuation_notice_count();
    if (notice_count < 0 || notice_count > static_cast<int>(notices.size()) ||
        (notice_count && hyprimate_continuation_read_notices(0, notices.data(), notice_count))) return -1;
    if (!store->advance({++revision, clock.delta_s, double(progress) * duration, false, false},
            std::span(records).first(count))) return -1;
    for (int i = 0; i < notice_count; ++i) {
        const auto &notice = notices[i];
        if (finished || !producer || notice.producer_token != producer || notice.scope_tag != scope ||
            !notice.revision || (event_known && notice.event_seed != event_seed) ||
            notice.kind > HYPRIMATE_CONTINUATION_INTERRUPTED || !std::isfinite(notice.progress) ||
            notice.progress < progress || notice.progress > 1) return -1;
        event_seed = notice.event_seed;
        event_known = true;
        progress = notice.progress;
        const bool ended = notice.kind == HYPRIMATE_CONTINUATION_COMPLETED;
        const bool cancelled = notice.kind == HYPRIMATE_CONTINUATION_INTERRUPTED;
        if (!store->advance({++revision, 0, double(progress) * duration, ended, cancelled}, {})) return -1;
        finished = ended || cancelled;
    }
    last_tick = clock.tick;
    store->view(view);
    alignas(8) HyprimateContinuationFrameResultV1 result{};
    result.version = 1;
    result.status = finished && store->done() ? HYPRIMATE_CONTINUATION_COMPLETE : HYPRIMATE_CONTINUATION_RUNNING;
    return hyprimate_upload(0, &view, sizeof(view)) || hyprimate_continuation_frame_result(&result);
}
