#include "hyprimate_window_v1.h"

static uint64_t last_promoted_tick;

static uint32_t step_count;
static uint32_t random_state;
static float positions[12];
static const float colors[24] = {
    1, 1, 1, 1,  1, 1, 1, 1,  1, 1, 1, 1,
    1, 1, 1, 1,  1, 1, 1, 1,  1, 1, 1, 1,
};

HYPRIMATE_ENTRY("begin")
int32_t begin(void) {
    HyprimateWindowObservationV1 observation = {0};
    if (hyprimate_window_observation(&observation) != 0 ||
        observation.phase != HYPRIMATE_WINDOW_INITIALIZE ||
        hyprimate_window_last_promoted_tick(&last_promoted_tick) != 0 || last_promoted_tick != 0) return 1;
    random_state = (uint32_t)(observation.acquisition_seed ^ observation.event_seed ^ 0x9e3779b9u);
    if (random_state == 0) random_state = 1;
    step_count = 0;
    return 0;
}

HYPRIMATE_ENTRY("observe")
int32_t observe(void) {
    HyprimateWindowObservationV1 observation = {0};
    if (hyprimate_window_observation(&observation) != 0 ||
        observation.phase != HYPRIMATE_WINDOW_OBSERVE ||
        hyprimate_window_last_promoted_tick(&last_promoted_tick) != 0) return 1;

    ++step_count;
    random_state = random_state * 1664525u + 1013904223u;

    HyprimateWindowStepResultV1 result = {0};
    result.status = HYPRIMATE_WINDOW_DRAW;
    return hyprimate_window_step_result(&result);
}

HYPRIMATE_ENTRY("project")
int32_t project(void) {
    HyprimateWindowObservationV1 observation = {0};
    if (hyprimate_window_observation(&observation) != 0 ||
        observation.phase != HYPRIMATE_WINDOW_PROJECT || step_count == 0 ||
        hyprimate_window_last_promoted_tick(&last_promoted_tick) != 0) return 1;

    /* The output depends on persistent per-Store state, not on a replay call. */
    const float phase = step_count < 3u ? 0.25f * (float)(step_count + 1u) : 1.0f;
    union {
        float value;
        uint32_t bits;
    } encoded_phase = {phase};
    HyprimateParameterV1 parameter = {0};
    parameter.type = HYPRIMATE_FLOAT;
    parameter.words[0] = encoded_phase.bits;
    if (hyprimate_set_parameter(0, &parameter) != 0) return 1;

    float x_offset = 0.0f;
    switch ((step_count - 1u) % 3u) {
        case 0: x_offset = -0.5f; break;
        case 1: x_offset = 0.0f; break;
        default: x_offset = 0.25f; break;
    }
    positions[0] = -0.4f + x_offset;
    positions[1] = -0.6f;
    positions[2] = 0.4f + x_offset;
    positions[3] = -0.6f;
    positions[4] = 0.4f + x_offset;
    positions[5] = 0.6f;
    positions[6] = -0.4f + x_offset;
    positions[7] = -0.6f;
    positions[8] = 0.4f + x_offset;
    positions[9] = 0.6f;
    positions[10] = -0.4f + x_offset;
    positions[11] = 0.6f;
    if (hyprimate_window_stage_output(0, positions, sizeof positions) != 0 ||
        hyprimate_window_stage_output(1, colors, sizeof colors) != 0) return 1;

    HyprimateWindowPoseResultV1 pose = {0};
    /* Encode the test receipt without moving the origin or excluding the clip. */
    pose.bounds[2] = 32.0 + (double)last_promoted_tick;
    pose.bounds[3] = 32.0;
    if (step_count == 3u) {
        pose.clip[0] = 0.0;
        pose.clip[1] = 0.0;
        pose.clip[2] = 16.0;
        pose.clip[3] = 32.0;
        pose.flags = HYPRIMATE_WINDOW_CLIP_PRESENT;
    }
    pose.progress = (float)(random_state >> 24) / 255.0f;
    return hyprimate_window_pose_result(&pose);
}
