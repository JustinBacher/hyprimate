# Move and Resize share an entry point and movement step; Open/Close replaces both.
set(cloth_move_entry effects/wasm-cloth/simulation.cpp)
set(cloth_shared_sources
    src/window/cloth/ClothSolver.cpp
    src/window/shared/SheetFrame.cpp)
set(cloth_shader_dir "${CMAKE_CURRENT_SOURCE_DIR}/effects/wasm-cloth-resize")
foreach(cloth_package IN ITEMS wasm-cloth wasm-cloth-resize wasm-cloth-transition)
    hyprimate_wasm_package_is_staged(${cloth_package} cloth_is_staged)
    if(cloth_is_staged)
        continue()
    endif()

    set(cloth_variant)
    if(cloth_package STREQUAL "wasm-cloth-transition")
        set(cloth_entry effects/wasm-cloth-transition/simulation.cpp)
        set(cloth_step src/window/cloth/ClothTransitionStep.cpp)
    else()
        set(cloth_entry ${cloth_move_entry})
        set(cloth_step src/window/cloth/ClothMovementStep.cpp)
        if(cloth_package STREQUAL "wasm-cloth-resize")
            set(cloth_variant VARIANT_SOURCE ${cloth_entry} VARIANT_OPTIONS -DHYPRIMATE_CLOTH_RESIZE)
        endif()
    endif()
    hyprimate_add_wasm_package(${cloth_package} INSTALL
        MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/effects/${cloth_package}/effect.json"
        SOURCES ${cloth_entry} ${cloth_step} ${cloth_shared_sources}
        ASSETS "${CMAKE_CURRENT_SOURCE_DIR}/effects/${cloth_package}/effect.json"
            "${cloth_shader_dir}/cloth.vert" "${cloth_shader_dir}/cloth.frag"
        # The WASM SSE shim is needed by the shared solver, not just the variant entry.
        COMPILE_OPTIONS -O2 -msimd128 -D__SSE2__=1 -ffp-contract=off -fno-math-errno
            "-I${CMAKE_CURRENT_SOURCE_DIR}/effects/wasm-cloth"
        LINK_OPTIONS -Wl,--strip-all -Wl,-z,stack-size=8388608 -Wl,--initial-memory=33554432
        ${cloth_variant})
endforeach()

hyprimate_wasm_package_is_staged(wasm-liquid liquid_is_staged)
if(NOT liquid_is_staged)
    set(liquid_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/effects/wasm-liquid")
    set(liquid_output_dir "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/wasm-liquid")
    set(liquid_index_generator "${liquid_source_dir}/generate-indices.py")
    set(liquid_indices "${liquid_output_dir}/surface-indices.u32le")
    add_custom_command(OUTPUT "${liquid_indices}"
        COMMAND "${Python3_EXECUTABLE}" "${liquid_index_generator}" "${liquid_indices}"
        DEPENDS "${liquid_index_generator}"
        VERBATIM)
    hyprimate_add_wasm_package(wasm-liquid INSTALL OUTPUT_DIR "${liquid_output_dir}"
        MANIFEST "${liquid_source_dir}/effect.json"
        SOURCES effects/wasm-liquid/simulation.cpp
            src/window/liquid/LiquidLifecycle.cpp
            src/window/liquid/LiquidMesh.cpp
            src/window/liquid/LiquidPose.cpp
            src/window/liquid/EdgeTransition.cpp
            src/window/shared/EdgeFrame.cpp
        ASSETS "${liquid_source_dir}/effect.json" "${liquid_source_dir}/liquid.vert"
            "${liquid_source_dir}/meniscus.frag" "${liquid_source_dir}/surface.frag"
        GENERATED_ASSETS "${liquid_indices}"
        COMPILE_OPTIONS -O3
        LINK_OPTIONS -Wl,--strip-all)
endif()
