set(HYPRIMATE_SMOKE_PRESSURE_ITERATIONS "22" CACHE STRING "Pressure solver iterations in the Smoke guest package (1–22)")
option(HYPRIMATE_SMOKE_PRIVATE_PHASE_MARKER "Draw the private Smoke phase marker in the guest package" OFF)
option(HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP "Trap on positive-time Smoke guest updates for private evidence" OFF)

if(NOT BUILD_TESTING AND (HYPRIMATE_SMOKE_PRIVATE_PHASE_MARKER OR HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP))
    message(FATAL_ERROR "HYPRIMATE_SMOKE_PRIVATE_PHASE_MARKER and HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP require BUILD_TESTING")
endif()

hyprimate_wasm_package_is_staged(smoke smoke_staged)
if(NOT smoke_staged)
    set(smoke_pressure_counts)
    foreach(iterations RANGE 1 22)
        list(APPEND smoke_pressure_counts "${iterations}")
    endforeach()
    if(NOT HYPRIMATE_SMOKE_PRESSURE_ITERATIONS IN_LIST smoke_pressure_counts)
        message(FATAL_ERROR "HYPRIMATE_SMOKE_PRESSURE_ITERATIONS must be an integer between 1 and 22")
    endif()

    set(smoke_source_dir "${CMAKE_CURRENT_LIST_DIR}/smoke")
    set(smoke_output_dir "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/smoke")
    set(smoke_build_dir "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/smoke-build")
    set(smoke_mode "${smoke_build_dir}/build-mode")
    set(smoke_stage_args --pressure-iterations "${HYPRIMATE_SMOKE_PRESSURE_ITERATIONS}")
    set(smoke_stage_inputs "${smoke_source_dir}/stage.py" "${smoke_source_dir}/smoke.frag")
    set(smoke_entry_options)
    set(smoke_link_options -Wl,--strip-all)
    # The shared generator names the guest's write banks after the CPU passes
    # and capture projection in the staged manifest; the trap macro is a plain
    # header define for the same header.
    set(smoke_parameter_alias_groups "WRITE_PROJECT=project_cpu")
    set(smoke_parameter_defines)
    if(BUILD_TESTING)
        list(APPEND smoke_stage_args --capture-state)
        list(APPEND smoke_parameter_alias_groups "WRITE_OBSERVE=observe"
            "WRITE_CAPTURE=project_cpu+@capture_history")
        list(APPEND smoke_entry_options -DHYPRIMATE_CAPTURE_STATE)
        list(APPEND smoke_link_options -Wl,--max-memory=16777216)
    endif()
    if(HYPRIMATE_SMOKE_PRIVATE_PHASE_MARKER)
        list(APPEND smoke_stage_args --private-phase-marker)
        list(APPEND smoke_stage_inputs "${smoke_source_dir}/phase-marker.glsl")
    endif()
    if(HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP)
        list(APPEND smoke_parameter_defines HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP)
    endif()
    # Make mode changes rebuild the same package outputs on timestamp-only generators, too.
    file(CONFIGURE OUTPUT "${smoke_mode}" CONTENT "${smoke_stage_args}\n${smoke_parameter_defines}\n${smoke_parameter_alias_groups}\n")

    set(smoke_generated_assets "${smoke_output_dir}/effect.json" "${smoke_output_dir}/noise.r8"
        "${smoke_output_dir}/smoke.frag")
    add_custom_command(OUTPUT ${smoke_generated_assets}
        COMMAND "${Python3_EXECUTABLE}" "${smoke_source_dir}/stage.py" "${smoke_output_dir}"
            ${smoke_stage_args}
        DEPENDS ${smoke_stage_inputs} "${smoke_mode}"
        VERBATIM)
    # Give the generated files one owner. parameter_indices.hpp is generated
    # from effect.json by the shared generator (MANIFEST below), depending on
    # the staged manifest and the build-mode file; only the simulation entry
    # waits for this target before compiling.
    add_custom_target(smoke-stage DEPENDS ${smoke_generated_assets})

    hyprimate_add_wasm_package(smoke INSTALL OUTPUT_DIR "${smoke_output_dir}"
        MANIFEST "${smoke_output_dir}/effect.json"
        PARAMETER_DEFINES ${smoke_parameter_defines}
        PARAMETER_ALIAS_GROUPS ${smoke_parameter_alias_groups}
        PARAMETER_EXTRA_DEPENDS "${smoke_mode}"
        SOURCES effects/smoke/smoke/simulation.cpp effects/smoke/model/Smoke.cpp effects/smoke/model/SmokeTransit.cpp
        ASSETS "${smoke_source_dir}/velocity.frag" "${smoke_source_dir}/divergence.frag"
            "${smoke_source_dir}/pressure.frag" "${smoke_source_dir}/project.frag"
            "${smoke_source_dir}/advect.frag" "${smoke_source_dir}/dye.frag"
        GENERATED_ASSETS ${smoke_generated_assets} GENERATED_ASSET_TARGETS smoke-stage
        LINK_OPTIONS ${smoke_link_options}
        VARIANT_SOURCE effects/smoke/smoke/simulation.cpp VARIANT_OPTIONS ${smoke_entry_options}
        INCLUDE_DIRS "${smoke_build_dir}" DEPENDS smoke-stage)
endif()

if(BUILD_TESTING)
    add_library(smoke-test-model STATIC effects/smoke/model/Smoke.cpp effects/smoke/model/SmokeTransit.cpp)
    target_include_directories(smoke-test-model PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/effects")
    target_link_libraries(smoke-test-model PUBLIC hyprimate-core)

    add_executable(smoke-tests effects/smoke/tests/SmokeTests.cpp)
    target_link_libraries(smoke-tests PRIVATE smoke-test-model)
    target_include_directories(smoke-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME smoke-tests COMMAND smoke-tests)

    hyprimate_wasm_package_is_staged(smoke smoke_package_staged)
    set(smoke_package_manifest "")
    if(smoke_package_staged)
        set(smoke_package_manifest "${HYPRIMATE_STAGED_SHADER_DIR}/smoke/effect.json")
    elseif(TARGET smoke-package AND NOT HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP)
        set(smoke_package_manifest "${smoke_output_dir}/effect.json")
    endif()

    add_executable(smoke-package-tests
        effects/smoke/tests/SmokePackageTests.cpp)
    target_compile_definitions(smoke-package-tests PRIVATE
        HYPRIMATE_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/effects/smoke/tests/golden")
    target_include_directories(smoke-package-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(smoke-package-tests PRIVATE
        smoke-test-model shader-gles PkgConfig::TEST_EGL PNG::PNG)

    if(smoke_package_manifest)
        if(TARGET smoke-package AND NOT smoke_package_staged)
            add_dependencies(smoke-package-tests smoke-package)
        endif()
        add_test(NAME smoke-package-tests
            COMMAND smoke-package-tests "${smoke_package_manifest}"
                --experimental-pressure-iterations "${HYPRIMATE_SMOKE_PRESSURE_ITERATIONS}")
        add_test(NAME smoke-package-es30-tests
            COMMAND smoke-package-tests "${smoke_package_manifest}"
                --require-es30
                --experimental-pressure-iterations "${HYPRIMATE_SMOKE_PRESSURE_ITERATIONS}")
        set_tests_properties(smoke-package-tests PROPERTIES
            ENVIRONMENT "EGL_PLATFORM=surfaceless"
            SKIP_RETURN_CODE 77)
        hyprimate_configure_es30_test(smoke-package-es30-tests)
    endif()
endif()
