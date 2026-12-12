cmake_minimum_required(VERSION 3.25)
project(hyprimate VERSION 0.1.0 LANGUAGES CXX)

# The plugin runs inside the compositor's frame loop: an unoptimised build halves the frame rate during paper
# crumples. Default to the same build type hyprpm uses.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)

option(BUILD_TESTING "Build Hyprimate's development tests" OFF)
option(HYPRIMATE_DIAGNOSTICS "Enable indexed mesh comparisons and experimental GPU instrumentation" OFF)
option(HYPRIMATE_CAPTURE_HOLD_CLIENT "Enable the private nested capture witness target" OFF)
option(HYPRIMATE_CONTINUATION_WITNESS "Enable private continuation presentation evidence" OFF)
set(HYPRIMATE_COMPOSITORS "auto" CACHE STRING "Compositors to build (auto or a semicolon-separated list)")
option(HYPRIMATE_ENABLE_WASM "Build the required ABI v1 WASM CPU runtime with Wasmtime 51" ON)
set(HYPRIMATE_SUPPORTED_COMPOSITORS hyprland)
include(${CMAKE_CURRENT_SOURCE_DIR}/tools/compositors/select.cmake)
foreach(compositor IN LISTS HYPRIMATE_SUPPORTED_COMPOSITORS)
    include(${CMAKE_CURRENT_SOURCE_DIR}/tools/compositors/${compositor}-detect.cmake)
endforeach()
hyprimate_select_compositors("${HYPRIMATE_COMPOSITORS}" "${HYPRIMATE_SUPPORTED_COMPOSITORS}" HYPRIMATE_ENABLED_COMPOSITORS)
# -----------------------------------------------------------------
# Third-party dependencies: use system packages when available,
# otherwise vendor them at build time via FetchContent.
# -----------------------------------------------------------------
include(FetchContent)
find_package(PNG QUIET)
if(NOT PNG_FOUND)
    message(STATUS "libpng not found -- vendoring it")
    FetchContent_Declare(
        libpng
        GIT_REPOSITORY https://github.com/glennrp/libpng.git
        GIT_TAG ed217e3e601d8e462f7fd1e04bed43ac42212429
    )
    FetchContent_Populate(libpng)
    set(PNG_STATIC ON CACHE BOOL "" FORCE)
    set(PNG_SHARED OFF CACHE BOOL "" FORCE)
    set(PNG_TESTS OFF CACHE BOOL "" FORCE)
    set(PNG_EXECUTABLES OFF CACHE BOOL "" FORCE)
    add_subdirectory(${libpng_SOURCE_DIR} ${libpng_BINARY_DIR} EXCLUDE_FROM_ALL)
    add_library(PNG::PNG ALIAS png_static)
endif()
find_package(nlohmann_json QUIET)
if(NOT nlohmann_json_FOUND)
    message(STATUS "nlohmann-json not found -- vendoring it")
    FetchContent_Declare(
        nlohmann_json
        GIT_REPOSITORY https://github.com/nlohmann/json.git
        GIT_TAG 9cca280a4d0ccf0c08f47a99aa71d1b0e52f8d03
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif()

# WASM guests need a WASI SDK and the runtime needs Wasmtime 51's C API; use installed copies when
# present and fetch pinned, hash-checked releases otherwise (see tools/fetch_wasm_sdks.cmake).
include(${CMAKE_CURRENT_SOURCE_DIR}/tools/fetch_wasm_sdks.cmake)


find_package(PkgConfig REQUIRED)
pkg_check_modules(GLES REQUIRED IMPORTED_TARGET GLOBAL glesv2)

if(BUILD_TESTING)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    pkg_check_modules(TEST_EGL REQUIRED IMPORTED_TARGET GLOBAL egl glesv2)
endif()

add_compile_options(
    -Wall -Wextra -Wpedantic
    -Wunused-function -Wunused-variable
    $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wunused-private-field>
)

set(CONFIG_SNAPSHOT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/config/generated)
set(CONFIG_SNAPSHOTS
    ${CONFIG_SNAPSHOT_DIR}/config_settings_generated.hpp
    ${CONFIG_SNAPSHOT_DIR}/config_parse_generated.hpp
)
set(CONFIG_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
add_custom_command(
    OUTPUT ${CONFIG_GENERATED_DIR}/config_settings_generated.hpp
           ${CONFIG_GENERATED_DIR}/config_parse_generated.hpp
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CONFIG_GENERATED_DIR}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CONFIG_SNAPSHOTS} ${CONFIG_GENERATED_DIR}
    DEPENDS ${CONFIG_SNAPSHOTS}
    VERBATIM
)
add_custom_target(generate-config DEPENDS ${CONFIG_GENERATED_DIR}/config_settings_generated.hpp
    ${CONFIG_GENERATED_DIR}/config_parse_generated.hpp)

