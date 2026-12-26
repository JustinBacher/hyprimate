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
    ${CONFIG_SNAPSHOT_DIR}/hyprland_config_generated.cpp
    src/compositors/hyprland/main.cpp
    src/compositors/hyprland/PluginRuntime.cpp
    src/perf/GpuTimer.cpp
    src/compositors/hyprland/perf/RuntimeProfiler.cpp
    src/compositors/hyprland/window/AnimationTransformer.cpp
    src/compositors/hyprland/window/AnimationCloseRenderer.cpp
    src/compositors/hyprland/window/HyprWindowIdentity.cpp
    src/compositors/hyprland/window/HyprWindowAnimations.cpp
    src/compositors/hyprland/window/AnimationCloseHooks.cpp
    src/compositors/hyprland/window/CloseRenderGuard.cpp
    src/compositors/hyprland/window/HyprContinuationOutput.cpp
    src/compositors/hyprland/window/ContinuationObservationRegistry.cpp
    src/compositors/hyprland/window/ContinuationLayerPool.cpp
    src/compositors/hyprland/window/HyprStockContinuationOutput.cpp
    src/compositors/hyprland/window/HyprContinuationPresentation.cpp
    src/compositors/hyprland/window/AnimationCloseAssociation.cpp
    src/compositors/hyprland/window/HyprWindowPort.cpp
    src/compositors/hyprland/window/HyprWindowVisuals.cpp
    src/compositors/hyprland/window/HyprAnimationCanvas.cpp
    src/compositors/hyprland/window/WindowAnimationPass.cpp
    src/compositors/hyprland/window/WindowEffectHandoff.cpp
    src/compositors/hyprland/window/StyleContract.cpp
    src/compositors/hyprland/window/NativeFadeoutPass.cpp
    src/compositors/hyprland/gl/CompositorContext.cpp
    src/compositors/hyprland/gl/NativeFramebuffer.cpp
    src/compositors/hyprland/gl/NativeResource.cpp
    src/compositors/hyprland/window/shared/PackageWindowStyle.cpp
    src/compositors/hyprland/window/shared/StockLowerScene.cpp
    src/compositors/hyprland/window/shader/ShaderLiveStyle.cpp
    src/compositors/hyprland/shader/WindowRenderer.cpp
    src/compositors/hyprland/shader/HyprShaderProgram.cpp
    src/compositors/hyprland/shader/HyprShaderTarget.cpp
    src/compositors/hyprland/shader/SceneShader.cpp
    src/compositors/hyprland/shader/HyprEnvironmentInteractions.cpp
    src/compositors/hyprland/shader/HyprWallpaperSource.cpp
    src/compositors/hyprland/shader/ShaderWallpaper.cpp
    src/compositors/hyprland/workspace/WorkspaceCapture.cpp
    src/compositors/hyprland/workspace/WorkspaceCaptureBank.cpp
    src/compositors/hyprland/workspace/WorkspaceCaptureViews.cpp
    src/compositors/hyprland/workspace/WorkspaceAnimation.cpp
    src/compositors/hyprland/workspace/WorkspaceHookBridge.cpp
    src/compositors/hyprland/workspace/WorkspaceHookTrampolines.cpp
    src/compositors/hyprland/workspace/WorkspaceInputMethodWatcher.cpp
    src/compositors/hyprland/workspace/WorkspaceCaptureBuffers.cpp
    src/compositors/hyprland/workspace/WorkspacePreviews.cpp
    src/compositors/hyprland/workspace/WorkspacePreviewService.cpp
    src/compositors/hyprland/workspace/WorkspacePresentationPass.cpp
    src/compositors/hyprland/workspace/WorkspaceRenderOutputState.cpp
    src/compositors/hyprland/workspace/WorkspaceSafetyOracle.cpp
    src/compositors/hyprland/workspace/WorkspaceStyleDispatch.cpp
    src/compositors/hyprland/workspace/WorkspaceSpring.cpp
    src/compositors/hyprland/workspace/WorkspaceNamedCurves.cpp
    src/compositors/hyprland/EffectConfigLua.cpp
)
# Off for development, where one edit would recompile its whole batch.
if(HYPRIMATE_UNITY_PLUGIN)
    set_target_properties(hyprimate PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 4)
endif()
if(BUILD_TESTING AND HYPRIMATE_CONTINUATION_WITNESS)
    target_sources(hyprimate PRIVATE src/compositors/hyprland/diagnostics/ContinuationWitness.cpp)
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
    target_compile_definitions(hyprimate PRIVATE HYPRIMATE_DIAGNOSTICS=1 HYPRIMATE_CONTINUATION_COST_DIAGNOSTICS=1)
