#include "hyprimate_window_v1.h"
#include "hyprimate_window_worker_v1.h"
#include "hyprimate_window_worker_v3.h"

/*
 * Deterministic Close-only worker fixture.
 *
 * Borrowed from the smallest current worker guest, sdk/examples/worker
 * (one triangle output, pose = capture bounds), narrowed to a fresh,
 * ordinary (non-normalized) Close: no Open bridge, no continuation, no
 * handoff, and no source ownership of any kind.
 *
 * The guest never waits: it answers every job immediately. Holding is
 * entirely host-side (see build.sh). While the host holds the first
 * Close pose before publishing it, the consumer sees a genuine
 * Awaiting (no Ready packet); after release the same loop publishes
 * poses and finally COMPLETE when the requested duration elapses.
 */

static const float positions[6] = {-1, -1, 3, -1, -1, 3};

HYPRIMATE_ENTRY("simulate") int32_t simulate(void) {
    HyprimateWindowWorkerJobV1 job = {0};
    HyprimateWindowWorkerPublicationV3 publication = {0};
    HyprimateWindowPoseResultV1 pose = {0};
    HyprimateWindowWorkerResultV1 result = {0};
    if (hyprimate_worker_job(&job) != 0 || hyprimate_worker_publication(&publication) != 0)
        return 1;
    /* Fresh Close only: never an Open continuation, never another event. */
    if (job.observation.event != HYPRIMATE_CLOSE || publication.open_to_close ||
        job.reserved || job.observation.reserved ||
        job.observation.phase != HYPRIMATE_WINDOW_PROJECT)
        return 1;
    if (job.op != HYPRIMATE_WINDOW_WORKER_BEGIN && job.op != HYPRIMATE_WINDOW_WORKER_ADVANCE)
        return 1;
    if (job.op == HYPRIMATE_WINDOW_WORKER_BEGIN && job.advance_s != 0)
        return 1;

    const double duration = job.observation.requested_duration_s;
    const double elapsed = job.observation.event_elapsed_s;
    /* Close pose bounds are local to the retained crop. */
    pose.bounds[2] = job.observation.capture[2];
    pose.bounds[3] = job.observation.capture[3];
    pose.progress = duration > 0 ? (float)(elapsed / duration) : 1.0f;
    if (pose.progress < 0.0f) pose.progress = 0.0f;
    if (pose.progress > 1.0f) pose.progress = 1.0f;

    result.status = duration <= 0 || elapsed >= duration ? HYPRIMATE_WINDOW_WORKER_COMPLETE
                                                          : HYPRIMATE_WINDOW_WORKER_POSE;
    if (hyprimate_window_pose_result(&pose) != 0 ||
        hyprimate_window_stage_output(0, positions, sizeof positions) != 0 ||
        hyprimate_worker_result(&result) != 0)
        return 1;
    return 0;
}
