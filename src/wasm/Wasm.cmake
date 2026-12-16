# Compositor-independent ABI v1 WASM CPU runtime (Wasmtime 51) and guest tests.
include(GNUInstallDirs)
include("${CMAKE_CURRENT_SOURCE_DIR}/tools/WasmPackages.cmake")

option(HYPRIMATE_WORKER_RECEIPT_MARKER "Enable private worker receipt pixels for compositor evidence" OFF)

if("$ENV{WASI_SDK_PATH}" STREQUAL "" OR
    NOT EXISTS "$ENV{WASI_SDK_PATH}/bin/clang++" OR
    NOT EXISTS "$ENV{WASI_SDK_PATH}/share/wasi-sysroot")
    message(FATAL_ERROR
        "Production Swarm requires a build-time WASI SDK; set WASI_SDK_PATH to an SDK with bin/clang++ and share/wasi-sysroot")
endif()
if(NOT WASMTIME_LIBRARY)
    message(FATAL_ERROR "Production Swarm requires the Wasmtime 51 C API development package (wasmtime.h and shared libwasmtime.so); set WASMTIME_ROOT or install it")
endif()

# Resolve SDK symlinks, including Nix's joined SDK, before constructing the
# relocatable runtime. The linker name and the ELF SONAME can be different.
file(REAL_PATH "${WASMTIME_LIBRARY}" wasmtime_real_library)
if(NOT CMAKE_READELF)
    find_program(CMAKE_READELF NAMES readelf llvm-readelf REQUIRED)
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E env LC_ALL=C "${CMAKE_READELF}" -d "${wasmtime_real_library}"
    OUTPUT_VARIABLE wasmtime_dynamic COMMAND_ERROR_IS_FATAL ANY)
string(REGEX MATCH "\\(SONAME\\)[^\n]*\\[([^/\n]+)\\]" wasmtime_soname_entry "${wasmtime_dynamic}")
if(wasmtime_soname_entry)
    set(wasmtime_soname "${CMAKE_MATCH_1}")
elseif(wasmtime_dynamic MATCHES "\\(SONAME\\)")
    message(FATAL_ERROR "Wasmtime SONAME must be a filename: ${wasmtime_real_library}")
endif()

# Use the same names in the build runtime and in the install tree. Only the
# build's concrete filename points back to the SDK; the install copies its bytes.
set(wasmtime_build_dir "${CMAKE_CURRENT_BINARY_DIR}/wasmtime-runtime")
set(wasmtime_install_dir "${CMAKE_INSTALL_LIBDIR}/wasmtime")
get_filename_component(wasmtime_real_name "${wasmtime_real_library}" NAME)
file(MAKE_DIRECTORY "${wasmtime_build_dir}")
file(CREATE_LINK "${wasmtime_real_library}" "${wasmtime_build_dir}/${wasmtime_real_name}" SYMBOLIC)
install(FILES "${wasmtime_real_library}" DESTINATION "${wasmtime_install_dir}")
set(wasmtime_aliases libwasmtime.so ${wasmtime_soname})
list(REMOVE_DUPLICATES wasmtime_aliases)
list(REMOVE_ITEM wasmtime_aliases "${wasmtime_real_name}")
foreach(alias IN LISTS wasmtime_aliases)
    file(CREATE_LINK "${wasmtime_real_name}" "${wasmtime_build_dir}/${alias}" SYMBOLIC)
    install(FILES "${wasmtime_build_dir}/${alias}" DESTINATION "${wasmtime_install_dir}")
endforeach()

add_library(Wasmtime::Wasmtime SHARED IMPORTED)
set_target_properties(Wasmtime::Wasmtime PROPERTIES IMPORTED_LOCATION "${wasmtime_build_dir}/libwasmtime.so")
if(wasmtime_soname)
    set_target_properties(Wasmtime::Wasmtime PROPERTIES IMPORTED_SONAME "${wasmtime_soname}")
else()
    # With no SONAME, linking by full path would embed that path in DT_NEEDED.
    set_target_properties(Wasmtime::Wasmtime PROPERTIES IMPORTED_NO_SONAME TRUE)
endif()

find_package(Threads REQUIRED)
if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)
    # Vendored musl libm subset is C; top-level project is CXX-only.
    enable_language(C)
    include(third_party/musl-math/MuslMath.cmake)
    hyprimate_add_musl_math_library()
endif()
add_library(shader-wasm STATIC src/wasm/WasmRuntime.cpp src/wasm/WindowWorker.cpp)
if(BUILD_TESTING AND HYPRIMATE_CONTINUATION_WITNESS)
    target_compile_definitions(shader-wasm PRIVATE HYPRIMATE_WORKER_WITNESS_HOLD=1 HYPRIMATE_WORKER_TIMING_TRACE=1)
endif()
if(HYPRIMATE_WORKER_RECEIPT_MARKER)
    target_sources(shader-wasm PRIVATE src/diagnostics/WorkerReceiptMarker.cpp)
    target_compile_definitions(shader-wasm PRIVATE HYPRIMATE_WORKER_RECEIPT_MARKER=1)
