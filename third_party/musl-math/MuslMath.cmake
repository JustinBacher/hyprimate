# MuslMath.cmake — CMake integration for the vendored musl math subset.
#
# This file is include()-ed from src/wasm/Wasm.cmake (and any other consumer).
# It defines variables describing the vendored sources and a function that
# creates the native static library target hyprimate-musl-math.
#
# The vendored sources are verbatim upstream musl 1.2.6 (commit
# 9fa28ece75d8a2191de7c5bb53bed224c5947417) with
# hm_prefix.h force-included to rename all symbols and disable FMA/intrinsics.

# ---------------------------------------------------------------------------
# Absolute paths to the vendored .c files (exactly the minimal closure for
# sin, cos, asin, exp, expm1, atan2, hypot, pow — double precision only).
# ---------------------------------------------------------------------------
set(HYPRIMATE_MUSL_MATH_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/src/math/sin.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/cos.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/asin.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/exp.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/expm1.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/atan2.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/atan.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/hypot.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/pow.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/__sin.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/__cos.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/__rem_pio2.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/__rem_pio2_large.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/__math_oflow.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/__math_uflow.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/__math_xflow.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/__math_invalid.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/__math_divzero.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/exp_data.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/pow_data.c
    ${CMAKE_CURRENT_LIST_DIR}/src/math/scalbn.c
)

# ---------------------------------------------------------------------------
# C-only compile options for the vendored TUs.
# These flags are applied ONLY to the .c files listed above (not to C++ TUs).
# ---------------------------------------------------------------------------
set(HYPRIMATE_MUSL_MATH_C_OPTIONS
    -std=c11
    -ffp-contract=off
    -fno-math-errno
    -fno-builtin
    "-include${CMAKE_CURRENT_LIST_DIR}/hm_prefix.h"
    -I${CMAKE_CURRENT_LIST_DIR}/src/internal
    -Wno-unused-parameter
    -Wno-sign-compare
    -Wno-tautological-compare
    -Wno-parentheses
)

# ---------------------------------------------------------------------------
# Public include directory for consumers (holds hm_math.h).
# ---------------------------------------------------------------------------
set(HYPRIMATE_MUSL_MATH_INCLUDE_DIR ${CMAKE_CURRENT_LIST_DIR}/include)

# ---------------------------------------------------------------------------
# Function: hyprimate_add_musl_math_library()
# Creates the native static library target hyprimate-musl-math.
# Call this once from a top-level CMake context (e.g. Wasm.cmake).
# ---------------------------------------------------------------------------
function(hyprimate_add_musl_math_library)
    # Enable C language if not already enabled
    enable_language(C)

    # Create the static library target
    add_library(hyprimate-musl-math STATIC ${HYPRIMATE_MUSL_MATH_SOURCES})

    # Apply C-only options to the vendored C sources
    target_compile_options(hyprimate-musl-math PRIVATE ${HYPRIMATE_MUSL_MATH_C_OPTIONS})
    # Upstream FORCE_EVAL volatiles and __rem_pio2_large's fq[] trip GCC-only
    # diagnostics; the files stay verbatim, so silence them for this target only.
    target_compile_options(hyprimate-musl-math PRIVATE -Wno-unused-but-set-variable
        $<$<C_COMPILER_ID:GNU>:-Wno-maybe-uninitialized>)

    # Public include directory for hm_math.h
    target_include_directories(hyprimate-musl-math
        PUBLIC ${HYPRIMATE_MUSL_MATH_INCLUDE_DIR}
    )

    # Ensure the target is built with the same C standard
    set_target_properties(hyprimate-musl-math PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF
    )

    # Hide all symbols except the hm_* public API (optional but recommended)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(hyprimate-musl-math PRIVATE -fvisibility=hidden)
    endif()
endfunction()
