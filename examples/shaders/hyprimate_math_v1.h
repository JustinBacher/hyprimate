#ifndef HYPRIMATE_MATH_V1_H
#define HYPRIMATE_MATH_V1_H

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__wasi__)
#define HYPRIMATE_MATH_IMPORT(name) __attribute__((import_module("hyprimate_math_v1"), import_name(name)))
double hyprimate_math_sin(double x) HYPRIMATE_MATH_IMPORT("sin");
double hyprimate_math_cos(double x) HYPRIMATE_MATH_IMPORT("cos");
double hyprimate_math_exp(double x) HYPRIMATE_MATH_IMPORT("exp");
double hyprimate_math_expm1(double x) HYPRIMATE_MATH_IMPORT("expm1");
double hyprimate_math_atan2(double y, double x) HYPRIMATE_MATH_IMPORT("atan2");
double hyprimate_math_hypot3(double x, double y, double z) HYPRIMATE_MATH_IMPORT("hypot3");
double hyprimate_math_hypot(double x, double y) HYPRIMATE_MATH_IMPORT("hypot");
double hyprimate_math_pow(double x, double y) HYPRIMATE_MATH_IMPORT("pow");
#undef HYPRIMATE_MATH_IMPORT
#endif

#ifdef __cplusplus
}
#endif
#endif
