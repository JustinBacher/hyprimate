add_executable(gl-context-tests src/compositors/hyprland/gl/tests/GlContextTests.cpp)
target_include_directories(gl-context-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(gl-context-tests PRIVATE PkgConfig::TEST_EGL Threads::Threads)
add_test(NAME gl-context-tests COMMAND gl-context-tests)
set_tests_properties(gl-context-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")

add_executable(corner-radii-tests src/compositors/hyprland/window/tests/CornerRadiiTests.cpp)
target_include_directories(corner-radii-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME corner-radii-tests COMMAND corner-radii-tests)
