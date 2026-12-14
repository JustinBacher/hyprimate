#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>

#include "hyprimate_window_worker_v3.h"

// Compile the actual guest against native host imports. BEGIN resets its store.
#define HYPRIMATE_ENTRY(name)
int32_t hyprimate_worker_job(HyprimateWindowWorkerJobV1 *);
int32_t hyprimate_worker_publication(HyprimateWindowWorkerPublicationV3 *);
int32_t hyprimate_worker_result(const HyprimateWindowWorkerResultV1 *);
int32_t hyprimate_worker_read_handoff(void *, uint32_t);
int32_t hyprimate_worker_stage_handoff(const void *, uint32_t);
int32_t hyprimate_window_pose_result(const HyprimateWindowPoseResultV1 *);
int32_t hyprimate_window_stage_output(uint32_t, const void *, uint32_t);
#include "simulation.c"

namespace {
    HyprimateWindowWorkerJobV1 job{};
    HyprimateWindowWorkerPublicationV3 publication{};
    HyprimateWindowWorkerResultV1 result{};
    HyprimateWindowPoseResultV1 pose{};
    HandoffV1 incoming{}, outgoing{};
    int read_status = 1, results, poses, outputs, handoffs, failures;
    float state;

    void expect(bool condition, const char *what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }
    void setup(uint32_t event, uint32_t op, uint64_t serial, double elapsed = 0) {
        job = {};
        publication = {};
        result = {};
        pose = {};
        results = poses = outputs = handoffs = 0;
        state = -1;
        job.op = op;
        job.serial = serial;
        job.observation.event = event;
        job.observation.phase = HYPRIMATE_WINDOW_PROJECT;
        job.observation.capture[2] = 120;
        job.observation.capture[3] = 80;
        job.observation.requested_duration_s = 1;
        job.observation.event_elapsed_s = elapsed;
        publication.publish_eligible = 1;
    }
    void open_sequence(uint64_t floor, unsigned count) {
        read_status = 1;
        for (unsigned i = 1; i <= count; ++i) {
            setup(HYPRIMATE_OPEN,
                i == 1 ? HYPRIMATE_WINDOW_WORKER_BEGIN : HYPRIMATE_WINDOW_WORKER_ADVANCE,
                i,
                i / 20.0);
            publication.retain_from_serial = floor;
            expect(simulate() == 0 && result.status == HYPRIMATE_WINDOW_WORKER_POSE,
                "Open checkpoint produced");
            expect(pose.progress == 1.0F, "Open enum zero emits full pose progress");
        }
    }
    void rollback(uint64_t serial, bool present, float expected) {
        setup(HYPRIMATE_CLOSE, HYPRIMATE_WINDOW_WORKER_ADVANCE, 100);
        publication.open_to_close = 1;
        publication.rollback_serial = serial;
        const int rc = simulate();
        if (present) {
            expect(rc == 0 && result.status == HYPRIMATE_WINDOW_WORKER_POSE &&
                       std::fabs(state - expected) < 0.00001F && pose.progress == state,
                "exact rollback restores selected pose");
        } else {
            expect(rc != 0 && results == 0 && poses == 0 && outputs == 0 && handoffs == 0,
                "missing rollback rejects without publishing");
        }
    }
    void close_with_handoff(const HandoffV1 &value, bool valid) {
        incoming = value;
        read_status = 0;
        setup(HYPRIMATE_CLOSE, HYPRIMATE_WINDOW_WORKER_BEGIN, 900);
        publication.last_drawn_serial = 17;
        const int rc = simulate();
        if (valid) {
            expect(rc == 0 && result.status == HYPRIMATE_WINDOW_WORKER_POSE &&
                       pose.bounds[2] == value.bounds[2] && pose.bounds[3] == value.bounds[3] &&
                       state == value.progress,
                "fresh Close restores predecessor handoff");
        } else {
            expect(rc != 0 && results == 0 && poses == 0 && outputs == 0 && handoffs == 0,
                "malformed handoff rejected without publishing");
        }
    }
}  // namespace

