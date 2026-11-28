#include "hyprimate_window_v1.h"
#include "hyprimate_continuation_v1.h"

/* The producer store and each output consumer store are independent. */
static unsigned offers;
static int active;
static double start;
static float position[2];

HYPRIMATE_ENTRY("begin") int begin(void) { offers = 0; return 0; }
HYPRIMATE_ENTRY("observe") int observe(void) {
    HyprimateWindowStepResultV1 step = {0};
    step.status = HYPRIMATE_WINDOW_DRAW;
    return hyprimate_window_step_result(&step);
}
HYPRIMATE_ENTRY("project") int project(void) {
    HyprimateWindowObservationV1 o = {0};
    if (hyprimate_window_observation(&o)) return 1;
    HyprimateWindowPoseResultV1 pose = {0};
    pose.bounds[2] = o.capture[2]; pose.bounds[3] = o.capture[3];
    pose.progress = 0.5f;
    if (hyprimate_window_pose_result(&pose)) return 1;
    /* Staging is provisional. A few owner frames can straddle startup;
       the consumer latches only its first accepted record. */
    if (offers < 8 && o.event == HYPRIMATE_OPEN && o.scale == 1.0 &&
        o.goal_body[2] > 0 && o.goal_body[3] >= 16 && hyprimate_continuation_can_stage(0) > 0) {
        float record[2] = {(float)(o.goal_body[0] + o.goal_body[2]), (float)(o.goal_body[1] + 8)};
        if (hyprimate_continuation_stage_records(0, record, 1)) return 1;
        ++offers;
    }
    return 0;
}
HYPRIMATE_ENTRY("marker_begin") int marker_begin(void) { active = 0; return 0; }
HYPRIMATE_ENTRY("marker_update") int marker_update(void) {
    HyprimateContinuationScreenV1 screen = {0};
    HyprimateContinuationOutputV1 output = {0};
    if (hyprimate_continuation_screen(&screen) || hyprimate_continuation_output(&output) || output.scale != 1.0) return 1;
    int count = hyprimate_continuation_record_count();
    float records[16][2];
    if (count < 0 || count > 16 || (count && hyprimate_continuation_read_records(0, records, count))) return 1;
    const int notice_count = hyprimate_continuation_notice_count();
    HyprimateContinuationNoticeV1 notices[16];
    if (notice_count < 0 || notice_count > 16 ||
        (notice_count && hyprimate_continuation_read_notices(0, notices, notice_count))) return 1;
    if (count && !active) { position[0] = records[0][0]; position[1] = records[0][1]; start = screen.elapsed_s; active = 1; }
    struct { HyprimateContinuationFrameResultV1 header; HyprimateContinuationDrawV1 draw; } result = {0};
    result.header.version = 1;
    result.header.status = active && screen.elapsed_s - start < 2.0 ? HYPRIMATE_CONTINUATION_RUNNING : HYPRIMATE_CONTINUATION_COMPLETE;
    float vertices[12] = {0};
    if (result.header.status == HYPRIMATE_CONTINUATION_RUNNING) {
        float x = position[0] - (float)output.logical[0], y = position[1] - (float)output.logical[1];
        if (x < 0 || y < 0 || x + 32 > screen.width || y + 16 > screen.height) return 1;
        float x0 = 2*x/screen.width-1, x1 = 2*(x+32)/screen.width-1;
        float y0 = 1-2*y/screen.height, y1 = 1-2*(y+16)/screen.height;
        const float marker[12] = {x0,y0,x1,y0,x1,y1,x0,y0,x1,y1,x0,y1};
        for (unsigned i = 0; i < 12; ++i) vertices[i] = marker[i];
        result.header.draw_count = 1;
        result.header.footprint[0] = x; result.header.footprint[1] = y;
        result.header.footprint[2] = 32; result.header.footprint[3] = 16;
        result.draw.placement = HYPRIMATE_CONTINUATION_POST_WINDOWS;
        result.draw.count = 6;
        result.draw.clip[0] = x; result.draw.clip[1] = y;
        result.draw.clip[2] = 32; result.draw.clip[3] = 16;
    }
    if (hyprimate_upload(0, vertices, sizeof vertices)) return 1;
    return hyprimate_continuation_frame_result(&result.header);
}
