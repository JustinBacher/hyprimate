hyprimate_wasm_package_is_staged(liquid liquid_is_staged)
if(NOT liquid_is_staged)
    set(liquid_source_dir "${CMAKE_CURRENT_LIST_DIR}/liquid")
    set(liquid_output_dir "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/liquid")
    set(liquid_index_generator "${liquid_source_dir}/generate-indices.py")
    set(liquid_indices "${liquid_output_dir}/surface-indices.u32le")
    add_custom_command(OUTPUT "${liquid_indices}"
        COMMAND "${Python3_EXECUTABLE}" "${liquid_index_generator}" "${liquid_indices}"
        DEPENDS "${liquid_index_generator}"
        VERBATIM)
    hyprimate_add_wasm_package(liquid INSTALL OUTPUT_DIR "${liquid_output_dir}"
        MANIFEST "${liquid_source_dir}/effect.json"
        SOURCES effects/liquid/liquid/simulation.cpp
            effects/liquid/model/LiquidLifecycle.cpp
            effects/liquid/model/LiquidMesh.cpp
            effects/liquid/model/LiquidPose.cpp
            effects/liquid/model/EdgeTransition.cpp
            src/window/shared/EdgeFrame.cpp
        ASSETS "${liquid_source_dir}/effect.json" "${liquid_source_dir}/liquid.vert"
            "${liquid_source_dir}/meniscus.frag" "${liquid_source_dir}/surface.frag"
        GENERATED_ASSETS "${liquid_indices}"
        COMPILE_OPTIONS -O3
        LINK_OPTIONS -Wl,--strip-all)
endif()

if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)
    add_library(liquid-oracle STATIC
        effects/liquid/model/EdgeTransition.cpp
        effects/liquid/model/LiquidLifecycle.cpp
        effects/liquid/model/LiquidPose.cpp
        effects/liquid/model/LiquidMesh.cpp
    )
    target_include_directories(liquid-oracle PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/effects")
    target_link_libraries(liquid-oracle PUBLIC hyprimate-core)
endif()

if(BUILD_TESTING)
    add_executable(liquid-mesh-tests effects/liquid/tests/LiquidMeshTests.cpp)
    target_link_libraries(liquid-mesh-tests PRIVATE liquid-oracle)
    target_include_directories(liquid-mesh-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME liquid-mesh-tests COMMAND liquid-mesh-tests)

    add_executable(edge-transition-tests effects/liquid/tests/EdgeTransitionTests.cpp)
    target_link_libraries(edge-transition-tests PRIVATE liquid-oracle)
    target_include_directories(edge-transition-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME edge-transition-tests COMMAND edge-transition-tests)
endif()
