hyprimate_wasm_package_is_staged(burn-v2 burn_v2_is_staged)
if(NOT burn_v2_is_staged)
    set(burn_v2_source "${CMAKE_CURRENT_LIST_DIR}/burn/burn-v2")
    set(burn_v2_output "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/burn-v2")
    set(burn_v2_assembler "${burn_v2_source}/assemble_shaders.py")

    # Every stage file the assembler writes (see STAGES in assemble_shaders.py).
    set(burn_v2_stage_stems
        w_arrival w_fuel w_air w_root w_blur w_sheet w_flames w_chip w_piece w_glow
        t_deposit t_fuel t_air t_blur t_sheet t_flames t_piece t_glow)
    set(burn_v2_shaders)
    foreach(stem IN LISTS burn_v2_stage_stems)
        if(stem MATCHES "^w_(chip|piece)$")
            list(APPEND burn_v2_shaders "${burn_v2_output}/${stem}.vert" "${burn_v2_output}/${stem}.frag")
        else()
            list(APPEND burn_v2_shaders "${burn_v2_output}/${stem}.frag")
        endif()
    endforeach()
    list(APPEND burn_v2_shaders "${burn_v2_output}/t_piece.vert")
    list(APPEND burn_v2_shaders "${burn_v2_output}/noise.rgba16f")

    file(GLOB burn_v2_shader_inputs CONFIGURE_DEPENDS "${burn_v2_source}/*.glsl" "${burn_v2_source}/*.frag" "${burn_v2_source}/*.vert")
    list(APPEND burn_v2_shader_inputs "${burn_v2_assembler}")

    add_custom_command(OUTPUT ${burn_v2_shaders}
        COMMAND "${Python3_EXECUTABLE}" "${burn_v2_assembler}" "${burn_v2_source}" "${burn_v2_output}"
        DEPENDS ${burn_v2_shader_inputs}
        COMMENT "Assembling burn-v2 shaders"
        VERBATIM)
    add_custom_target(burn_v2_shaders DEPENDS ${burn_v2_shaders})

    hyprimate_add_wasm_package(burn-v2 OUTPUT_DIR "${burn_v2_output}" INSTALL
        MANIFEST "${burn_v2_source}/effect.json"
        PARAMETER_SOURCES "${burn_v2_source}/simulation.cpp" "${burn_v2_source}/ground.cpp"
        SOURCES
            "${burn_v2_source}/simulation.cpp"
            "${burn_v2_source}/ground.cpp"
        INCLUDE_DIRS src sdk/include
        LINK_OPTIONS -Wl,--strip-all
        ASSETS "${burn_v2_source}/effect.json"
        GENERATED_ASSETS ${burn_v2_shaders})
endif()
