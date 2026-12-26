if(BUILD_TESTING)
    add_executable(cube-package-tests src/workspace/cube/tests/CubePackageTests.cpp)
    target_include_directories(cube-package-tests PRIVATE tests)
    target_compile_definitions(cube-package-tests PRIVATE
        CUBE_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/workspace/cube/tests/golden")
    target_link_libraries(cube-package-tests PRIVATE
        shader-gles hyprimate-core PkgConfig::TEST_EGL PNG::PNG)
    set(CUBE_PACKAGE "${CMAKE_CURRENT_SOURCE_DIR}/effects/cube/effect.json")
    add_test(NAME cube-package-tests COMMAND cube-package-tests "${CUBE_PACKAGE}")
    set_tests_properties(cube-package-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    add_test(NAME cube-package-es30-tests COMMAND cube-package-tests "${CUBE_PACKAGE}" --require-es30)
    hyprimate_configure_es30_test(cube-package-es30-tests)
endif()
