if(BUILD_TESTING)
    add_library(smoke-test-model STATIC src/window/smoke/Smoke.cpp src/window/smoke/SmokeTransit.cpp)
    target_link_libraries(smoke-test-model PUBLIC hyprimate-core)

    add_executable(smoke-tests src/window/smoke/tests/SmokeTests.cpp)
    target_link_libraries(smoke-tests PRIVATE smoke-test-model)
    target_include_directories(smoke-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME smoke-tests COMMAND smoke-tests)

    hyprimate_wasm_package_is_staged(smoke smoke_package_staged)
    set(smoke_package_manifest "")
    if(smoke_package_staged)
        set(smoke_package_manifest "${HYPRIMATE_STAGED_SHADER_DIR}/smoke/effect.json")
    elseif(TARGET smoke-package AND NOT HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP)
        set(smoke_package_manifest "${smoke_output_dir}/effect.json")
    endif()

    add_executable(smoke-package-tests
        src/window/smoke/tests/SmokePackageTests.cpp)
    target_compile_definitions(smoke-package-tests PRIVATE
        HYPRIMATE_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/window/smoke/tests/golden")
    target_include_directories(smoke-package-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(smoke-package-tests PRIVATE
        smoke-test-model shader-gles PkgConfig::TEST_EGL PNG::PNG)

    if(smoke_package_manifest)
        if(TARGET smoke-package AND NOT smoke_package_staged)
            add_dependencies(smoke-package-tests smoke-package)
        endif()
        add_test(NAME smoke-package-tests
            COMMAND smoke-package-tests "${smoke_package_manifest}"
                --experimental-pressure-iterations "${HYPRIMATE_SMOKE_PRESSURE_ITERATIONS}")
        add_test(NAME smoke-package-es30-tests
            COMMAND smoke-package-tests "${smoke_package_manifest}"
                --require-es30
                --experimental-pressure-iterations "${HYPRIMATE_SMOKE_PRESSURE_ITERATIONS}")
        set_tests_properties(smoke-package-tests PROPERTIES
            ENVIRONMENT "EGL_PLATFORM=surfaceless"
            SKIP_RETURN_CODE 77)
        hyprimate_configure_es30_test(smoke-package-es30-tests)
    endif()
endif()
