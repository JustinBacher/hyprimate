#include "hyprimate_window_v1.h"
#include "hyprimate_window_worker_v1.h"
#include "hyprimate_window_worker_v3.h"

/*
 * Independent checkpointed-v3 worker handoff witness guest.
 *
 * Same-store Open -> Close: every publish-eligible Open result retains a
 * checkpoint keyed by job.serial (preferring eviction below the retain floor).
 * The first open_to_close ADVANCE (advance_s == 0) restores exactly
 * publication.rollback_serial -- an absent checkpoint fails closed, never
 * substituted -- and emits the restored pose before Close advances normally.
 *
 * Separate-store Move/Resize -> Close: every publish-eligible motion result
 * stages a 48-byte handoff {serial, bounds, progress, event} bound by the
 * host to the drawn pose. A fresh Close store's BEGIN reads it back and
 * preserves the visible predecessor pose as its first pose.
 *
 * Visible serialized state: the emitted progress is staged in the "state"
 * buffer and rendered as brightness (0.25 + 0.70 * progress). The restored
 * checkpoint/handoff progress is therefore screenshot-measurable: a fresh
 * or restarted Close starts near the dark base, the restored first Close
 * frame matches the predecessor brightness, and later Close frames advance
 * monotonically toward full brightness. Bounds always stay the capture box.
 */

#define CHECKPOINTS 8

typedef struct {
    uint64_t serial;
    double bounds[4];
    float progress;
    uint32_t event;
} HandoffV1;

typedef struct {
    uint64_t serial;
    double bounds[4];
    float progress;
    uint32_t event;
} CheckpointV1;

static const float positions[6] = {-1, -1, 3, -1, -1, 3};

static CheckpointV1 checkpoints[CHECKPOINTS];
static uint32_t active_event;
static int closing;       /* open_to_close transition consumed */
static float base_progress; /* restored progress Close continues from */
static double accumulated;  /* advance_s fallback clock (durationless events) */

static void retain_checkpoint(uint64_t serial, const double bounds[4],
                              float progress, uint32_t event,
                              uint64_t retain_from) {
    uint32_t slot = 0;
    int have_free = 0;
    for (uint32_t i = 0; i < CHECKPOINTS; ++i) {
        if (retain_from && checkpoints[i].serial &&
            checkpoints[i].serial < retain_from)
            checkpoints[i].serial = 0;
        if (checkpoints[i].serial == serial) {
            slot = i;
            have_free = 1;
            break;
        }
        if (!checkpoints[i].serial && !have_free) {
            slot = i;
            have_free = 1;
        }
    }
    if (!have_free) {
        slot = 0;
        for (uint32_t i = 1; i < CHECKPOINTS; ++i)
            if (checkpoints[i].serial < checkpoints[slot].serial) slot = i;
    }
    checkpoints[slot].serial = serial;
    for (uint32_t i = 0; i < 4; ++i) checkpoints[slot].bounds[i] = bounds[i];
    checkpoints[slot].progress = progress;
    checkpoints[slot].event = event;
}

static const CheckpointV1 *find_checkpoint(uint64_t serial) {
    if (!serial) return 0;
    for (uint32_t i = 0; i < CHECKPOINTS; ++i)
        if (checkpoints[i].serial == serial) return &checkpoints[i];
    return 0;
}

static float clamp01(float value) {
    if (value < 0.0f) return 0.0f;
    if (value > 1.0f) return 1.0f;
    return value;
}

static float event_fraction(const HyprimateWindowObservationV1 *o) {
    const double duration = o->requested_duration_s;
    if (duration > 0) return clamp01((float)(o->event_elapsed_s / duration));
    return clamp01((float)accumulated);
}