endif()
target_include_directories(shader-wasm PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
target_include_directories(shader-wasm SYSTEM PRIVATE "${WASMTIME_INCLUDE_DIR}")
target_link_libraries(shader-wasm PRIVATE hyprimate-plugin-options Wasmtime::Wasmtime ${CMAKE_DL_LIBS} Threads::Threads)

if(BUILD_TESTING)
    # Test-only second compilation of the Wasm runtime with
    # HYPRIMATE_PAPER_OPEN_FIBER_PROBE=1. Probe executables link either
    # shader-wasm or this archive, never both. The WindowWorker witness and
    # receipt-marker properties are mirrored for the runtime translation unit
    # (WasmRuntime.cpp only; WindowWorker.cpp is not compiled here).
    add_library(shader-wasm-paper-probe STATIC src/wasm/WasmRuntime.cpp)
    target_compile_definitions(shader-wasm-paper-probe PUBLIC HYPRIMATE_PAPER_OPEN_FIBER_PROBE=1)
    if(HYPRIMATE_CONTINUATION_WITNESS)
        target_compile_definitions(shader-wasm-paper-probe PRIVATE HYPRIMATE_WORKER_WITNESS_HOLD=1 HYPRIMATE_WORKER_TIMING_TRACE=1)
    endif()
    if(HYPRIMATE_WORKER_RECEIPT_MARKER)
        target_sources(shader-wasm-paper-probe PRIVATE src/diagnostics/WorkerReceiptMarker.cpp)
        target_compile_definitions(shader-wasm-paper-probe PRIVATE HYPRIMATE_WORKER_RECEIPT_MARKER=1)
    endif()
    target_include_directories(shader-wasm-paper-probe PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
    target_include_directories(shader-wasm-paper-probe SYSTEM PRIVATE "${WASMTIME_INCLUDE_DIR}")
    target_link_libraries(shader-wasm-paper-probe PRIVATE hyprimate-plugin-options Wasmtime::Wasmtime ${CMAKE_DL_LIBS} Threads::Threads)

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

    set(math_parity_guest "${CMAKE_CURRENT_BINARY_DIR}/math-parity-guest.wasm")
    hyprimate_add_wasm_module("${math_parity_guest}"
        SOURCES src/wasm/tests/MathParityGuest.cpp ${HYPRIMATE_MUSL_MATH_SOURCES}
        INCLUDE_DIRS sdk/include src/wasm/tests ${HYPRIMATE_MUSL_MATH_INCLUDE_DIR}
        COMPILE_OPTIONS -ffp-contract=off
        C_OPTIONS ${HYPRIMATE_MUSL_MATH_C_OPTIONS}
        LINK_OPTIONS -Wl,--strip-all)
    add_custom_target(shader-wasm-math-parity-guest DEPENDS "${math_parity_guest}")
    add_executable(shader-wasm-math-parity src/wasm/tests/MathParity.cpp)
    target_link_libraries(shader-wasm-math-parity PRIVATE shader-wasm hyprimate-musl-math)
    target_include_directories(shader-wasm-math-parity PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/wasm/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include"
        "${HYPRIMATE_MUSL_MATH_INCLUDE_DIR}")
    add_dependencies(shader-wasm-math-parity shader-wasm-math-parity-guest)
    add_test(NAME shader-wasm-math-parity COMMAND shader-wasm-math-parity "${math_parity_guest}")

    set(wasm_test_guest "${CMAKE_CURRENT_BINARY_DIR}/shader-guest.wasm")
    compile_wasm_guest("${wasm_test_guest}" "${CMAKE_CURRENT_SOURCE_DIR}/src/wasm/tests/guest.c" -msimd128)
    add_custom_target(shader-wasm-test-guest DEPENDS "${wasm_test_guest}")
    add_executable(shader-wasm-runtime-tests src/wasm/tests/RuntimeTests.cpp)
    add_dependencies(shader-wasm-runtime-tests shader-wasm-test-guest)
    target_link_libraries(shader-wasm-runtime-tests PRIVATE shader-wasm-paper-probe)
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

    add_executable(shader-window-worker-tests src/wasm/tests/WindowWorkerTests.cpp)
    target_link_libraries(shader-window-worker-tests PRIVATE shader-wasm)
    target_include_directories(shader-window-worker-tests SYSTEM PRIVATE "${WASMTIME_INCLUDE_DIR}")
    add_test(NAME shader-window-worker-tests COMMAND shader-window-worker-tests)

    add_executable(shader-paper-worker-comparison EXCLUDE_FROM_ALL
        src/wasm/tests/PaperWorkerComparison.cpp
        src/window/paper/PaperRenderMesh.cpp)
    target_link_libraries(shader-paper-worker-comparison PRIVATE shader-wasm paper-oracle)

    # First-party module size budgets. effects/WasmSwarmPackage.cmake appends the
    # effect packages and registers the single test once every package target exists.
    add_executable(shader-wasm-module-size-tests src/wasm/tests/WasmModuleSizeTests.cpp)
    target_link_libraries(shader-wasm-module-size-tests PRIVATE shader-wasm)
    add_dependencies(shader-wasm-module-size-tests
        shader-wasm-test-guest shader-wasm-math-parity-guest shader-wasm-math-crossing-guest)
    set(size_test_module_paths "${wasm_test_guest}" "${math_parity_guest}" "${math_crossing_guest}")
endif()
