# Resize and Open/Close build CPU WASM workers; Move uses the GPU-compute cloth-gpu package.
set(cloth_shared_sources
    src/window/cloth/ClothSolver.cpp
    src/window/shared/SheetFrame.cpp)
set(cloth_shader_dir "${CMAKE_CURRENT_LIST_DIR}/cloth-resize")
foreach(cloth_package IN ITEMS cloth-resize cloth-transition)
    hyprimate_wasm_package_is_staged(${cloth_package} cloth_is_staged)
    if(cloth_is_staged)
        continue()
    endif()

    set(cloth_variant)
    if(cloth_package STREQUAL "cloth-transition")
        set(cloth_entry effects/cloth/cloth-transition/simulation.cpp)
        set(cloth_step src/window/cloth/ClothTransitionStep.cpp)
    else()
        set(cloth_entry effects/cloth/cloth-resize/simulation.cpp)
        set(cloth_step src/window/cloth/ClothMovementStep.cpp)
        set(cloth_variant VARIANT_SOURCE ${cloth_entry} VARIANT_OPTIONS -DHYPRIMATE_CLOTH_RESIZE)
    endif()
    hyprimate_add_wasm_package(${cloth_package} INSTALL
        MANIFEST "${CMAKE_CURRENT_LIST_DIR}/${cloth_package}/effect.json"
        SOURCES ${cloth_entry} ${cloth_step} ${cloth_shared_sources}
        ASSETS "${CMAKE_CURRENT_LIST_DIR}/${cloth_package}/effect.json"
            "${cloth_shader_dir}/cloth.vert" "${cloth_shader_dir}/cloth.frag"
        COMPILE_OPTIONS -O2 -msimd128 -ffp-contract=off -fno-math-errno
        LINK_OPTIONS -Wl,--strip-all -Wl,-z,stack-size=524288 -Wl,--initial-memory=8388608
        ${cloth_variant})
endforeach()

