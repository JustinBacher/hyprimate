find_package(PkgConfig REQUIRED)

include(CheckCXXSourceCompiles)
include(CMakePushCheckState)
function(hyprimate_check_snapshot_paint)
    cmake_push_check_state(RESET)
    set(CMAKE_REQUIRED_LIBRARIES PkgConfig::HYPRLAND)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    check_cxx_source_compiles([=[
        #include <concepts>
        #include <hyprland/src/desktop/state/WindowFadeout.hpp>
        #include <hyprland/src/render/Context.hpp>
        using SnapshotCreate = SP<Desktop::CWindowFadeout> (*)(
            PHLWINDOW, SP<Render::IFramebuffer>, float, const Desktop::SWindowSnapshotGeometry&,
            SP<Render::IFramebuffer>);
        static_assert(requires(Desktop::SWindowSnapshotGeometry& geometry, const Desktop::CWindowFadeout& fadeout,
                Render::CRenderContext& context) {
            { geometry.anchor } -> std::same_as<CBox&>;
            { geometry.paint } -> std::same_as<CBox&>;
            { fadeout.paintBox() } -> std::same_as<CBox>;
            static_cast<SnapshotCreate>(&Desktop::CWindowFadeout::create);
            { context.m_snapshotGeometry } -> std::same_as<Desktop::SWindowSnapshotGeometry*&>;
        });
    ]=] HYPRIMATE_HAS_SNAPSHOT_PAINT)
    cmake_pop_check_state()
endfunction()
function(hyprimate_check_continuation_fence)
    cmake_push_check_state(RESET)
    set(CMAKE_REQUIRED_LIBRARIES PkgConfig::HYPRLAND)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    check_cxx_source_compiles([=[
        #include <cstddef>
        #include <cstdint>
        #include <hyprland/src/render/ContinuationFence.hpp>
        static_assert(HYPRLAND_CONTINUATION_FENCE_ABI >= 2 && HYPRLAND_CONTINUATION_FENCE_ABI <= 3);
        using Query = const Render::Continuation::SAPI* (*)(uint32_t, size_t) noexcept;
        static_assert(static_cast<Query>(&hyprland_continuation_fence) != nullptr);
    ]=] HYPRIMATE_HAS_CONTINUATION_FENCE_V2_V3)
    check_cxx_source_compiles([=[
        #include <hyprland/src/render/ContinuationFence.hpp>
        static_assert(HYPRLAND_CONTINUATION_FENCE_ABI == 3);
        static_assert(requires(Render::Continuation::SAPI api) {
            api.validateScene;
            Render::Continuation::eEvent::PRE_OWNER;
        });
    ]=] HYPRIMATE_HAS_SCENE_CAPTURE_FENCE)
    cmake_pop_check_state()
endfunction()
hyprimate_check_continuation_fence()
hyprimate_check_snapshot_paint()

add_library(hyprimate SHARED
    src/main.cpp
    src/plugin/PluginRuntime.cpp
    src/perf/GpuTimer.cpp
    src/perf/RuntimeProfiler.cpp
    src/window/hyprland/AnimationTransformer.cpp
    src/window/hyprland/AnimationCloseRenderer.cpp
    src/window/hyprland/HyprWindowIdentity.cpp
    src/window/hyprland/AnimationCloseHooks.cpp
    src/window/hyprland/CloseRenderGuard.cpp
    src/window/hyprland/HyprContinuationOutput.cpp
    src/window/hyprland/HyprStockContinuationOutput.cpp
    src/window/hyprland/HyprContinuationPresentation.cpp
    src/window/hyprland/AnimationCloseAssociation.cpp
    src/window/hyprland/HyprWindowPort.cpp
    src/window/hyprland/HyprWindowVisuals.cpp
    src/window/hyprland/HyprAnimationCanvas.cpp
    src/window/hyprland/HyprglassCompat.cpp
    src/window/hyprland/WindowAnimationPass.cpp
    src/window/hyprland/StyleContract.cpp
    src/window/hyprland/NativeFadeoutPass.cpp
    src/gl/CompositorContext.cpp
    src/gl/GlProgram.cpp
    src/gl/NativeFramebuffer.cpp
    src/gl/IndexedMesh.cpp
    src/gl/GotRedirect.cpp
    src/gl/NativeResource.cpp
    src/window/shared/SheetRenderer.cpp
    src/window/shared/SolidFill.cpp
    src/workspace/WorkspaceCapture.cpp
    src/workspace/WorkspaceCaptureViews.cpp
    src/workspace/WorkspaceAnimation.cpp
    src/workspace/WorkspaceCaptureBuffers.cpp
    src/workspace/WorkspacePreviews.cpp
    src/workspace/WorkspaceStyleDispatch.cpp
    src/workspace/WorkspaceSpring.cpp
)
if(BUILD_TESTING AND HYPRIMATE_CONTINUATION_WITNESS)
    target_compile_definitions(hyprimate PRIVATE HYPRIMATE_CONTINUATION_WITNESS=1)
endif()
if(HYPRIMATE_HAS_SNAPSHOT_PAINT)
    target_compile_definitions(hyprimate PRIVATE HYPRIMATE_HAS_SNAPSHOT_PAINT=1)
