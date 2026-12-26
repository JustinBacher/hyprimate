if(BUILD_TESTING)
    set(SWARM_SHADER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/window/swarm/shaders)
    set(SWARM_SHADER_EMBEDDER ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_shaders.cmake)
    add_custom_command(
        OUTPUT ${CONFIG_GENERATED_DIR}/swarm_shaders_generated.hpp
        COMMAND ${CMAKE_COMMAND}
                -DSTYLE=swarm
                -DSOURCE_DIR=${SWARM_SHADER_DIR}
                -DOUTPUT=${CONFIG_GENERATED_DIR}/swarm_shaders_generated.hpp
                -P ${SWARM_SHADER_EMBEDDER}
        DEPENDS ${SWARM_SHADER_DIR}/surface.vert ${SWARM_SHADER_DIR}/surface.frag
                ${SWARM_SHADER_DIR}/field.vert ${SWARM_SHADER_DIR}/field.frag
                ${SWARM_SHADER_EMBEDDER}
        VERBATIM
    )
    add_custom_target(generate-swarm-shaders DEPENDS ${CONFIG_GENERATED_DIR}/swarm_shaders_generated.hpp)
endif()

# HYPRIMATE_SPRITE_DIR is a runtime-only override. Empty (or the old cached
# default directory) means use the sprite assets bundled with the shaders.
set(HYPRIMATE_SPRITE_DIR "" CACHE PATH "Runtime sprite directory override")
set(swarm_runtime_sprite_dir "${HYPRIMATE_SPRITE_DIR}")
if(swarm_runtime_sprite_dir STREQUAL "" OR swarm_runtime_sprite_dir STREQUAL swarm_sprite_source_dir)
    set(swarm_runtime_sprite_dir "${HYPRIMATE_BUNDLED_SHADER_DIR}/swarm")
endif()
# The development probe keeps using checkout assets when no override is given.
set(swarm_probe_sprite_dir "${HYPRIMATE_SPRITE_DIR}")
if(swarm_probe_sprite_dir STREQUAL "")
    set(swarm_probe_sprite_dir "${swarm_sprite_source_dir}")
endif()
add_library(swarm-sprite-assets STATIC
    src/window/swarm/SwarmSpriteLoader.cpp
    src/window/swarm/SwarmAtlas.cpp
    src/window/swarm/SwarmSprite.cpp)
target_include_directories(swarm-sprite-assets PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
# SwarmGeometry.hpp includes hm_math.h; consumers (swarm-atlas, the shader package library)
# only link this target.
target_include_directories(swarm-sprite-assets PUBLIC "${HYPRIMATE_MUSL_MATH_INCLUDE_DIR}")
target_link_libraries(swarm-sprite-assets PRIVATE PNG::PNG hyprimate-plugin-options)
target_sources(shader-package PRIVATE src/window/swarm/SwarmPackageAssets.cpp)
target_link_libraries(shader-package PRIVATE swarm-sprite-assets)
target_compile_definitions(shader-package PRIVATE HYPRIMATE_SPRITE_DIR="${swarm_runtime_sprite_dir}")

if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)
    # swarm-oracle intentionally relies on the header default math mode (5),
    # so the native swarm-tests exercise the same axis-cull/batch path the
    # production guest runs. The parity probes below still override the mode
    # per guest (0/4/2/5) to preserve the alternate-mode benchmarks.
    # The shared sources call the vendored musl subset (hm_*) directly here and
    # in the guests, so native and WASM agree bit for bit without binding any
    # bare libm symbol.
    add_library(swarm-oracle STATIC
        src/window/swarm/Swarm.cpp
        src/window/swarm/SwarmStep.cpp
        src/window/swarm/SwarmSpriteProjection.cpp)
    # PUBLIC: header inlines instantiated by consumers (SwarmGeometry.hpp fill) reference
    # hm_* symbols and need the hm_math.h include directory.
    target_link_libraries(swarm-oracle PUBLIC hyprimate-core hyprimate-musl-math)
    target_compile_options(swarm-oracle PRIVATE -ffp-contract=off)
endif()

