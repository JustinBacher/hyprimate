set(bubble_recipe "${CMAKE_CURRENT_LIST_DIR}/bubble")
set(bubble_model "${CMAKE_CURRENT_SOURCE_DIR}/effects/bubble/model")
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

hyprimate_wasm_package_is_staged(bubble bubble_staged)
if(NOT bubble_staged OR BUILD_TESTING)
    add_executable(bubble-film-table EXCLUDE_FROM_ALL
        "${bubble_recipe}/film-table.cpp" "${bubble_model}/BubbleOptics.cpp")
    target_include_directories(bubble-film-table PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/effects")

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
    set(bubble_output "${bubble_outputs}/bubble")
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
    hyprimate_add_wasm_package(bubble INSTALL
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

if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)
    add_library(bubble-oracle STATIC
        effects/bubble/model/Bubble.cpp
        effects/bubble/model/BubbleFrame.cpp
        effects/bubble/model/BubbleFoam.cpp
        effects/bubble/model/BubbleFoamAccess.cpp
        effects/bubble/model/BubbleFormation.cpp
        effects/bubble/model/BubbleRupture.cpp
        effects/bubble/model/BubbleRuptureEvents.cpp
        effects/bubble/model/BubbleSheets.cpp
        effects/bubble/model/BubbleDebris.cpp
        effects/bubble/model/BubbleOptics.cpp
        effects/bubble/model/BubbleMotion.cpp
        effects/bubble/model/BubbleDeformation.cpp
        effects/bubble/model/BubbleMicrobubbles.cpp
        effects/bubble/model/BubbleMotionTrail.cpp
        effects/bubble/model/BubbleWake.cpp)
    target_include_directories(bubble-oracle PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/effects")
    target_link_libraries(bubble-oracle PUBLIC hyprimate-core)
endif()

if(BUILD_TESTING)
    add_executable(bubble-tests effects/bubble/tests/BubbleTests.cpp)
    target_link_libraries(bubble-tests PRIVATE bubble-oracle)
    target_include_directories(bubble-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME bubble-tests COMMAND bubble-tests)

    add_executable(bubble-foam-tests effects/bubble/tests/BubbleFoamTests.cpp)
    target_link_libraries(bubble-foam-tests PRIVATE bubble-oracle)
    target_include_directories(bubble-foam-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME bubble-foam-tests COMMAND bubble-foam-tests)

    add_executable(bubble-formation-tests effects/bubble/tests/BubbleFormationTests.cpp)
    target_link_libraries(bubble-formation-tests PRIVATE bubble-oracle)
    target_include_directories(bubble-formation-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME bubble-formation-tests COMMAND bubble-formation-tests)

    add_executable(bubble-rupture-tests effects/bubble/tests/BubbleRuptureTests.cpp)
    target_link_libraries(bubble-rupture-tests PRIVATE bubble-oracle)
    target_include_directories(bubble-rupture-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME bubble-rupture-tests COMMAND bubble-rupture-tests)

    add_executable(bubble-optics-tests effects/bubble/tests/BubbleOpticsTests.cpp)
    target_link_libraries(bubble-optics-tests PRIVATE bubble-oracle)
    target_include_directories(bubble-optics-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME bubble-optics-tests COMMAND bubble-optics-tests)

    add_executable(bubble-motion-tests effects/bubble/tests/BubbleMotionTests.cpp)
    target_link_libraries(bubble-motion-tests PRIVATE bubble-oracle)
    target_include_directories(bubble-motion-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME bubble-motion-tests COMMAND bubble-motion-tests)
    set(bubble_test_parameter_dir "${CMAKE_CURRENT_BINARY_DIR}/bubble-producer-test-parameters")
    set(bubble_test_parameter_header "${bubble_test_parameter_dir}/parameter_indices.hpp")
    hyprimate_generate_parameter_indices("${bubble_test_parameter_header}" effects/bubble/bubble/effect.json)
    # Standalone generation target so analysis (prepare_clang_db -> generate-all)
    # produces the header without building bubble-producer-tests.
    add_custom_target(generate-bubble-parameter-indices DEPENDS "${bubble_test_parameter_header}")
    add_executable(bubble-producer-tests
        "${bubble_test_parameter_header}"
        effects/bubble/tests/BubbleProducerTests.cpp
        effects/bubble/model/BubblePackage.cpp)
    target_include_directories(bubble-producer-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include "${bubble_test_parameter_dir}")
    target_link_libraries(bubble-producer-tests PRIVATE bubble-oracle)
    add_test(NAME bubble-producer-tests COMMAND bubble-producer-tests)

    if(HYPRIMATE_STAGED_SHADER_DIR AND EXISTS "${HYPRIMATE_STAGED_SHADER_DIR}/bubble")
        set(bubble_package "${HYPRIMATE_STAGED_SHADER_DIR}/bubble")
        set(bubble_probe_dir "${bubble_package}")
        set(bubble_generated FALSE)
    else()
        set(bubble_package "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/bubble")
        set(bubble_probe_dir "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/bubble-probes")
        set(bubble_generated TRUE)
    endif()
    if(bubble_generated OR EXISTS "${bubble_probe_dir}/screen-oracle.wasm")
        set(bubble_screen_exclusion)
    else()
        set(bubble_screen_exclusion EXCLUDE_FROM_ALL)
    endif()
    add_executable(shader-bubble-lifecycle-replay
        effects/bubble/tests/BubbleLifecycleReplay.cpp
        effects/bubble/model/BubblePackage.cpp)
    target_compile_definitions(shader-bubble-lifecycle-replay PRIVATE
        HYPRIMATE_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/effects/bubble/tests/golden")
    target_include_directories(shader-bubble-lifecycle-replay PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(shader-bubble-lifecycle-replay PRIVATE
        shader-gles bubble-oracle PkgConfig::TEST_EGL PNG::PNG)
    add_executable(bubble-wake-parity-tests
        effects/bubble/tests/BubbleWakeParity.cpp
        effects/bubble/model/BubbleScreen.cpp)
    target_compile_definitions(bubble-wake-parity-tests PRIVATE
        HYPRIMATE_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/effects/bubble/tests/golden")
    target_include_directories(bubble-wake-parity-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(bubble-wake-parity-tests PRIVATE
        shader-gles bubble-oracle PkgConfig::TEST_EGL PNG::PNG)
    add_executable(shader-bubble-screen-replay ${bubble_screen_exclusion}
        effects/bubble/tests/BubbleScreenReplay.cpp
        effects/bubble/model/BubbleScreen.cpp)
    target_include_directories(shader-bubble-screen-replay PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
    target_link_libraries(shader-bubble-screen-replay PRIVATE
        shader-wasm bubble-oracle)
    add_executable(shader-bubble-fuel-probe EXCLUDE_FROM_ALL
        effects/bubble/tests/BubbleFuelProbe.cpp)
    target_link_libraries(shader-bubble-fuel-probe PRIVATE shader-wasm)
    # Runtime tests work with either the staged package or the generated package.
    if(NOT bubble_generated OR (EXISTS "$ENV{WASI_SDK_PATH}/bin/clang++" AND EXISTS "$ENV{WASI_SDK_PATH}/share/wasi-sysroot"))
        if(bubble_generated)
            add_dependencies(shader-bubble-lifecycle-replay bubble-package)
            add_dependencies(bubble-wake-parity-tests bubble-package)
            add_dependencies(shader-bubble-screen-replay bubble-package)
            add_dependencies(shader-bubble-fuel-probe bubble-package)
        endif()
        add_test(NAME shader-bubble-lifecycle-replay
            COMMAND shader-bubble-lifecycle-replay "${bubble_package}/effect.json")
        add_test(NAME shader-bubble-lifecycle-es30-replay
            COMMAND shader-bubble-lifecycle-replay "${bubble_package}/effect.json" --require-es30)
        # Visual parity is a test; the timing gate is host-load sensitive and is run by hand.
        add_test(NAME bubble-wake-parity-tests
            COMMAND bubble-wake-parity-tests "${bubble_package}/effect.json" --skip-timing)
        add_test(NAME bubble-wake-parity-es30-tests
            COMMAND bubble-wake-parity-tests "${bubble_package}/effect.json" --skip-timing --require-es30)
        set_tests_properties(bubble-wake-parity-tests
            PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")
        hyprimate_configure_es30_test(bubble-wake-parity-es30-tests)
        if(bubble_generated OR EXISTS "${bubble_probe_dir}/screen-oracle.wasm")
            add_test(NAME shader-bubble-screen-replay
                COMMAND shader-bubble-screen-replay "${bubble_probe_dir}/screen-oracle.wasm" "${bubble_package}/simulation.wasm")
        endif()
        set_tests_properties(shader-bubble-lifecycle-replay
            PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")
        hyprimate_configure_es30_test(shader-bubble-lifecycle-es30-replay)
    endif()
endif()
