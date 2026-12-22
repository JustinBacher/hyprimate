#ifndef HYPRIMATE_WINDOW_V1_H
#define HYPRIMATE_WINDOW_V1_H

#include <stddef.h>
#include <float.h>
#include <stdint.h>
#include "hyprimate_wasm_v1.h"

#ifdef __cplusplus
extern "C" {
#endif

/* All records are little-endian. Optional absent fields and reserved fields are zero. */
enum HyprimateWindowPhaseV1 {
    HyprimateWindowInitialize = 0, HyprimateWindowObserve = 1, HyprimateWindowProject = 2
};
enum HyprimateWindowEdgeV1 {
    HyprimateWindowEdgeNone = 0, HyprimateWindowEdgeTop = 1,
    HyprimateWindowEdgeBottom = 2, HyprimateWindowEdgeLeft = 3, HyprimateWindowEdgeRight = 4
};
enum HyprimateWindowFlagsV1 {
    HyprimateWindowEventEntry = 1u << 0, HyprimateWindowRetainedEventEntry = 1u << 1,
    HyprimateWindowDying = 1u << 2, HyprimateWindowStalled = 1u << 3,
    HyprimateWindowMoveHeld = 1u << 4, HyprimateWindowResizeHeld = 1u << 5,
    HyprimateWindowMovementEnabled = 1u << 6, HyprimateWindowOpenEnabled = 1u << 7,
    HyprimateWindowWorkspaceVisible = 1u << 8, HyprimateWindowWorkspaceMoving = 1u << 9,
    HyprimateWindowPinned = 1u << 10, HyprimateWindowPointerValid = 1u << 11,
    HyprimateWindowWorkspaceBypass = 1u << 12
};
enum HyprimateWindowEdgeSidesV1 {
    HyprimateWindowEdgeSidesAvailable = 1u << 0,
    HyprimateWindowEdgeSidesTop = 1u << HyprimateWindowEdgeTop,
    HyprimateWindowEdgeSidesBottom = 1u << HyprimateWindowEdgeBottom,
    HyprimateWindowEdgeSidesLeft = 1u << HyprimateWindowEdgeLeft,
    HyprimateWindowEdgeSidesRight = 1u << HyprimateWindowEdgeRight,
    HyprimateWindowEdgeSidesAlone = 1u << 5
};
enum HyprimateWindowMotionFlagsV1 {
    HyprimateWindowMotionSample = 1u << 0, HyprimateWindowTranslated = 1u << 1,
    HyprimateWindowResized = 1u << 2, HyprimateWindowCaptureChanged = 1u << 3,
    HyprimateWindowLayoutAnimated = 1u << 4, HyprimateWindowWorkspaceShifted = 1u << 5,
    HyprimateWindowPresentedGeometry = 1u << 6, HyprimateWindowSelectedMotionActive = 1u << 7
};
enum HyprimateWindowStatusV1 {
    HyprimateWindowDecline = 0, HyprimateWindowDraw = 1,
    HyprimateWindowNative = 2, HyprimateWindowComplete = 3
};
enum HyprimateWindowActionV1 {
    HyprimateWindowActionNone = 0, HyprimateWindowDrive = 1, HyprimateWindowRelease = 2
};
enum HyprimateWindowPoseFlagsV1 { HyprimateWindowClipPresent = 1u << 0 };
#define HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT UINT32_MAX

typedef struct {
    uint64_t tick, acquisition_seed, event_seed;
    uint32_t event, previous_event, phase, flags, motion_flags, edge, opening_edge, reserved;
    double delta_s, event_elapsed_s, sample_s, requested_duration_s, scale;
    double body[4], capture[4], goal_body[4], rest_capture[4], screen[4], work_area[4];
    double motion_from_body[4], motion_from_capture[4], motion_body[4], motion_capture[4];
    double pointer[2];
    /* edge_distance, capture_far, body_near, body_far, body_t0, body_t1 */
    double edge_frame[6];
    double presented_body[4], previous_presented_body[4];
} HyprimateWindowObservationV1;

/* Adjusted logical coordinates share a top-left origin (+X right, +Y down).
 * Rectangles are half-open. Cursor availability does not imply it is inside
 * the body: preserve the signed position for gestures starting outside it. */
static inline int hyprimate_window_local_cursor(
    const HyprimateWindowObservationV1 *observation, double out[2]) {
    out[0] = out[1] = 0;
    if (!(observation->flags & HyprimateWindowPointerValid)) return 0;
    const double x = observation->pointer[0] - observation->body[0];
    const double y = observation->pointer[1] - observation->body[1];
    if (!(x >= -DBL_MAX && x <= DBL_MAX && y >= -DBL_MAX && y <= DBL_MAX)) return 0;
    out[0] = x;
    out[1] = y;
    return 1;
}

/* Raw observed position delta per sample second, not presented geometry,
 * delta_s, or the derivative of the size. A stationary valid sample is zero
 * with a true return; missing input is zero with a false return. */
static inline int hyprimate_window_drag_velocity(
    const HyprimateWindowObservationV1 *observation, double out[2]) {
    out[0] = out[1] = 0;
    const double sample = observation->sample_s;
    if (!(observation->motion_flags & HyprimateWindowMotionSample) ||
        !(sample > 0 && sample <= DBL_MAX)) return 0;
    const double x = (observation->motion_body[0] - observation->motion_from_body[0]) / sample;
    const double y = (observation->motion_body[1] - observation->motion_from_body[1]) / sample;
    if (!(x >= -DBL_MAX && x <= DBL_MAX && y >= -DBL_MAX && y <= DBL_MAX)) return 0;
    out[0] = x;
    out[1] = y;
    return 1;
}

/* Opt in with window_lifecycle.output_layout: true (synchronous lifecycle
 * with Move or Resize). Rectangles are x, y, width, height in adjusted logical
 * coordinates shared with observation body and capture. Available only during
 * mapped Move/Resize Observe; a return of 1 means unavailable and leaves the
 * destination untouched. Unused boxes and reserved are zero. No output
 * identifiers or native handles are exposed. */
#define HYPRIMATE_WINDOW_MAX_OUTPUTS 32
typedef struct {
    double owner[4];
    uint32_t count, reserved;
    double boxes[HYPRIMATE_WINDOW_MAX_OUTPUTS][4];
} HyprimateWindowOutputLayoutV1;

enum HyprimateWindowOutputLayoutStatusV1 {
    HyprimateWindowOutputLayoutOk = 0, HyprimateWindowOutputLayoutUnavailable = 1
};

typedef struct {
    uint32_t status, action, reserved[2];
    double body[4];
} HyprimateWindowStepResultV1;

typedef struct {
    double bounds[4], clip[4];
    float progress;
    uint32_t flags;
} HyprimateWindowPoseResultV1;

#ifdef __cplusplus
#define HYPRIMATE_WINDOW_ASSERT(c, m) static_assert(c, m)
#define HYPRIMATE_WINDOW_ALIGNOF(t) alignof(t)
#else
#define HYPRIMATE_WINDOW_ASSERT(c, m) _Static_assert(c, m)
#define HYPRIMATE_WINDOW_ALIGNOF(t) _Alignof(t)
#endif
HYPRIMATE_WINDOW_ASSERT(sizeof(HyprimateWindowObservationV1) == 544, "observation wire size");
HYPRIMATE_WINDOW_ASSERT(HYPRIMATE_WINDOW_ALIGNOF(HyprimateWindowObservationV1) == 8, "observation alignment");
HYPRIMATE_WINDOW_ASSERT(offsetof(HyprimateWindowObservationV1, event) == 24, "observation event offset");
HYPRIMATE_WINDOW_ASSERT(offsetof(HyprimateWindowObservationV1, delta_s) == 56, "observation clock offset");
HYPRIMATE_WINDOW_ASSERT(offsetof(HyprimateWindowObservationV1, body) == 96, "observation geometry offset");
HYPRIMATE_WINDOW_ASSERT(offsetof(HyprimateWindowObservationV1, pointer) == 416, "observation pointer offset");
HYPRIMATE_WINDOW_ASSERT(offsetof(HyprimateWindowObservationV1, edge_frame) == 432, "observation edge offset");
HYPRIMATE_WINDOW_ASSERT(offsetof(HyprimateWindowObservationV1, presented_body) == 480, "observation presented offset");
HYPRIMATE_WINDOW_ASSERT(sizeof(HyprimateWindowOutputLayoutV1) == 1064, "output layout wire size");
HYPRIMATE_WINDOW_ASSERT(HYPRIMATE_WINDOW_ALIGNOF(HyprimateWindowOutputLayoutV1) == 8, "output layout alignment");
HYPRIMATE_WINDOW_ASSERT(offsetof(HyprimateWindowOutputLayoutV1, count) == 32, "output layout count offset");
HYPRIMATE_WINDOW_ASSERT(offsetof(HyprimateWindowOutputLayoutV1, boxes) == 40, "output layout boxes offset");
HYPRIMATE_WINDOW_ASSERT(sizeof(HyprimateWindowStepResultV1) == 48, "step wire size");
HYPRIMATE_WINDOW_ASSERT(HYPRIMATE_WINDOW_ALIGNOF(HyprimateWindowStepResultV1) == 8, "step alignment");
HYPRIMATE_WINDOW_ASSERT(offsetof(HyprimateWindowStepResultV1, body) == 16, "step body offset");
HYPRIMATE_WINDOW_ASSERT(sizeof(HyprimateWindowPoseResultV1) == 72, "pose wire size");
HYPRIMATE_WINDOW_ASSERT(HYPRIMATE_WINDOW_ALIGNOF(HyprimateWindowPoseResultV1) == 8, "pose alignment");
HYPRIMATE_WINDOW_ASSERT(offsetof(HyprimateWindowPoseResultV1, progress) == 64, "pose progress offset");
HYPRIMATE_WINDOW_ASSERT(offsetof(HyprimateWindowPoseResultV1, flags) == 68, "pose flags offset");
#undef HYPRIMATE_WINDOW_ASSERT
#undef HYPRIMATE_WINDOW_ALIGNOF

#if defined(__wasm32__)
#define HYPRIMATE_WINDOW_IMPORT(name) __attribute__((import_module("hyprimate_window_v1"), import_name(name)))
int32_t hyprimate_window_observation(HyprimateWindowObservationV1 *observation) HYPRIMATE_WINDOW_IMPORT("observation");
int32_t hyprimate_window_step_result(const HyprimateWindowStepResultV1 *result) HYPRIMATE_WINDOW_IMPORT("step_result");
int32_t hyprimate_window_pose_result(const HyprimateWindowPoseResultV1 *result) HYPRIMATE_WINDOW_IMPORT("pose_result");
int32_t hyprimate_window_stage_output(uint32_t slot, const void *data, uint32_t bytes) HYPRIMATE_WINDOW_IMPORT("stage_output");
int32_t hyprimate_window_last_promoted_tick(uint64_t *tick) HYPRIMATE_WINDOW_IMPORT("last_promoted_tick");
int32_t hyprimate_window_edge_sides(void) HYPRIMATE_WINDOW_IMPORT("edge_sides");
int32_t hyprimate_window_output_layout(HyprimateWindowOutputLayoutV1 *layout) HYPRIMATE_WINDOW_IMPORT("output_layout");
#undef HYPRIMATE_WINDOW_IMPORT
#endif

#ifdef __cplusplus
}
#endif
#endif
