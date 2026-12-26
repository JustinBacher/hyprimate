#include <cstdint>

#include "wasm/hm_math.h"

// Steering compounds tiny libm differences into different crowd interactions, so the shared
// Swarm sources call the pinned musl math subset (hm_*) directly and no TU in the guest or
// the native oracle binds a bare libm symbol. The guest-only batch helper below is the sole
// exception, and it stays package-local behind a hyprimate_ prefix.
#if defined(__wasi__)
#ifndef HYPRIMATE_SWARM_MATH_MODE
#define HYPRIMATE_SWARM_MATH_MODE 5
#endif
#if HYPRIMATE_SWARM_MATH_MODE == 2 || HYPRIMATE_SWARM_MATH_MODE == 5
extern "C" void hyprimate_swarm_hypot_batch(
    const double *inputs, double *outputs, std::uint32_t count) {
    for (std::uint32_t i = 0; i < count; ++i) {
        outputs[i] = hm_hypot(inputs[2 * i], inputs[(2 * i) + 1]);
    }
}
#endif
#endif