if(BUILD_TESTING)
    set(HYPRIMATE_WIKI_DIR "" CACHE PATH
        "Optional path to a local hyprimate.wiki checkout for updating generated Wiki configuration docs")
    set(CONFIG_GENERATOR ${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_config.py)
    set(CONFIG_GENERATOR_ARGS
        --schema ${CMAKE_CURRENT_SOURCE_DIR}/config/settings.json
        --header ${CONFIG_SNAPSHOT_DIR}/hyprland_config_generated.hpp
        --parse-header ${CONFIG_SNAPSHOT_DIR}/config_parse_generated.hpp
        --settings-header ${CONFIG_SNAPSHOT_DIR}/config_settings_generated.hpp
        --lua ${CMAKE_CURRENT_SOURCE_DIR}/tests/nested/hyprland.lua
    )
    if(HYPRIMATE_WIKI_DIR)
        list(APPEND CONFIG_GENERATOR_ARGS --wiki ${HYPRIMATE_WIKI_DIR})
    endif()
    add_custom_target(update-config
        COMMAND ${Python3_EXECUTABLE} ${CONFIG_GENERATOR} ${CONFIG_GENERATOR_ARGS}
        VERBATIM
    )
endif()

# Hyprland-independent core: liquid mesh, edge transition, paper, cloth and swarm models. The plugin and the tests
# link it.
add_library(hyprimate-core STATIC
    src/window/ContinuationBroker.cpp
    src/window/WindowAnimationClock.cpp
    src/window/WindowAnimationGeometry.cpp
    src/window/shared/EdgeFrame.cpp
    src/window/shared/SheetFrame.cpp
    src/window/paper/PaperBounds.cpp
    src/workspace/WorkspaceTransition.cpp
    src/window/WindowTracker.cpp
    src/perf/LiveProfiler.cpp
    src/window/liquid/EdgeTransition.cpp
    src/window/liquid/LiquidLifecycle.cpp
    src/window/liquid/LiquidPose.cpp
    src/window/liquid/LiquidMesh.cpp
    src/window/paper/PaperCrumple.cpp
    src/window/paper/PaperInteraction.cpp
    src/window/paper/PaperTopology.cpp
    src/window/paper/PaperContact.cpp
    src/window/paper/PaperWorkers.cpp
    src/window/cloth/ClothFlutter.cpp
    src/window/cloth/ClothWorkers.cpp
    src/window/cloth/ClothMovementStep.cpp
    src/window/cloth/ClothTransitionStep.cpp
    src/window/cloth/ClothRecording.cpp
    src/window/cloth/ClothPlayback.cpp
    src/window/cloth/ClothSimulation.cpp
    src/window/cloth/ClothSolver.cpp
    src/window/swarm/Swarm.cpp
    src/window/swarm/SwarmStep.cpp
    src/window/swarm/SwarmSprite.cpp
    src/window/swarm/SwarmSpriteProjection.cpp
    src/window/bubble/Bubble.cpp
    src/window/bubble/BubbleFrame.cpp
    src/window/bubble/BubbleFoam.cpp
    src/window/bubble/BubbleFoamAccess.cpp
    src/window/bubble/BubbleFormation.cpp
    src/window/bubble/BubbleRupture.cpp
    src/window/bubble/BubbleRuptureEvents.cpp
    src/window/bubble/BubbleSheets.cpp
    src/window/bubble/BubbleDebris.cpp
    src/window/bubble/BubbleOptics.cpp
    src/window/bubble/BubbleMotion.cpp
    src/window/bubble/BubbleDeformation.cpp
    src/window/bubble/BubbleMicrobubbles.cpp
    src/window/bubble/BubbleMotionTrail.cpp
    src/window/bubble/BubbleWake.cpp
    src/window/smoke/Smoke.cpp
    src/window/smoke/SmokeTransit.cpp
    src/window/construction/ConstructionSite.cpp
    src/window/construction/ConstructionCrew.cpp
    src/window/construction/ConstructionCloseSite.cpp
    src/window/construction/ConstructionCloseSource.cpp
    src/window/construction/ConstructionCloseArt.cpp
    src/window/construction/ConstructionMotionArt.cpp
    src/window/construction/ConstructionCraneArt.cpp
    src/window/construction/ConstructionPieceArt.cpp
    src/window/construction/ConstructionMotionSite.cpp
    src/window/construction/studies/IntactTransport.cpp
    src/window/construction/studies/IntactTransportCarry.cpp
    src/window/construction/studies/IntactTransportCrane.cpp
    src/window/construction/studies/EdgeStretch.cpp
    src/window/construction/studies/PieceRelocation.cpp
    src/window/construction/studies/RegionalClose.cpp
    src/window/construction/studies/RegionalCloseMesh.cpp
    src/workspace/rotation/RotationGeometry.cpp
    src/workspace/planet_hop/PlanetScene.cpp
)
target_include_directories(hyprimate-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
target_compile_options(hyprimate-core PRIVATE -frtti $<$<CXX_COMPILER_ID:GNU>:-fno-gnu-unique>)
find_package(Threads REQUIRED)
target_link_libraries(hyprimate-core PRIVATE Threads::Threads)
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


if(BUILD_TESTING)
    add_custom_target(clang-tidy-check
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_clang_tidy.py
                --build-dir ${CMAKE_BINARY_DIR}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Checking project translation units with clang-tidy"
        DEPENDS generate-config
        VERBATIM
    )
endif()

find_program(CLANG_FORMAT_EXECUTABLE clang-format)
if(CLANG_FORMAT_EXECUTABLE)
    file(GLOB_RECURSE FORMAT_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.hpp"
    )
    add_custom_target(format
        COMMAND ${CLANG_FORMAT_EXECUTABLE} -i ${FORMAT_FILES}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Formatting C++ sources"
        VERBATIM
    )
    add_custom_target(format-check
        COMMAND ${CLANG_FORMAT_EXECUTABLE} --dry-run --Werror ${FORMAT_FILES}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Checking C++ formatting"
        VERBATIM
    )
endif()

if(BUILD_TESTING)
    find_file(SHADER_MESA_EGL_VENDOR_JSON 50_mesa.json
        PATHS /usr/share/glvnd/egl_vendor.d /usr/local/share/glvnd/egl_vendor.d
        NO_DEFAULT_PATH)
    # Inject one failed storage request into offscreen GL test executables, not
    # the plugin or its driver.
    add_library(gl-allocation-fault STATIC tests/GlAllocationFault.cpp)
    target_link_libraries(gl-allocation-fault PRIVATE PkgConfig::TEST_EGL)
    foreach(call glTexStorage2D glTexStorage3D glRenderbufferStorage glBufferData)
        target_link_options(gl-allocation-fault INTERFACE "LINKER:--wrap=${call}")
    endforeach()
endif()

include(CTest)

# Compositor-independent GPU compute, WASM worker, and shader package runtimes.
include(${CMAKE_CURRENT_SOURCE_DIR}/src/compute/Compute.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/src/wasm/Wasm.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/src/shader/Runtime.cmake)

set(HYPRIMATE_STYLES liquid paper cloth swarm bubble smoke burn construction shader)
foreach(style IN LISTS HYPRIMATE_STYLES)
    include(${CMAKE_CURRENT_SOURCE_DIR}/src/window/${style}/Style.cmake)
endforeach()
set(HYPRIMATE_WORKSPACE_STYLES rotation planet_hop cube lava)
foreach(style IN LISTS HYPRIMATE_WORKSPACE_STYLES)
    include(${CMAKE_CURRENT_SOURCE_DIR}/src/workspace/${style}/Style.cmake)
endforeach()

if(BUILD_TESTING)
    add_executable(gpu-timer-tests tests/GpuTimerTests.cpp src/perf/GpuTimer.cpp)
    target_include_directories(gpu-timer-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(gpu-timer-tests PRIVATE PkgConfig::TEST_EGL Threads::Threads)
    target_link_options(gpu-timer-tests PRIVATE "LINKER:--wrap=glGetIntegerv")
    add_test(NAME gpu-timer-tests COMMAND gpu-timer-tests)
    set_tests_properties(gpu-timer-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)

    add_executable(raw-gl-state-tests tests/RawGlStateTests.cpp)
    target_include_directories(raw-gl-state-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(raw-gl-state-tests PRIVATE PkgConfig::TEST_EGL)
    add_test(NAME raw-gl-state-tests COMMAND raw-gl-state-tests)
    add_test(NAME raw-gl-state-es30-tests COMMAND raw-gl-state-tests --require-es30)
    add_test(NAME raw-gl-state-indexed-extension-tests COMMAND raw-gl-state-tests --require-indexed-extension)
    set_tests_properties(raw-gl-state-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")
    set_tests_properties(raw-gl-state-es30-tests raw-gl-state-indexed-extension-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless;MESA_GLES_VERSION_OVERRIDE=3.0"
        SKIP_RETURN_CODE 77)
    if(SHADER_MESA_EGL_VENDOR_JSON)
        set_property(TEST raw-gl-state-es30-tests raw-gl-state-indexed-extension-tests APPEND PROPERTY
            ENVIRONMENT "__EGL_VENDOR_LIBRARY_FILENAMES=${SHADER_MESA_EGL_VENDOR_JSON}" "LIBGL_ALWAYS_SOFTWARE=true")
    endif()

    add_executable(gl-storage-tests tests/GlStorageTests.cpp)
    target_include_directories(gl-storage-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(gl-storage-tests PRIVATE PkgConfig::TEST_EGL)
    add_test(NAME gl-storage-tests COMMAND gl-storage-tests)
    set_tests_properties(gl-storage-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")

    add_executable(gl-context-tests tests/GlContextTests.cpp)
    target_include_directories(gl-context-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(gl-context-tests PRIVATE PkgConfig::TEST_EGL Threads::Threads)
    add_test(NAME gl-context-tests COMMAND gl-context-tests)
    set_tests_properties(gl-context-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")

    add_executable(close-source-crop-tests tests/CloseSourceCropTests.cpp)
    target_include_directories(close-source-crop-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(close-source-crop-tests PRIVATE PkgConfig::TEST_EGL)
    add_test(NAME close-source-crop-tests COMMAND close-source-crop-tests)
    set_tests_properties(close-source-crop-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    if(SHADER_MESA_EGL_VENDOR_JSON)
        set_property(TEST close-source-crop-tests APPEND PROPERTY
            ENVIRONMENT "__EGL_VENDOR_LIBRARY_FILENAMES=${SHADER_MESA_EGL_VENDOR_JSON}" "LIBGL_ALWAYS_SOFTWARE=true")
    endif()

    add_test(NAME compositor-selection-tests COMMAND ${CMAKE_COMMAND} -P
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/compositor-selection-tests.cmake)
    add_executable(live-profiler-probe tests/LiveProfilerProbe.cpp)
    target_link_libraries(live-profiler-probe PRIVATE hyprimate-core)
    add_test(NAME live-profiler-tests COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_live_profiler.py $<TARGET_FILE:live-profiler-probe>)
    add_executable(output-timing-pair-tests tests/OutputTimingPairTests.cpp)
    target_include_directories(output-timing-pair-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME output-timing-pair-tests COMMAND output-timing-pair-tests)

    add_executable(corner-radii-tests tests/CornerRadiiTests.cpp)
    target_include_directories(corner-radii-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME corner-radii-tests COMMAND corner-radii-tests)

    add_test(NAME config-generated-check
        COMMAND ${Python3_EXECUTABLE} ${CONFIG_GENERATOR} ${CONFIG_GENERATOR_ARGS} --check)
    add_test(NAME config-generator-tests COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -p test_config_generator.py)
    add_test(NAME style-independence-tests COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -p test_style_independence.py)
    add_test(NAME compositor-independence-tests COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -p test_compositor_independence.py)
    add_executable(config-inheritance-tests tests/ConfigInheritanceTests.cpp)
    add_dependencies(config-inheritance-tests generate-config)
    target_include_directories(config-inheritance-tests PRIVATE ${CONFIG_GENERATED_DIR} ${CONFIG_SNAPSHOT_DIR})
    add_test(NAME config-inheritance-tests COMMAND config-inheritance-tests)

    add_executable(edge-transition-tests tests/EdgeTransitionTests.cpp)
    target_link_libraries(edge-transition-tests PRIVATE hyprimate-core)
    target_include_directories(edge-transition-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME edge-transition-tests COMMAND edge-transition-tests)

    add_executable(workspace-transition-tests src/workspace/tests/WorkspaceTransitionTests.cpp)
    target_link_libraries(workspace-transition-tests PRIVATE hyprimate-core)
    target_include_directories(workspace-transition-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME workspace-transition-tests COMMAND workspace-transition-tests)

    add_executable(workspace-turn-tests src/workspace/tests/WorkspaceTurnTests.cpp)
    target_link_libraries(workspace-turn-tests PRIVATE hyprimate-core)
    target_include_directories(workspace-turn-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME workspace-turn-tests COMMAND workspace-turn-tests)

    add_executable(workspace-hook-lifetime-tests src/workspace/tests/WorkspaceHookLifetimeTests.cpp)
    target_link_libraries(workspace-hook-lifetime-tests PRIVATE hyprimate-core)
    target_include_directories(workspace-hook-lifetime-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME workspace-hook-lifetime-tests COMMAND workspace-hook-lifetime-tests)

    add_executable(workspace-inventory-tests src/workspace/tests/WorkspaceInventoryTests.cpp)
    target_link_libraries(workspace-inventory-tests PRIVATE hyprimate-core)
    target_include_directories(workspace-inventory-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME workspace-inventory-tests COMMAND workspace-inventory-tests)


    add_executable(window-tracker-tests tests/WindowTrackerTests.cpp)
    target_link_libraries(window-tracker-tests PRIVATE hyprimate-core)
    add_test(NAME window-tracker-tests COMMAND window-tracker-tests)

    add_executable(presentation-tracker-tests tests/PresentationTrackerTests.cpp)
    target_include_directories(presentation-tracker-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME presentation-tracker-tests COMMAND presentation-tracker-tests)

    add_executable(window-animations-tests tests/WindowAnimationsTests.cpp)
    if(HYPRIMATE_DIAGNOSTICS)
        target_compile_definitions(window-animations-tests PRIVATE HYPRIMATE_DIAGNOSTICS=1)
    endif()
    add_dependencies(window-animations-tests generate-config)
    target_link_libraries(window-animations-tests PRIVATE hyprimate-core)
    target_include_directories(window-animations-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests ${CONFIG_GENERATED_DIR})
    add_test(NAME window-animations-tests COMMAND window-animations-tests)


    add_executable(sheet-mesh-tests tests/SheetMeshTests.cpp)
    target_link_libraries(sheet-mesh-tests PRIVATE hyprimate-core)
    target_include_directories(sheet-mesh-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME sheet-mesh-tests COMMAND sheet-mesh-tests)

    add_executable(got-redirect-tests tests/GotRedirectTests.cpp src/gl/GotRedirect.cpp)
    target_include_directories(got-redirect-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_definitions(got-redirect-tests PRIVATE HYPRIMATE_GOT_REDIRECT_TESTING=1)
    target_compile_options(got-redirect-tests PRIVATE -fplt)
    target_link_options(got-redirect-tests PRIVATE -Wl,-z,now,-z,relro)
    target_link_libraries(got-redirect-tests PRIVATE ${CMAKE_DL_LIBS})
    add_test(NAME got-redirect-tests COMMAND got-redirect-tests)

    add_library(plugin-import-fixture SHARED tests/PluginImportFixture.cpp)
    target_link_options(plugin-import-fixture PRIVATE -Wl,-z,lazy,-z,relro)
    add_library(plugin-import-protected-fixture SHARED tests/PluginImportFixture.cpp)
    target_link_options(plugin-import-protected-fixture PRIVATE -Wl,-z,now,-z,relro)
    add_executable(plugin-import-tests tests/PluginImportTests.cpp)
    target_include_directories(plugin-import-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(plugin-import-tests PRIVATE ${CMAKE_DL_LIBS})
    add_dependencies(plugin-import-tests plugin-import-fixture plugin-import-protected-fixture)
    add_test(NAME plugin-import-tests COMMAND plugin-import-tests
        $<TARGET_FILE:plugin-import-fixture> $<TARGET_FILE:plugin-import-protected-fixture>)

    add_executable(slot-pool-tests tests/SlotPoolTests.cpp)
    target_include_directories(slot-pool-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME slot-pool-tests COMMAND slot-pool-tests)
endif()

# Compositor backends: only enabled compositors are configured and compiled.
foreach(compositor IN LISTS HYPRIMATE_ENABLED_COMPOSITORS)
    include(${CMAKE_CURRENT_SOURCE_DIR}/tools/compositors/${compositor}.cmake)
endforeach()