HYPRIMATE_ENTRY("simulate") int32_t simulate(void) {
    HyprimateWindowWorkerJobV1 job = {0};
    HyprimateWindowWorkerPublicationV3 publication = {0};
    HandoffV1 outgoing;
    HyprimateWindowPoseResultV1 pose = {0};
    HyprimateWindowWorkerResultV1 result = {0};
    if (hyprimate_worker_job(&job) != 0 ||
        hyprimate_worker_publication(&publication) != 0)
        return 1;
    if (job.reserved || publication.reserved ||
        publication.publish_eligible > 1 || publication.open_to_close > 1 ||
        job.observation.reserved ||
        job.observation.phase != HYPRIMATE_WINDOW_PROJECT)
        return 1;
    if (job.op != HYPRIMATE_WINDOW_WORKER_BEGIN &&
        job.op != HYPRIMATE_WINDOW_WORKER_ADVANCE)
        return 1;
    const HyprimateWindowObservationV1 *o = &job.observation;
    const uint32_t event = o->event;
    if (job.op == HYPRIMATE_WINDOW_WORKER_ADVANCE) accumulated += job.advance_s;

    double bounds[4];
    float progress;
    int restored = 0;

    if (job.op == HYPRIMATE_WINDOW_WORKER_BEGIN) {
        if (job.advance_s != 0) return 1;
        for (uint32_t i = 0; i < CHECKPOINTS; ++i) checkpoints[i].serial = 0;
        closing = 0;
        accumulated = 0;
        base_progress = 0.0f;
        active_event = event;
        /* Pose bounds are capture-local: footprint = capture origin +
           bounds, so x/y must be 0 here, not the global capture origin. */
        bounds[0] = bounds[1] = 0;
        bounds[2] = o->capture[2];
        bounds[3] = o->capture[3];
        if (event == HYPRIMATE_CLOSE) {
            closing = 1;
            HandoffV1 incoming;
            const int32_t received =
                hyprimate_worker_read_handoff(&incoming, sizeof incoming);
            if (received == 0) {
                /* The source receipt identifies the drawn producer, not this
                   fresh Close job. This Close consumes motion handoffs. */
                if (!incoming.serial ||
                    incoming.serial != publication.last_drawn_serial ||
                    (incoming.event != HYPRIMATE_MOVE &&
                     incoming.event != HYPRIMATE_RESIZE) ||
                    incoming.bounds[0] != 0 || incoming.bounds[1] != 0 ||
                    !(incoming.bounds[2] > 0 && incoming.bounds[2] <= DBL_MAX) ||
                    !(incoming.bounds[3] > 0 && incoming.bounds[3] <= DBL_MAX) ||
                    !(incoming.progress >= 0.0f && incoming.progress <= 1.0f))
                    return 1;
                for (uint32_t i = 0; i < 4; ++i) bounds[i] = incoming.bounds[i];
                base_progress = incoming.progress;
                restored = 1;
            } else if (received != 1 || publication.last_drawn_serial) {
                return 1;
            }
            progress = base_progress +
                       (1.0f - base_progress) * event_fraction(o);
        } else {
            progress = event_fraction(o);
        }
    } else if (publication.open_to_close) {
        /* Same-store Open -> Close: zero-delta transition, exact rollback. */
        if (event != HYPRIMATE_CLOSE || active_event != HYPRIMATE_OPEN ||
            job.advance_s != 0 || closing)
            return 1;
        const CheckpointV1 *checkpoint =
            find_checkpoint(publication.rollback_serial);
        if (!checkpoint) return 1; /* fail closed: no substitution */
        for (uint32_t i = 0; i < 4; ++i) bounds[i] = checkpoint->bounds[i];
        base_progress = clamp01(checkpoint->progress);
        progress = base_progress; /* zero-delta: emit the restored state */
        restored = 1;
        closing = 1;
        active_event = HYPRIMATE_CLOSE;
    } else {
        bounds[0] = bounds[1] = 0;
        bounds[2] = o->capture[2];
        bounds[3] = o->capture[3];
        progress = (closing && event == HYPRIMATE_CLOSE)
                       ? base_progress +
                             (1.0f - base_progress) * event_fraction(o)
                       : event_fraction(o);
    }
    progress = clamp01(progress);

    for (uint32_t i = 0; i < 4; ++i) pose.bounds[i] = bounds[i];
    /* Open pose.progress must be exactly 1 for every publishable result,
       including intermediate POSEs well before COMPLETE; the fractional
       serialized state lives only in the staged state buffer. */
    pose.progress = event == HYPRIMATE_OPEN ? 1.0f : progress;

    const int motion = event == HYPRIMATE_MOVE || event == HYPRIMATE_RESIZE;
    result.status =
        !motion && !restored &&
                (o->requested_duration_s <= 0 ||
                 o->event_elapsed_s >= o->requested_duration_s)
            ? HYPRIMATE_WINDOW_WORKER_COMPLETE
            : HYPRIMATE_WINDOW_WORKER_POSE;
    if (result.status == HYPRIMATE_WINDOW_WORKER_COMPLETE) {
        /* COMPLETE carries no pose/outputs: WasmRuntime rejects them
           (lease fault -> 'no authorized window lifecycle pose'). */
        return hyprimate_worker_result(&result) != 0;
    }
    if (publication.publish_eligible) {
        retain_checkpoint(job.serial, bounds, progress, event,
                          publication.retain_from_serial);
        if (event == HYPRIMATE_OPEN || motion) {
            outgoing.serial = job.serial;
            for (uint32_t i = 0; i < 4; ++i) outgoing.bounds[i] = bounds[i];
            outgoing.progress = progress;
            outgoing.event = event;
            if (hyprimate_worker_stage_handoff(&outgoing, sizeof outgoing) != 0)
                return 1;
        }
    }

    const float state[3] = {progress, progress, progress};
    if (hyprimate_window_pose_result(&pose) != 0 ||
        hyprimate_window_stage_output(0, positions, sizeof positions) != 0 ||
        hyprimate_window_stage_output(1, state, sizeof state) != 0 ||
        hyprimate_worker_result(&result) != 0)
        return 1;
    return 0;
}
