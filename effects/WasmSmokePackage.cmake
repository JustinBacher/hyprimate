set(HYPRIMATE_SMOKE_PRESSURE_ITERATIONS "22" CACHE STRING "Pressure solver iterations in the Smoke guest package (1–22)")
option(HYPRIMATE_SMOKE_PRIVATE_PHASE_MARKER "Draw the private Smoke phase marker in the guest package" OFF)
option(HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP "Trap on positive-time Smoke guest updates for private evidence" OFF)

if(NOT BUILD_TESTING AND (HYPRIMATE_SMOKE_PRIVATE_PHASE_MARKER OR HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP))
    message(FATAL_ERROR "HYPRIMATE_SMOKE_PRIVATE_PHASE_MARKER and HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP require BUILD_TESTING")
endif()

hyprimate_wasm_package_is_staged(wasm-smoke smoke_staged)
if(NOT smoke_staged)
    set(smoke_pressure_counts)
    foreach(iterations RANGE 1 22)
        list(APPEND smoke_pressure_counts "${iterations}")
    endforeach()
    if(NOT HYPRIMATE_SMOKE_PRESSURE_ITERATIONS IN_LIST smoke_pressure_counts)
        message(FATAL_ERROR "HYPRIMATE_SMOKE_PRESSURE_ITERATIONS must be an integer between 1 and 22")
    endif()

    set(smoke_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/effects/wasm-smoke")
    set(smoke_output_dir "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/wasm-smoke")
    set(smoke_build_dir "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/wasm-smoke-build")
    set(smoke_indices "${smoke_build_dir}/parameter_indices.hpp")
    set(smoke_mode "${smoke_build_dir}/build-mode")
    set(smoke_stage_args --pressure-iterations "${HYPRIMATE_SMOKE_PRESSURE_ITERATIONS}")
    set(smoke_stage_inputs "${smoke_source_dir}/stage.py" "${smoke_source_dir}/smoke.frag")
    set(smoke_entry_options)
    set(smoke_link_options -Wl,--strip-all)
    if(BUILD_TESTING)
        list(APPEND smoke_stage_args --capture-state)
        list(APPEND smoke_entry_options -DHYPRIMATE_CAPTURE_STATE)
        list(APPEND smoke_link_options -Wl,--max-memory=16777216)
    endif()
    if(HYPRIMATE_SMOKE_PRIVATE_PHASE_MARKER)
        list(APPEND smoke_stage_args --private-phase-marker)
        list(APPEND smoke_stage_inputs "${smoke_source_dir}/phase-marker.glsl")
    endif()
    if(HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP)
        list(APPEND smoke_stage_args --evidence-update-trap)
    endif()
    # Make mode changes rebuild the same package outputs on timestamp-only generators, too.
    file(CONFIGURE OUTPUT "${smoke_mode}" CONTENT "${smoke_stage_args}\n")

    set(smoke_generated_assets "${smoke_output_dir}/effect.json" "${smoke_output_dir}/noise.r8"
        "${smoke_output_dir}/smoke.frag")
    add_custom_command(OUTPUT "${smoke_indices}" ${smoke_generated_assets}
        COMMAND "${Python3_EXECUTABLE}" "${smoke_source_dir}/stage.py" "${smoke_output_dir}"
            --indices-output "${smoke_indices}" ${smoke_stage_args}
        DEPENDS ${smoke_stage_inputs} "${smoke_mode}"
        VERBATIM)
    # Give the generated files one owner. Only the simulation entry waits for
    # this target before compiling; its depfile tracks subsequent header changes.
    add_custom_target(wasm-smoke-stage DEPENDS "${smoke_indices}" ${smoke_generated_assets})

    hyprimate_add_wasm_package(wasm-smoke INSTALL OUTPUT_DIR "${smoke_output_dir}"
        SOURCES effects/wasm-smoke/simulation.cpp src/window/smoke/Smoke.cpp src/window/smoke/SmokeTransit.cpp
        ASSETS "${smoke_source_dir}/velocity.frag" "${smoke_source_dir}/divergence.frag"
            "${smoke_source_dir}/pressure.frag" "${smoke_source_dir}/project.frag"
            "${smoke_source_dir}/advect.frag" "${smoke_source_dir}/dye.frag"
        GENERATED_ASSETS ${smoke_generated_assets} GENERATED_ASSET_TARGETS wasm-smoke-stage
        LINK_OPTIONS ${smoke_link_options}
        VARIANT_SOURCE effects/wasm-smoke/simulation.cpp VARIANT_OPTIONS ${smoke_entry_options}
        INCLUDE_DIRS "${smoke_build_dir}" DEPENDS wasm-smoke-stage)
endif()
