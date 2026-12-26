#include "hyprimate_window_v1.h"
#include "hyprimate_window_worker_v1.h"
#include "hyprimate_window_worker_v3.h"
#include "hyprimate_wasm_v1.h"

#include <stdint.h>

static const float POSITIONS[12] = {
    -0.5f, -0.5f, 0.5f, -0.5f, 0.5f, 0.5f,
    -0.5f, -0.5f, 0.5f, 0.5f, -0.5f, 0.5f,
};
static const float COLORS[24] = {
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
};
static const uint16_t INDICES[6] = {0, 1, 2, 3, 4, 5};
static uint32_t close_started;
static uint8_t handoff[15080];
/* Private host backpressure fixture; the ordinary Close guest is unchanged. */
static uint32_t pressure_stage;
static uint64_t pressure_serial;

HYPRIMATE_ENTRY("worker")
int32_t worker(void) {
    HyprimateWindowWorkerJobV1 job = {0};
    HyprimateWindowWorkerPublicationV3 publication = {0};
    if (hyprimate_worker_job(&job) != 0 || hyprimate_worker_publication(&publication) != 0 ||
        job.reserved || job.observation.reserved || job.observation.phase != HyprimateWindowProject) return 1;
    if (job.observation.event == HyprimateOpen) {
        if (publication.open_to_close || job.observation.delta_s != 0 ||
            !(job.observation.flags & HyprimateWindowOpenEnabled)) return 1;
    } else if (job.observation.event == HyprimateClose) {
        if (job.op != HyprimateWindowWorkerAdvance ||
            (close_started == 0 && (!publication.open_to_close ||
                (job.observation.acquisition_seed == UINT64_C(0xabcddcba) ?
                    (publication.last_drawn_serial <= 1 || publication.rollback_serial != 1) :
                    publication.last_drawn_serial != 1) || job.advance_s != 0)) ||
            (close_started != 0 && publication.open_to_close)) return 1;
        close_started = 1;
        if (!(job.observation.flags & HyprimateWindowDying)) return 1;
        HyprimateParameterV1 tint = {0};
        if (hyprimate_parameter(0, &tint) != 0 || tint.type != HyprimateVeC4 ||
            tint.words[0] != 0 || tint.words[1] != 0 || tint.words[2] != 0x3f800000u ||
            tint.words[3] != 0x3f800000u) return 1;
    } else if (job.observation.event != HyprimateMove && job.observation.event != HyprimateResize) return 1;

    HyprimateWindowPoseResultV1 pose = {0};
    pose.bounds[2] = job.observation.capture[2];
    pose.bounds[3] = job.observation.capture[3];
    pose.progress = job.observation.event == HyprimateOpen ? 1.0f : 0.5f;
    const int delayed_open = job.observation.event == HyprimateOpen &&
        job.observation.acquisition_seed == UINT64_C(0x12340003);
    const HyprimateWindowWorkerResultV1 result = {HyprimateWindowWorkerPose, 0};
    if (delayed_open) {
        /* Deliberately multi-batch prepare: ready but still empty until visible time advances. */
        pose.progress = job.serial >= 58 ? 1.0f : 0.0f;
        if (job.advance_s == 0) {
            if (publication.last_drawn_serial ||
                publication.confirmed_serial || hyprimate_window_pose_result(&pose) != 0 ||
                hyprimate_window_stage_output(0, 0, 0) != 0 ||
                hyprimate_window_stage_output(1, 0, 0) != 0 ||
                hyprimate_window_stage_output(2, 0, 0) != 0) return 1;
            return hyprimate_worker_result(&result);
        } else if (pose.progress < 1.0f) {
            return 1;
        }
    }
    const int pressure = (job.observation.acquisition_seed & ~UINT64_C(3)) ==
        UINT64_C(0x725192c0);
    float pressure_positions[12];
    float pressure_colors[24];
    if (pressure) {
        const uint32_t heldMask = job.observation.event == HyprimateResize ?
            HyprimateWindowResizeHeld : HyprimateWindowMoveHeld;
        const uint64_t tick = job.observation.tick;
        if (tick == 100) return 1; /* This older target must be superseded. */
        if (tick == 101) {
            if (pressure_stage != 0 || !(job.observation.flags & heldMask) ||
                !(job.observation.motion_flags & HyprimateWindowMotionSample) ||
                job.observation.motion_capture[0] != 10 ||
                job.advance_s > 1.0 / 60.0) return 1;
            pressure_stage = 1;
            pressure_serial = job.serial;
        } else if (tick == 103 || tick == 104) {
            const uint32_t wanted = tick == 103 ? 1 : 2;
            if (pressure_stage != wanted || job.serial != pressure_serial + 1 ||
                !!(job.observation.flags & heldMask) != (tick == 104) ||
                job.advance_s > 1.0 / 60.0) return 1;
            ++pressure_stage;
            pressure_serial = job.serial;
        } else if (tick == 102) {
            return 1; /* A stationary tick must not erase the real target. */
        }
        pose.progress = 0.2f + pressure_stage * 0.2f;
        for (uint32_t i = 0; i < 12; ++i)
            pressure_positions[i] = POSITIONS[i] + ((i % 2 == 0) ? pressure_stage * 0.04f : 0);
        for (uint32_t i = 0; i < 24; i += 4) {
            pressure_colors[i] = pose.progress;
            pressure_colors[i + 1] = 0;
            pressure_colors[i + 2] = 0;
            pressure_colors[i + 3] = 1;
        }
    }
    if (job.observation.acquisition_seed == UINT64_C(0xabcddcba) &&
        job.observation.event == HyprimateOpen && job.serial > 1) {
        for (uint32_t i = 0; i < 12; ++i)
            pressure_positions[i] = POSITIONS[i] + ((i % 2 == 0) ? 0.5f : 0);
    }
    if (job.observation.acquisition_seed == 0xface1234u &&
        hyprimate_worker_stage_handoff(handoff, sizeof handoff) != 0) return 1;
    if ((job.observation.acquisition_seed == UINT64_C(0x6a09e667f3bcc909) || pressure ||
         delayed_open) &&
        hyprimate_window_stage_output(2, INDICES, sizeof INDICES) != 0) return 1;
    if (hyprimate_window_pose_result(&pose) != 0 ||
        hyprimate_window_stage_output(0, (pressure ||
            (job.observation.acquisition_seed == UINT64_C(0xabcddcba) &&
                job.observation.event == HyprimateOpen && job.serial > 1)) ?
                pressure_positions : POSITIONS, sizeof POSITIONS) != 0 ||
        hyprimate_window_stage_output(1, pressure ? pressure_colors : COLORS, sizeof COLORS) != 0 ||
        hyprimate_worker_result(&result) != 0) return 1;
    return 0;
}
