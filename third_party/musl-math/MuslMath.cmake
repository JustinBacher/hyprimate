# Compile only the portable musl math subset used by the native and WASM builds.
include(FetchContent)
FetchContent_Declare(musl
    URL https://musl.libc.org/releases/musl-1.2.6.tar.gz
    URL_HASH SHA256=d585fd3b613c66151fc3249e8ed44f77020cb5e6c1e635a616d3f9f82460512a)
FetchContent_MakeAvailable(musl)

set(HYPRIMATE_MUSL_MATH_SOURCES
    "${musl_SOURCE_DIR}/src/math/sin.c"
    "${musl_SOURCE_DIR}/src/math/cos.c"
    "${musl_SOURCE_DIR}/src/math/asin.c"
    "${musl_SOURCE_DIR}/src/math/exp.c"
    "${musl_SOURCE_DIR}/src/math/expm1.c"
    "${musl_SOURCE_DIR}/src/math/atan2.c"
    "${musl_SOURCE_DIR}/src/math/atan.c"
    "${musl_SOURCE_DIR}/src/math/hypot.c"
    "${musl_SOURCE_DIR}/src/math/pow.c"
    "${musl_SOURCE_DIR}/src/math/__sin.c"
    "${musl_SOURCE_DIR}/src/math/__cos.c"
    "${musl_SOURCE_DIR}/src/math/__rem_pio2.c"
    "${musl_SOURCE_DIR}/src/math/__rem_pio2_large.c"
    "${musl_SOURCE_DIR}/src/math/__math_oflow.c"
    "${musl_SOURCE_DIR}/src/math/__math_uflow.c"
    "${musl_SOURCE_DIR}/src/math/__math_xflow.c"
    "${musl_SOURCE_DIR}/src/math/__math_invalid.c"
    "${musl_SOURCE_DIR}/src/math/__math_divzero.c"
    "${musl_SOURCE_DIR}/src/math/exp_data.c"
    "${musl_SOURCE_DIR}/src/math/pow_data.c"
    "${musl_SOURCE_DIR}/src/math/scalbn.c"
)

# ---------------------------------------------------------------------------
# C-only compile options for the upstream math sources.
# These flags are applied ONLY to the .c files listed above (not to C++ TUs).
# ---------------------------------------------------------------------------
set(HYPRIMATE_MUSL_MATH_C_OPTIONS
    -std=c11
    -ffp-contract=off
    -fno-math-errno
    -fno-builtin
    "-include${CMAKE_CURRENT_LIST_DIR}/hm_prefix.h"
    "-I${musl_SOURCE_DIR}/src/internal"
    "-I${musl_SOURCE_DIR}/arch/generic"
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

    # Apply C-only options to the upstream math sources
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
