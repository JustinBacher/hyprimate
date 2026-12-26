# musl math shims

Upstream musl libc v1.2.6 (commit `9fa28ece75d8a2191de7c5bb53bed224c5947417`,
release tarball `https://musl.libc.org/releases/musl-1.2.6.tar.gz`, SHA-256
`d585fd3b613c66151fc3249e8ed44f77020cb5e6c1e635a616d3f9f82460512a`) is not
vendored here. `MuslMath.cmake` fetches the tarball through CMake
FetchContent and exposes its root as `musl_SOURCE_DIR`. The fetched tree
supplies the math sources, the internal headers, `COPYRIGHT`, and the generic
`arch/generic/fp_arch.h`. The upstream license is installed as
`musl-COPYRIGHT` under `${CMAKE_INSTALL_DATADIR}/licenses/hyprimate`.

Project-owned files in this directory:

- `hm_prefix.h`
- `include/hm_math.h`
- `MuslMath.cmake`
- this README

The build force-includes `hm_prefix.h` only in fetched musl C translation
units. It prefixes external functions and tables, selects the portable
non-FMA paths, and maps the used primitive math operations to compiler
builtins. C is compiled with floating-point contraction disabled and without
math errno. `hm_math.h` exposes the eight requested functions to C and C++.

Renamed symbols are `sin`, `cos`, `asin`, `exp`, `expm1`, `atan2`, `hypot`,
`pow`, `atan`, `scalbn` (to `hm_` names); `__sin`, `__cos`, `__rem_pio2`,
`__rem_pio2_large`, `__math_oflow`, `__math_uflow`, `__math_xflow`,
`__math_invalid`, `__math_divzero`, `__exp_data`, and `__pow_log_data` (to
corresponding `__hm_` names).

The prefix header also renames unused upstream internal declarations to avoid
host-header collisions: `__tan`, `__expo2`, `__rem_pio2f`, `__sindf`, `__cosdf`,
`__tandf`, `__expo2f`, `__rem_pio2l`, `__sinl`, `__cosl`, `__tanl`, `__polevll`,
`__p1evll`, `__signgam`, `__lgamma_r`, `__lgammaf_r`, `__math_xflowf`,
`__math_uflowf`, `__math_oflowf`, `__math_divzerof`, `__math_invalidf`,
`__math_invalidl`, `__invtrigl_R`, `__lgammal_r`, `__exp2f_data`, and
`__logf_data`.

`MuslMath.cmake` provides `HYPRIMATE_MUSL_MATH_SOURCES`,
`HYPRIMATE_MUSL_MATH_C_OPTIONS`, and `HYPRIMATE_MUSL_MATH_INCLUDE_DIR`.
`hyprimate_add_musl_math_library()` creates the native static target
`hyprimate-musl-math`.