endif()
if(HYPRIMATE_WORKER_RECEIPT_MARKER)
    target_compile_definitions(hyprimate PRIVATE HYPRIMATE_WORKER_RECEIPT_MARKER=1)
endif()
set_target_properties(hyprimate PROPERTIES
    PREFIX ""
    INTERPROCEDURAL_OPTIMIZATION FALSE
    INSTALL_RPATH "$ORIGIN/wasmtime"
    INSTALL_RPATH_USE_LINK_PATH FALSE)
install(TARGETS hyprimate LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
if(HYPRIMATE_INSTALL_GLES2_COMPAT)
    install(TARGETS hyprimate-gles2-compat LIBRARY
        DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT gles2-compat)
    install(FILES "${HYPRIMATE_GLSLANG_SOURCE_DIR}/LICENSE.txt"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/hyprimate"
        COMPONENT gles2-compat RENAME glslang-LICENSE)
    install(FILES "${HYPRIMATE_SPIRV_CROSS_SOURCE_DIR}/LICENSE"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/hyprimate"
        COMPONENT gles2-compat RENAME spirv-cross-LICENSE)
    install(FILES "${picosha2_SOURCE_DIR}/LICENSE"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/hyprimate"
        COMPONENT gles2-compat RENAME picosha2-LICENSE)
endif()
# The plugin reads the copy of the sprites distributed with the shader package.
install(FILES ${swarm_sprite_files} DESTINATION "${CMAKE_INSTALL_DATADIR}/hyprimate/sprites")
install(FILES LICENSE NOTICE THIRD_PARTY_NOTICES.md CREDITS.md
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/hyprimate")
add_custom_target(hyprimate-distribution DEPENDS hyprimate hyprimate-packages)
if(HYPRIMATE_INSTALL_GLES2_COMPAT)
    add_dependencies(hyprimate-distribution hyprimate-gles2-compat)
endif()
target_include_directories(hyprimate PRIVATE ${CONFIG_SNAPSHOT_DIR})
target_link_libraries(hyprimate PRIVATE
    hyprimate-plugin-options
    PkgConfig::HYPRLAND
    PkgConfig::HYPRLAND_LUA
    PkgConfig::EGL
    PkgConfig::GLES
    hyprimate-core
    shader-gles
    planet-package
    planet-scene
)
# Keep only used host dependencies and prevent internal static libraries from interposing.
target_link_options(hyprimate PRIVATE LINKER:--as-needed -Wl,--exclude-libs,ALL)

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
        target_include_directories(capture-hold-client SYSTEM PRIVATE ${CAPTURE_PROTOCOL_DIR})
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
        target_include_directories(swarm-session-lock-client SYSTEM PRIVATE ${CAPTURE_PROTOCOL_DIR})
        target_link_libraries(swarm-session-lock-client PRIVATE PkgConfig::CAPTURE_WAYLAND)
        add_custom_target(generate-capture-protocols DEPENDS
            ${CAPTURE_PROTOCOL_SOURCES} ${SESSION_LOCK_HEADER} ${SESSION_LOCK_CODE})
        add_dependencies(capture-hold-client generate-capture-protocols)
        add_dependencies(swarm-session-lock-client generate-capture-protocols)
    endif()

    pkg_check_modules(BUBBLE_TEST_PIXMAN REQUIRED IMPORTED_TARGET pixman-1)
    add_executable(bubble-vestige-tests
        src/compositors/hyprland/window/bubble/tests/BubbleVestigeTests.cpp
        src/compositors/hyprland/window/bubble/tests/BubbleLiveStyle.cpp
        src/compositors/hyprland/window/bubble/tests/BubbleVestige.cpp)
    target_include_directories(bubble-vestige-tests PRIVATE ${CONFIG_SNAPSHOT_DIR} ${CONFIG_GENERATED_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(bubble-vestige-tests PRIVATE -ffunction-sections -fdata-sections)
    target_link_options(bubble-vestige-tests PRIVATE -Wl,--gc-sections)
    target_link_libraries(bubble-vestige-tests PRIVATE bubble-oracle PkgConfig::HYPRLAND PkgConfig::BUBBLE_TEST_PIXMAN)
    add_test(NAME bubble-vestige-tests COMMAND bubble-vestige-tests)

    # Private compositor pass using the retired native renderer and package runtime.
    add_library(swarm-native-pass-probe SHARED EXCLUDE_FROM_ALL
        src/compositors/hyprland/window/swarm/tests/SwarmNativePassProbe.cpp
        src/compositors/hyprland/window/swarm/tests/NativeSwarmStyle.cpp
        src/compositors/hyprland/window/swarm/tests/SwarmRenderer.cpp
        src/compositors/hyprland/window/swarm/tests/SwarmSurface.cpp
        src/window/swarm/tests/SwarmAcceptanceFixture.cpp
        src/compositors/hyprland/window/swarm/tests/SwarmHostSelectionProbe.cpp)
    set_target_properties(swarm-native-pass-probe PROPERTIES PREFIX "")
    add_dependencies(swarm-native-pass-probe generate-swarm-shaders)
    target_include_directories(swarm-native-pass-probe PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src ${CONFIG_SNAPSHOT_DIR} ${CONFIG_GENERATED_DIR})
    target_link_libraries(swarm-native-pass-probe PRIVATE
        hyprimate-plugin-options hyprimate swarm-oracle shader-gles swarm-sprite-assets
        PkgConfig::HYPRLAND PkgConfig::HYPRLAND_LUA PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
    target_compile_definitions(swarm-native-pass-probe PRIVATE
        HYPRIMATE_SPRITE_DIR="${swarm_probe_sprite_dir}")
    target_link_options(swarm-native-pass-probe PRIVATE -Wl,--exclude-libs,ALL)

    pkg_check_modules(PLANET_HYPRUTILS REQUIRED IMPORTED_TARGET hyprutils)
    add_executable(continuation-paint-tests src/compositors/hyprland/window/tests/ContinuationPaintTests.cpp)
    target_include_directories(continuation-paint-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(continuation-paint-tests PRIVATE hyprimate-core PkgConfig::PLANET_HYPRUTILS)
    add_test(NAME continuation-paint-tests COMMAND continuation-paint-tests)

    add_executable(planet-spring-tests src/compositors/hyprland/workspace/planet_hop/tests/PlanetSpringTests.cpp
        src/compositors/hyprland/workspace/WorkspaceSpring.cpp)
    target_include_directories(planet-spring-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(planet-spring-tests PRIVATE hyprimate-core planet-scene PkgConfig::PLANET_HYPRUTILS)
    add_test(NAME planet-spring-tests COMMAND planet-spring-tests)

    add_executable(planet-curves-tests
        src/compositors/hyprland/workspace/planet_hop/tests/PlanetCurvesTests.cpp
        src/compositors/hyprland/workspace/WorkspaceNamedCurves.cpp
        src/compositors/hyprland/workspace/WorkspaceSpring.cpp)
    target_include_directories(planet-curves-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(planet-curves-tests PRIVATE -ffunction-sections -fdata-sections)
    target_link_options(planet-curves-tests PRIVATE "LINKER:--gc-sections"
        "LINKER:--wrap=_ZN9Hyprutils9Animation17CAnimationManager12bezierExistsERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE")
    target_link_libraries(planet-curves-tests PRIVATE
        hyprimate-core PkgConfig::HYPRLAND PkgConfig::HYPRLAND_LUA PkgConfig::PLANET_HYPRUTILS)
    add_test(NAME planet-curves-tests COMMAND planet-curves-tests)

    add_executable(effect-config-lua-tests
        src/compositors/hyprland/tests/EffectConfigLuaTests.cpp
        src/compositors/hyprland/EffectConfigLua.cpp)
    target_link_libraries(effect-config-lua-tests PRIVATE
        shader-package PkgConfig::HYPRLAND_LUA nlohmann_json::nlohmann_json)
    add_test(NAME effect-config-lua-tests COMMAND effect-config-lua-tests)

    add_test(NAME plugin-symbol-tests COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -p test_plugin_symbols.py)
    add_library(window-mesh-abi-tests OBJECT src/compositors/hyprland/window/tests/WindowMeshAbiTests.cpp)
    target_include_directories(window-mesh-abi-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(window-mesh-abi-tests PRIVATE PkgConfig::HYPRLAND)

    add_library(workspace-style-coverage-tests OBJECT src/compositors/hyprland/workspace/tests/WorkspaceStyleCoverageTests.cpp)
    target_include_directories(workspace-style-coverage-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CONFIG_SNAPSHOT_DIR})
    target_link_libraries(workspace-style-coverage-tests PRIVATE PkgConfig::HYPRLAND shader-gles)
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
