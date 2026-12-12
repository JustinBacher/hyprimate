#include "hyprimate_window_v1.h"

/*
 * Bundled runtime-fault fixture (non-worker window lifecycle, ABI v1).
 * Adapted from retained-close-lifecycle/simulation.c, minus the
 * retained_close_recenter capability and the oversize-sampler guard.
 *
 * observe traps iff: CLOSE, body[0] within 0.5 of 32, at least two
 * prior DRAW step_results in this Close segment, and elapsed >= 0.24s.
 * The trap fires before that tick's step_result. Nothing else traps.
 *
 * All events: DRAW while elapsed < requested_duration_s, then
 * COMPLETE. Assumes requested_duration_s > 0.24 (harness uses 2.4s+).
 * project: fixed full-local pose (0,0,capture.w,capture.h); the host
 * places it at the original box or translates it with a moving body.
 */

#define FAULT_X 32.0
#define FAULT_X_TOLERANCE 0.5
#define FAULT_MIN_ELAPSED_S 0.24
#define FAULT_MIN_PRIOR_DRAWS 2u

static HyprimateWindowObservationV1 observation;
static uint64_t observed_tick;
static unsigned projected;
static uint32_t current_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
static unsigned prior_draws;           /* successful DRAW step_results, this event segment */

static int selected_fault_close(void) {
    double dx = observation.body[0] - FAULT_X;
    if (dx < 0) dx = -dx;
    return observation.event == HYPRIMATE_CLOSE && dx < FAULT_X_TOLERANCE &&
        prior_draws >= FAULT_MIN_PRIOR_DRAWS &&
        observation.event_elapsed_s >= FAULT_MIN_ELAPSED_S;
}

HYPRIMATE_ENTRY("initialize") int initialize(void) {
    if (hyprimate_window_observation(&observation)) return 1;
    if (observation.event != HYPRIMATE_OPEN && observation.event != HYPRIMATE_MOVE &&
        observation.event != HYPRIMATE_CLOSE)
        return 1;
    current_event = observation.event;
    return 0;
}

HYPRIMATE_ENTRY("observe") int observe(void) {
    if (hyprimate_window_observation(&observation) || observation.tick <= observed_tick)
        return 1;
    if (observation.event != current_event) {
        current_event = observation.event;
        prior_draws = 0;
    }
    if (selected_fault_close()) __builtin_trap();
    observed_tick = observation.tick;
    projected = 0;

    const uint32_t status = observation.event_elapsed_s < observation.requested_duration_s
        ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE;
    const HyprimateWindowStepResultV1 step = {.status = status};
    if (hyprimate_window_step_result(&step)) return 1;
    if (status == HYPRIMATE_WINDOW_DRAW) prior_draws++;
    return 0;
}

HYPRIMATE_ENTRY("project") int project(void) {
    if (hyprimate_window_observation(&observation) || observation.tick != observed_tick || projected)
        return 1;
    projected = 1;
    /* Fixed, full local pose for every event: the host places this at the
     * original body box (Open/Close) or translates it with the moving
     * body (Move). No recenter, no clip. */
    HyprimateWindowPoseResultV1 pose = {0};
    pose.bounds[2] = observation.capture[2];
    pose.bounds[3] = observation.capture[3];
    double progress = observation.requested_duration_s > 0
        ? observation.event_elapsed_s / observation.requested_duration_s : 1.0;
    if (progress < 0) progress = 0;
    if (progress > 1) progress = 1;
    pose.progress = (float)progress;
    return hyprimate_window_pose_result(&pose);
}
