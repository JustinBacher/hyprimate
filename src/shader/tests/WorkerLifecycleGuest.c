#include "hyprimate_window_worker_v1.h"

static uint64_t last_serial;
static uint64_t last_tick;
static uint32_t advances;
static float positions[12];
static const float colors[24] = {
    1, 1, 1, 1,  1, 1, 1, 1,  1, 1, 1, 1,
    1, 1, 1, 1,  1, 1, 1, 1,  1, 1, 1, 1,
};
static const float indexed_positions[12] = {
    -0.75f, -0.75f,  0.75f, -0.75f, 0.0f, 0.75f,
    -0.75f, -0.75f,  0.75f, -0.75f, 0.0f, 0.75f,
};
static const float indexed_colors[24] = {
    1, 0, 0, 1,  1, 0, 0, 1,  1, 0, 0, 1,
    0, 1, 0, 0,  0, 1, 0, 0,  0, 1, 0, 0,
};
static const float short_positions[6] = {
    -0.5f, -0.5f,  0.5f, -0.5f, 0.0f, 0.5f,
};
static const float short_colors[12] = {
    0, 0, 1, 1,  0, 0, 1, 1,  0, 0, 1, 1,
};
static const uint16_t u16_opaque_last[6] __attribute__((aligned(4))) = {
    3, 4, 5, 0, 1, 2,
};
static const uint16_t u16_transparent_last[6] __attribute__((aligned(4))) = {
    0, 1, 2, 3, 4, 5,
};
static const uint16_t u16_short[3] __attribute__((aligned(4))) = {0, 1, 2};
static const uint32_t u32_high[3] __attribute__((aligned(4))) = {
    65536, 65537, 65538,
};

static void malformed(void) { __builtin_trap(); }

static void set_quad(float x) {
    positions[0] = -0.5f + x; positions[1] = -0.5f;
    positions[2] =  0.5f + x; positions[3] = -0.5f;
    positions[4] =  0.5f + x; positions[5] =  0.5f;
    positions[6] = -0.5f + x; positions[7] = -0.5f;
    positions[8] =  0.5f + x; positions[9] =  0.5f;
    positions[10] = -0.5f + x; positions[11] = 0.5f;
}

static int32_t publish_pose(const HyprimateWindowWorkerJobV1 *job) {
    /* Stable guest payload makes a missed-pin re-selection deterministic. */
    HyprimateWindowPoseResultV1 pose = {0};
    pose.bounds[0] = job->observation.capture[0];
    pose.bounds[1] = job->observation.capture[1];
    pose.bounds[2] = job->observation.capture[2];
    pose.bounds[3] = job->observation.capture[3];
    pose.progress = 0.375f;
    HyprimateWindowWorkerResultV1 result = {0};
    result.status = HYPRIMATE_WINDOW_WORKER_POSE;

    if (job->observation.acquisition_seed == 0xbb67ae8584caa73bULL) {
        if (hyprimate_window_pose_result(&pose) != 0 ||
            hyprimate_window_stage_output(0, u32_high, sizeof u32_high) != 0 ||
            hyprimate_worker_result(&result) != 0) return 1;
        return 0;
    }

    if (job->observation.acquisition_seed == 0x6a09e667f3bcc909ULL) {
        const void *position_data = indexed_positions;
        const void *color_data = indexed_colors;
        const void *index_data = job->serial <= 2 ? u16_opaque_last :
            job->serial == 3 ? u16_transparent_last :
            job->serial == 4 ? u16_short : 0;
        uint32_t position_bytes = sizeof indexed_positions;
        uint32_t color_bytes = sizeof indexed_colors;
        uint32_t index_bytes = job->serial <= 3 ? sizeof u16_opaque_last :
            job->serial == 4 ? sizeof u16_short : 0;
        if (job->serial == 4) {
            position_data = short_positions;
            color_data = short_colors;
            position_bytes = sizeof short_positions;
            color_bytes = sizeof short_colors;
        } else if (job->serial >= 5) {
            position_data = color_data = 0;
            position_bytes = color_bytes = 0;
        }
        if (hyprimate_window_pose_result(&pose) != 0 ||
            hyprimate_window_stage_output(0, position_data, position_bytes) != 0 ||
            hyprimate_window_stage_output(1, color_data, color_bytes) != 0 ||
            hyprimate_window_stage_output(2, index_data, index_bytes) != 0 ||
            hyprimate_worker_result(&result) != 0) return 1;
        return 0;
    }

    if (hyprimate_window_pose_result(&pose) != 0 ||
        hyprimate_window_stage_output(0, positions, sizeof positions) != 0 ||
        hyprimate_window_stage_output(1, colors, sizeof colors) != 0 ||
        hyprimate_worker_result(&result) != 0) return 1;
    return 0;
}

HYPRIMATE_ENTRY("worker")
int32_t worker(void) {
    HyprimateWindowWorkerJobV1 job = {0};
    if (hyprimate_worker_job(&job) != 0 || job.reserved != 0 ||
        job.observation.reserved != 0 || job.observation.event != HYPRIMATE_MOVE ||
        job.observation.phase != HYPRIMATE_WINDOW_PROJECT || job.observation.delta_s != 0.0 ||
        !(job.observation.flags & HYPRIMATE_WINDOW_MOVEMENT_ENABLED) ||
        (job.observation.flags & (HYPRIMATE_WINDOW_WORKSPACE_BYPASS | HYPRIMATE_WINDOW_WORKSPACE_MOVING |
            HYPRIMATE_WINDOW_RESIZE_HELD)) ||
        (job.observation.motion_flags & (HYPRIMATE_WINDOW_RESIZED | HYPRIMATE_WINDOW_WORKSPACE_SHIFTED)))
        malformed();

    if (!last_serial) {
        if (job.op != HYPRIMATE_WINDOW_WORKER_BEGIN || job.serial != 1 || job.advance_s != 0.0)
            malformed();
        last_serial = job.serial;
        last_tick = job.observation.tick;
        set_quad(-0.5f);
    } else {
        if (job.op != HYPRIMATE_WINDOW_WORKER_ADVANCE || job.serial != last_serial + 1 ||
            job.advance_s <= 0.0 || job.advance_s > 0.05 ||
            job.advance_s != job.observation.sample_s ||
            job.observation.tick < last_tick ||
            (job.serial > 2 && job.observation.tick == last_tick))
            malformed();
        last_tick = job.observation.tick;
        last_serial = job.serial;
        /* Every ADVANCE keeps the same payload; only lifecycle state advances. */
        ++advances;
        if (advances == 12u) {
            HyprimateWindowWorkerResultV1 complete = {0};
            complete.status = HYPRIMATE_WINDOW_WORKER_COMPLETE;
            return hyprimate_worker_result(&complete);
        }
    }
    return publish_pose(&job);
}
