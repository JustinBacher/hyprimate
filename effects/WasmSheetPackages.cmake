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
        COMPILE_OPTIONS -O2 -msimd128 -ffp-contract=off -fno-math-errno
        LINK_OPTIONS -Wl,--strip-all -Wl,-z,stack-size=524288 -Wl,--initial-memory=8388608
        ${cloth_variant})
endforeach()

hyprimate_wasm_package_is_staged(wasm-cloth-gpu cloth_gpu_staged)
if(NOT cloth_gpu_staged)
    set(gpu_source "${CMAKE_CURRENT_SOURCE_DIR}/effects/wasm-cloth-gpu")
    set(gpu_out "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/wasm-cloth-gpu")
    set(atlas "${gpu_out}/topology.u32le")
    add_executable(wasm-cloth-atlas EXCLUDE_FROM_ALL "${gpu_source}/atlas.cpp" ${cloth_shared_sources})
    target_include_directories(wasm-cloth-atlas PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(wasm-cloth-atlas PRIVATE -ffp-contract=off)
    add_custom_command(OUTPUT "${atlas}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${gpu_out}"
        COMMAND wasm-cloth-atlas "${atlas}"
        DEPENDS wasm-cloth-atlas VERBATIM)
    set(cloth_kernels reset seed_history air maxrow limit bend stretch tiles clusters
        contact publish playback surface checkpoint)
    list(TRANSFORM cloth_kernels PREPEND "${gpu_source}/")
    list(TRANSFORM cloth_kernels APPEND ".glsl")
    hyprimate_add_wasm_package(wasm-cloth-gpu INSTALL OUTPUT_DIR "${gpu_out}"
        MANIFEST "${gpu_source}/effect.json"
        SOURCES effects/wasm-cloth-gpu/simulation.cpp src/window/cloth/ClothMovementStep.cpp
        ASSETS "${gpu_source}/effect.json" "${gpu_source}/cloth.vert"
            "${cloth_shader_dir}/cloth.frag" ${cloth_kernels}
        GENERATED_ASSETS "${atlas}"
        COMPILE_OPTIONS -O2 -ffp-contract=off -fno-math-errno
        LINK_OPTIONS -Wl,--strip-all -Wl,-z,stack-size=524288 -Wl,--initial-memory=8388608)
endif()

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