hyprimate_wasm_package_is_staged(cloth-gpu cloth_gpu_staged)
if(NOT cloth_gpu_staged)
    set(gpu_source "${CMAKE_CURRENT_LIST_DIR}/cloth-gpu")
    set(gpu_out "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/cloth-gpu")
    set(atlas "${gpu_out}/topology.u32le")
    add_executable(cloth-atlas EXCLUDE_FROM_ALL "${gpu_source}/atlas.cpp" ${cloth_shared_sources})
    target_include_directories(cloth-atlas PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(cloth-atlas PRIVATE -ffp-contract=off)
    add_custom_command(OUTPUT "${atlas}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${gpu_out}"
        COMMAND cloth-atlas "${atlas}"
        DEPENDS cloth-atlas VERBATIM)
    set(cloth_kernels reset seed_history air relax tiles clusters contact publish
        playback surface checkpoint)
    list(TRANSFORM cloth_kernels PREPEND "${gpu_source}/")
    list(TRANSFORM cloth_kernels APPEND ".glsl")
    hyprimate_add_wasm_package(cloth-gpu INSTALL OUTPUT_DIR "${gpu_out}"
        MANIFEST "${gpu_source}/effect.json"
        SOURCES effects/cloth/cloth-gpu/simulation.cpp src/window/cloth/ClothMovementStep.cpp
        ASSETS "${gpu_source}/effect.json" "${gpu_source}/cloth.vert"
            "${cloth_shader_dir}/cloth.frag" ${cloth_kernels}
        GENERATED_ASSETS "${atlas}"
        COMPILE_OPTIONS -O2 -ffp-contract=off -fno-math-errno
        LINK_OPTIONS -Wl,--strip-all -Wl,-z,stack-size=524288 -Wl,--initial-memory=8388608)
endif()

if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)
    set(cloth_oracle_sources
        src/window/cloth/ClothMovementStep.cpp
        src/window/cloth/ClothTransitionStep.cpp
        src/window/cloth/ClothSolver.cpp
    )
    add_library(cloth-oracle STATIC ${cloth_oracle_sources})
    target_link_libraries(cloth-oracle PUBLIC hyprimate-core sheet-oracle)
    set_source_files_properties(${cloth_oracle_sources}
        PROPERTIES COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden;-ffp-contract=off")
    # The solver consumes IEEE square-root results, not libm errno. Keep contraction disabled.
    set_property(SOURCE src/window/cloth/ClothSolver.cpp APPEND PROPERTY COMPILE_OPTIONS -fno-math-errno)

    set(cloth_threaded_sources
        src/window/cloth/ClothFlutter.cpp
        src/window/cloth/ClothWorkers.cpp
        src/window/cloth/ClothRecording.cpp
        src/window/cloth/ClothPlayback.cpp
        src/window/cloth/ClothSimulation.cpp
    )
    add_library(cloth-threaded STATIC ${cloth_threaded_sources})
    target_link_libraries(cloth-threaded PUBLIC cloth-oracle PRIVATE Threads::Threads)
    set_source_files_properties(${cloth_threaded_sources}
        PROPERTIES COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden;-ffp-contract=off")
endif()

if(BUILD_TESTING)
    add_executable(cloth-flutter-tests effects/cloth/tests/ClothFlutterTests.cpp)
    target_link_libraries(cloth-flutter-tests PRIVATE cloth-threaded Threads::Threads)
    target_include_directories(cloth-flutter-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME cloth-flutter-tests COMMAND cloth-flutter-tests)

    add_executable(cloth-lease-failure-tests effects/cloth/tests/ClothLeaseFailureTests.cpp)
    target_link_libraries(cloth-lease-failure-tests PRIVATE cloth-threaded Threads::Threads ${CMAKE_DL_LIBS})
    target_link_options(cloth-lease-failure-tests PRIVATE "-Wl,--wrap=pthread_mutex_lock")
    add_test(NAME cloth-lease-failure-tests COMMAND cloth-lease-failure-tests)

    add_executable(cloth-style-tests effects/cloth/tests/ClothStyleTests.cpp)
    target_include_directories(cloth-style-tests PRIVATE
        ${CONFIG_SNAPSHOT_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(cloth-style-tests PRIVATE cloth-threaded Threads::Threads ${CMAKE_DL_LIBS})
    add_test(NAME cloth-style-tests COMMAND cloth-style-tests)

    add_executable(cloth-solver-tests effects/cloth/tests/ClothSolverTests.cpp)
    target_link_libraries(cloth-solver-tests PRIVATE cloth-oracle)
    target_include_directories(cloth-solver-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME cloth-solver-tests COMMAND cloth-solver-tests)

    add_executable(cloth-handoff-tests effects/cloth/tests/ClothHandoffTests.cpp)
    target_link_libraries(cloth-handoff-tests PRIVATE hyprimate-core)
    target_include_directories(cloth-handoff-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME cloth-handoff-tests COMMAND cloth-handoff-tests)

    add_executable(cloth-replay EXCLUDE_FROM_ALL effects/cloth/tests/ClothReplay.cpp)
    target_link_libraries(cloth-replay PRIVATE cloth-threaded)

    if(TARGET cloth-gpu-package)
        add_executable(shader-cloth-gpu-replay effects/cloth/tests/ClothGpuReplay.cpp)
        target_include_directories(shader-cloth-gpu-replay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        target_link_libraries(shader-cloth-gpu-replay PRIVATE shader-gles cloth-oracle PkgConfig::TEST_EGL)
        add_dependencies(shader-cloth-gpu-replay cloth-gpu-package)
        add_test(NAME shader-cloth-gpu-replay COMMAND shader-cloth-gpu-replay
            "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/cloth-gpu/effect.json")
        set_tests_properties(shader-cloth-gpu-replay PROPERTIES SKIP_RETURN_CODE 77)
    endif()
    add_executable(shader-cloth-transition-replay EXCLUDE_FROM_ALL
        effects/cloth/tests/ClothTransitionPackageReplay.cpp)
    target_link_libraries(shader-cloth-transition-replay PRIVATE
        shader-gles cloth-threaded PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
    target_link_options(shader-cloth-transition-replay PRIVATE "LINKER:--wrap=glBufferSubData")
    target_include_directories(shader-cloth-transition-replay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_executable(shader-cloth-transition-fuel EXCLUDE_FROM_ALL
        effects/cloth/tests/ClothTransitionFuel.cpp)
    target_link_libraries(shader-cloth-transition-fuel PRIVATE
        shader-wasm hyprimate-core)
    target_include_directories(shader-cloth-transition-fuel PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_executable(shader-cloth-resize-fuel
        effects/cloth/tests/ClothResizeFuel.cpp)
    target_link_libraries(shader-cloth-resize-fuel PRIVATE shader-wasm)
    add_executable(shader-cloth-resize-replay
        effects/cloth/tests/ClothResizeReplay.cpp)
    target_link_libraries(shader-cloth-resize-replay PRIVATE
        shader-gles cloth-threaded PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
    target_link_options(shader-cloth-resize-replay PRIVATE "LINKER:--wrap=glBufferSubData")
    target_include_directories(shader-cloth-resize-replay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_executable(shader-cloth-fault-tests
        effects/cloth/tests/ClothFaultTests.cpp)
    target_link_libraries(shader-cloth-fault-tests PRIVATE
        shader-gles cloth-threaded PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
    target_link_options(shader-cloth-fault-tests PRIVATE "LINKER:--wrap=glBufferSubData")
    target_include_directories(shader-cloth-fault-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    if(HYPRIMATE_STAGED_SHADER_DIR AND EXISTS "${HYPRIMATE_STAGED_SHADER_DIR}/cloth-resize")
        set(cloth-resize_test_dir "${HYPRIMATE_STAGED_SHADER_DIR}/cloth-resize")
    else()
        set(cloth-resize_test_dir "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/cloth-resize")
        add_dependencies(shader-cloth-fault-tests cloth-resize-package)
        add_dependencies(shader-cloth-resize-replay cloth-resize-package)
        add_dependencies(shader-cloth-resize-fuel cloth-resize-package)
    endif()
    set(cloth_resize_manifest "${cloth-resize_test_dir}/effect.json")
    add_test(NAME shader-cloth-resize-fuel-tests
        COMMAND shader-cloth-resize-fuel "${cloth-resize_test_dir}/simulation.wasm")
    add_test(NAME shader-cloth-resize-replay-tests
        COMMAND shader-cloth-resize-replay "${cloth_resize_manifest}")
    add_test(NAME shader-cloth-resize-replay-es30-tests
        COMMAND shader-cloth-resize-replay "${cloth_resize_manifest}" --require-es30)
    add_test(NAME shader-cloth-fault-tests
        COMMAND shader-cloth-fault-tests "${cloth-resize_test_dir}")
    add_test(NAME shader-cloth-fault-es30-tests
        COMMAND shader-cloth-fault-tests "${cloth-resize_test_dir}" --require-es30)
    set_tests_properties(shader-cloth-resize-replay-tests shader-cloth-fault-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    hyprimate_configure_es30_test(shader-cloth-resize-replay-es30-tests shader-cloth-fault-es30-tests)
endif()
