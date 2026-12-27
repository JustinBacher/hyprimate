# Compositor-independent GLES compute runtime and offscreen tests.
add_library(compute-source STATIC src/compute/KernelSource.cpp)
target_include_directories(compute-source PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(compute-source PRIVATE hyprimate-plugin-options)
add_library(compute-gles STATIC
    src/compute/Device.cpp
    src/compute/FieldStorage.cpp
    src/compute/Gles2Compute.cpp
    src/compute/NativeBackend.cpp
    src/compute/SlibsBackend.cpp)
target_link_libraries(compute-gles PUBLIC compute-source PkgConfig::GLES)
target_link_libraries(compute-gles PRIVATE hyprimate-plugin-options gles2-sidecar-loader)

if(BUILD_TESTING)
    add_executable(compute-example sdk/examples/compute/main.cpp)
    target_link_libraries(compute-example PRIVATE compute-gles PkgConfig::TEST_EGL)
    target_include_directories(compute-example PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME compute-example COMMAND compute-example)
    set_tests_properties(compute-example PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")

    add_executable(compute-tests src/compute/tests/ComputeTests.cpp)
    target_link_libraries(compute-tests PRIVATE compute-gles PkgConfig::TEST_EGL)
    target_link_options(compute-tests PRIVATE
        "LINKER:--wrap=glCreateShader"
        "LINKER:--wrap=glTexStorage2D")
    target_include_directories(compute-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME compute-tests COMMAND compute-tests)
    set_tests_properties(compute-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    add_test(NAME compute-es30-tests COMMAND compute-tests --require-es30)
    add_test(NAME compute-es31-tests COMMAND compute-tests --require-es31)
    add_test(NAME compute-es30-no-float-tests COMMAND compute-tests --require-es30 --without-float-render)
    hyprimate_configure_es30_test(compute-es30-tests compute-es30-no-float-tests)
    hyprimate_configure_software_egl_test(3.1 compute-es31-tests)
    set_property(TEST compute-es30-no-float-tests APPEND PROPERTY ENVIRONMENT
        "MESA_EXTENSION_OVERRIDE=-GL_EXT_color_buffer_float -GL_EXT_color_buffer_half_float")

    add_executable(gles2-compute-tests src/compute/tests/Gles2ComputeTests.cpp)
    target_link_libraries(gles2-compute-tests PRIVATE compute-gles PkgConfig::TEST_EGL)
    target_link_options(gles2-compute-tests PRIVATE "LINKER:--wrap=glGetShaderPrecisionFormat")
    target_include_directories(gles2-compute-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    set(GLES2_COMPUTE_REF "${CMAKE_CURRENT_BINARY_DIR}/gles2-compute-ref.bin")
    add_test(NAME gles2-compute-es31-ref COMMAND gles2-compute-tests --ref "${GLES2_COMPUTE_REF}" --suite float)
    hyprimate_configure_software_egl_test(3.1 gles2-compute-es31-ref)
    add_test(NAME gles2-compute-tests COMMAND gles2-compute-tests --parity "${GLES2_COMPUTE_REF}" --suite float)
    # The ES 2.0 lane compares against bytes the ES 3.1 lane writes; a fixture
    # makes the reference run whenever the parity test is selected.
    set_tests_properties(gles2-compute-es31-ref PROPERTIES FIXTURES_SETUP gles2-compute-reference)
    set_tests_properties(gles2-compute-tests PROPERTIES FIXTURES_REQUIRED gles2-compute-reference)
    hyprimate_configure_software_egl_test(2.0 gles2-compute-tests)

    add_executable(compute-bench src/compute/tests/ComputeBench.cpp)
    target_link_libraries(compute-bench PRIVATE compute-gles PkgConfig::TEST_EGL)
    target_include_directories(compute-bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_definitions(compute-bench PRIVATE
        HYPRIMATE_SHADER_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/sdk/examples/shaders")
endif()
