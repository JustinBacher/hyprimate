if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)
    add_library(rotation-oracle STATIC
        src/workspace/rotation/RotationGeometry.cpp)
    target_link_libraries(rotation-oracle PUBLIC hyprimate-core)
endif()

if(BUILD_TESTING)
    add_executable(rotation-geometry-tests src/workspace/rotation/tests/RotationGeometryTests.cpp)
    target_link_libraries(rotation-geometry-tests PRIVATE rotation-oracle)
    target_include_directories(rotation-geometry-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME rotation-geometry-tests COMMAND rotation-geometry-tests)

    add_executable(rotation-renderer-tests src/workspace/rotation/tests/RotationRendererTests.cpp
        src/workspace/rotation/RotationRenderer.cpp)
    target_include_directories(rotation-renderer-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(rotation-renderer-tests PRIVATE rotation-oracle PkgConfig::TEST_EGL)
    add_test(NAME rotation-renderer-tests COMMAND rotation-renderer-tests)
    set_tests_properties(rotation-renderer-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")

    add_executable(rotation-package-tests src/workspace/rotation/tests/RotationPackageTests.cpp
        src/workspace/rotation/RotationRenderer.cpp)
    target_compile_definitions(rotation-package-tests PRIVATE
        HYPRIMATE_ROTATION_PACKAGE="${CMAKE_CURRENT_SOURCE_DIR}/effects/rotation/effect.json")
    target_include_directories(rotation-package-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(rotation-package-tests PRIVATE rotation-oracle shader-gles PkgConfig::TEST_EGL)
    add_test(NAME rotation-package-tests COMMAND rotation-package-tests)
    set_tests_properties(rotation-package-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless"
        SKIP_RETURN_CODE 77)
    add_test(NAME rotation-package-es30-tests COMMAND rotation-package-tests --require-es30)
    hyprimate_configure_es30_test(rotation-package-es30-tests)
endif()
