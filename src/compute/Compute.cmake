# Compositor-independent GLES compute runtime and offscreen tests.
add_library(compute-source STATIC src/compute/KernelSource.cpp)
target_include_directories(compute-source PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_library(compute-gles STATIC
    src/compute/Device.cpp
    src/compute/FieldStorage.cpp
    src/compute/NativeBackend.cpp
    src/compute/SlibsBackend.cpp)
target_link_libraries(compute-gles PUBLIC compute-source PkgConfig::GLES)
foreach(target compute-source compute-gles)
    target_compile_options(${target} PRIVATE -frtti $<$<CXX_COMPILER_ID:GNU>:-fno-gnu-unique>)
endforeach()

if(BUILD_TESTING)
    add_executable(compute-example examples/compute/main.cpp)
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
    set_tests_properties(compute-es30-tests compute-es30-no-float-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless;MESA_GLES_VERSION_OVERRIDE=3.0;LIBGL_ALWAYS_SOFTWARE=true"
        SKIP_RETURN_CODE 77)
    set_tests_properties(compute-es31-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless;MESA_GLES_VERSION_OVERRIDE=3.1;LIBGL_ALWAYS_SOFTWARE=true"
        SKIP_RETURN_CODE 77)
    set_property(TEST compute-es30-no-float-tests APPEND PROPERTY ENVIRONMENT
        "MESA_EXTENSION_OVERRIDE=-GL_EXT_color_buffer_float -GL_EXT_color_buffer_half_float")
    if(SHADER_MESA_EGL_VENDOR_JSON)
        set_property(TEST compute-es30-tests compute-es31-tests compute-es30-no-float-tests
            APPEND PROPERTY ENVIRONMENT "__EGL_VENDOR_LIBRARY_FILENAMES=${SHADER_MESA_EGL_VENDOR_JSON}")
    endif()

    add_executable(compute-bench src/compute/tests/ComputeBench.cpp)
    target_link_libraries(compute-bench PRIVATE compute-gles PkgConfig::TEST_EGL)
    target_include_directories(compute-bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_definitions(compute-bench PRIVATE
        HYPRIMATE_SHADER_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/examples/shaders")
endif()
