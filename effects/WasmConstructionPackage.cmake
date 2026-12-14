hyprimate_wasm_package_is_staged(wasm-construction wasm_construction_staged)
if(NOT wasm_construction_staged)
    set(wasm_construction_dir "${CMAKE_CURRENT_LIST_DIR}/wasm-construction")
    set(wasm_construction_models "${CMAKE_CURRENT_SOURCE_DIR}/src/window/construction")
    set(wasm_construction_output "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/wasm-construction")
    set(wasm_construction_atlas "${wasm_construction_output}/atlas.png")
    set(wasm_construction_atlas_source "${wasm_construction_models}/art/construction.png")

    add_executable(wasm-construction-atlas EXCLUDE_FROM_ALL "${wasm_construction_dir}/atlas.cpp")
    target_link_libraries(wasm-construction-atlas PRIVATE PNG::PNG)

    # Native replay embeds the original straight-alpha PNG and premultiplies it independently.
    add_custom_command(OUTPUT "${wasm_construction_atlas}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${wasm_construction_output}"
        COMMAND wasm-construction-atlas "${wasm_construction_atlas_source}" "${wasm_construction_atlas}"
        DEPENDS wasm-construction-atlas "${wasm_construction_atlas_source}"
        VERBATIM)

    hyprimate_add_wasm_package(wasm-construction
        OUTPUT_DIR "${wasm_construction_output}"
        MANIFEST "${wasm_construction_dir}/effect.json"
        INSTALL
        SOURCES
            "${wasm_construction_dir}/simulation.cpp"
            "${wasm_construction_models}/ConstructionSite.cpp"
            "${wasm_construction_models}/ConstructionCrew.cpp"
            "${wasm_construction_models}/ConstructionMotionSite.cpp"
            "${wasm_construction_models}/ConstructionMotionArt.cpp"
            "${wasm_construction_models}/ConstructionCraneArt.cpp"
            "${wasm_construction_models}/ConstructionPieceArt.cpp"
            "${wasm_construction_models}/studies/IntactTransport.cpp"
            "${wasm_construction_models}/studies/IntactTransportCarry.cpp"
            "${wasm_construction_models}/studies/IntactTransportCrane.cpp"
            "${wasm_construction_models}/studies/EdgeStretch.cpp"
            "${wasm_construction_models}/studies/PieceRelocation.cpp"
            "${wasm_construction_models}/ConstructionCloseSite.cpp"
            "${wasm_construction_models}/ConstructionCloseSource.cpp"
            "${wasm_construction_models}/ConstructionCloseArt.cpp"
            "${wasm_construction_models}/studies/RegionalClose.cpp"
            "${wasm_construction_models}/studies/RegionalCloseMesh.cpp"
        ASSETS
            "${wasm_construction_dir}/effect.json"
            "${wasm_construction_dir}/effect-close.json"
            "${wasm_construction_dir}/effect-crew-carry.json"
            "${wasm_construction_dir}/effect-resize.json"
            "${wasm_construction_dir}/effect-unified.json"
            "${wasm_construction_dir}/close.vert"
            "${wasm_construction_dir}/construction.vert"
            "${wasm_construction_dir}/construction.frag"
        GENERATED_ASSETS "${wasm_construction_atlas}"
        LINK_OPTIONS -Wl,--strip-all)
endif()
