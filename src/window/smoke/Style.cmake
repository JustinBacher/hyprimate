if(BUILD_TESTING)
set(SMOKE_SHADER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/window/smoke/shaders)
set(SMOKE_SHADER_EMBEDDER ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_shaders.cmake)
add_custom_command(
    OUTPUT ${CONFIG_GENERATED_DIR}/smoke_shaders_generated.hpp
    COMMAND ${CMAKE_COMMAND}
            -DSTYLE=smoke
            -DSOURCE_DIR=${SMOKE_SHADER_DIR}
            -DOUTPUT=${CONFIG_GENERATED_DIR}/smoke_shaders_generated.hpp
            -DDEPFILE=${CONFIG_GENERATED_DIR}/smoke_shaders_generated.d
            -P ${SMOKE_SHADER_EMBEDDER}
    DEPENDS ${SMOKE_SHADER_EMBEDDER}
    DEPFILE ${CONFIG_GENERATED_DIR}/smoke_shaders_generated.d
    VERBATIM
)
add_custom_target(generate-smoke-shaders DEPENDS ${CONFIG_GENERATED_DIR}/smoke_shaders_generated.hpp)
if(TARGET clang-tidy-check)
    add_dependencies(clang-tidy-check generate-smoke-shaders)
endif()

    add_library(smoke-test-model STATIC src/window/smoke/Smoke.cpp src/window/smoke/SmokeTransit.cpp)
    target_link_libraries(smoke-test-model PUBLIC hyprimate-core)

    add_executable(smoke-tests src/window/smoke/tests/SmokeTests.cpp)
    target_link_libraries(smoke-tests PRIVATE smoke-test-model)
    target_include_directories(smoke-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME smoke-tests COMMAND smoke-tests)

    add_executable(smoke-material-tests
        src/window/smoke/tests/SmokeMaterialTests.cpp
        src/window/smoke/SmokeMaterial.cpp)
    add_dependencies(smoke-material-tests generate-smoke-shaders)
    target_include_directories(smoke-material-tests PRIVATE ${CONFIG_GENERATED_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(smoke-material-tests PRIVATE smoke-test-model PkgConfig::TEST_EGL gl-allocation-fault)
    foreach(call glGenTextures glDeleteTextures glGenFramebuffers glDeleteFramebuffers glFramebufferTexture2D glDrawArrays)
        target_link_options(smoke-material-tests PRIVATE "LINKER:--wrap=${call}")
    endforeach()
    add_test(NAME smoke-material-tests COMMAND smoke-material-tests)
    set_tests_properties(smoke-material-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")

    add_executable(smoke-visual-qualification EXCLUDE_FROM_ALL
        src/window/smoke/tests/SmokeVisualQualification.cpp
        src/window/smoke/SmokeMaterial.cpp)
    add_dependencies(smoke-visual-qualification generate-smoke-shaders)
    target_include_directories(smoke-visual-qualification PRIVATE
        ${CONFIG_GENERATED_DIR} ${CONFIG_SNAPSHOT_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(smoke-visual-qualification PRIVATE
        smoke-test-model PkgConfig::TEST_EGL gl-allocation-fault shader-gles shader-wasm)
    foreach(call glGenTextures glDeleteTextures glGenFramebuffers glDeleteFramebuffers
            glFramebufferTexture2D glDrawArrays)
        target_link_options(smoke-visual-qualification PRIVATE "LINKER:--wrap=${call}")
    endforeach()

    add_executable(smoke-package-replay EXCLUDE_FROM_ALL
        src/window/smoke/tests/SmokeMaterialTests.cpp
        src/window/smoke/SmokeMaterial.cpp)
    add_dependencies(smoke-package-replay generate-smoke-shaders)
    target_include_directories(smoke-package-replay PRIVATE ${CONFIG_GENERATED_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_definitions(smoke-package-replay PRIVATE HYPRIMATE_SMOKE_PACKAGE_REPLAY=1)
    target_link_libraries(smoke-package-replay PRIVATE smoke-test-model PkgConfig::TEST_EGL gl-allocation-fault shader-gles)
    foreach(call glGenTextures glDeleteTextures glGenFramebuffers glDeleteFramebuffers glFramebufferTexture2D glDrawArrays)
        target_link_options(smoke-package-replay PRIVATE "LINKER:--wrap=${call}")
    endforeach()

    hyprimate_wasm_package_is_staged(smoke smoke_replay_staged)
    set(smoke_replay_manifest "")
    if(smoke_replay_staged)
        set(smoke_replay_manifest "${HYPRIMATE_STAGED_SHADER_DIR}/smoke/effect.json")
    elseif(TARGET smoke-package AND NOT HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP)
        set(smoke_replay_manifest "${smoke_output_dir}/effect.json")
        add_dependencies(smoke-package-replay smoke-package)
    endif()

    if(smoke_replay_manifest)
        set_target_properties(smoke-package-replay PROPERTIES EXCLUDE_FROM_ALL FALSE)
        add_test(NAME smoke-stationary-close-tests
            COMMAND smoke-package-replay --package "${smoke_replay_manifest}" --stationary-close
                --experimental-pressure-iterations "${HYPRIMATE_SMOKE_PRESSURE_ITERATIONS}")
        set_tests_properties(smoke-stationary-close-tests PROPERTIES
            ENVIRONMENT "EGL_PLATFORM=surfaceless"
            SKIP_RETURN_CODE 77)
    endif()
endif()