endif()
if(HYPRIMATE_HAS_CONTINUATION_FENCE_V2_V3)
    target_compile_definitions(hyprimate PRIVATE HYPRIMATE_HAS_CONTINUATION_FENCE=1)
endif()
if(HYPRIMATE_HAS_SCENE_CAPTURE_FENCE)
    target_compile_definitions(hyprimate PRIVATE HYPRIMATE_HAS_SCENE_CAPTURE_FENCE=1)
endif()
if(HYPRIMATE_DIAGNOSTICS)
    target_sources(hyprimate PRIVATE src/perf/GpuStopwatch.cpp)
    target_compile_definitions(hyprimate PRIVATE HYPRIMATE_DIAGNOSTICS=1)
endif()
set_target_properties(hyprimate PROPERTIES PREFIX "" INTERPROCEDURAL_OPTIMIZATION FALSE)
add_dependencies(hyprimate generate-config)
target_include_directories(hyprimate PRIVATE ${CONFIG_GENERATED_DIR})
target_link_libraries(hyprimate PRIVATE PkgConfig::HYPRLAND PkgConfig::HYPRLAND_LUA PkgConfig::EGL PkgConfig::GLES hyprimate-core ${CMAKE_DL_LIBS})
# Internal static libraries must not interpose on symbols in the compositor process.
target_link_options(hyprimate PRIVATE -Wl,--exclude-libs,ALL)
# GNU-unique inline statics otherwise make dlclose retain stale plugin code.
target_compile_options(hyprimate PRIVATE -frtti $<$<CXX_COMPILER_ID:GNU>:-fno-gnu-unique>)

# Shared plugins may import host APIs, but every strong import must have a provider.
set(PLUGIN_SYMBOL_CHECKER ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_plugin_symbols.cmake)
set_property(TARGET hyprimate APPEND PROPERTY LINK_DEPENDS
    ${PLUGIN_SYMBOL_CHECKER} ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_plugin_symbols.sh
    ${HYPRLAND_EXECUTABLE})
add_custom_command(TARGET hyprimate POST_BUILD
    COMMAND ${CMAKE_COMMAND}
            "-DPLUGIN=$<TARGET_FILE:hyprimate>" "-DHOST=${HYPRLAND_EXECUTABLE}" "-DNM=${CMAKE_NM}"
            -P ${PLUGIN_SYMBOL_CHECKER}
    COMMENT "Checking plugin imports against Hyprland and shared dependencies"
    VERBATIM
)

if(BUILD_TESTING)
    # Surfaceless EGL for the GL material tests any Style may add.
    pkg_check_modules(TEST_EGL REQUIRED IMPORTED_TARGET egl glesv2)
endif()
set(HYPRIMATE_STYLES liquid paper cloth swarm bubble smoke burn construction shader)
foreach(style IN LISTS HYPRIMATE_STYLES)
    include(src/window/${style}/Style.cmake)
endforeach()
set(HYPRIMATE_WORKSPACE_STYLES rotation planet_hop cube lava)
foreach(style IN LISTS HYPRIMATE_WORKSPACE_STYLES)
    include(src/workspace/${style}/Style.cmake)
endforeach()

