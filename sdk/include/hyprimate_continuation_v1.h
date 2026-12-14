#ifndef HYPRIMATE_CONTINUATION_V1_H
#define HYPRIMATE_CONTINUATION_V1_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum HyprimateContinuationStatusV1 {
    HYPRIMATE_CONTINUATION_RUNNING = 0,
    HYPRIMATE_CONTINUATION_COMPLETE = 1
};
enum HyprimateContinuationPlacementV1 {
    HYPRIMATE_CONTINUATION_POST_WALLPAPER = 0,
    HYPRIMATE_CONTINUATION_UNDER_OWNER = 1,
    HYPRIMATE_CONTINUATION_POST_WINDOWS = 2
};
typedef struct {
    uint64_t tick;
    double elapsed_s, delta_s;
    uint32_t width, height, reserved[2];
} HyprimateContinuationScreenV1;
typedef struct {
    double logical[4], scale;
    // Nonzero tags identify regular/special authority. Both zero means output-wide pinned;
    // only that partition uses zero as its record/notice scope tag.
    uint32_t regular_scope, special_scope;
    uint64_t stream_seed;
} HyprimateContinuationOutputV1;

enum HyprimateContinuationObserveFlagsV1 { HYPRIMATE_CONTINUATION_HAS_MOTION = 1 };
typedef struct {
    double presentation_offset[2], body[4], capture[4], from_capture[4];
    uint32_t flags, reserved;
} HyprimateContinuationObserveGeometryV1;

enum HyprimateContinuationNoticeKindV1 {
    HYPRIMATE_CONTINUATION_PROGRESS = 0,
    HYPRIMATE_CONTINUATION_COMPLETED = 1,
    HYPRIMATE_CONTINUATION_INTERRUPTED = 2,
    HYPRIMATE_CONTINUATION_OWNER_DETACHED = 3
};
typedef struct {
    uint64_t producer_token, revision, event_seed;
    uint32_t scope_tag, kind;
    float progress;
    uint32_t reserved;
} HyprimateContinuationNoticeV1;


typedef struct {
    uint64_t producer_token;
    float progress;
    uint32_t scope_tag;
    uint32_t reserved[2];
} HyprimateContinuationRecordInfoV1;


typedef struct {
    uint64_t producer_token; // Required for under-owner; zero for output-wide placements.
    uint32_t placement, first, count, reserved;
    float clip[4];
} HyprimateContinuationDrawV1;

typedef struct {
    uint32_t version, status, draw_count, reserved;
    float footprint[4];
    // Immediately followed in guest memory by draw_count HyprimateContinuationDrawV1 entries.
} HyprimateContinuationFrameResultV1;
// Publication acknowledgments are independent of draw promotion. A zero id
// means no terminal result has been recorded for this declaration.
enum HyprimateContinuationPublicationResultV2 {
    HYPRIMATE_CONTINUATION_PUBLICATION_PENDING = 0,
    HYPRIMATE_CONTINUATION_PUBLICATION_ACCEPTED = 1,
    HYPRIMATE_CONTINUATION_PUBLICATION_REJECTED = 2,
    HYPRIMATE_CONTINUATION_PUBLICATION_EXPIRED = 3,
    HYPRIMATE_CONTINUATION_PUBLICATION_REVOKED = 4
};
typedef struct {
    uint64_t id;
    uint32_t result, reserved;
} HyprimateContinuationPublicationV2;
// The uint64_t correlation ID is immediately followed by count records.
// IDs are nonzero and strictly increasing per declaration.
// A return of 1 means the ID is duplicate, out of order, or another batch is
// pending; no new publication is created. Zero means staged, not accepted.
// The result remains readable until a later batch reaches a terminal outcome.
typedef struct { uint64_t id; } HyprimateContinuationBatchV2;
// Worker-only reservation: source_token is host-issued for the current
// offered sample and declaration. It is not a publication correlation ID.
// Zero means no reservation. The host can revoke it before publication.
typedef struct { uint64_t id, source_token; } HyprimateContinuationBatchV3;
// Records immediately follow this header. A return of 1 means the token or
// correlation was rejected; no record bytes were staged.
// V4 keeps at most eight IDs outstanding per declaration, including terminal
// results not yet acknowledged. IDs must be strictly increasing. The batch
// uses the V3 header; source_token is zero for synchronous producer calls and
// the offered source token for worker calls. A staged batch returns 0, while
// capacity, correlation or source rejection returns 1 without staging.
// Poll returns the oldest terminal result, or id=0 when the head is pending
// or the queue is empty. Acknowledge removes only that exact terminal head.
#define HYPRIMATE_CONTINUATION_MAX_OUTSTANDING 8

