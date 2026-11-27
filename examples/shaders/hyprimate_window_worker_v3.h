#ifndef HYPRIMATE_WINDOW_WORKER_V3_H
#define HYPRIMATE_WINDOW_WORKER_V3_H

#include <stddef.h>
#include <stdint.h>
#include "hyprimate_window_worker_v1.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Little-endian. An eligible POSE may be selected for owner presentation.
 * last_drawn_serial identifies the last successful owner draw, not the most
 * recently computed or staged result. open_to_close marks an ADVANCE that
 * starts Close in the existing Open instance with advance_s == 0. */
typedef struct {
    uint32_t publish_eligible, open_to_close;
    uint64_t last_drawn_serial, reserved;
} HyprimateWindowWorkerPublicationV3;

#ifdef __cplusplus
static_assert(sizeof(HyprimateWindowWorkerPublicationV3) == 24, "worker publication size");
static_assert(offsetof(HyprimateWindowWorkerPublicationV3, last_drawn_serial) == 8, "worker publication serial offset");
#else
_Static_assert(sizeof(HyprimateWindowWorkerPublicationV3) == 24, "worker publication size");
_Static_assert(offsetof(HyprimateWindowWorkerPublicationV3, last_drawn_serial) == 8, "worker publication serial offset");
#endif

#if defined(__wasm32__)
#define HYPRIMATE_WORKER_V3_IMPORT(name) __attribute__((import_module("hyprimate_window_worker_v3"), import_name(name)))
int32_t hyprimate_worker_publication(HyprimateWindowWorkerPublicationV3 *publication) HYPRIMATE_WORKER_V3_IMPORT("publication");
/* The handoff is bounded geometry/state only; it must not contain client pixels.
 * The host binds it to the same serial/tick as the successfully drawn POSE.
 * read_handoff returns 1 when no previous handoff exists, 0 on success, and a
 * negative value for invalid use. */
int32_t hyprimate_worker_stage_handoff(const void *bytes, uint32_t size) HYPRIMATE_WORKER_V3_IMPORT("stage_handoff");
int32_t hyprimate_worker_read_handoff(void *bytes, uint32_t size) HYPRIMATE_WORKER_V3_IMPORT("read_handoff");
#undef HYPRIMATE_WORKER_V3_IMPORT
#endif

#ifdef __cplusplus
}
#endif
#endif
