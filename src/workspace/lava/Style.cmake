if(BUILD_TESTING)
    add_executable(lava-renderer-tests src/workspace/lava/tests/LavaRendererTests.cpp
        src/workspace/lava/tests/LavaRendererContractTests.cpp
        src/workspace/lava/LavaRenderer.cpp)
    target_include_directories(lava-renderer-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(lava-renderer-tests PRIVATE hyprimate-core PkgConfig::TEST_EGL)
    add_test(NAME lava-renderer-tests COMMAND lava-renderer-tests)
    set_tests_properties(lava-renderer-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")
    add_executable(lava-package-tests src/workspace/lava/tests/LavaPackageTests.cpp
        src/workspace/lava/tests/LavaRendererContractTests.cpp
        src/workspace/lava/LavaRenderer.cpp)
    target_include_directories(lava-package-tests PRIVATE tests)
    target_link_libraries(lava-package-tests PRIVATE hyprimate-core shader-gles PkgConfig::TEST_EGL)
    set(LAVA_MELT_PACKAGE "${CMAKE_CURRENT_SOURCE_DIR}/effects/lava/melt.json")
    set(LAVA_BURN_PACKAGE "${CMAKE_CURRENT_SOURCE_DIR}/effects/lava/burn-up.json")
    add_test(NAME lava-package-tests COMMAND lava-package-tests
        "${LAVA_MELT_PACKAGE}" "${LAVA_BURN_PACKAGE}")
    set_tests_properties(lava-package-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    add_test(NAME lava-package-es30-tests COMMAND lava-package-tests
        "${LAVA_MELT_PACKAGE}" "${LAVA_BURN_PACKAGE}" --package-only-es30)
    hyprimate_configure_es30_test(lava-package-es30-tests)
endif()
