if(BUILD_TESTING)
    add_executable(lava-package-tests src/workspace/lava/tests/LavaPackageTests.cpp)
    target_compile_definitions(lava-package-tests PRIVATE
        HYPRIMATE_LAVA_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/workspace/lava/tests/golden")
    target_include_directories(lava-package-tests PRIVATE tests)
    target_link_libraries(lava-package-tests PRIVATE hyprimate-core shader-gles PkgConfig::TEST_EGL PNG::PNG)
    set(LAVA_MELT_PACKAGE "${CMAKE_CURRENT_SOURCE_DIR}/effects/lava/melt.json")
    set(LAVA_BURN_PACKAGE "${CMAKE_CURRENT_SOURCE_DIR}/effects/lava/burn-up.json")
    add_test(NAME lava-package-tests COMMAND lava-package-tests
        "${LAVA_MELT_PACKAGE}" "${LAVA_BURN_PACKAGE}")
    set_tests_properties(lava-package-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    add_test(NAME lava-package-es30-tests COMMAND lava-package-tests
        "${LAVA_MELT_PACKAGE}" "${LAVA_BURN_PACKAGE}" --require-es30)
    hyprimate_configure_es30_test(lava-package-es30-tests)
    add_test(NAME lava-package-context-recreate-tests COMMAND lava-package-tests
        "${LAVA_MELT_PACKAGE}" "${LAVA_BURN_PACKAGE}" --context-recreate)
    set_tests_properties(lava-package-context-recreate-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
endif()
