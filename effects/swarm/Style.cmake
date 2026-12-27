set(HYPRIMATE_SWARM_MATH_MODE "5" CACHE STRING "Math implementation for the WASM Swarm guest (0, 2, 4, or 5)")
set_property(CACHE HYPRIMATE_SWARM_MATH_MODE PROPERTY STRINGS 0 2 4 5)
if(NOT HYPRIMATE_SWARM_MATH_MODE MATCHES "^[0245]$")
    message(FATAL_ERROR "HYPRIMATE_SWARM_MATH_MODE must be 0, 2, 4, or 5")
endif()

set(swarm_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/window/swarm")
set(swarm_sprite_source_dir "${swarm_source_dir}/sprites")
set(swarm_sprite_files
    "${swarm_sprite_source_dir}/bird.png"
    "${swarm_sprite_source_dir}/cat.png"
    "${swarm_sprite_source_dir}/spider.png")
set(HYPRIMATE_SWARM_SPRITE "${swarm_source_dir}/sprites/spider.png" CACHE FILEPATH
    "Source PNG sprite sheet for the WASM Swarm atlas")
get_filename_component(swarm_sprite "${HYPRIMATE_SWARM_SPRITE}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

# HYPRIMATE_SPRITE_DIR is a runtime-only override. Empty (or the old cached
# default directory) means use the sprite assets bundled with the shaders.
set(HYPRIMATE_SPRITE_DIR "" CACHE PATH "Runtime sprite directory override")
set(swarm_runtime_sprite_dir "${HYPRIMATE_SPRITE_DIR}")
if(swarm_runtime_sprite_dir STREQUAL "" OR swarm_runtime_sprite_dir STREQUAL swarm_sprite_source_dir)
    set(swarm_runtime_sprite_dir "${HYPRIMATE_BUNDLED_SHADER_DIR}/swarm")
endif()
add_library(swarm-sprite-assets STATIC
    src/window/swarm/SwarmSpriteLoader.cpp
    src/window/swarm/SwarmAtlas.cpp
    src/window/swarm/SwarmSprite.cpp)
target_include_directories(swarm-sprite-assets PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(swarm-sprite-assets PRIVATE PNG::PNG hyprimate-plugin-options)
target_sources(shader-package PRIVATE src/window/swarm/SwarmPackageAssets.cpp)
target_link_libraries(shader-package PRIVATE swarm-sprite-assets)
target_compile_definitions(shader-package PRIVATE HYPRIMATE_SPRITE_DIR="${swarm_runtime_sprite_dir}")

if(NOT TARGET Python3::Interpreter)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
endif()

set(swarm_guest_dir "${CMAKE_CURRENT_LIST_DIR}/swarm")
set(swarm_output_root "${CMAKE_CURRENT_BINARY_DIR}/swarm-shaders")
set(swarm_guest_output "${swarm_output_root}/swarm")
set(swarm_atlas_png "${swarm_guest_output}/atlas.png")
set(swarm_atlas_metadata "${swarm_output_root}/atlas.json")

add_executable(swarm-atlas EXCLUDE_FROM_ALL "${swarm_guest_dir}/atlas.cpp")
target_link_libraries(swarm-atlas PRIVATE swarm-sprite-assets PNG::PNG)

# A cache change can select a sheet older than the current bake.
set(swarm_sprite_selection "${swarm_output_root}/sprite-source.txt")
file(GENERATE OUTPUT "${swarm_sprite_selection}" CONTENT "${swarm_sprite}\n")

add_custom_command(OUTPUT "${swarm_atlas_png}" "${swarm_atlas_metadata}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${swarm_guest_output}"
    COMMAND swarm-atlas "${swarm_sprite}" "${swarm_atlas_png}" "${swarm_atlas_metadata}"
    DEPENDS swarm-atlas "${swarm_sprite}" "${swarm_sprite_selection}"
    COMMENT "Baking the WASM Swarm sprite atlas"
    VERBATIM)

set(swarm_manifest "${swarm_guest_output}/effect.json")
set(swarm_manifest_template "${swarm_guest_dir}/effect.json")
set(swarm_manifest_encoder "${swarm_guest_dir}/encode_atlas_manifest.py")
add_custom_command(OUTPUT "${swarm_manifest}"
    COMMAND Python3::Interpreter "${swarm_manifest_encoder}"
        "${swarm_manifest_template}" "${swarm_atlas_metadata}" "${swarm_manifest}"
    DEPENDS "${swarm_manifest_encoder}" "${swarm_manifest_template}" "${swarm_atlas_metadata}"
    VERBATIM)

hyprimate_add_wasm_package(swarm INSTALL OUTPUT_DIR "${swarm_guest_output}"
    MANIFEST "${swarm_manifest_template}"
    SOURCES
        "${swarm_guest_dir}/simulation.cpp"
        "${swarm_guest_dir}/math.cpp"
        "${swarm_source_dir}/Swarm.cpp"
        "${swarm_source_dir}/SwarmStep.cpp"
        "${swarm_source_dir}/SwarmSpriteProjection.cpp"
        ${HYPRIMATE_MUSL_MATH_SOURCES}
    COMPILE_OPTIONS -msimd128 "-DHYPRIMATE_SWARM_MATH_MODE=${HYPRIMATE_SWARM_MATH_MODE}" -ffp-contract=off
    C_OPTIONS ${HYPRIMATE_MUSL_MATH_C_OPTIONS}
    LINK_OPTIONS -Wl,--strip-all
    ASSETS
        ${swarm_sprite_files}
        "${swarm_guest_dir}/field.frag"
        "${swarm_guest_dir}/field.vert"
        "${swarm_guest_dir}/mask.frag"
        "${swarm_guest_dir}/piece_instances.vert"
        "${swarm_guest_dir}/pieces.frag"
        "${swarm_guest_dir}/rect.vert"
        "${swarm_guest_dir}/smooth.frag"
        "${swarm_guest_dir}/smooth.vert"
        "${swarm_guest_dir}/source.frag"
        "${swarm_guest_dir}/source.vert"
        "${swarm_guest_dir}/sprite.frag"
        "${swarm_guest_dir}/sprite.vert"
    GENERATED_ASSETS "${swarm_manifest}" "${swarm_atlas_png}"
    EXTRA_OUTPUTS "${swarm_atlas_metadata}")

if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)
    # swarm-oracle intentionally relies on the header default math mode (5),
    # so the native swarm-tests exercise the same axis-cull/batch path the
    # production guest runs. The parity probes below still override the mode
    # per guest (0/4/2/5) to preserve the alternate-mode benchmarks.
    # The shared sources call the musl math subset (hm_*) directly here and
    # in the guests, so native and WASM agree bit for bit without binding any
    # bare libm symbol.
    add_library(swarm-oracle STATIC
        src/window/swarm/Swarm.cpp
        src/window/swarm/SwarmStep.cpp
        src/window/swarm/SwarmSpriteProjection.cpp)
    # PUBLIC: header inlines instantiated by consumers (SwarmGeometry.hpp fill) reference
    # hm_* symbols.
    target_link_libraries(swarm-oracle PUBLIC hyprimate-core hyprimate-musl-math)
    target_compile_options(swarm-oracle PRIVATE -ffp-contract=off)
endif()

if(BUILD_TESTING)
    add_executable(swarm-tests effects/swarm/tests/SwarmTests.cpp)
    target_link_libraries(swarm-tests PRIVATE swarm-oracle swarm-sprite-assets)
    target_include_directories(swarm-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME swarm-tests COMMAND swarm-tests)

    add_executable(swarm-acceptance-stats-tests effects/swarm/tests/SwarmAcceptanceStatsTests.cpp)
    add_test(NAME swarm-acceptance-stats-tests COMMAND swarm-acceptance-stats-tests)
    add_executable(swarm-offscreen-device-tests effects/swarm/tests/SwarmOffscreenDeviceTests.cpp)
    target_include_directories(swarm-offscreen-device-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME swarm-offscreen-device-tests COMMAND swarm-offscreen-device-tests)

    add_executable(swarm-sprite-assets-tests effects/swarm/tests/SwarmSpriteAssetsTests.cpp)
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
                    effects/swarm/tests/SwarmProbeGuest.cpp
                    src/window/swarm/Swarm.cpp
                    src/window/swarm/SwarmStep.cpp
                    effects/swarm/swarm/math.cpp
                    ${HYPRIMATE_MUSL_MATH_SOURCES}
                COMPILE_OPTIONS -msimd128 -fno-access-control "-DHYPRIMATE_SWARM_MATH_MODE=${mode}" -ffp-contract=off
                C_OPTIONS ${HYPRIMATE_MUSL_MATH_C_OPTIONS}
                LINK_OPTIONS -Wl,--strip-all)
            list(APPEND swarm_probe_guests "${guest}")
        endforeach()
        add_custom_target(swarm-cpu-probe-guests DEPENDS ${swarm_probe_guests})
        add_executable(swarm-cpu-parity effects/swarm/tests/SwarmCpuParity.cpp)
        add_dependencies(swarm-cpu-parity swarm-cpu-probe-guests)
        target_link_libraries(swarm-cpu-parity PRIVATE shader-wasm swarm-oracle)
        target_include_directories(swarm-cpu-parity PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")
        add_executable(swarm-cpu-bench EXCLUDE_FROM_ALL effects/swarm/tests/SwarmCpuBench.cpp)
        add_dependencies(swarm-cpu-bench swarm-cpu-probe-guests)
        target_link_libraries(swarm-cpu-bench PRIVATE shader-wasm swarm-oracle)
        target_include_directories(swarm-cpu-bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")
        add_test(NAME swarm-cpu-parity COMMAND swarm-cpu-parity ${swarm_probe_guests})
    endif()
    add_executable(shader-swarm-package-replay
        effects/swarm/tests/SwarmPackageReplay.cpp
        effects/swarm/tests/SwarmAcceptanceFixture.cpp)
    target_link_libraries(shader-swarm-package-replay PRIVATE
        shader-gles swarm-oracle swarm-sprite-assets PkgConfig::TEST_EGL PNG::PNG nlohmann_json::nlohmann_json)
    target_link_options(shader-swarm-package-replay PRIVATE
        "LINKER:--wrap=glBufferSubData" "LINKER:--wrap=glDrawArraysInstanced")
    target_compile_definitions(shader-swarm-package-replay PRIVATE
        SWARM_TEST_SPRITE_DIR="${swarm_sprite_source_dir}"
        HYPRIMATE_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/effects/swarm/tests/golden")
    target_include_directories(shader-swarm-package-replay PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    if(TARGET swarm-package)
        add_dependencies(shader-swarm-package-replay swarm-package)
        add_test(NAME shader-swarm-package-replay
            COMMAND shader-swarm-package-replay
                "${CMAKE_CURRENT_BINARY_DIR}/swarm-shaders/swarm/effect.json"
                "${CMAKE_CURRENT_BINARY_DIR}/swarm-shaders/atlas.json")
        add_test(NAME shader-swarm-package-es30-replay
            COMMAND shader-swarm-package-replay
                "${CMAKE_CURRENT_BINARY_DIR}/swarm-shaders/swarm/effect.json"
                "${CMAKE_CURRENT_BINARY_DIR}/swarm-shaders/atlas.json"
                --require-es30)
        set_tests_properties(shader-swarm-package-replay
            PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")
        hyprimate_configure_es30_test(shader-swarm-package-es30-replay)
    endif()
    add_executable(swarm-raster-profile EXCLUDE_FROM_ALL
        effects/swarm/tests/SwarmRasterProfile.cpp
        effects/swarm/tests/SwarmAcceptanceFixture.cpp)
    target_link_libraries(swarm-raster-profile PRIVATE
        shader-gles swarm-oracle PkgConfig::TEST_EGL nlohmann_json::nlohmann_json)
    target_include_directories(swarm-raster-profile PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
endif()