if(BUILD_TESTING)
    # Private nested-compositor witness; only built when explicitly requested.
    if(HYPRIMATE_CAPTURE_HOLD_CLIENT)
        enable_language(C)
        pkg_check_modules(CAPTURE_WAYLAND REQUIRED IMPORTED_TARGET wayland-client)
        pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
        find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
        set(CAPTURE_PROTOCOL_DIR ${CMAKE_CURRENT_BINARY_DIR}/capture-protocols)
        file(MAKE_DIRECTORY ${CAPTURE_PROTOCOL_DIR})
        set(CAPTURE_PROTOCOL_SOURCES)
        foreach(protocol ext-foreign-toplevel-list ext-image-capture-source ext-image-copy-capture)
            set(xml ${WAYLAND_PROTOCOLS_DIR}/staging/${protocol}/${protocol}-v1.xml)
            set(header ${CAPTURE_PROTOCOL_DIR}/${protocol}-v1-client-protocol.h)
            set(code ${CAPTURE_PROTOCOL_DIR}/${protocol}-v1-protocol.c)
            add_custom_command(OUTPUT ${header} ${code}
                COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${header}
                COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${code}
                DEPENDS ${xml} VERBATIM)
            list(APPEND CAPTURE_PROTOCOL_SOURCES ${header} ${code})
        endforeach()
        add_executable(capture-hold-client EXCLUDE_FROM_ALL
            tests/nested/ParkedCaptureClient.cpp ${CAPTURE_PROTOCOL_SOURCES})
        target_include_directories(capture-hold-client PRIVATE ${CAPTURE_PROTOCOL_DIR})
        target_link_libraries(capture-hold-client PRIVATE PkgConfig::CAPTURE_WAYLAND nlohmann_json::nlohmann_json)
        set(SESSION_LOCK_XML ${WAYLAND_PROTOCOLS_DIR}/staging/ext-session-lock/ext-session-lock-v1.xml)
        set(SESSION_LOCK_HEADER ${CAPTURE_PROTOCOL_DIR}/ext-session-lock-v1-client-protocol.h)
        set(SESSION_LOCK_CODE ${CAPTURE_PROTOCOL_DIR}/ext-session-lock-v1-protocol.c)
        add_custom_command(OUTPUT ${SESSION_LOCK_HEADER} ${SESSION_LOCK_CODE}
            COMMAND ${WAYLAND_SCANNER} client-header ${SESSION_LOCK_XML} ${SESSION_LOCK_HEADER}
            COMMAND ${WAYLAND_SCANNER} private-code ${SESSION_LOCK_XML} ${SESSION_LOCK_CODE}
            DEPENDS ${SESSION_LOCK_XML} VERBATIM)
        add_executable(swarm-session-lock-client EXCLUDE_FROM_ALL
            tests/nested/SessionLockClient.c ${SESSION_LOCK_HEADER} ${SESSION_LOCK_CODE})
        target_include_directories(swarm-session-lock-client PRIVATE ${CAPTURE_PROTOCOL_DIR})
        target_link_libraries(swarm-session-lock-client PRIVATE PkgConfig::CAPTURE_WAYLAND)
    endif()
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
    # On mixed-vendor hosts the default EGL implementation may ignore Mesa's version override.
    find_file(MESA_EGL_VENDOR_JSON 50_mesa.json PATH_SUFFIXES glvnd/egl_vendor.d PATHS /usr/local/share /usr/share)
    if(MESA_EGL_VENDOR_JSON)
        set_property(TEST raw-gl-state-es30-tests raw-gl-state-indexed-extension-tests APPEND PROPERTY
            ENVIRONMENT "__EGL_VENDOR_LIBRARY_FILENAMES=${MESA_EGL_VENDOR_JSON}" "LIBGL_ALWAYS_SOFTWARE=true")
        set_property(TEST construction-material-es30-tests APPEND PROPERTY ENVIRONMENT "__EGL_VENDOR_LIBRARY_FILENAMES=${MESA_EGL_VENDOR_JSON}" "LIBGL_ALWAYS_SOFTWARE=true")
    endif()
    # Inject one failed storage request into the test executable, not the plugin or its
    # driver. All other calls use the real surfaceless context and production material.
    add_library(gl-allocation-fault STATIC tests/GlAllocationFault.cpp)
    target_link_libraries(gl-allocation-fault PRIVATE PkgConfig::TEST_EGL)
    foreach(call glTexStorage2D glTexStorage3D glRenderbufferStorage glBufferData)
        target_link_options(gl-allocation-fault INTERFACE "LINKER:--wrap=${call}")
    endforeach()
    foreach(target construction-material-tests paper-material-tests smoke-material-tests bubble-material-tests planet-renderer-tests)
        target_link_libraries(${target} PRIVATE gl-allocation-fault)
    endforeach()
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
    if(MESA_EGL_VENDOR_JSON)
        set_property(TEST close-source-crop-tests APPEND PROPERTY
            ENVIRONMENT "__EGL_VENDOR_LIBRARY_FILENAMES=${MESA_EGL_VENDOR_JSON}" "LIBGL_ALWAYS_SOFTWARE=true")
    endif()
    add_test(NAME plugin-symbol-tests COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -p test_plugin_symbols.py)
    add_library(window-mesh-abi-tests OBJECT tests/WindowMeshAbiTests.cpp)
    target_include_directories(window-mesh-abi-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(window-mesh-abi-tests PRIVATE PkgConfig::HYPRLAND)

    add_library(workspace-style-coverage-tests OBJECT src/workspace/tests/WorkspaceStyleCoverageTests.cpp)
    add_dependencies(workspace-style-coverage-tests generate-config)
    target_include_directories(workspace-style-coverage-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CONFIG_GENERATED_DIR})
    target_link_libraries(workspace-style-coverage-tests PRIVATE PkgConfig::HYPRLAND)
    add_library(workspace-swipe-probe SHARED tests/nested/WorkspaceSwipeProbe.cpp)
    set_target_properties(workspace-swipe-probe PROPERTIES PREFIX "")
    target_link_libraries(workspace-swipe-probe PRIVATE PkgConfig::HYPRLAND PkgConfig::HYPRLAND_LUA)
    add_library(workspace-revocation-probe SHARED tests/nested/WorkspaceRevocationProbe.cpp)
    set_target_properties(workspace-revocation-probe PROPERTIES PREFIX "")
    target_link_libraries(workspace-revocation-probe PRIVATE PkgConfig::HYPRLAND
        PkgConfig::HYPRLAND_LUA PkgConfig::TEST_EGL)
    add_library(post-windows-target-probe SHARED EXCLUDE_FROM_ALL tests/nested/PostWindowsTargetProbe.cpp)
    set_target_properties(post-windows-target-probe PROPERTIES PREFIX "")
    target_include_directories(post-windows-target-probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(post-windows-target-probe PRIVATE PkgConfig::HYPRLAND
        PkgConfig::HYPRLAND_LUA PkgConfig::TEST_EGL)
endif()
