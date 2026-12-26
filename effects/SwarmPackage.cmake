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
    INCLUDE_DIRS ${HYPRIMATE_MUSL_MATH_INCLUDE_DIR}
    C_OPTIONS ${HYPRIMATE_MUSL_MATH_C_OPTIONS}
    LINK_OPTIONS -Wl,--strip-all
    ASSETS
        ${swarm_sprite_files}
        "${swarm_guest_dir}/field.frag"
        "${swarm_guest_dir}/field.vert"
        "${swarm_guest_dir}/layer.vert"
        "${swarm_guest_dir}/mask.frag"
        "${swarm_guest_dir}/piece_instances.vert"
        "${swarm_guest_dir}/pieces.frag"
        "${swarm_guest_dir}/pieces.vert"
        "${swarm_guest_dir}/rect.vert"
        "${swarm_guest_dir}/smooth.frag"
        "${swarm_guest_dir}/smooth.vert"
        "${swarm_guest_dir}/source.frag"
        "${swarm_guest_dir}/source.vert"
        "${swarm_guest_dir}/sprite.frag"
        "${swarm_guest_dir}/sprite.vert"
    GENERATED_ASSETS "${swarm_manifest}" "${swarm_atlas_png}"
    EXTRA_OUTPUTS "${swarm_atlas_metadata}")

# Runtime.cmake includes this file after every first-party package file so all package targets exist; cmake_language(DEFER) is banned in shared CMake modules under src/
if(TARGET shader-wasm-module-size-tests)
    foreach(package IN ITEMS swarm paper-worker paper-resize paper-crumple)
        hyprimate_wasm_package_is_staged("${package}" package_staged)
        if(package_staged)
            list(APPEND size_test_module_paths "${HYPRIMATE_STAGED_SHADER_DIR}/${package}/simulation.wasm")
        else()
            if(package STREQUAL "swarm")
                list(APPEND size_test_module_paths "${CMAKE_CURRENT_BINARY_DIR}/swarm-shaders/${package}/simulation.wasm")
            else()
                list(APPEND size_test_module_paths "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/${package}/simulation.wasm")
            endif()
            if(TARGET "${package}-package")
                add_dependencies(shader-wasm-module-size-tests "${package}-package")
            endif()
        endif()
    endforeach()
    add_test(NAME shader-wasm-module-size-tests COMMAND shader-wasm-module-size-tests ${size_test_module_paths})
endif()