#ifdef __cplusplus
#define HYPRIMATE_CONTINUATION_ASSERT(c, m) static_assert(c, m)
#define HYPRIMATE_CONTINUATION_ALIGNOF(t) alignof(t)
#else
#define HYPRIMATE_CONTINUATION_ASSERT(c, m) _Static_assert(c, m)
#define HYPRIMATE_CONTINUATION_ALIGNOF(t) _Alignof(t)
#endif
// Wire layout is explicit and identical for C and C++: size, alignment and every field offset.
HYPRIMATE_CONTINUATION_ASSERT(sizeof(HyprimateContinuationScreenV1) == 40, "screen wire size");
HYPRIMATE_CONTINUATION_ASSERT(HYPRIMATE_CONTINUATION_ALIGNOF(HyprimateContinuationScreenV1) == 8, "screen wire alignment");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationScreenV1, tick) == 0, "screen tick offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationScreenV1, elapsed_s) == 8, "screen elapsed offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationScreenV1, delta_s) == 16, "screen delta offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationScreenV1, width) == 24, "screen width offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationScreenV1, height) == 28, "screen height offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationScreenV1, reserved) == 32, "screen reserved offset");
HYPRIMATE_CONTINUATION_ASSERT(sizeof(HyprimateContinuationOutputV1) == 56, "output wire size");
HYPRIMATE_CONTINUATION_ASSERT(HYPRIMATE_CONTINUATION_ALIGNOF(HyprimateContinuationOutputV1) == 8, "output wire alignment");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationOutputV1, logical) == 0, "output logical offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationOutputV1, scale) == 32, "output scale offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationOutputV1, regular_scope) == 40, "output regular scope offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationOutputV1, special_scope) == 44, "output special scope offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationOutputV1, stream_seed) == 48, "output stream seed offset");
HYPRIMATE_CONTINUATION_ASSERT(sizeof(HyprimateContinuationRecordInfoV1) == 24, "record metadata wire size");
HYPRIMATE_CONTINUATION_ASSERT(HYPRIMATE_CONTINUATION_ALIGNOF(HyprimateContinuationRecordInfoV1) == 8, "record metadata wire alignment");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationRecordInfoV1, producer_token) == 0, "record metadata token offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationRecordInfoV1, progress) == 8, "record metadata progress offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationRecordInfoV1, scope_tag) == 12, "record metadata scope offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationRecordInfoV1, reserved) == 16, "record metadata reserved offset");
HYPRIMATE_CONTINUATION_ASSERT(sizeof(HyprimateContinuationDrawV1) == 40, "draw wire size");
HYPRIMATE_CONTINUATION_ASSERT(HYPRIMATE_CONTINUATION_ALIGNOF(HyprimateContinuationDrawV1) == 8, "draw wire alignment");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationDrawV1, producer_token) == 0, "draw token offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationDrawV1, placement) == 8, "draw placement offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationDrawV1, first) == 12, "draw first offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationDrawV1, count) == 16, "draw count offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationDrawV1, reserved) == 20, "draw reserved offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationDrawV1, clip) == 24, "draw clip offset");
HYPRIMATE_CONTINUATION_ASSERT(sizeof(HyprimateContinuationFrameResultV1) == 32, "frame result wire size");
HYPRIMATE_CONTINUATION_ASSERT(HYPRIMATE_CONTINUATION_ALIGNOF(HyprimateContinuationFrameResultV1) == 4, "frame result wire alignment");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationFrameResultV1, version) == 0, "frame result version offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationFrameResultV1, status) == 4, "frame result status offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationFrameResultV1, draw_count) == 8, "frame result draw count offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationFrameResultV1, reserved) == 12, "frame result reserved offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationFrameResultV1, footprint) == 16, "frame result footprint offset");
HYPRIMATE_CONTINUATION_ASSERT(sizeof(HyprimateContinuationObserveGeometryV1) == 120, "observe geometry wire size");
HYPRIMATE_CONTINUATION_ASSERT(HYPRIMATE_CONTINUATION_ALIGNOF(HyprimateContinuationObserveGeometryV1) == 8, "observe geometry wire alignment");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationObserveGeometryV1, presentation_offset) == 0, "observe presentation offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationObserveGeometryV1, body) == 16, "observe body offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationObserveGeometryV1, capture) == 48, "observe capture offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationObserveGeometryV1, from_capture) == 80, "observe from capture offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationObserveGeometryV1, flags) == 112, "observe flags offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationObserveGeometryV1, reserved) == 116, "observe reserved offset");
HYPRIMATE_CONTINUATION_ASSERT(sizeof(HyprimateContinuationNoticeV1) == 40, "notice wire size");
HYPRIMATE_CONTINUATION_ASSERT(HYPRIMATE_CONTINUATION_ALIGNOF(HyprimateContinuationNoticeV1) == 8, "notice wire alignment");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationNoticeV1, producer_token) == 0, "notice token offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationNoticeV1, revision) == 8, "notice revision offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationNoticeV1, event_seed) == 16, "notice event seed offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationNoticeV1, scope_tag) == 24, "notice scope offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationNoticeV1, kind) == 28, "notice kind offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationNoticeV1, progress) == 32, "notice progress offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationNoticeV1, reserved) == 36, "notice reserved offset");
HYPRIMATE_CONTINUATION_ASSERT(sizeof(HyprimateContinuationPublicationV2) == 16, "publication wire size");
HYPRIMATE_CONTINUATION_ASSERT(HYPRIMATE_CONTINUATION_ALIGNOF(HyprimateContinuationPublicationV2) == 8, "publication wire alignment");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationPublicationV2, id) == 0, "publication id offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationPublicationV2, result) == 8, "publication result offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationPublicationV2, reserved) == 12, "publication reserved offset");
HYPRIMATE_CONTINUATION_ASSERT(sizeof(HyprimateContinuationBatchV2) == 8, "correlation batch wire size");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationBatchV2, id) == 0, "correlation batch id offset");
HYPRIMATE_CONTINUATION_ASSERT(HYPRIMATE_CONTINUATION_ALIGNOF(HyprimateContinuationBatchV2) == 8, "correlation batch wire alignment");
HYPRIMATE_CONTINUATION_ASSERT(sizeof(HyprimateContinuationBatchV3) == 16, "reserved batch wire size");
HYPRIMATE_CONTINUATION_ASSERT(HYPRIMATE_CONTINUATION_ALIGNOF(HyprimateContinuationBatchV3) == 8, "reserved batch wire alignment");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationBatchV3, id) == 0, "reserved batch id offset");
HYPRIMATE_CONTINUATION_ASSERT(offsetof(HyprimateContinuationBatchV3, source_token) == 8, "reserved batch token offset");
#undef HYPRIMATE_CONTINUATION_ASSERT
#undef HYPRIMATE_CONTINUATION_ALIGNOF

