#include "hyprimate_wasm_v1.h"
#include "hyprimate_continuation_v1.h"

static unsigned updates;
static struct {
    HyprimateContinuationFrameResultV1 header;
    HyprimateContinuationDrawV1 draw;
    HyprimateContinuationDrawV1 second;
} result;

HYPRIMATE_ENTRY("begin") int begin(void) { return 0; }
HYPRIMATE_ENTRY("observe") int observe(void) { return 0; }
HYPRIMATE_ENTRY("project") int project(void) {
    const float record = 1.0f;
    return hyprimate_continuation_stage_records(0, &record, 1);
}
HYPRIMATE_ENTRY("consumer_init") int consumer_init(void) { updates = 0; return 0; }
HYPRIMATE_ENTRY("consumer_update") int consumer_update(void) {
    HyprimateContinuationScreenV1 screen = {0};
    HyprimateContinuationOutputV1 output = {0};
    HyprimateContinuationRecordInfoV1 info[16] = {{0}};
    float record = 0;
    if (hyprimate_continuation_screen(&screen) || hyprimate_continuation_output(&output) ||
        (output.stream_seed != 1 && output.stream_seed != 2 && output.stream_seed != 3 && output.stream_seed != 4)) return 1;
    const uint32_t scope = output.regular_scope ? output.regular_scope : output.special_scope;
    const int count = hyprimate_continuation_record_count();
    if (count < 0 || (count && hyprimate_continuation_read_records(0, &record, 1))) return 1;
    if (count && (hyprimate_continuation_record_info(0, info, (uint32_t)count) ||
        info[0].producer_token != 7 || info[0].scope_tag != scope)) return 1;
    const int notice_count = hyprimate_continuation_notice_count();
    HyprimateContinuationNoticeV1 notices[768] = {{0}};
    const int read_count = notice_count - (record == 4.0f && notice_count ? 1 : 0);
    if (notice_count < 0 || notice_count > 768 ||
        (read_count && hyprimate_continuation_read_notices(0, notices, (uint32_t)read_count)) ||
        (read_count && hyprimate_continuation_read_notices(0, notices, 1))) return 1;
    // Consecutive stock motion samples must arrive one per tick with their own notice.
    const int motion = record == 5.0f || record == 6.0f;
    if (motion && (count != 1 || read_count != 1 || record != 5.0f + updates ||
        notices[0].revision != updates + 1)) return 1;
    const uint32_t expected = motion ? HYPRIMATE_CONTINUATION_PROGRESS : HYPRIMATE_CONTINUATION_INTERRUPTED;
    if (read_count && (notices[0].producer_token != 7 || notices[0].scope_tag != scope ||
        notices[0].kind != expected || notices[0].event_seed != 9 ||
        notices[read_count - 1].producer_token != 7)) return 1;
    if (record == 2.0f) __builtin_trap();
    result.header.reserved = record == 3.0f;
    ++updates;
    result.header.version = 1;
    result.header.status = HYPRIMATE_CONTINUATION_RUNNING;
    result.header.draw_count = output.stream_seed == 3 ? 2 : 1;
    result.header.footprint[2] = (float)screen.width;
    result.header.footprint[3] = (float)screen.height;
    result.draw.placement = output.stream_seed == 2 ?
        HYPRIMATE_CONTINUATION_POST_WALLPAPER : HYPRIMATE_CONTINUATION_POST_WINDOWS;
    result.draw.first = 0;
    result.draw.count = 3;
    result.draw.clip[2] = (float)screen.width;
    result.draw.clip[3] = (float)screen.height;
    if (output.stream_seed == 3 || output.stream_seed == 4) result.draw.clip[0] = (float)screen.width;
    if (output.stream_seed == 3) {
        result.second = result.draw;
        result.second.clip[0] = 0;
    }
    return hyprimate_continuation_frame_result(&result.header);
}

