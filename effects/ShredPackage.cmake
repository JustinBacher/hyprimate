hyprimate_wasm_package_is_staged(shred shred_is_staged)
if(NOT shred_is_staged)
    set(shred_source "${CMAKE_CURRENT_LIST_DIR}/shred")
    set(shred_output "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/shred")

    hyprimate_add_wasm_package(shred OUTPUT_DIR "${shred_output}" INSTALL
        MANIFEST "${shred_source}/effect.json"
        SOURCES "${shred_source}/simulation.cpp"
        INCLUDE_DIRS src sdk/include
        LINK_OPTIONS -Wl,--strip-all
        ASSETS
            "${shred_source}/effect.json"
            "${shred_source}/shred.vert"
            "${shred_source}/shred.frag")
endif()
