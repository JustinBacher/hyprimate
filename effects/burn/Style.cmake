hyprimate_wasm_package_is_staged(burn burn_is_staged)
if(NOT burn_is_staged)
    set(burn_source "${CMAKE_CURRENT_LIST_DIR}/burn")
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
            effects/burn/model/BurnDynamics.cpp
            effects/burn/model/BurnGround.cpp
            effects/burn/model/BurnGroundMovement.cpp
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

hyprimate_wasm_package_is_staged(burn-v2 burn_v2_is_staged)
if(NOT burn_v2_is_staged)
    set(burn_v2_source "${CMAKE_CURRENT_LIST_DIR}/burn-v2")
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

if(BUILD_TESTING)
    add_library(burn-oracle STATIC
        effects/burn/model/BurnDynamics.cpp
        effects/burn/model/BurnGround.cpp
        effects/burn/model/BurnGroundMovement.cpp)
    target_include_directories(burn-oracle PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/effects")
    target_link_libraries(burn-oracle PUBLIC hyprimate-core)

    foreach(kind IN ITEMS Dynamics Ground)
        string(TOLOWER "${kind}" target)
        add_executable(burn-${target}-tests effects/burn/tests/Burn${kind}Tests.cpp)
        target_include_directories(burn-${target}-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        target_link_libraries(burn-${target}-tests PRIVATE burn-oracle)
        add_test(NAME burn-${target}-tests COMMAND burn-${target}-tests)
    endforeach()
    add_executable(burn-ground-routed-tests effects/burn/tests/BurnGroundRoutedTests.cpp)
    target_include_directories(burn-ground-routed-tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")
    target_link_libraries(burn-ground-routed-tests PRIVATE burn-oracle)
    add_test(NAME burn-ground-routed-tests COMMAND burn-ground-routed-tests)

    add_executable(shader-burn-ground-package-replay EXCLUDE_FROM_ALL
        effects/burn/tests/BurnGroundPackageReplay.cpp)
    target_link_libraries(shader-burn-ground-package-replay PRIVATE
        shader-gles burn-oracle PkgConfig::TEST_EGL)
    target_include_directories(shader-burn-ground-package-replay PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")
    add_executable(shader-burn-v2-package-replay EXCLUDE_FROM_ALL
        effects/burn/tests/BurnV2PackageReplay.cpp)
    target_link_libraries(shader-burn-v2-package-replay PRIVATE
        shader-gles burn-oracle PkgConfig::TEST_EGL)
    target_include_directories(shader-burn-v2-package-replay PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")
    add_executable(shader-burn-v2-ground-package-replay EXCLUDE_FROM_ALL
        effects/burn/tests/BurnV2GroundPackageReplay.cpp)
    target_link_libraries(shader-burn-v2-ground-package-replay PRIVATE
        shader-gles burn-oracle PkgConfig::TEST_EGL)
    target_include_directories(shader-burn-v2-ground-package-replay PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")

    hyprimate_wasm_package_is_staged(burn burn_test_staged)
    set(burn_test_manifest "")
    if(burn_test_staged)
        set(burn_test_manifest "${HYPRIMATE_STAGED_SHADER_DIR}/burn/effect.json")
    elseif(TARGET burn-package)
        set(burn_test_manifest "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/burn/effect.json")
    endif()
    if(burn_test_manifest)
        add_executable(burn-package-tests effects/burn/tests/BurnPackageTests.cpp)
        if(TARGET burn-package)
            add_dependencies(burn-package-tests burn-package)
        endif()
        target_include_directories(burn-package-tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/tests"
            "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")
        target_compile_definitions(burn-package-tests PRIVATE
            BURN_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/effects/burn/tests/golden")
        target_link_libraries(burn-package-tests PRIVATE
            shader-gles burn-oracle PkgConfig::TEST_EGL PNG::PNG)
        add_test(NAME burn-package-tests COMMAND burn-package-tests "${burn_test_manifest}")
        set_tests_properties(burn-package-tests PROPERTIES
            ENVIRONMENT "EGL_PLATFORM=surfaceless"
            SKIP_RETURN_CODE 77)
        add_test(NAME burn-package-es30-tests
            COMMAND burn-package-tests "${burn_test_manifest}" --require-es30)
        hyprimate_configure_es30_test(burn-package-es30-tests)
    endif()
endif()