int32_t hyprimate_worker_job(HyprimateWindowWorkerJobV1 *out) {
    *out = job;
    return 0;
}
int32_t hyprimate_worker_publication(HyprimateWindowWorkerPublicationV3 *out) {
    *out = publication;
    return 0;
}
int32_t hyprimate_worker_result(const HyprimateWindowWorkerResultV1 *value) {
    result = *value;
    ++results;
    return 0;
}
int32_t hyprimate_worker_read_handoff(void *out, uint32_t size) {
    if (size != sizeof incoming) return -1;
    if (!read_status) std::memcpy(out, &incoming, size);
    return read_status;
}
int32_t hyprimate_worker_stage_handoff(const void *data, uint32_t size) {
    if (size != sizeof outgoing) return -1;
    std::memcpy(&outgoing, data, size);
    ++handoffs;
    return 0;
}
int32_t hyprimate_window_pose_result(const HyprimateWindowPoseResultV1 *value) {
    pose = *value;
    ++poses;
    return 0;
}
int32_t hyprimate_window_stage_output(uint32_t slot, const void *data, uint32_t size) {
    ++outputs;
    if (slot == 1 && size == 3 * sizeof(float)) std::memcpy(&state, data, sizeof state);
    return 0;
}

int main() {
    open_sequence(0, 9);
    rollback(2, true, 0.10F);
    open_sequence(0, 9);
    rollback(1, false, 0);
    open_sequence(5, 8);
    rollback(5, true, 0.25F);
    open_sequence(5, 8);
    rollback(1, false, 0);
    open_sequence(0, 2);
    setup(HYPRIMATE_OPEN, HYPRIMATE_WINDOW_WORKER_ADVANCE, 3, 0.15);
    publication.publish_eligible = 0;
    expect(simulate() == 0 && handoffs == 0, "ineligible Open does not stage handoff");
    rollback(3, false, 0);

    setup(HYPRIMATE_OPEN, HYPRIMATE_WINDOW_WORKER_BEGIN, 1, 1);
    expect(simulate() == 0 && results == 1 && result.status == HYPRIMATE_WINDOW_WORKER_COMPLETE &&
               poses == 0 && outputs == 0 && handoffs == 0,
        "COMPLETE is result-only for Open enum zero");

    setup(HYPRIMATE_MOVE, HYPRIMATE_WINDOW_WORKER_BEGIN, 17, 0.4);
    expect(simulate() == 0 && handoffs == 1 && outgoing.serial == 17 &&
               outgoing.event == HYPRIMATE_MOVE,
        "motion stages its own handoff");
    HandoffV1 valid = outgoing;
    close_with_handoff(valid, true);
    valid.event = HYPRIMATE_OPEN;
    close_with_handoff(valid, false);
    valid.event = HYPRIMATE_RESIZE;
    close_with_handoff(valid, true);
    auto bad = valid;
    bad.serial = 0;
    close_with_handoff(bad, false);
    bad = valid;
    bad.serial = 18;
    close_with_handoff(bad, false);
    bad = valid;
    bad.event = HYPRIMATE_CLOSE;
    close_with_handoff(bad, false);
    bad = valid;
    bad.event = 999;
    close_with_handoff(bad, false);
    bad = valid;
    bad.bounds[0] = 1;
    close_with_handoff(bad, false);
    bad = valid;
    bad.bounds[2] = 0;
    close_with_handoff(bad, false);
    bad = valid;
    bad.bounds[3] = std::numeric_limits<double>::infinity();
    close_with_handoff(bad, false);
    bad = valid;
    bad.bounds[2] = std::numeric_limits<double>::quiet_NaN();
    close_with_handoff(bad, false);
    bad = valid;
    bad.progress = -0.1F;
    close_with_handoff(bad, false);
    bad = valid;
    bad.progress = 1.1F;
    close_with_handoff(bad, false);
    bad = valid;
    bad.progress = std::numeric_limits<float>::quiet_NaN();
    close_with_handoff(bad, false);
    incoming = valid;
    read_status = 0;
    setup(HYPRIMATE_CLOSE, HYPRIMATE_WINDOW_WORKER_BEGIN, 900);
    expect(simulate() != 0 && results == 0 && poses == 0 && outputs == 0,
        "handoff without source receipt is rejected");
    read_status = 1;
    setup(HYPRIMATE_CLOSE, HYPRIMATE_WINDOW_WORKER_BEGIN, 901);
    publication.last_drawn_serial = 17;
    expect(simulate() != 0 && results == 0 && poses == 0 && outputs == 0,
        "missing handoff with source receipt is rejected");
    setup(HYPRIMATE_CLOSE, HYPRIMATE_WINDOW_WORKER_BEGIN, 901);
    expect(simulate() == 0 && state == 0, "absent handoff starts fresh Close");
    return failures ? 1 : 0;
}