if(BUILD_TESTING)
    add_executable(swarm-tests src/window/swarm/tests/SwarmTests.cpp)
    target_link_libraries(swarm-tests PRIVATE swarm-oracle swarm-sprite-assets)
    target_include_directories(swarm-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME swarm-tests COMMAND swarm-tests)

    add_executable(swarm-acceptance-stats-tests src/window/swarm/tests/SwarmAcceptanceStatsTests.cpp)
    add_test(NAME swarm-acceptance-stats-tests COMMAND swarm-acceptance-stats-tests)
    add_executable(swarm-offscreen-device-tests src/window/swarm/tests/SwarmOffscreenDeviceTests.cpp)
    target_include_directories(swarm-offscreen-device-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME swarm-offscreen-device-tests COMMAND swarm-offscreen-device-tests)

    add_executable(swarm-sprite-assets-tests src/window/swarm/tests/SwarmSpriteAssetsTests.cpp)
    target_link_libraries(swarm-sprite-assets-tests PRIVATE swarm-sprite-assets)
    target_include_directories(swarm-sprite-assets-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_definitions(swarm-sprite-assets-tests PRIVATE SWARM_TEST_SPRITE_DIR="${swarm_sprite_source_dir}")
    add_test(NAME swarm-sprite-assets-tests COMMAND swarm-sprite-assets-tests)
    set(HYPRIMATE_SWARM_PROBE_WASI_SDK "$ENV{WASI_SDK_PATH}" CACHE PATH
        "WASI SDK for the optional Swarm CPU parity probes")
    if(HYPRIMATE_SWARM_PROBE_WASI_SDK)
        set(swarm_probe_guests)
        foreach(mode 0 4 2 5)
            set(guest "${CMAKE_CURRENT_BINARY_DIR}/swarm-cpu-probe-${mode}.wasm")
            hyprimate_add_wasm_module("${guest}"
                SDK "${HYPRIMATE_SWARM_PROBE_WASI_SDK}"
                SOURCES
                    src/window/swarm/tests/SwarmProbeGuest.cpp
                    src/window/swarm/Swarm.cpp
                    src/window/swarm/SwarmStep.cpp
                    effects/swarm/math.cpp
                    ${HYPRIMATE_MUSL_MATH_SOURCES}
                INCLUDE_DIRS ${HYPRIMATE_MUSL_MATH_INCLUDE_DIR}
                COMPILE_OPTIONS -msimd128 -fno-access-control "-DHYPRIMATE_SWARM_MATH_MODE=${mode}" -ffp-contract=off
                C_OPTIONS ${HYPRIMATE_MUSL_MATH_C_OPTIONS}
                LINK_OPTIONS -Wl,--strip-all)
            list(APPEND swarm_probe_guests "${guest}")
        endforeach()
        add_custom_target(swarm-cpu-probe-guests DEPENDS ${swarm_probe_guests})
        add_executable(swarm-cpu-parity src/window/swarm/tests/SwarmCpuParity.cpp)
        add_dependencies(swarm-cpu-parity swarm-cpu-probe-guests)
        target_link_libraries(swarm-cpu-parity PRIVATE shader-wasm swarm-oracle)
        target_include_directories(swarm-cpu-parity PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")
        add_executable(swarm-cpu-bench EXCLUDE_FROM_ALL src/window/swarm/tests/SwarmCpuBench.cpp)
        add_dependencies(swarm-cpu-bench swarm-cpu-probe-guests)
        target_link_libraries(swarm-cpu-bench PRIVATE shader-wasm swarm-oracle)
        target_include_directories(swarm-cpu-bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")
        add_test(NAME swarm-cpu-parity COMMAND swarm-cpu-parity ${swarm_probe_guests})
    endif()
    add_executable(shader-swarm-package-replay EXCLUDE_FROM_ALL
        src/window/swarm/tests/SwarmPackageReplay.cpp
        src/window/swarm/tests/SwarmAcceptanceFixture.cpp
        src/window/swarm/tests/SwarmRasterParity.cpp)
    target_link_libraries(shader-swarm-package-replay PRIVATE
        shader-gles swarm-oracle swarm-sprite-assets PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
    target_link_options(shader-swarm-package-replay PRIVATE
        "LINKER:--wrap=glBufferSubData" "LINKER:--wrap=glDrawArraysInstanced")
    target_compile_definitions(shader-swarm-package-replay PRIVATE
        SWARM_TEST_SPRITE_DIR="${swarm_sprite_source_dir}")
    target_include_directories(shader-swarm-package-replay PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_executable(swarm-raster-profile EXCLUDE_FROM_ALL
        src/window/swarm/tests/SwarmRasterProfile.cpp
        src/window/swarm/tests/SwarmAcceptanceFixture.cpp)
    target_link_libraries(swarm-raster-profile PRIVATE
        shader-gles swarm-oracle PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
    target_include_directories(swarm-raster-profile PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
endif()
