target_sources(hyprimate-core PRIVATE
    src/window/cloth/ClothFlutter.cpp
    src/window/cloth/ClothWorkers.cpp
    src/window/cloth/ClothMovementStep.cpp
    src/window/cloth/ClothTransitionStep.cpp
    src/window/cloth/ClothRecording.cpp
    src/window/cloth/ClothPlayback.cpp
    src/window/cloth/ClothSimulation.cpp
    src/window/cloth/ClothSolver.cpp
)

target_sources(hyprimate PRIVATE
    src/window/cloth/ClothLiveStyle.cpp
)

set_source_files_properties(
    src/window/cloth/ClothFlutter.cpp
    src/window/cloth/ClothWorkers.cpp
    src/window/cloth/ClothMovementStep.cpp
    src/window/cloth/ClothTransitionStep.cpp
    src/window/cloth/ClothRecording.cpp
    src/window/cloth/ClothPlayback.cpp
    src/window/cloth/ClothSimulation.cpp
    src/window/cloth/ClothSolver.cpp
    PROPERTIES COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden;-ffp-contract=off")
# The solver consumes IEEE square-root results, not libm errno. Keep contraction disabled.
set_property(SOURCE src/window/cloth/ClothSolver.cpp APPEND PROPERTY COMPILE_OPTIONS -fno-math-errno)

find_package(Threads REQUIRED)
target_link_libraries(hyprimate-core PRIVATE Threads::Threads)
if(BUILD_TESTING)
    add_executable(cloth-flutter-tests src/window/cloth/tests/ClothFlutterTests.cpp)
    target_link_libraries(cloth-flutter-tests PRIVATE hyprimate-core Threads::Threads)
    target_include_directories(cloth-flutter-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME cloth-flutter-tests COMMAND cloth-flutter-tests)

    add_executable(cloth-lease-failure-tests src/window/cloth/tests/ClothLeaseFailureTests.cpp)
    target_link_libraries(cloth-lease-failure-tests PRIVATE hyprimate-core Threads::Threads ${CMAKE_DL_LIBS})
    target_link_options(cloth-lease-failure-tests PRIVATE "-Wl,--wrap=pthread_mutex_lock")
    add_test(NAME cloth-lease-failure-tests COMMAND cloth-lease-failure-tests)

    add_executable(cloth-style-tests src/window/cloth/tests/ClothStyleTests.cpp)
    add_dependencies(cloth-style-tests generate-config)
    target_include_directories(cloth-style-tests PRIVATE
        ${CONFIG_GENERATED_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(cloth-style-tests PRIVATE hyprimate-core Threads::Threads ${CMAKE_DL_LIBS})
    add_test(NAME cloth-style-tests COMMAND cloth-style-tests)

    add_executable(cloth-solver-tests src/window/cloth/tests/ClothSolverTests.cpp)
    target_link_libraries(cloth-solver-tests PRIVATE hyprimate-core)
    target_include_directories(cloth-solver-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME cloth-solver-tests COMMAND cloth-solver-tests)

    add_executable(cloth-handoff-tests src/window/cloth/tests/ClothHandoffTests.cpp)
    target_link_libraries(cloth-handoff-tests PRIVATE hyprimate-core)
    target_include_directories(cloth-handoff-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME cloth-handoff-tests COMMAND cloth-handoff-tests)

    add_executable(cloth-replay EXCLUDE_FROM_ALL src/window/cloth/tests/ClothReplay.cpp)
    if(HYPRIMATE_ENABLE_WASM)
        add_executable(shader-cloth-package-replay EXCLUDE_FROM_ALL
            src/window/cloth/tests/ClothPackageReplay.cpp)
        cmake_language(DEFER CALL target_link_libraries shader-cloth-package-replay PRIVATE
            shader-gles hyprimate-core PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
        target_link_options(shader-cloth-package-replay PRIVATE "LINKER:--wrap=glBufferSubData")
        target_include_directories(shader-cloth-package-replay PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        add_executable(shader-cloth-transition-replay EXCLUDE_FROM_ALL
            src/window/cloth/tests/ClothTransitionPackageReplay.cpp)
        cmake_language(DEFER CALL target_link_libraries shader-cloth-transition-replay PRIVATE
            shader-gles hyprimate-core PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
        target_link_options(shader-cloth-transition-replay PRIVATE "LINKER:--wrap=glBufferSubData")
        target_include_directories(shader-cloth-transition-replay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        add_executable(shader-cloth-transition-fuel EXCLUDE_FROM_ALL
            src/window/cloth/tests/ClothTransitionFuel.cpp)
        cmake_language(DEFER CALL target_link_libraries shader-cloth-transition-fuel PRIVATE
            shader-wasm hyprimate-core)
        target_include_directories(shader-cloth-transition-fuel PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        add_executable(shader-cloth-resize-fuel EXCLUDE_FROM_ALL
            src/window/cloth/tests/ClothResizeFuel.cpp)
        cmake_language(DEFER CALL target_link_libraries shader-cloth-resize-fuel PRIVATE shader-wasm)
        add_executable(shader-cloth-resize-replay EXCLUDE_FROM_ALL
            src/window/cloth/tests/ClothResizeReplay.cpp)
        cmake_language(DEFER CALL target_link_libraries shader-cloth-resize-replay PRIVATE
            shader-gles hyprimate-core PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
        target_link_options(shader-cloth-resize-replay PRIVATE "LINKER:--wrap=glBufferSubData")
        target_include_directories(shader-cloth-resize-replay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    endif()
    target_link_libraries(cloth-replay PRIVATE hyprimate-core)
endif()
