cmake_minimum_required(VERSION 3.25)
# CMake 3.25 first supports CXX_STANDARD 26, but compiler support is also required.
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

option(BUILD_TESTING "Build Hyprimate's development tests" OFF)
option(HYPRIMATE_BUILD_BENCH "Build native models for development benchmarks" OFF)
option(HYPRIMATE_TRACY "Enable Tracy profiling in development builds" OFF)
option(HYPRIMATE_DIAGNOSTICS "Enable experimental GPU instrumentation" OFF)
option(HYPRIMATE_CAPTURE_HOLD_CLIENT "Enable the private nested capture witness target" OFF)
option(HYPRIMATE_CONTINUATION_WITNESS "Enable private continuation presentation evidence" OFF)
option(HYPRIMATE_UNITY_PLUGIN "Compile the plugin in unity batches for faster clean builds" OFF)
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
    # Match the WASI guest build (effects/SheetPackages.cmake) so native oracle geometry is bit-identical to the guest.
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
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/GlTests.cmake)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/GeneralTests.cmake)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/WorkspaceTests.cmake)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/WindowTests.cmake)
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
    foreach(generator generate-bubble-parameter-indices generate-bubble-shaders generate-swarm-shaders
            generate-construction-atlas generate-smoke-shaders generate-planet-shaders generate-capture-protocols)
        if(TARGET ${generator})
            add_dependencies(generate-all ${generator})
        endif()
    endforeach()
endif()

# Apply project warnings target-scoped, rather than directory-wide, so they
# deliberately avoid affecting fetched third-party subdirectories.
get_property(_hyprimate_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_hyprimate_target IN LISTS _hyprimate_targets)
    # These targets compile third-party sources.
    if(_hyprimate_target STREQUAL "hyprimate-tracy"
            OR _hyprimate_target STREQUAL "hyprimate-musl-math")
        continue()
    endif()
    get_target_property(_hyprimate_target_type ${_hyprimate_target} TYPE)
    if(_hyprimate_target_type STREQUAL "EXECUTABLE"
            OR _hyprimate_target_type STREQUAL "STATIC_LIBRARY"
            OR _hyprimate_target_type STREQUAL "SHARED_LIBRARY"
            OR _hyprimate_target_type STREQUAL "MODULE_LIBRARY"
            OR _hyprimate_target_type STREQUAL "OBJECT_LIBRARY")
        target_compile_options(${_hyprimate_target} PRIVATE
            $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-Wall>
            $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-Wextra>
            $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-Wpedantic>
            $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-Wunused-function>
            $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-Wunused-variable>
            $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang>:-Wunused-private-field>
        )
    endif()
endforeach()
unset(_hyprimate_targets)
unset(_hyprimate_target)
unset(_hyprimate_target_type)
