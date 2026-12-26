# Standalone package-author tools use the production runtime, without compositor headers.
# hyprimate-validate is offline-only: it links the shared shader-package-wasm
# preparation and a private static glslang for GLSL ES semantic checks. It
# never links EGL/GLES or shader-gles, and glslang never enters the plugin
# release graph (hyprimate.so).
if(BUILD_TESTING)
    set(_hyprimate_package_sdk_default ON)
else()
    set(_hyprimate_package_sdk_default OFF)
endif()
option(HYPRIMATE_BUILD_PACKAGE_SDK
    "Build offline package tools and fetch the pinned glslang/SPIRV-Cross toolchain"
    ${_hyprimate_package_sdk_default})

if(HYPRIMATE_BUILD_PACKAGE_SDK)
    # The private static toolchain enables SPIR-V output for future compiler clients.
    # The offline validator still links glslang only; neither compiler dependency
    # enters the runtime plugin link graph.
    include("${CMAKE_CURRENT_LIST_DIR}/../cmake/HyprimateShaderToolchain.cmake")
    hyprimate_fetch_shader_toolchain()
    if(NOT EXISTS "${HYPRIMATE_GLSLANG_SOURCE_DIR}/LICENSE.txt")
        message(FATAL_ERROR "Fetched glslang source has no LICENSE.txt at ${HYPRIMATE_GLSLANG_SOURCE_DIR}")
    endif()
    set(HYPRIMATE_GLSLANG_LICENSE "${HYPRIMATE_GLSLANG_SOURCE_DIR}/LICENSE.txt")
    # Known build-dir license artifact, so direct stage-package-sdk.cmake
    # callers (sdk/tests/{standalone,math-batch}.sh) need no extra path.
    # The full upstream LICENSE.txt is staged verbatim under this name;
    # tools/stage-package-sdk.cmake copies it into the SDK licenses directory.
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/licenses")
    file(COPY_FILE "${HYPRIMATE_GLSLANG_LICENSE}"
        "${CMAKE_CURRENT_BINARY_DIR}/licenses/glslang-LICENSE" ONLY_IF_DIFFERENT)

    add_executable(hyprimate-validate
        "${CMAKE_CURRENT_LIST_DIR}/validate.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/OfflineShaders.cpp")
    target_link_libraries(hyprimate-validate PRIVATE shader-package-wasm glslang glslang-default-resource-limits)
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

        # Offline shader validation regression test (no EGL/GLES context). WASM
        # packages are validated from their built copies, so building the
        # validator, the test's executable, builds them too.
        get_property(_hyprimate_built_packages GLOBAL PROPERTY HYPRIMATE_BUILT_PACKAGES)
        get_property(_hyprimate_built_package_targets GLOBAL PROPERTY HYPRIMATE_BUILT_PACKAGE_TARGETS)
        if(_hyprimate_built_package_targets)
            add_dependencies(hyprimate-validate ${_hyprimate_built_package_targets})
        endif()
        add_test(NAME offline-shader-validation
            COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_LIST_DIR}/tests/offline-validation.py"
                "$<TARGET_FILE:hyprimate-validate>"
                "${CMAKE_CURRENT_SOURCE_DIR}"
                ${_hyprimate_built_packages})
        # The build-tree validator carries only the staged $ORIGIN/../lib
        # RUNPATH; point the loader at the configured Wasmtime instead.
        file(REAL_PATH "${WASMTIME_LIBRARY}" _hyprimate_offline_wasmtime)
        get_filename_component(_hyprimate_offline_wasmtime_dir "${_hyprimate_offline_wasmtime}" DIRECTORY)
        set_tests_properties(offline-shader-validation PROPERTIES
            ENVIRONMENT "LD_LIBRARY_PATH=${_hyprimate_offline_wasmtime_dir}")
    endif()
endif()
