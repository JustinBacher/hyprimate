# Standalone libFuzzer subproject (roadmap P2-3): configure and build from
# here without the production build, compositor, EGL/GLES, Wasmtime or WASI:
#   cmake -S tests/fuzz -B build/fuzz -G Ninja -DCMAKE_CXX_COMPILER=clang++
#   cmake --build build/fuzz -j 2 && ctest --test-dir build/fuzz
# Instrumented with -fsanitize=fuzzer-no-link,address,undefined and
# -fno-sanitize-recover=all so sanitizer errors fail rather than recover;
# the fuzzer entry point is linked only into these test executables.
cmake_minimum_required(VERSION 3.25)
project(hyprimate-fuzz LANGUAGES CXX)
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "hyprimate-fuzz requires Clang (libFuzzer); use -DCMAKE_CXX_COMPILER=clang++")
endif()
set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()
find_package(PNG REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(Threads REQUIRED)
get_filename_component(HYPRIMATE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(HYPRIMATE_FUZZ_INSTRUMENT
    -fsanitize=fuzzer-no-link,address,undefined
    -fno-sanitize-recover=all
    -Wall -Wextra -Wpedantic -Wunused-function -Wunused-variable)
# Real sources behind load_package()/validate_package(), compiled once as
# instrumented objects shared by both package fuzzers. PackageValidation
# needs shader_source() (ShaderSource.cpp) and the compute-source helpers
# (KernelSource.cpp: parse_type, field_layout, validate_kernel, ...).
set(HYPRIMATE_FUZZ_PACKAGE_SOURCES
    "${HYPRIMATE_ROOT}/src/shader/Package.cpp"
    "${HYPRIMATE_ROOT}/src/shader/PackageValidation.cpp"
    "${HYPRIMATE_ROOT}/src/shader/ShaderSource.cpp"
    "${HYPRIMATE_ROOT}/src/compute/KernelSource.cpp")
add_library(fuzz-package-parser-objects OBJECT ${HYPRIMATE_FUZZ_PACKAGE_SOURCES})
target_include_directories(fuzz-package-parser-objects PRIVATE
    "${HYPRIMATE_ROOT}/src" "${HYPRIMATE_ROOT}/sdk/include")
target_compile_options(fuzz-package-parser-objects PRIVATE ${HYPRIMATE_FUZZ_INSTRUMENT})
set_target_properties(fuzz-package-parser-objects PROPERTIES
    CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
# Usage requirements (include dirs) for its own compilation, even when PNG /
# nlohmann-json come from non-system prefixes.
target_link_libraries(fuzz-package-parser-objects PRIVATE PNG::PNG nlohmann_json::nlohmann_json)
function(hyprimate_fuzz_target name harness)
    add_executable(${name} "${harness}" ${ARGN})
    target_include_directories(${name} PRIVATE
        "${HYPRIMATE_ROOT}/src" "${HYPRIMATE_ROOT}/sdk/include")
    target_compile_options(${name} PRIVATE ${HYPRIMATE_FUZZ_INSTRUMENT})
    target_link_options(${name} PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(${name} PRIVATE Threads::Threads)
endfunction()
# Both harness TUs are compiled instrumented by the helper above; the
# parser objects are built once and shared via the TARGET_OBJECTS genex.
# Executables also link PNG/nlohmann directly for the final link step.
hyprimate_fuzz_target(fuzz-package-manifest
    "${CMAKE_CURRENT_SOURCE_DIR}/PackageManifestFuzz.cpp" "$<TARGET_OBJECTS:fuzz-package-parser-objects>")
target_link_libraries(fuzz-package-manifest PRIVATE PNG::PNG nlohmann_json::nlohmann_json)
hyprimate_fuzz_target(fuzz-package-validation
    "${CMAKE_CURRENT_SOURCE_DIR}/PackageValidationFuzz.cpp" "$<TARGET_OBJECTS:fuzz-package-parser-objects>")
target_link_libraries(fuzz-package-validation PRIVATE PNG::PNG nlohmann_json::nlohmann_json)
# Header-only: GlslTokens.hpp (no GL) and WasmModuleScan.hpp (no Wasmtime).
hyprimate_fuzz_target(fuzz-glsl-tokens "${CMAKE_CURRENT_SOURCE_DIR}/GlslTokensFuzz.cpp")
hyprimate_fuzz_target(fuzz-wasm-scan "${CMAKE_CURRENT_SOURCE_DIR}/WasmScanFuzz.cpp")
enable_testing()
set(HYPRIMATE_FUZZ_SMOKE_KINDS manifest validation glsl wasm)
set(HYPRIMATE_FUZZ_SMOKE_TARGETS
    fuzz-package-manifest fuzz-package-validation fuzz-glsl-tokens fuzz-wasm-scan)
list(LENGTH HYPRIMATE_FUZZ_SMOKE_KINDS HYPRIMATE_FUZZ_SMOKE_COUNT)
math(EXPR HYPRIMATE_FUZZ_SMOKE_LAST "${HYPRIMATE_FUZZ_SMOKE_COUNT} - 1")
foreach(index RANGE 0 ${HYPRIMATE_FUZZ_SMOKE_LAST})
    list(GET HYPRIMATE_FUZZ_SMOKE_KINDS ${index} kind)
    list(GET HYPRIMATE_FUZZ_SMOKE_TARGETS ${index} kind_target)
    add_test(NAME fuzz-${kind}-smoke
        COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/run-smoke.py"
            --binary "$<TARGET_FILE:${kind_target}>" --kind "${kind}" --runs 128)
endforeach()