#if defined(__wasm32__)
#define HYPRIMATE_CONTINUATION_IMPORT(name) __attribute__((import_module("hyprimate_continuation_v1"), import_name(name)))
// Availability is not publication approval; staging can still fail.
int32_t hyprimate_continuation_can_stage(uint32_t declaration)
    HYPRIMATE_CONTINUATION_IMPORT("can_stage");
int32_t hyprimate_continuation_observe_geometry(HyprimateContinuationObserveGeometryV1 *geometry)
    HYPRIMATE_CONTINUATION_IMPORT("observe_geometry");
// Eligible producer Observe or Project only. The host copies before return.
int32_t hyprimate_continuation_stage_records(uint32_t declaration, const void *records, uint32_t count)
    HYPRIMATE_CONTINUATION_IMPORT("stage_records");
// Consumer Update only. The count and record layout belong to the active declaration.
int32_t hyprimate_continuation_screen(HyprimateContinuationScreenV1 *screen)
    HYPRIMATE_CONTINUATION_IMPORT("screen");
int32_t hyprimate_continuation_output(HyprimateContinuationOutputV1 *output)
    HYPRIMATE_CONTINUATION_IMPORT("output");
int32_t hyprimate_continuation_record_info(uint32_t first, HyprimateContinuationRecordInfoV1 *info,
    uint32_t count) HYPRIMATE_CONTINUATION_IMPORT("record_info");
int32_t hyprimate_continuation_record_count(void) HYPRIMATE_CONTINUATION_IMPORT("record_count");
int32_t hyprimate_continuation_read_records(uint32_t first, void *records, uint32_t count)
    HYPRIMATE_CONTINUATION_IMPORT("read_records");
int32_t hyprimate_continuation_notice_count(void) HYPRIMATE_CONTINUATION_IMPORT("notice_count");
int32_t hyprimate_continuation_read_notices(uint32_t first, HyprimateContinuationNoticeV1 *notices,
    uint32_t count) HYPRIMATE_CONTINUATION_IMPORT("read_notices");
int32_t hyprimate_continuation_frame_result(const HyprimateContinuationFrameResultV1 *result)
    HYPRIMATE_CONTINUATION_IMPORT("frame_result");
int32_t hyprimate_continuation_stage_records_v2(uint32_t declaration,
    const HyprimateContinuationBatchV2 *batch, uint32_t count)
    __attribute__((import_module("hyprimate_continuation_v2"), import_name("stage_records")));
int32_t hyprimate_continuation_publication_result(uint32_t declaration,
    HyprimateContinuationPublicationV2 *result)
    __attribute__((import_module("hyprimate_continuation_v2"), import_name("publication_result")));
int32_t hyprimate_continuation_source_token(uint32_t declaration, uint64_t *token)
    __attribute__((import_module("hyprimate_continuation_v3"), import_name("source_token")));
int32_t hyprimate_continuation_stage_records_v3(uint32_t declaration,
    const HyprimateContinuationBatchV3 *batch, uint32_t count)
    __attribute__((import_module("hyprimate_continuation_v3"), import_name("stage_records")));
int32_t hyprimate_continuation_stage_records_v4(uint32_t declaration,
    const HyprimateContinuationBatchV3 *batch, uint32_t count)
    __attribute__((import_module("hyprimate_continuation_v4"), import_name("stage_records")));
int32_t hyprimate_continuation_publication_result_v4(uint32_t declaration,
    HyprimateContinuationPublicationV2 *result)
    __attribute__((import_module("hyprimate_continuation_v4"), import_name("publication_result")));
int32_t hyprimate_continuation_acknowledge_v4(uint32_t declaration, const uint64_t *id)
    __attribute__((import_module("hyprimate_continuation_v4"), import_name("acknowledge")));
#undef HYPRIMATE_CONTINUATION_IMPORT
#endif

#ifdef __cplusplus
}
#endif
#endif
