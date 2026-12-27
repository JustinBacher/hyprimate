hyprimate_wasm_package_is_staged(construction construction_staged)
if(NOT construction_staged)
    set(construction_dir "${CMAKE_CURRENT_LIST_DIR}/construction/construction")
    set(construction_models "${CMAKE_CURRENT_SOURCE_DIR}/src/window/construction")
    set(construction_output "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/construction")
    set(construction_atlas "${construction_output}/atlas.png")
    set(construction_atlas_source "${construction_models}/art/construction.png")

    add_executable(construction-atlas EXCLUDE_FROM_ALL "${construction_dir}/atlas.cpp")
    target_link_libraries(construction-atlas PRIVATE PNG::PNG)

    # Native replay embeds the original straight-alpha PNG and premultiplies it independently.
    add_custom_command(OUTPUT "${construction_atlas}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${construction_output}"
        COMMAND construction-atlas "${construction_atlas_source}" "${construction_atlas}"
        DEPENDS construction-atlas "${construction_atlas_source}"
        VERBATIM)

    hyprimate_add_wasm_package(construction
        OUTPUT_DIR "${construction_output}"
        MANIFEST "${construction_dir}/effect.json"
        INSTALL
        SOURCES
            "${construction_dir}/simulation.cpp"
            "${construction_models}/ConstructionSite.cpp"
            "${construction_models}/ConstructionCrew.cpp"
            "${construction_models}/ConstructionMotionSite.cpp"
            "${construction_models}/ConstructionMotionArt.cpp"
            "${construction_models}/ConstructionCraneArt.cpp"
            "${construction_models}/ConstructionPieceArt.cpp"
            "${construction_models}/studies/IntactTransport.cpp"
            "${construction_models}/studies/IntactTransportCarry.cpp"
            "${construction_models}/studies/IntactTransportCrane.cpp"
            "${construction_models}/studies/EdgeStretch.cpp"
            "${construction_models}/studies/PieceRelocation.cpp"
            "${construction_models}/ConstructionCloseSite.cpp"
            "${construction_models}/ConstructionCloseSource.cpp"
            "${construction_models}/ConstructionCloseArt.cpp"
            "${construction_models}/studies/RegionalClose.cpp"
            "${construction_models}/studies/RegionalCloseMesh.cpp"
        ASSETS
            "${construction_dir}/effect.json"
            "${construction_dir}/effect-close.json"
            "${construction_dir}/effect-crew-carry.json"
            "${construction_dir}/effect-resize.json"
            "${construction_dir}/effect-unified.json"
            "${construction_dir}/close.vert"
            "${construction_dir}/construction.vert"
            "${construction_dir}/construction.frag"
        GENERATED_ASSETS "${construction_atlas}"
        LINK_OPTIONS -Wl,--strip-all)
endif()
