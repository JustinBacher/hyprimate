set(paper_worker_source effects/wasm-paper-worker)
set(paper_resize_source effects/wasm-paper-resize)
set(paper_crumple_source effects/wasm-paper-crumple)
set(paper_generated_dir "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders")

hyprimate_wasm_package_is_staged(wasm-paper-worker paper_worker_staged)
hyprimate_wasm_package_is_staged(wasm-paper-resize paper_resize_staged)
hyprimate_wasm_package_is_staged(wasm-paper-crumple paper_crumple_staged)

if(NOT paper_worker_staged OR NOT paper_resize_staged)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(paper_index_name surface-indices.u32le)
    set(paper_index_generator "${CMAKE_CURRENT_SOURCE_DIR}/${paper_worker_source}/generate-indices.py")
    set(paper_index_source "${CMAKE_CURRENT_BINARY_DIR}/paper-assets/${paper_index_name}")
    add_custom_command(OUTPUT "${paper_index_source}"
        COMMAND "${Python3_EXECUTABLE}" "${paper_index_generator}" "${paper_index_source}"
        DEPENDS "${paper_index_generator}"
        VERBATIM)
    add_custom_target(paper-surface-indices DEPENDS "${paper_index_source}")

    foreach(paper_variant IN ITEMS worker resize)
        if(NOT paper_${paper_variant}_staged)
            set(paper_${paper_variant}_output "${paper_generated_dir}/wasm-paper-${paper_variant}")
            set(paper_${paper_variant}_indices "${paper_${paper_variant}_output}/${paper_index_name}")
            add_custom_command(OUTPUT "${paper_${paper_variant}_indices}"
                COMMAND "${CMAKE_COMMAND}" -E make_directory "${paper_${paper_variant}_output}"
                COMMAND "${CMAKE_COMMAND}" -E copy "${paper_index_source}" "${paper_${paper_variant}_indices}"
                DEPENDS "${paper_index_source}" paper-surface-indices
                VERBATIM)
        endif()
    endforeach()
endif()

set(paper_interaction_sources
    src/window/paper/PaperInteraction.cpp
    src/window/paper/PaperBounds.cpp)
set(paper_grid_shared_assets
    ${paper_worker_source}/paper-common.glsl
    ${paper_worker_source}/paper.vert
    ${paper_worker_source}/shadow-depth.frag
    ${paper_worker_source}/desktop-shadow.vert
    ${paper_worker_source}/desktop-shadow.frag)

if(NOT paper_worker_staged)
    hyprimate_add_wasm_package(wasm-paper-worker INSTALL
        MANIFEST "${paper_worker_source}/effect.json"
        OUTPUT_DIR "${paper_worker_output}"
        SOURCES ${paper_worker_source}/simulation.cpp ${paper_interaction_sources}
            ${HYPRIMATE_MUSL_MATH_SOURCES}
        ASSETS
            ${paper_worker_source}/effect.json
            ${paper_worker_source}/paper.frag
            ${paper_worker_source}/present.frag
            ${paper_worker_source}/shadow-depth.vert
            ${paper_grid_shared_assets}
        GENERATED_ASSETS "${paper_worker_indices}"
        INCLUDE_DIRS ${HYPRIMATE_MUSL_MATH_INCLUDE_DIR}
        COMPILE_OPTIONS -ffp-contract=off
        C_OPTIONS ${HYPRIMATE_MUSL_MATH_C_OPTIONS}
        LINK_OPTIONS -Wl,--strip-all)
endif()

if(NOT paper_resize_staged)
    hyprimate_add_wasm_package(wasm-paper-resize INSTALL
        MANIFEST "${paper_resize_source}/effect.json"
        OUTPUT_DIR "${paper_resize_output}"
        SOURCES ${paper_resize_source}/simulation.cpp ${paper_interaction_sources}
            ${HYPRIMATE_MUSL_MATH_SOURCES}
        ASSETS
            ${paper_resize_source}/effect.json
            ${paper_resize_source}/paper.frag
            ${paper_resize_source}/present.frag
            ${paper_resize_source}/shadow-depth.vert
            ${paper_grid_shared_assets}
        GENERATED_ASSETS "${paper_resize_indices}"
        INCLUDE_DIRS ${HYPRIMATE_MUSL_MATH_INCLUDE_DIR}
        COMPILE_OPTIONS -ffp-contract=off
        C_OPTIONS ${HYPRIMATE_MUSL_MATH_C_OPTIONS}
        LINK_OPTIONS -Wl,--strip-all)
endif()

# Paper Open replay and the install use the same crumple package, including staged overrides.
if(paper_crumple_staged)
    set(paper_open_package "${HYPRIMATE_STAGED_SHADER_DIR}/wasm-paper-crumple")
else()
    set(paper_open_package "${paper_generated_dir}/wasm-paper-crumple")
    set(paper_crumple_target_options -msimd128 -mbulk-memory -mnontrapping-fptoint)
    hyprimate_add_wasm_package(wasm-paper-crumple INSTALL
        MANIFEST "${paper_crumple_source}/effect.json"
        OUTPUT_DIR "${paper_open_package}"
        SOURCES
            ${paper_crumple_source}/simulation.cpp
            src/window/paper/PaperCrumple.cpp
            src/window/paper/PaperTopology.cpp
            src/window/paper/PaperContact.cpp
            ${paper_interaction_sources}
            ${HYPRIMATE_MUSL_MATH_SOURCES}
            src/window/paper/PaperRenderMesh.cpp
        ASSETS
            ${paper_crumple_source}/effect.json
            ${paper_crumple_source}/paper-common.glsl
            ${paper_crumple_source}/paper.vert
            ${paper_crumple_source}/shadow-depth.vert
            ${paper_crumple_source}/desktop-shadow.vert
            ${paper_worker_source}/paper.frag
            ${paper_worker_source}/shadow-depth.frag
            ${paper_worker_source}/desktop-shadow.frag
            ${paper_worker_source}/present.frag
        COMPILE_OPTIONS -O3 -fhosted -ffp-contract=off ${paper_crumple_target_options}
        C_OPTIONS ${HYPRIMATE_MUSL_MATH_C_OPTIONS}
        INCLUDE_DIRS ${HYPRIMATE_MUSL_MATH_INCLUDE_DIR}
        LINK_OPTIONS -Wl,--strip-all ${paper_crumple_target_options})
endif()
