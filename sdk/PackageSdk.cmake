# Standalone package-author tools use the production runtime, without compositor headers.
if(TARGET PkgConfig::TEST_EGL)
    set(package_sdk_egl PkgConfig::TEST_EGL)
else()
    pkg_check_modules(PACKAGE_SDK_EGL REQUIRED IMPORTED_TARGET egl)
    set(package_sdk_egl PkgConfig::PACKAGE_SDK_EGL PkgConfig::GLES)
endif()

add_executable(hyprimate-validate "${CMAKE_CURRENT_LIST_DIR}/validate.cpp")
target_include_directories(hyprimate-validate PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
target_link_libraries(hyprimate-validate PRIVATE shader-gles ${package_sdk_egl})
# The staged copy must not search the original build's Wasmtime installation.
set_target_properties(hyprimate-validate PROPERTIES
    BUILD_WITH_INSTALL_RPATH TRUE
    INSTALL_RPATH "$ORIGIN/../lib"
    INSTALL_RPATH_USE_LINK_PATH FALSE)

set(HYPRIMATE_SDK_DEST "${CMAKE_CURRENT_BINARY_DIR}/package-sdk" CACHE PATH
    "Destination of the hyprimate-package-sdk staging target")
set(HYPRIMATE_SDK_WASMTIME_LICENSE "" CACHE FILEPATH
    "Wasmtime license to stage if it is not at the root of its C API SDK")
add_custom_target(hyprimate-package-sdk
    COMMAND ${CMAKE_COMMAND}
        "-DDEST=${HYPRIMATE_SDK_DEST}"
        "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        "-DVALIDATOR=$<TARGET_FILE:hyprimate-validate>"
        "-DWASMTIME_LIBRARY=${WASMTIME_LIBRARY}"
        "-DWASMTIME_LICENSE=${HYPRIMATE_SDK_WASMTIME_LICENSE}"
        "-DCMAKE_READELF=${CMAKE_READELF}"
        -P "${CMAKE_CURRENT_LIST_DIR}/../tools/stage-package-sdk.cmake"
    DEPENDS hyprimate-validate
    VERBATIM)

if(BUILD_TESTING)
    add_executable(package-sdk-worker-proof "${CMAKE_CURRENT_LIST_DIR}/tests/worker-proof.cpp")
    target_link_libraries(package-sdk-worker-proof PRIVATE shader-package shader-wasm)

    add_executable(package-sdk-math-batch-proof "${CMAKE_CURRENT_LIST_DIR}/tests/math-batch-proof.cpp")
    target_link_libraries(package-sdk-math-batch-proof PRIVATE shader-wasm)
    add_dependencies(package-sdk-math-batch-proof hyprimate-validate)

    # CTest runs the proof, not a build. This target is for focused test builds.
    add_custom_target(package-sdk-test-dependencies)
    add_dependencies(package-sdk-test-dependencies hyprimate-validate
        package-sdk-worker-proof shader-wasm-package-tests compute-package-example-tests)
    add_test(NAME package-sdk-standalone
        COMMAND ${CMAKE_COMMAND} -E env
            "BUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            "WASI_SDK_PATH=$ENV{WASI_SDK_PATH}"
            "WASMTIME_LIBRARY=${WASMTIME_LIBRARY}"
            "WASMTIME_LICENSE=${HYPRIMATE_SDK_WASMTIME_LICENSE}"
            "VALIDATOR=$<TARGET_FILE:hyprimate-validate>"
            "WORKER_PROOF=$<TARGET_FILE:package-sdk-worker-proof>"
            "WASM_PACKAGE_TESTS=$<TARGET_FILE:shader-wasm-package-tests>"
            "COMPUTE_PACKAGE_TESTS=$<TARGET_FILE:compute-package-example-tests>"
            bash "${CMAKE_CURRENT_LIST_DIR}/tests/standalone.sh")
    set_tests_properties(package-sdk-standalone PROPERTIES SKIP_RETURN_CODE 77)
    if(SHADER_MESA_EGL_VENDOR_JSON)
        set_property(TEST package-sdk-standalone PROPERTY ENVIRONMENT
            "__EGL_VENDOR_LIBRARY_FILENAMES=${SHADER_MESA_EGL_VENDOR_JSON}")
    endif()
endif()
