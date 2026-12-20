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
option(HYPRIMATE_BUILD_BENCH "Build native models for development benchmarks" OFF)
option(HYPRIMATE_TRACY "Enable Tracy profiling in development builds" OFF)
option(HYPRIMATE_DIAGNOSTICS "Enable experimental GPU instrumentation" OFF)
option(HYPRIMATE_CAPTURE_HOLD_CLIENT "Enable the private nested capture witness target" OFF)
option(HYPRIMATE_CONTINUATION_WITNESS "Enable private continuation presentation evidence" OFF)
set(HYPRIMATE_COMPOSITORS "auto" CACHE STRING "Compositors to build (auto or a semicolon-separated list)")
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
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/HyprimateTracy.cmake)
find_package(PNG QUIET)
if(NOT PNG_FOUND)
    message(STATUS "libpng not found -- vendoring it")
    FetchContent_Declare(
        libpng
        GIT_REPOSITORY https://github.com/glennrp/libpng.git
        GIT_TAG ed217e3e601d8e462f7fd1e04bed43ac42212429
    )
    set(PNG_STATIC ON CACHE BOOL "" FORCE)
    set(PNG_SHARED OFF CACHE BOOL "" FORCE)
    set(PNG_TESTS OFF CACHE BOOL "" FORCE)
    set(PNG_EXECUTABLES OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(libpng)
    set_property(DIRECTORY "${libpng_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)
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
    $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang>:-Wunused-private-field>
)

set(CONFIG_SNAPSHOT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/config/generated)
set(CONFIG_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)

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

# GNU-unique inline statics otherwise keep unloaded plugin code resident.
add_library(hyprimate-plugin-options INTERFACE)
target_compile_options(hyprimate-plugin-options INTERFACE -frtti $<$<CXX_COMPILER_ID:GNU>:-fno-gnu-unique>)

set(WINDOW_ANIMATION_RUNTIME_SOURCES
    src/window/WindowAnimationRuntime.cpp
    src/window/WindowAnimationsMapped.cpp
    src/window/WindowAnimationsClose.cpp
    src/window/WindowAnimationsDraw.cpp
)
set_property(SOURCE ${WINDOW_ANIMATION_RUNTIME_SOURCES}
    APPEND PROPERTY INCLUDE_DIRECTORIES ${CONFIG_SNAPSHOT_DIR})
if(HYPRIMATE_DIAGNOSTICS)
    set_property(SOURCE ${WINDOW_ANIMATION_RUNTIME_SOURCES}
        APPEND PROPERTY COMPILE_DEFINITIONS HYPRIMATE_DIAGNOSTICS=1)
endif()

# Compositor-independent host runtime shared by the plugin and development targets.
add_library(hyprimate-core STATIC
    ${WINDOW_ANIMATION_RUNTIME_SOURCES}
    src/window/ContinuationBroker.cpp
    src/window/WindowAnimationClock.cpp
    src/window/WindowAnimationCore.cpp
    src/window/WindowWarpLifetime.cpp
    src/window/WindowRetainedClose.cpp
    src/window/WindowCloseDraw.cpp
    src/window/WindowDyingFrame.cpp
    src/window/WindowCloseBind.cpp
    src/window/WindowCloseAdmission.cpp
    src/window/WindowMappedLifecycle.cpp
    src/window/WindowMappedPresentation.cpp
    src/window/WindowMappedAdmission.cpp
    src/window/WindowMappedPublication.cpp
    src/window/WindowMappedDrawAdmission.cpp
    src/window/WindowAnimationGeometry.cpp
    src/window/shared/EdgeFrame.cpp
    src/workspace/WorkspaceTransition.cpp
    src/workspace/WorkspaceTurn.cpp
    src/window/WindowTracker.cpp
    src/perf/LiveProfiler.cpp
    src/workspace/planet_hop/PlanetScene.cpp
)
target_include_directories(hyprimate-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
find_package(Threads REQUIRED)
target_link_libraries(hyprimate-core PRIVATE Threads::Threads hyprimate-plugin-options)
hyprimate_enable_tracy(hyprimate-core)

if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)
    add_library(sheet-oracle STATIC src/window/shared/SheetFrame.cpp)
    # Match the WASI guest build (effects/WasmSheetPackages.cmake) so native oracle geometry is bit-identical to the guest.
    target_compile_options(sheet-oracle PRIVATE -ffp-contract=off)
    target_link_libraries(sheet-oracle PUBLIC hyprimate-core)
endif()

if(BUILD_TESTING)
    add_custom_target(clang-tidy-check
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_clang_tidy.py
                --build-dir ${CMAKE_BINARY_DIR}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Checking project translation units with clang-tidy"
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
    function(hyprimate_configure_software_egl_test version)
        set(environment "EGL_PLATFORM=surfaceless" "LIBGL_ALWAYS_SOFTWARE=true"
            "MESA_GLES_VERSION_OVERRIDE=${version}")
        if(SHADER_MESA_EGL_VENDOR_JSON)
            list(APPEND environment "__EGL_VENDOR_LIBRARY_FILENAMES=${SHADER_MESA_EGL_VENDOR_JSON}")
        endif()
        set_property(TEST ${ARGN} APPEND PROPERTY ENVIRONMENT ${environment})
        set_tests_properties(${ARGN} PROPERTIES SKIP_RETURN_CODE 77)
    endfunction()

    function(hyprimate_configure_es30_test)
        hyprimate_configure_software_egl_test(3.0 ${ARGN})
    endfunction()

    # Inject one failed storage request into offscreen GL test executables, not
    # the plugin or its driver.
    add_library(gl-allocation-fault STATIC tests/GlAllocationFault.cpp)
    target_link_libraries(gl-allocation-fault PRIVATE PkgConfig::TEST_EGL)
    foreach(call glTexStorage2D glTexStorage3D glRenderbufferStorage glBufferData)
        target_link_options(gl-allocation-fault INTERFACE "LINKER:--wrap=${call}")
    endforeach()
endif()

include(CTest)

# Compositor-independent GL helpers, GPU compute, WASM worker, and shader package runtimes.
include(${CMAKE_CURRENT_SOURCE_DIR}/src/gl/Gl.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/src/compute/Compute.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/src/wasm/Wasm.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/src/shader/Runtime.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/sdk/PackageSdk.cmake)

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
    hyprimate_configure_es30_test(raw-gl-state-es30-tests raw-gl-state-indexed-extension-tests)

    add_executable(gles2-capabilities-tests tests/Gles2CapabilitiesTests.cpp)
    target_include_directories(gles2-capabilities-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME gles2-capabilities-tests COMMAND gles2-capabilities-tests)

    add_executable(gles2-resources-tests tests/Gles2ResourcesTests.cpp src/gl/Gles2Resources.cpp)
    target_include_directories(gles2-resources-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(gles2-resources-tests PRIVATE PkgConfig::TEST_EGL)
    add_test(NAME gles2-resources-tests COMMAND gles2-resources-tests)
    hyprimate_configure_software_egl_test(2.0 gles2-resources-tests)

    add_executable(gles2-texture-atlas-tests src/gl/tests/Gles2TextureAtlasTests.cpp src/gl/Gles2TextureAtlas.cpp)
    target_include_directories(gles2-texture-atlas-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(gles2-texture-atlas-tests PRIVATE gles2-volume-atlas PkgConfig::TEST_EGL)
    add_test(NAME gles2-texture-atlas-tests COMMAND gles2-texture-atlas-tests)
    add_test(NAME gles2-texture-atlas-es2-tests COMMAND gles2-texture-atlas-tests --atlas-es2)
    hyprimate_configure_software_egl_test(2.0 gles2-texture-atlas-es2-tests)
    add_test(NAME gles2-texture-atlas-compare-tests COMMAND gles2-texture-atlas-tests --compare)
    hyprimate_configure_es30_test(gles2-texture-atlas-compare-tests)

    add_executable(gles2-shader-cache-tests
        src/shader/tests/Gles2ShaderCacheTests.cpp src/shader/Gles2ShaderCache.cpp)
    target_include_directories(gles2-shader-cache-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME gles2-shader-cache-tests COMMAND gles2-shader-cache-tests)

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
    target_link_options(live-profiler-probe PRIVATE "LINKER:--wrap=fopen" "LINKER:--wrap=clock_gettime")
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
    target_include_directories(config-inheritance-tests PRIVATE ${CONFIG_SNAPSHOT_DIR})
    add_test(NAME config-inheritance-tests COMMAND config-inheritance-tests)

    add_executable(edge-transition-tests tests/EdgeTransitionTests.cpp)
    target_link_libraries(edge-transition-tests PRIVATE liquid-oracle)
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

    add_executable(workspace-capture-activity-tests src/workspace/tests/WorkspaceCaptureActivityTests.cpp)
    target_link_libraries(workspace-capture-activity-tests PRIVATE hyprimate-core)
    target_include_directories(workspace-capture-activity-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME workspace-capture-activity-tests COMMAND workspace-capture-activity-tests)

    add_executable(workspace-inventory-tests src/workspace/tests/WorkspaceInventoryTests.cpp)
    target_link_libraries(workspace-inventory-tests PRIVATE hyprimate-core)
    target_include_directories(workspace-inventory-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME workspace-inventory-tests COMMAND workspace-inventory-tests)


    add_executable(window-tracker-tests tests/WindowTrackerTests.cpp)
    target_link_libraries(window-tracker-tests PRIVATE hyprimate-core)
    add_test(NAME window-tracker-tests COMMAND window-tracker-tests)

    add_executable(tracked-windows-tests tests/TrackedWindowsTests.cpp)
    target_link_libraries(tracked-windows-tests PRIVATE hyprimate-core)
    add_test(NAME tracked-windows-tests COMMAND tracked-windows-tests)

    add_executable(window-animation-core-tests tests/WindowAnimationCoreTests.cpp)
    target_link_libraries(window-animation-core-tests PRIVATE hyprimate-core)
    add_test(NAME window-animation-core-tests COMMAND window-animation-core-tests)

    add_executable(window-warp-lifetime-tests tests/WindowWarpLifetimeTests.cpp)
    target_link_libraries(window-warp-lifetime-tests PRIVATE hyprimate-core)
    add_test(NAME window-warp-lifetime-tests COMMAND window-warp-lifetime-tests)

    add_executable(window-close-draw-tests tests/WindowCloseDrawTests.cpp)
    target_link_libraries(window-close-draw-tests PRIVATE hyprimate-core)
    add_test(NAME window-close-draw-tests COMMAND window-close-draw-tests)

    add_executable(window-close-bind-tests tests/WindowCloseBindTests.cpp)
    target_link_libraries(window-close-bind-tests PRIVATE hyprimate-core)
    add_test(NAME window-close-bind-tests COMMAND window-close-bind-tests)

    add_executable(window-close-admission-tests tests/WindowCloseAdmissionTests.cpp)
    target_link_libraries(window-close-admission-tests PRIVATE hyprimate-core)
    add_test(NAME window-close-admission-tests COMMAND window-close-admission-tests)

    add_executable(window-mapped-admission-tests tests/WindowMappedAdmissionTests.cpp)
    target_link_libraries(window-mapped-admission-tests PRIVATE hyprimate-core)
    add_test(NAME window-mapped-admission-tests COMMAND window-mapped-admission-tests)

    add_executable(window-mapped-draw-admission-tests tests/WindowMappedDrawAdmissionTests.cpp)
    target_link_libraries(window-mapped-draw-admission-tests PRIVATE hyprimate-core)
    add_test(NAME window-mapped-draw-admission-tests COMMAND window-mapped-draw-admission-tests)

    add_executable(window-mapped-presentation-tests tests/WindowMappedPresentationTests.cpp)
    target_link_libraries(window-mapped-presentation-tests PRIVATE hyprimate-core)
    add_test(NAME window-mapped-presentation-tests COMMAND window-mapped-presentation-tests)

    add_executable(window-dying-frame-tests tests/WindowDyingFrameTests.cpp)
    target_link_libraries(window-dying-frame-tests PRIVATE hyprimate-core)
    add_test(NAME window-dying-frame-tests COMMAND window-dying-frame-tests)

    add_executable(presentation-tracker-tests tests/PresentationTrackerTests.cpp)
    target_include_directories(presentation-tracker-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME presentation-tracker-tests COMMAND presentation-tracker-tests)

    add_executable(window-animations-tests tests/WindowAnimationsTests.cpp)
    if(HYPRIMATE_DIAGNOSTICS)
        target_compile_definitions(window-animations-tests PRIVATE HYPRIMATE_DIAGNOSTICS=1)
    endif()
    target_link_libraries(window-animations-tests PRIVATE hyprimate-core)
    target_include_directories(window-animations-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests ${CONFIG_SNAPSHOT_DIR})
    add_test(NAME window-animations-tests COMMAND window-animations-tests)


    add_executable(sheet-mesh-tests tests/SheetMeshTests.cpp)
    target_link_libraries(sheet-mesh-tests PRIVATE sheet-oracle liquid-oracle)
    target_include_directories(sheet-mesh-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME sheet-mesh-tests COMMAND sheet-mesh-tests)

    add_executable(got-redirect-tests tests/GotRedirectTests.cpp tests/GotRedirect.cpp)
    target_include_directories(got-redirect-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_definitions(got-redirect-tests PRIVATE HYPRIMATE_GOT_REDIRECT_TESTING=1)
    target_compile_options(got-redirect-tests PRIVATE -fplt)
    target_link_options(got-redirect-tests PRIVATE -Wl,-z,now,-z,relro)
    target_link_libraries(got-redirect-tests PRIVATE ${CMAKE_DL_LIBS})
    add_test(NAME got-redirect-tests COMMAND got-redirect-tests)

    # -fsemantic-interposition: clang at -O2 otherwise inlines
    # hyprimate_import_value/hyprimate_import_bias into hyprimate_import_consumer
    # and constant-folds it (mov $10), leaving no PLT/JUMP_SLOT entries for
    # writable_plugin_imports to find; GCC calls through the PLT by default.
    add_library(plugin-import-fixture SHARED tests/PluginImportFixture.cpp)
    target_compile_options(plugin-import-fixture PRIVATE -fsemantic-interposition)
    target_link_options(plugin-import-fixture PRIVATE -Wl,-z,lazy,-z,relro)
    add_library(plugin-import-protected-fixture SHARED tests/PluginImportFixture.cpp)
    target_compile_options(plugin-import-protected-fixture PRIVATE -fsemantic-interposition)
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
# Zones live in the plugin and in the runtime libraries it links.
foreach(tracy_target IN ITEMS hyprimate shader-gles shader-wasm)
    if(TARGET ${tracy_target})
        hyprimate_enable_tracy(${tracy_target})
    endif()
endforeach()
# Proves a plugin built without Tracy carries none of it. Builds where Tracy is
# active link it on purpose, so the audit is not registered there.
if(BUILD_TESTING AND TARGET hyprimate AND NOT HYPRIMATE_TRACY_AVAILABLE)
    add_test(NAME tracy-plugin-symbol-audit
        COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/tracy_symbol_audit.py"
            "$<TARGET_FILE:hyprimate>"
            "${CMAKE_NM}")
endif()

add_custom_target(generate-all)
if(TARGET generate-swarm-sprites)
    add_dependencies(generate-all generate-swarm-sprites)
endif()
if(BUILD_TESTING)
    foreach(generator generate-bubble-shaders generate-swarm-shaders
            generate-construction-atlas generate-smoke-shaders generate-planet-shaders)
        if(TARGET ${generator})
            add_dependencies(generate-all ${generator})
        endif()
    endforeach()
endif()
