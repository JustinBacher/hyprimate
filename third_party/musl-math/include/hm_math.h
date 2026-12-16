/*
 * hm_math.h — Public C interface for the vendored musl math subset.
 *
 * Declares exactly 8 double-precision functions, prefixed with hm_ to avoid
 * collisions with host libc (glibc, wasi-libc, etc.). This header is
 * intended for inclusion by both C and C++ translation units.
 *
 * The implementation is provided by the static library target
 * hyprimate-musl-math (see MuslMath.cmake), which is built from verbatim
 * upstream musl 1.2.6 sources with hm_prefix.h force-included.
 */

#ifndef HM_MATH_H
#define HM_MATH_H

#ifdef __cplusplus
extern "C" {
#endif

/* Trigonometric */
double hm_sin(double x);
double hm_cos(double x);
double hm_asin(double x);

/* Exponential / logarithmic */
double hm_exp(double x);
double hm_expm1(double x);

/* Arctangent / Euclidean distance */
double hm_atan2(double y, double x);
double hm_hypot(double x, double y);

/* Power */
double hm_pow(double x, double y);

#ifdef __cplusplus
}
#endif

#endif /* HM_MATH_H */
