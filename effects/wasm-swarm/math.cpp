#include <cstdint>

#include "hm_math.h"

// Steering compounds tiny libm differences into different crowd interactions.
// The guest and the native oracle both bind these libm symbols to the same
// vendored musl subset (third_party/musl-math), so neither depends on its
// platform libm or on a host import.
extern "C" double sin(double value) {
    return hm_sin(value);
}
extern "C" double cos(double value) {
    return hm_cos(value);
}
extern "C" double atan2(double y, double x) {
    return hm_atan2(y, x);
}
extern "C" double hypot(double x, double y) {
    return hm_hypot(x, y);
}
extern "C" double exp(double value) {
    return hm_exp(value);
}
// GCC fuses sin and cos of one argument into a single sincos call; bind it to
// the same musl pair so the fused path cannot reach the platform libm.
extern "C" void sincos(double value, double *sine, double *cosine) {
    *sine = hm_sin(value);
    *cosine = hm_cos(value);
}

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
