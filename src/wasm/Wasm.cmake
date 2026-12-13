# Compositor-independent ABI v1 WASM CPU runtime (Wasmtime 51) and guest tests.
include(GNUInstallDirs)

option(HYPRIMATE_WORKER_RECEIPT_MARKER "Enable private worker receipt pixels for compositor evidence" OFF)

if(NOT HYPRIMATE_ENABLE_WASM)
    message(FATAL_ERROR "Production Swarm requires HYPRIMATE_ENABLE_WASM=ON; native production fallback is not available")
endif()

set(WASMTIME_ROOT "" CACHE PATH "Path to the Wasmtime 51 C API SDK")
if("$ENV{WASI_SDK_PATH}" STREQUAL "" OR
    NOT EXISTS "$ENV{WASI_SDK_PATH}/bin/clang++" OR
    NOT EXISTS "$ENV{WASI_SDK_PATH}/share/wasi-sysroot")
    message(FATAL_ERROR
        "Production Swarm requires a build-time WASI SDK; set WASI_SDK_PATH to an SDK with bin/clang++ and share/wasi-sysroot")
endif()
find_path(WASMTIME_INCLUDE_DIR wasmtime.h HINTS "${WASMTIME_ROOT}" PATH_SUFFIXES include)
find_library(WASMTIME_LIBRARY NAMES wasmtime HINTS "${WASMTIME_ROOT}" PATH_SUFFIXES lib)
if(NOT WASMTIME_INCLUDE_DIR OR NOT EXISTS "${WASMTIME_INCLUDE_DIR}/wasmtime.h"
    OR NOT WASMTIME_LIBRARY OR NOT EXISTS "${WASMTIME_LIBRARY}")
    message(FATAL_ERROR "Production Swarm requires the Wasmtime 51 C API development package (wasmtime.h and shared libwasmtime.so); set WASMTIME_ROOT or install it")
endif()
if(NOT WASMTIME_LIBRARY MATCHES "\\.so(\\.[0-9]+)*$")
    message(FATAL_ERROR "Hyprimate requires the shared Wasmtime library to preserve trap handler lifetime")
endif()
file(STRINGS "${WASMTIME_INCLUDE_DIR}/wasmtime.h" WASMTIME_VERSION
    REGEX "^#define WASMTIME_VERSION_MAJOR[ \t]+51$")
if(NOT WASMTIME_VERSION)
    message(FATAL_ERROR "Hyprimate requires the Wasmtime 51 C API SDK")
endif()

find_package(Threads REQUIRED)
add_library(shader-wasm STATIC src/wasm/WasmRuntime.cpp src/wasm/WindowWorker.cpp)
if(BUILD_TESTING AND HYPRIMATE_CONTINUATION_WITNESS)
    target_compile_definitions(shader-wasm PRIVATE HYPRIMATE_WORKER_WITNESS_HOLD=1)
endif()
if(HYPRIMATE_WORKER_RECEIPT_MARKER)
    target_compile_definitions(shader-wasm PRIVATE HYPRIMATE_WORKER_RECEIPT_MARKER=1)
endif()
target_include_directories(shader-wasm PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
target_include_directories(shader-wasm SYSTEM PRIVATE "${WASMTIME_INCLUDE_DIR}")
target_link_libraries(shader-wasm PRIVATE "${WASMTIME_LIBRARY}" ${CMAKE_DL_LIBS} Threads::Threads)
target_compile_options(shader-wasm PRIVATE $<$<CXX_COMPILER_ID:GNU>:-fno-gnu-unique>)
# Install Wasmtime shared library into the lib directory
install(FILES "${WASMTIME_LIBRARY}" DESTINATION "${CMAKE_INSTALL_LIBDIR}/wasmtime")

if(BUILD_TESTING)
    # The CI container lacks the Arch lld package; the pinned WASI SDK carries wasm-ld.
    # clang stays on PATH: SDK clang codegen emits memset/memcpy calls the freestanding
    # guest link cannot resolve.
    find_program(WASM_CLANG NAMES clang REQUIRED)
    find_program(WASM_LD NAMES wasm-ld HINTS "$ENV{WASI_SDK_PATH}/bin" REQUIRED)
    function(compile_wasm_guest output source)
        add_custom_command(OUTPUT "${output}"
            BYPRODUCTS "${output}.o"
            COMMAND "${WASM_CLANG}" --target=wasm32 -O2 -ffreestanding ${ARGN} -I "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include"
                -MMD -MF "${output}.d" -MT "${output}" -c "${source}" -o "${output}.o"
            COMMAND "${WASM_LD}" --no-entry --export-memory "${output}.o" -o "${output}"
            DEPENDS "${source}"
            DEPFILE "${output}.d"
            VERBATIM)
    endfunction()

    set(wasm_test_guest "${CMAKE_CURRENT_BINARY_DIR}/shader-guest.wasm")
    compile_wasm_guest("${wasm_test_guest}" "${CMAKE_CURRENT_SOURCE_DIR}/src/wasm/tests/guest.c" -msimd128)
    add_custom_target(shader-wasm-test-guest DEPENDS "${wasm_test_guest}")
    add_executable(shader-wasm-runtime-tests src/wasm/tests/RuntimeTests.cpp)
    add_dependencies(shader-wasm-runtime-tests shader-wasm-test-guest)
    target_link_libraries(shader-wasm-runtime-tests PRIVATE shader-wasm)
    target_include_directories(shader-wasm-runtime-tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_include_directories(shader-wasm-runtime-tests SYSTEM PRIVATE "${WASMTIME_INCLUDE_DIR}")
    add_test(NAME shader-wasm-runtime-tests COMMAND shader-wasm-runtime-tests "${wasm_test_guest}")

    set(math_crossing_guest "${CMAKE_CURRENT_BINARY_DIR}/math-crossing-guest.wasm")
    compile_wasm_guest("${math_crossing_guest}" "${CMAKE_CURRENT_SOURCE_DIR}/src/wasm/tests/math_crossing_guest.c"
        -D__wasi__ -msimd128)
    add_custom_target(shader-wasm-math-crossing-guest DEPENDS "${math_crossing_guest}")
    add_executable(shader-wasm-math-crossing-bench EXCLUDE_FROM_ALL src/wasm/tests/MathCrossingBench.cpp)
    add_dependencies(shader-wasm-math-crossing-bench shader-wasm-math-crossing-guest)
    target_link_libraries(shader-wasm-math-crossing-bench PRIVATE shader-wasm)

    add_executable(shader-window-worker-tests src/wasm/tests/WindowWorkerTests.cpp
        src/wasm/WindowWorker.cpp)
    target_compile_definitions(shader-window-worker-tests PRIVATE HYPRIMATE_WORKER_TEST_HOOK)
    target_link_libraries(shader-window-worker-tests PRIVATE shader-wasm)
    target_include_directories(shader-window-worker-tests SYSTEM PRIVATE "${WASMTIME_INCLUDE_DIR}")
    add_test(NAME shader-window-worker-tests COMMAND shader-window-worker-tests)

    add_executable(shader-paper-worker-comparison EXCLUDE_FROM_ALL
        src/wasm/tests/PaperWorkerComparison.cpp
        src/window/paper/PaperRenderMesh.cpp)
    target_link_libraries(shader-paper-worker-comparison PRIVATE shader-wasm hyprimate-core)
endif()
