set(bubble_recipe "${CMAKE_CURRENT_LIST_DIR}/wasm-bubble")
set(formation_recipe "${CMAKE_CURRENT_LIST_DIR}/wasm-bubble-formation")
set(bubble_model "${CMAKE_CURRENT_SOURCE_DIR}/src/window/bubble")
set(bubble_glsl "${bubble_recipe}/glsl")
set(bubble_outputs "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders")
set(bubble_guest_model
    ${bubble_model}/Bubble.cpp
    ${bubble_model}/BubbleFrame.cpp
    ${bubble_model}/BubbleFoam.cpp
    ${bubble_model}/BubbleFormation.cpp
    ${bubble_model}/BubbleRupture.cpp
    ${bubble_model}/BubbleRuptureEvents.cpp
    ${bubble_model}/BubbleSheets.cpp
    ${bubble_model}/BubbleDebris.cpp
    ${bubble_model}/BubbleMotion.cpp
    ${bubble_model}/BubbleDeformation.cpp
    ${bubble_model}/BubbleMicrobubbles.cpp
    ${bubble_model}/BubbleMotionTrail.cpp
    ${bubble_model}/BubblePackage.cpp)
set(bubble_screen_model ${bubble_model}/BubbleWake.cpp ${bubble_model}/BubbleScreen.cpp)

