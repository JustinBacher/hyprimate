hyprimate_wasm_package_is_staged(burn burn_is_staged)
if(NOT burn_is_staged)
    set(burn_source "${CMAKE_CURRENT_LIST_DIR}/burn/burn")
    set(burn_output "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/burn")
    set(burn_mesh_generator "${burn_source}/generate_meshes.py")
    set(burn_meshes
        "${burn_output}/sheet-vertices.f32le"
        "${burn_output}/sheet-flat.u32le"
        "${burn_output}/sheet-grid.u32le"
        "${burn_output}/debris-indices.u32le")
    add_custom_command(OUTPUT ${burn_meshes}
        COMMAND "${Python3_EXECUTABLE}" "${burn_mesh_generator}" "${burn_output}"
        DEPENDS "${burn_mesh_generator}"
        VERBATIM)

    hyprimate_add_wasm_package(burn OUTPUT_DIR "${burn_output}" INSTALL
        MANIFEST "${burn_source}/effect.json"
        PARAMETER_SOURCES "${burn_source}/simulation.cpp" "${burn_source}/ground.cpp"
        SOURCES
            "${burn_source}/simulation.cpp"
            "${burn_source}/ground.cpp"
            src/window/burn/BurnDynamics.cpp
            src/window/burn/BurnGround.cpp
            src/window/burn/BurnGroundMovement.cpp
        INCLUDE_DIRS src sdk/include
        LINK_OPTIONS -Wl,--strip-all
        ASSETS
            "${burn_source}/effect.json"
            "${burn_source}/burn.vert"
            "${burn_source}/burn.frag"
            "${burn_source}/open-burn.vert"
            "${burn_source}/open-present.vert"
            "${burn_source}/open-present.frag"
            "${burn_source}/ground.vert"
            "${burn_source}/ground.frag"
            "${burn_source}/visual.vert"
            "${burn_source}/visual.frag"
        GENERATED_ASSETS ${burn_meshes})
endif()
