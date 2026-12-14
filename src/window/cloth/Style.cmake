if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)
    set(cloth_oracle_sources
        src/window/cloth/ClothFlutter.cpp
        src/window/cloth/ClothWorkers.cpp
        src/window/cloth/ClothMovementStep.cpp
        src/window/cloth/ClothTransitionStep.cpp
        src/window/cloth/ClothRecording.cpp
        src/window/cloth/ClothPlayback.cpp
        src/window/cloth/ClothSimulation.cpp
        src/window/cloth/ClothSolver.cpp
    )
    add_library(cloth-oracle STATIC ${cloth_oracle_sources})
    target_link_libraries(cloth-oracle PUBLIC hyprimate-core sheet-oracle PRIVATE Threads::Threads)
    set_source_files_properties(${cloth_oracle_sources}
        PROPERTIES COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden;-ffp-contract=off")
    # The solver consumes IEEE square-root results, not libm errno. Keep contraction disabled.
    set_property(SOURCE src/window/cloth/ClothSolver.cpp APPEND PROPERTY COMPILE_OPTIONS -fno-math-errno)
endif()

if(BUILD_TESTING)
    add_executable(cloth-flutter-tests src/window/cloth/tests/ClothFlutterTests.cpp)
    target_link_libraries(cloth-flutter-tests PRIVATE cloth-oracle Threads::Threads)
    target_include_directories(cloth-flutter-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME cloth-flutter-tests COMMAND cloth-flutter-tests)

    add_executable(cloth-lease-failure-tests src/window/cloth/tests/ClothLeaseFailureTests.cpp)
    target_link_libraries(cloth-lease-failure-tests PRIVATE cloth-oracle Threads::Threads ${CMAKE_DL_LIBS})
    target_link_options(cloth-lease-failure-tests PRIVATE "-Wl,--wrap=pthread_mutex_lock")
    add_test(NAME cloth-lease-failure-tests COMMAND cloth-lease-failure-tests)

    add_executable(cloth-style-tests src/window/cloth/tests/ClothStyleTests.cpp)
    add_dependencies(cloth-style-tests generate-config)
    target_include_directories(cloth-style-tests PRIVATE
        ${CONFIG_GENERATED_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(cloth-style-tests PRIVATE cloth-oracle Threads::Threads ${CMAKE_DL_LIBS})
    add_test(NAME cloth-style-tests COMMAND cloth-style-tests)

    add_executable(cloth-solver-tests src/window/cloth/tests/ClothSolverTests.cpp)
    target_link_libraries(cloth-solver-tests PRIVATE cloth-oracle)
    target_include_directories(cloth-solver-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME cloth-solver-tests COMMAND cloth-solver-tests)

    add_executable(cloth-handoff-tests src/window/cloth/tests/ClothHandoffTests.cpp)
    target_link_libraries(cloth-handoff-tests PRIVATE hyprimate-core)
    target_include_directories(cloth-handoff-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME cloth-handoff-tests COMMAND cloth-handoff-tests)

    add_executable(cloth-replay EXCLUDE_FROM_ALL src/window/cloth/tests/ClothReplay.cpp)
    target_link_libraries(cloth-replay PRIVATE cloth-oracle)

    add_executable(shader-cloth-package-replay
        src/window/cloth/tests/ClothPackageReplay.cpp)
    target_link_libraries(shader-cloth-package-replay PRIVATE
        shader-gles cloth-oracle PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
    target_link_options(shader-cloth-package-replay PRIVATE "LINKER:--wrap=glBufferSubData")
    target_include_directories(shader-cloth-package-replay PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_executable(shader-cloth-transition-replay EXCLUDE_FROM_ALL
        src/window/cloth/tests/ClothTransitionPackageReplay.cpp)
    target_link_libraries(shader-cloth-transition-replay PRIVATE
        shader-gles cloth-oracle PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
    target_link_options(shader-cloth-transition-replay PRIVATE "LINKER:--wrap=glBufferSubData")
    target_include_directories(shader-cloth-transition-replay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_executable(shader-cloth-transition-fuel EXCLUDE_FROM_ALL
        src/window/cloth/tests/ClothTransitionFuel.cpp)
    target_link_libraries(shader-cloth-transition-fuel PRIVATE
        shader-wasm hyprimate-core)
    target_include_directories(shader-cloth-transition-fuel PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_executable(shader-cloth-resize-fuel
        src/window/cloth/tests/ClothResizeFuel.cpp)
    target_link_libraries(shader-cloth-resize-fuel PRIVATE shader-wasm)
    add_executable(shader-cloth-resize-replay
        src/window/cloth/tests/ClothResizeReplay.cpp)
    target_link_libraries(shader-cloth-resize-replay PRIVATE
        shader-gles cloth-oracle PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
    target_link_options(shader-cloth-resize-replay PRIVATE "LINKER:--wrap=glBufferSubData")
    target_include_directories(shader-cloth-resize-replay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_executable(shader-cloth-fault-tests
        src/window/cloth/tests/ClothFaultTests.cpp)
    target_link_libraries(shader-cloth-fault-tests PRIVATE
        shader-gles cloth-oracle PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
    target_link_options(shader-cloth-fault-tests PRIVATE "LINKER:--wrap=glBufferSubData")
    target_include_directories(shader-cloth-fault-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    foreach(cloth_package wasm-cloth wasm-cloth-resize)
        if(HYPRIMATE_STAGED_SHADER_DIR AND EXISTS "${HYPRIMATE_STAGED_SHADER_DIR}/${cloth_package}")
            set(${cloth_package}_test_dir "${HYPRIMATE_STAGED_SHADER_DIR}/${cloth_package}")
        else()
            set(${cloth_package}_test_dir "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/${cloth_package}")
            add_dependencies(shader-cloth-fault-tests ${cloth_package}-package)
            if(cloth_package STREQUAL "wasm-cloth")
                add_dependencies(shader-cloth-package-replay ${cloth_package}-package)
            else()
                add_dependencies(shader-cloth-resize-replay ${cloth_package}-package)
                add_dependencies(shader-cloth-resize-fuel ${cloth_package}-package)
            endif()
        endif()
    endforeach()
    find_file(CLOTH_MESA_EGL_VENDOR_JSON 50_mesa.json
        PATHS /usr/share/glvnd/egl_vendor.d /usr/local/share/glvnd/egl_vendor.d
        NO_DEFAULT_PATH)
    set(cloth_move_manifest "${wasm-cloth_test_dir}/effect.json")
    set(cloth_resize_manifest "${wasm-cloth-resize_test_dir}/effect.json")
    add_test(NAME shader-cloth-resize-fuel-tests
        COMMAND shader-cloth-resize-fuel "${wasm-cloth-resize_test_dir}/simulation.wasm")
    add_test(NAME shader-cloth-move-replay-tests
        COMMAND shader-cloth-package-replay "${cloth_move_manifest}")
    add_test(NAME shader-cloth-move-replay-es30-tests
        COMMAND shader-cloth-package-replay "${cloth_move_manifest}" --require-es30)
    add_test(NAME shader-cloth-resize-replay-tests
        COMMAND shader-cloth-resize-replay "${cloth_resize_manifest}")
    add_test(NAME shader-cloth-resize-replay-es30-tests
        COMMAND shader-cloth-resize-replay "${cloth_resize_manifest}" --require-es30)
    add_test(NAME shader-cloth-fault-tests
        COMMAND shader-cloth-fault-tests
            "${wasm-cloth_test_dir}"
            "${wasm-cloth-resize_test_dir}")
    add_test(NAME shader-cloth-fault-es30-tests
        COMMAND shader-cloth-fault-tests
            "${wasm-cloth_test_dir}"
            "${wasm-cloth-resize_test_dir}" --require-es30)
    set_tests_properties(shader-cloth-move-replay-tests shader-cloth-resize-replay-tests
        shader-cloth-fault-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    set_tests_properties(shader-cloth-move-replay-es30-tests
        shader-cloth-resize-replay-es30-tests shader-cloth-fault-es30-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless;MESA_GLES_VERSION_OVERRIDE=3.0;LIBGL_ALWAYS_SOFTWARE=true"
        SKIP_RETURN_CODE 77)
    if(CLOTH_MESA_EGL_VENDOR_JSON)
        set_property(TEST shader-cloth-move-replay-es30-tests
            shader-cloth-resize-replay-es30-tests shader-cloth-fault-es30-tests
            APPEND PROPERTY ENVIRONMENT
            "__EGL_VENDOR_LIBRARY_FILENAMES=${CLOTH_MESA_EGL_VENDOR_JSON}")
    endif()
endif()
