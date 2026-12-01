#include "../hyprimate_math_v1.h"

#if defined(__wasi__)
// Steering compounds tiny libm differences into different crowd interactions.
// Use the host's native scalar operations without changing the native solver.
extern "C" double sin(double value) { return hyprimate_math_sin(value); }
extern "C" double cos(double value) { return hyprimate_math_cos(value); }
extern "C" double atan2(double y, double x) { return hyprimate_math_atan2(y, x); }
extern "C" double hypot(double x, double y) { return hyprimate_math_hypot(x, y); }
extern "C" double exp(double value) { return hyprimate_math_exp(value); }
#endif