// Used by the consumer's instance-prefix regression: populate the tail first,
// then exercise an empty draw, a valid prefix, and a prefix that is too short.
HYPRIMATE_ENTRY("instance_update") int instance_update(void) {
    const float instances[4] = {1, 1, 1, 1};
    const unsigned lengths[] = {4, 0, 2, 1};
    const unsigned counts[] = {2, 0, 2, 2};
    const unsigned step = updates < 4 ? updates++ : 3;
    HyprimateParameterV1 count = {0};
    count.type = HYPRIMATE_INT;
    count.words[0] = counts[step];
    HyprimateContinuationScreenV1 screen = {0};
    if (hyprimate_continuation_screen(&screen) ||
        hyprimate_upload(0, instances, lengths[step] * sizeof(float)) ||
        hyprimate_set_parameter(0, &count)) return 1;
    result.header.version = 1;
    result.header.status = HYPRIMATE_CONTINUATION_RUNNING;
    result.header.draw_count = 1;
    result.header.reserved = 0;
    result.header.footprint[2] = (float)screen.width;
    result.header.footprint[3] = (float)screen.height;
    result.draw.placement = HYPRIMATE_CONTINUATION_POST_WINDOWS;
    result.draw.first = 0;
    result.draw.count = 3;
    result.draw.clip[2] = (float)screen.width;
    result.draw.clip[3] = (float)screen.height;
    return hyprimate_continuation_frame_result(&result.header);
}

// A shared vertex/instance buffer must be uploaded in full, even when the
// partial upload covers both the drawn vertices and instances.
HYPRIMATE_ENTRY("mixed_update") int mixed_update(void) {
    const float values[4] = {1, 1, 1, 1};
    const unsigned length = updates++ == 0 ? 4 : 3;
    HyprimateContinuationScreenV1 screen = {0};
    if (hyprimate_continuation_screen(&screen) ||
        hyprimate_upload(0, values, length * sizeof(float))) return 1;
    result.header.version = 1;
    result.header.status = HYPRIMATE_CONTINUATION_RUNNING;
    result.header.draw_count = 1;
    result.header.reserved = 0;
    result.header.footprint[2] = (float)screen.width;
    result.header.footprint[3] = (float)screen.height;
    result.draw.placement = HYPRIMATE_CONTINUATION_POST_WINDOWS;
    result.draw.first = 0;
    result.draw.count = 3;
    result.draw.clip[2] = (float)screen.width;
    result.draw.clip[3] = (float)screen.height;
    return hyprimate_continuation_frame_result(&result.header);
}
// Per-buffer vertex-prefix regression: the record selects upload lengths and
// order for two vertex buffers (0: 48 bytes, 1: 96 bytes) plus an unrelated
// buffer (2) that no mesh reads, which must be uploaded in full. Buffer 0
// needs 24 bytes for a 3-vertex draw (stride 8, 2 components); buffer 1
// needs 40 (offset 4, stride 16, 1 component).
HYPRIMATE_ENTRY("vertex_prefix_update") int vertex_prefix_update(void) {
    static const float zeroes[36] = {0};
    float record = 0;
    HyprimateContinuationScreenV1 screen = {0};
    if (hyprimate_continuation_screen(&screen)) return 1;
    const int count = hyprimate_continuation_record_count();
    if (count < 0 || (count && hyprimate_continuation_read_records(0, &record, 1))) return 1;
    unsigned lengths[3] = {0, 0, 0};
    int order[3] = {0, 1, 2};
    if (record == 10.0f) { lengths[0] = 24; lengths[1] = 40; lengths[2] = 16; }
    else if (record == 11.0f) { lengths[0] = 24; lengths[1] = 40; lengths[2] = 16; order[0] = 1; order[1] = 0; }
    else if (record == 12.0f) { lengths[0] = 16; lengths[1] = 64; lengths[2] = 16; }
    else if (record == 13.0f) { lengths[0] = 16; lengths[1] = 64; lengths[2] = 16; order[0] = 1; order[1] = 0; }
    else if (record == 14.0f) { lengths[0] = 24; lengths[1] = 32; lengths[2] = 16; }
    else if (record == 15.0f) { lengths[0] = 48; lengths[1] = 96; lengths[2] = 16; }
    else if (record == 16.0f) { lengths[0] = 0; lengths[1] = 40; lengths[2] = 16; }
    else return 1;
    const float *data[3] = {zeroes, zeroes + 12, zeroes};
    for (int i = 0; i < 3; ++i)
        if (hyprimate_upload((uint32_t)order[i], data[order[i]], lengths[order[i]])) return 1;
    result.header.version = 1;
    result.header.status = HYPRIMATE_CONTINUATION_RUNNING;
    result.header.draw_count = 1;
    result.header.reserved = 0;
    result.header.footprint[2] = (float)screen.width;
    result.header.footprint[3] = (float)screen.height;
    result.draw.placement = HYPRIMATE_CONTINUATION_POST_WINDOWS;
    result.draw.first = 0;
    result.draw.count = 3;
    result.draw.clip[2] = (float)screen.width;
    result.draw.clip[3] = (float)screen.height;
    return hyprimate_continuation_frame_result(&result.header);
}
