add_executable(gpu-timer-tests src/perf/tests/GpuTimerTests.cpp src/perf/GpuTimer.cpp)
target_include_directories(gpu-timer-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(gpu-timer-tests PRIVATE PkgConfig::TEST_EGL Threads::Threads)
target_link_options(gpu-timer-tests PRIVATE "LINKER:--wrap=glGetIntegerv")
add_test(NAME gpu-timer-tests COMMAND gpu-timer-tests)
set_tests_properties(gpu-timer-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)

add_executable(raw-gl-state-tests src/gl/tests/RawGlStateTests.cpp)
target_include_directories(raw-gl-state-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(raw-gl-state-tests PRIVATE PkgConfig::TEST_EGL)
add_test(NAME raw-gl-state-tests COMMAND raw-gl-state-tests)
add_test(NAME raw-gl-state-es30-tests COMMAND raw-gl-state-tests --require-es30)
add_test(NAME raw-gl-state-indexed-extension-tests COMMAND raw-gl-state-tests --require-indexed-extension)
set_tests_properties(raw-gl-state-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")
hyprimate_configure_es30_test(raw-gl-state-es30-tests raw-gl-state-indexed-extension-tests)

add_executable(gles2-capabilities-tests src/gl/tests/Gles2CapabilitiesTests.cpp)
target_include_directories(gles2-capabilities-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME gles2-capabilities-tests COMMAND gles2-capabilities-tests)

add_executable(gles2-resources-tests src/gl/tests/Gles2ResourcesTests.cpp src/gl/Gles2Resources.cpp)
target_include_directories(gles2-resources-tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(gles2-resources-tests PRIVATE PkgConfig::TEST_EGL)
add_test(NAME gles2-resources-tests COMMAND gles2-resources-tests)
hyprimate_configure_software_egl_test(2.0 gles2-resources-tests)

add_executable(gles2-texture-atlas-tests src/gl/tests/Gles2TextureAtlasTests.cpp src/gl/Gles2TextureAtlas.cpp)
target_include_directories(gles2-texture-atlas-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(gles2-texture-atlas-tests PRIVATE gles2-volume-atlas PkgConfig::TEST_EGL)
add_test(NAME gles2-texture-atlas-tests COMMAND gles2-texture-atlas-tests)
add_test(NAME gles2-texture-atlas-es2-tests COMMAND gles2-texture-atlas-tests --atlas-es2)
hyprimate_configure_software_egl_test(2.0 gles2-texture-atlas-es2-tests)
add_test(NAME gles2-texture-atlas-compare-tests COMMAND gles2-texture-atlas-tests --compare)
hyprimate_configure_es30_test(gles2-texture-atlas-compare-tests)

add_executable(gles2-shader-cache-tests
    src/shader/tests/Gles2ShaderCacheTests.cpp src/shader/Gles2ShaderCache.cpp)
target_include_directories(gles2-shader-cache-tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(gles2-shader-cache-tests PRIVATE picosha2)
add_test(NAME gles2-shader-cache-tests COMMAND gles2-shader-cache-tests)

add_executable(gl-storage-tests src/gl/tests/GlStorageTests.cpp)
target_include_directories(gl-storage-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(gl-storage-tests PRIVATE PkgConfig::TEST_EGL)
add_test(NAME gl-storage-tests COMMAND gl-storage-tests)
set_tests_properties(gl-storage-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")

add_executable(gl-context-tests src/compositors/hyprland/gl/tests/GlContextTests.cpp)
target_include_directories(gl-context-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(gl-context-tests PRIVATE PkgConfig::TEST_EGL Threads::Threads)
add_test(NAME gl-context-tests COMMAND gl-context-tests)
set_tests_properties(gl-context-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")

add_executable(close-source-crop-tests src/gl/tests/CloseSourceCropTests.cpp)
target_include_directories(close-source-crop-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(close-source-crop-tests PRIVATE PkgConfig::TEST_EGL)
add_test(NAME close-source-crop-tests COMMAND close-source-crop-tests)
set_tests_properties(close-source-crop-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
if(SHADER_MESA_EGL_VENDOR_JSON)
    set_property(TEST close-source-crop-tests APPEND PROPERTY
        ENVIRONMENT "__EGL_VENDOR_LIBRARY_FILENAMES=${SHADER_MESA_EGL_VENDOR_JSON}" "LIBGL_ALWAYS_SOFTWARE=true")
endif()