hyprimate_wasm_package_is_staged(wasm-bubble bubble_staged)
if(NOT bubble_staged OR BUILD_TESTING)
    add_executable(bubble-film-table EXCLUDE_FROM_ALL
        "${bubble_recipe}/film-table.cpp" "${bubble_model}/BubbleOptics.cpp")
    target_include_directories(bubble-film-table PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

    set(bubble_film_dir "${CMAKE_CURRENT_BINARY_DIR}/bubble-film")
    set(bubble_film_pixels "${bubble_film_dir}/film.rgba16f")
    set(bubble_film_scale "${bubble_film_dir}/film-scale.glsl")
    add_custom_command(OUTPUT "${bubble_film_pixels}" "${bubble_film_scale}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${bubble_film_dir}"
        COMMAND bubble-film-table "${bubble_film_pixels}" "${bubble_film_scale}"
        DEPENDS bubble-film-table
        VERBATIM)
    # One owner for the generated files even when both packages build in parallel.
    add_custom_target(bubble-film-assets DEPENDS "${bubble_film_pixels}" "${bubble_film_scale}")

    function(hyprimate_bubble_stage_film output_dir)
        add_custom_command(OUTPUT "${output_dir}/film.rgba16f"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${output_dir}"
            COMMAND ${CMAKE_COMMAND} -E copy "${bubble_film_pixels}" "${output_dir}/film.rgba16f"
            DEPENDS bubble-film-assets "${bubble_film_pixels}"
            VERBATIM)
    endfunction()

    function(hyprimate_bubble_glsl output)
        set(concat_glsl "${bubble_recipe}/concat-glsl.cmake")
        set(dependencies ${ARGN} "${concat_glsl}")
        if(bubble_film_scale IN_LIST ARGN)
            list(APPEND dependencies bubble-film-assets)
        endif()
        add_custom_command(OUTPUT "${output}"
            COMMAND ${CMAKE_COMMAND} "-DGLSL_SOURCES=${ARGN}" "-DGLSL_OUTPUT=${output}" -P "${concat_glsl}"
            DEPENDS ${dependencies}
            VERBATIM)
    endfunction()

    set(bubble_soap "${bubble_film_scale}" "${bubble_glsl}/soap.glsl")
    set(bubble_surfaces "${bubble_glsl}/surface.glsl")
    set(bubble_curls "${bubble_surfaces}" "${bubble_glsl}/curls.glsl")
    set(bubble_micro_material "${bubble_glsl}/microbubble-material.glsl")
    set(bubble_micro_paint "${bubble_glsl}/microbubble-paint.glsl")
endif()

if(NOT bubble_staged)
    set(bubble_output "${bubble_outputs}/wasm-bubble")
    hyprimate_bubble_stage_film("${bubble_output}")
    hyprimate_bubble_glsl("${bubble_output}/membrane.frag"
        "${bubble_glsl}/membrane-inputs.glsl" ${bubble_surfaces}
        "${bubble_glsl}/membrane-film-inputs.glsl" ${bubble_soap} "${bubble_recipe}/membrane.frag")
    hyprimate_bubble_glsl("${bubble_output}/curl.vert" ${bubble_curls} "${bubble_recipe}/curl.vert")
    hyprimate_bubble_glsl("${bubble_output}/curl.frag" ${bubble_curls}
        "${bubble_glsl}/curl-film-inputs.glsl" ${bubble_soap} "${bubble_recipe}/curl.frag")
    hyprimate_bubble_glsl("${bubble_output}/microbubble.frag"
        "${bubble_glsl}/microbubble-film-inputs.glsl" ${bubble_soap} "${bubble_micro_material}"
        "${bubble_recipe}/microbubble-main.glsl" "${bubble_micro_paint}")
    hyprimate_bubble_glsl("${bubble_output}/screen-micro.frag"
        "${bubble_glsl}/screen-micro-film-inputs.glsl" ${bubble_soap} "${bubble_micro_material}"
        "${bubble_recipe}/screen-micro-main.glsl" "${bubble_micro_paint}")
    hyprimate_bubble_glsl("${bubble_output}/screen-film.frag"
        "${bubble_glsl}/screen-film-inputs.glsl" ${bubble_soap} "${bubble_recipe}/screen-film.frag")

    set(bubble_probe_outputs)
    if(BUILD_TESTING)
        set(bubble_probe_dir "${bubble_outputs}/bubble-probes")
        hyprimate_add_wasm_module("${bubble_probe_dir}/fuel-probe.wasm"
            SOURCES "${bubble_recipe}/fuel-probe.cpp" ${bubble_guest_model})
        hyprimate_add_wasm_module("${bubble_probe_dir}/screen-oracle.wasm"
            SOURCES "${bubble_recipe}/screen.cpp" "${bubble_model}/BubbleFoam.cpp" ${bubble_screen_model}
            LINK_OPTIONS -Wl,--strip-all)
        set(bubble_probe_outputs EXTRA_OUTPUTS "${bubble_probe_dir}/fuel-probe.wasm" "${bubble_probe_dir}/screen-oracle.wasm")
    endif()
    hyprimate_add_wasm_package(wasm-bubble INSTALL
        MANIFEST "${bubble_recipe}/effect.json"
        SOURCES "${bubble_recipe}/simulation.cpp" "${bubble_recipe}/screen.cpp"
            ${bubble_guest_model} ${bubble_screen_model}
        VARIANT_SOURCE "${bubble_recipe}/screen.cpp" VARIANT_OPTIONS -DBUBBLE_DRAWABLE
        LINK_OPTIONS -Wl,--strip-all
        ASSETS "${bubble_recipe}/effect.json" "${bubble_recipe}/screen.vert"
            "${bubble_recipe}/microbubble.vert" "${bubble_recipe}/particle.vert"
            "${bubble_recipe}/particle.frag" "${bubble_recipe}/screen-bead.frag"
        GENERATED_ASSETS "${bubble_output}/film.rgba16f" "${bubble_output}/membrane.frag"
            "${bubble_output}/curl.vert" "${bubble_output}/curl.frag" "${bubble_output}/microbubble.frag"
            "${bubble_output}/screen-film.frag" "${bubble_output}/screen-micro.frag"
        ${bubble_probe_outputs})
endif()

if(BUILD_TESTING)
    set(formation_output "${bubble_outputs}/wasm-bubble-formation")
    hyprimate_bubble_stage_film("${formation_output}")
    hyprimate_bubble_glsl("${formation_output}/microbubble.frag"
        "${bubble_glsl}/microbubble-film-inputs.glsl" ${bubble_soap} "${bubble_micro_material}"
        "${formation_recipe}/microbubble-main.glsl" "${bubble_micro_paint}")
    hyprimate_add_wasm_package(wasm-bubble-formation
        MANIFEST "${formation_recipe}/effect.json"
        SOURCES "${formation_recipe}/simulation.cpp" "${bubble_model}/BubbleFormation.cpp" "${bubble_model}/BubbleFoam.cpp"
        LINK_OPTIONS -Wl,--strip-all
        ASSETS "${formation_recipe}/effect.json" "${formation_recipe}/microbubble.vert" "${formation_recipe}/copy.frag"
        GENERATED_ASSETS "${formation_output}/film.rgba16f" "${formation_output}/microbubble.frag")
endif()
