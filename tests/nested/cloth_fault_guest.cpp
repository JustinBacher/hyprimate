// Test-only wrapper around the unmodified transition guest. The normal job
// import still executes exactly once; only a 1.4-second Open BEGIN consumes
// the real host-call budget before the guest can publish its first pose.
#include "hyprimate_window_worker_v3.h"
#include "hyprimate_wasm_v1.h"

static int32_t fault_job(HyprimateWindowWorkerJobV1 *job) {
    const int32_t result = hyprimate_worker_job(job);
    if (result == 0 && job->op == HYPRIMATE_WINDOW_WORKER_BEGIN &&
        job->observation.event == HYPRIMATE_OPEN &&
        job->observation.requested_duration_s > 1.39 &&
        job->observation.requested_duration_s < 1.41) {
        HyprimateParameterV1 value{};
        for (int i = 0; i < 80; ++i)
            if (hyprimate_parameter(0, &value) != 0) return -1;
    }
    return result;
}

#define hyprimate_worker_job fault_job
#include "../../examples/shaders/wasm-cloth-transition/simulation.cpp"
