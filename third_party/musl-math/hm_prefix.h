/* Force-included only for the vendored musl C translation units. */
#ifndef HM_PREFIX_H
#define HM_PREFIX_H

/* Include the host declarations before defining function-like macros. */
#include <math.h>

/* musl's build normally provides this visibility attribute. */
#define hidden __attribute__((__visibility__("hidden")))

/* Prefix the public entry points and the two supporting public musl functions. */
#define sin hm_sin
#define cos hm_cos
#define asin hm_asin
#define exp hm_exp
#define expm1 hm_expm1
#define atan2 hm_atan2
#define hypot hm_hypot
#define pow hm_pow
#define atan hm_atan
#define scalbn hm_scalbn

/* math.h was included before renaming: declare cross-TU public helpers. */
double hm_atan(double);
double hm_scalbn(double, int);

/* Prefix the argument-reduction kernels and arithmetic error helpers. */
#define __sin __hm_sin
#define __cos __hm_cos
#define __rem_pio2 __hm_rem_pio2
#define __rem_pio2_large __hm_rem_pio2_large
#define __math_oflow __hm_math_oflow
#define __math_uflow __hm_math_uflow
#define __math_xflow __hm_math_xflow
#define __math_invalid __hm_math_invalid
#define __math_divzero __hm_math_divzero

/* Prefix the externally linked constant tables. */
#define __exp_data __hm_exp_data
#define __pow_log_data __hm_pow_log_data

/* Map every remaining external identifier declared in upstream libm.h. */
#define __tan __hm_tan
#define __expo2 __hm_expo2
#define __rem_pio2f __hm_rem_pio2f
#define __sindf __hm_sindf
#define __cosdf __hm_cosdf
#define __tandf __hm_tandf
#define __expo2f __hm_expo2f
#define __rem_pio2l __hm_rem_pio2l
#define __sinl __hm_sinl
#define __cosl __hm_cosl
#define __tanl __hm_tanl
#define __polevll __hm_polevll
#define __p1evll __hm_p1evll
#define __signgam __hm_signgam
#define __lgamma_r __hm_lgamma_r
#define __lgammaf_r __hm_lgammaf_r
#define __math_xflowf __hm_math_xflowf
#define __math_uflowf __hm_math_uflowf
#define __math_oflowf __hm_math_oflowf
#define __math_divzerof __hm_math_divzerof
#define __math_invalidf __hm_math_invalidf
#define __math_invalidl __hm_math_invalidl

/* Isolate other musl internals. */
#define __invtrigl_R __hm_invtrigl_R
#define __lgammal_r __hm_lgammal_r
#define __exp2f_data __hm_exp2f_data
#define __logf_data __hm_logf_data

/* Use the portable reduction and non-FMA implementations on both targets. */
#undef FP_FAST_FMA
#undef __FP_FAST_FMA
#define __FP_FAST_FMA 0
#undef TOINT_INTRINSICS
#define TOINT_INTRINSICS 0

/* These operations have native WASM instructions; -fno-math-errno makes
 * sqrt lower to an instruction on native targets as well. */
#define sqrt(x) __builtin_sqrt(x)
#define fabs(x) __builtin_fabs(x)
#define floor(x) __builtin_floor(x)

#endif
