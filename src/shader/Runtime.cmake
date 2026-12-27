# Compositor-independent shader package semantics, GLES execution runtime, first-party WASM packages, and tests.
include(GNUInstallDirs)
set(HYPRIMATE_BUNDLED_SHADER_DIR "${CMAKE_INSTALL_FULL_DATADIR}/hyprimate/shaders")
set(HYPRIMATE_STAGED_SHADER_DIR "" CACHE PATH
    "Directory containing explicitly staged first-party WASM shader packages")

include("${CMAKE_CURRENT_SOURCE_DIR}/tools/WasmPackages.cmake")
if(NOT Python3_Interpreter_FOUND)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
endif()

# Build installable packages even when no compositor plugin is enabled.
add_custom_target(hyprimate-packages ALL)

# Checked-in packages contain their complete runtime assets. Generated guests are
# built below unless an explicitly staged copy supplies them.
set(bundled_shader_packages
    compute-particles compute-stencil cube depth diffusion environment-emitter
    fade lava motion particles planet-hop private-blend reactive-burn
    reactive-water refraction rotation wallpaper workspace workspace-stack)
set(nested_bundled_shader_packages cube lava planet-hop rotation)
foreach(package IN LISTS bundled_shader_packages)
    hyprimate_installed_package_dir("${package}" installed_dir)
    if(package IN_LIST nested_bundled_shader_packages)
        set(package_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/effects/${package}/${package}")
    else()
        set(package_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/sdk/examples/shaders/${package}")
    endif()
    install(DIRECTORY "${package_source_dir}/"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/hyprimate/shaders/${installed_dir}"
        COMPONENT shader-packages
        FILES_MATCHING PATTERN "*.json" PATTERN "*.frag" PATTERN "*.vert"
        PATTERN "*.glsl" PATTERN "*.u32le" PATTERN "*.png")
    if(package IN_LIST nested_bundled_shader_packages AND
       EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/effects/${package}/config.json")
        install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/effects/${package}/config.json"
            DESTINATION "${CMAKE_INSTALL_DATADIR}/hyprimate/shaders/${installed_dir}"
            COMPONENT shader-packages)
    endif()
endforeach()
# These effects are made of several packages; the directory itself holds their options.
foreach(effect cloth paper)
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/effects/${effect}/config.json"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/hyprimate/shaders/${effect}"
        COMPONENT shader-packages)
endforeach()
# musl math ships inside paper and swarm WASM packages, not as a runtime musl library.
install(FILES "${musl_SOURCE_DIR}/COPYRIGHT" DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/hyprimate" RENAME "musl-COPYRIGHT")
if(HYPRIMATE_STAGED_SHADER_DIR)
    set(staged_shader_count 0)
    if(EXISTS "${HYPRIMATE_STAGED_SHADER_DIR}/swarm")
        message(FATAL_ERROR "swarm is built from the checked-in source and cannot be externally staged")
    endif()
    foreach(package bubble burn claw cloth-gpu cloth-resize cloth-transition construction liquid
            paper-crumple paper-resize paper-worker smoke)
        set(staged "${HYPRIMATE_STAGED_SHADER_DIR}/${package}")
        if(EXISTS "${staged}")
            if(NOT EXISTS "${staged}/effect.json" OR NOT EXISTS "${staged}/simulation.wasm")
                message(FATAL_ERROR "Incomplete staged shader package: ${staged}")
            endif()
            hyprimate_installed_package_dir("${package}" installed_dir)
            install(DIRECTORY "${staged}/" DESTINATION "${CMAKE_INSTALL_DATADIR}/hyprimate/shaders/${installed_dir}"
                COMPONENT shader-packages)
            set_property(GLOBAL APPEND PROPERTY HYPRIMATE_BUILT_PACKAGES "${package}=${staged}")
            if(NOT package STREQUAL "claw")
                set_property(TARGET hyprimate-packages APPEND PROPERTY
                    HYPRIMATE_GENERATED_SHADER_CHECKS "${package}=")
            endif()
            math(EXPR staged_shader_count "${staged_shader_count} + 1")
        endif()
    endforeach()
    if(staged_shader_count EQUAL 0)
        message(FATAL_ERROR "No first-party shader packages in ${HYPRIMATE_STAGED_SHADER_DIR}")
    endif()
endif()

# Package semantics and GLES execution have no compositor or EGL dependency.
add_library(shader-package STATIC src/shader/Package.cpp src/shader/PackageSelection.cpp src/shader/EffectCatalog.cpp src/shader/EffectSetup.cpp src/shader/RegisteredEffects.cpp src/shader/ShaderSource.cpp src/shader/PackageValidation.cpp)
target_include_directories(shader-package PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
target_include_directories(shader-package PRIVATE ${CONFIG_SNAPSHOT_DIR})
target_compile_definitions(shader-package PRIVATE HYPRIMATE_BUNDLED_SHADER_DIR="${HYPRIMATE_BUNDLED_SHADER_DIR}")
target_link_libraries(shader-package PRIVATE PNG::PNG nlohmann_json::nlohmann_json compute-source hyprimate-plugin-options)

add_library(shader-package-wasm STATIC src/shader/PackageWasm.cpp)
target_include_directories(shader-package-wasm PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
target_link_libraries(shader-package-wasm PUBLIC shader-package shader-wasm)

add_library(shader-gles STATIC
    src/shader/GlesRuntime.cpp
    src/shader/GlesWindowLifecycle.cpp
    src/shader/GlesState.cpp
    src/shader/GlesProgram.cpp
    src/shader/GlesInstanceStorage.cpp
    src/shader/GlesContinuationState.cpp)
target_include_directories(shader-gles PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
target_link_libraries(shader-gles PUBLIC shader-package compute-gles)

if(HYPRIMATE_WORKER_RECEIPT_MARKER)
    target_compile_definitions(shader-gles PRIVATE HYPRIMATE_WORKER_RECEIPT_MARKER=1)
endif()
if(HYPRIMATE_DIAGNOSTICS)
    target_compile_definitions(shader-gles PRIVATE HYPRIMATE_DIAGNOSTICS=1 HYPRIMATE_CONTINUATION_COST_DIAGNOSTICS=1)
endif()
if(BUILD_TESTING AND HYPRIMATE_CONTINUATION_WITNESS)
    target_compile_definitions(shader-gles PRIVATE HYPRIMATE_WORKER_TIMING_TRACE=1)
endif()

target_sources(shader-gles PRIVATE
    src/shader/GlesWasm.cpp
    src/shader/ContinuationConsumer.cpp
    src/shader/Gles2InstanceExecution.cpp
    src/shader/Gles2RasterExecution.cpp
    src/shader/Gles2RasterTargets.cpp
    src/gl/Gles2Resources.cpp
    src/gl/Gles2TextureAtlas.cpp)
target_link_libraries(shader-gles PRIVATE shader-wasm shader-package-wasm hyprimate-plugin-options
    gles2-sidecar-loader gles2-volume-atlas)

option(HYPRIMATE_INSTALL_GLES2_COMPAT "Install the optional GLES 2.0 compatibility sidecar" OFF)
set(_hyprimate_build_gles2_compiler_default ${BUILD_TESTING})
if(HYPRIMATE_INSTALL_GLES2_COMPAT)
    set(_hyprimate_build_gles2_compiler_default ON)
endif()
option(HYPRIMATE_BUILD_GLES2_COMPILER
    "Build the isolated GLES2 shader compiler (not linked into hyprimate.so)" ${_hyprimate_build_gles2_compiler_default})
if(HYPRIMATE_INSTALL_GLES2_COMPAT AND NOT HYPRIMATE_BUILD_GLES2_COMPILER)
    message(FATAL_ERROR "HYPRIMATE_INSTALL_GLES2_COMPAT requires HYPRIMATE_BUILD_GLES2_COMPILER=ON")
endif()
if(BUILD_TESTING OR HYPRIMATE_BUILD_GLES2_COMPILER)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PicoSHA2.cmake")
endif()
add_library(gles2-volume-atlas STATIC src/gl/Gles2VolumeAtlas.cpp)
target_include_directories(gles2-volume-atlas PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(gles2-volume-atlas PRIVATE hyprimate-plugin-options)
if(HYPRIMATE_BUILD_GLES2_COMPILER)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/HyprimateShaderToolchain.cmake")
    hyprimate_fetch_shader_toolchain()
    add_library(hyprimate-gles2-compiler STATIC
        src/shader/Gles2Compiler.cpp
        src/shader/Gles2FeatureLowering.cpp
        src/shader/Gles2UintLowering.cpp
        src/shader/Gles2Runtime.cpp
        src/shader/Gles2MrtSplit.cpp)
    target_include_directories(hyprimate-gles2-compiler PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(hyprimate-gles2-compiler PUBLIC spirv-cross-glsl PRIVATE gles2-volume-atlas)
    set_target_properties(hyprimate-gles2-compiler PROPERTIES POSITION_INDEPENDENT_CODE ON)

    add_library(hyprimate-gles2-source-frontend STATIC src/shader/Gles2SourceFrontend.cpp)
    target_include_directories(hyprimate-gles2-source-frontend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(hyprimate-gles2-source-frontend PRIVATE glslang::SPIRV glslang-default-resource-limits)
    set_target_properties(hyprimate-gles2-source-frontend PROPERTIES POSITION_INDEPENDENT_CODE ON)

    add_library(hyprimate-gles2-compat SHARED
        src/shader/Gles2SidecarModule.cpp
        src/shader/Gles2ShaderCache.cpp)

    # The sidecar cache must not reuse results from a different translator.
    get_target_property(gles2_compiler_sources hyprimate-gles2-compiler SOURCES)
    get_target_property(gles2_frontend_sources hyprimate-gles2-source-frontend SOURCES)
    get_target_property(gles2_sidecar_sources hyprimate-gles2-compat SOURCES)
    set(gles2_revision_inputs
        ${gles2_compiler_sources} ${gles2_frontend_sources} ${gles2_sidecar_sources}
        src/shader/Gles2Compiler.hpp
        src/shader/Gles2FeatureLowering.hpp
        src/shader/Gles2UintLowering.hpp
        src/shader/Gles2Runtime.hpp
        src/shader/Gles2MrtSplit.hpp
        src/shader/Gles2SourceFrontend.hpp
        src/gl/Gles2Sidecar.h
        src/shader/Gles2ShaderCache.hpp
        src/gl/Gles2Capabilities.hpp
        src/gl/Gles2VolumeAtlas.hpp
        src/gl/Gles2VolumeAtlas.cpp
        cmake/HyprimateShaderToolchain.cmake)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${gles2_revision_inputs})
    set(gles2_revision_material "")
    foreach(input IN LISTS gles2_revision_inputs)
        file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${input}" digest)
        string(APPEND gles2_revision_material "${digest}")
    endforeach()
    string(SHA256 gles2_revision "${gles2_revision_material}")
    target_compile_definitions(hyprimate-gles2-compat PRIVATE
        HYPRIMATE_GLES2_TRANSLATOR_REVISION="${gles2_revision}")
    target_link_libraries(hyprimate-gles2-compat PRIVATE
        hyprimate-gles2-compiler hyprimate-gles2-source-frontend picosha2)
    set(sidecar_exports "${CMAKE_CURRENT_SOURCE_DIR}/src/shader/Gles2Sidecar.exports")
    set_target_properties(hyprimate-gles2-compat PROPERTIES
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
        LINK_DEPENDS "${sidecar_exports}")
    target_link_options(hyprimate-gles2-compat PRIVATE "LINKER:--version-script,${sidecar_exports}")
    if(TARGET gles2-compute-tests)
        add_dependencies(gles2-compute-tests hyprimate-gles2-compat)
        set(GLES2_COMPUTE_UINT_REF "${CMAKE_CURRENT_BINARY_DIR}/gles2-compute-uint-ref.bin")
        add_test(NAME gles2-compute-uint-es31-ref COMMAND gles2-compute-tests
            --ref "${GLES2_COMPUTE_UINT_REF}" --suite uint)
        hyprimate_configure_software_egl_test(3.1 gles2-compute-uint-es31-ref)
        set_tests_properties(gles2-compute-uint-es31-ref PROPERTIES FIXTURES_SETUP gles2-compute-uint-reference)
        add_test(NAME gles2-compute-uint-tests COMMAND gles2-compute-tests
            --parity "${GLES2_COMPUTE_UINT_REF}" --suite uint)
        hyprimate_configure_software_egl_test(2.0 gles2-compute-uint-tests)
        set_tests_properties(gles2-compute-uint-tests PROPERTIES FIXTURES_REQUIRED gles2-compute-uint-reference)
        set_property(TEST gles2-compute-uint-tests APPEND PROPERTY ENVIRONMENT
            "XDG_CACHE_HOME=${CMAKE_CURRENT_BINARY_DIR}/test-cache/gles2-compute-uint")

        add_executable(gles2-compute-device-tests src/compute/tests/Gles2DeviceTests.cpp)
        target_link_libraries(gles2-compute-device-tests PRIVATE compute-gles PkgConfig::TEST_EGL)
        target_include_directories(gles2-compute-device-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        add_dependencies(gles2-compute-device-tests hyprimate-gles2-compat)
        add_test(NAME gles2-compute-device-tests COMMAND gles2-compute-device-tests
            $<TARGET_FILE:hyprimate-gles2-compat>)
        hyprimate_configure_software_egl_test(2.0 gles2-compute-device-tests)
        set_property(TEST gles2-compute-device-tests APPEND PROPERTY ENVIRONMENT
            "XDG_CACHE_HOME=${CMAKE_CURRENT_BINARY_DIR}/test-cache/gles2-compute-device")
    endif()
endif()

# Effect Style.cmake files are included from the top-level CMakeLists.txt so
# each built-in effect owns both its WASM package build and its tests in one place.

option(HYPRIMATE_SMOKE_DIAGNOSTICS "Enable intrusive Smoke qualification diagnostics" OFF)
if(HYPRIMATE_SMOKE_DIAGNOSTICS)
    if(NOT BUILD_TESTING)
        message(FATAL_ERROR "HYPRIMATE_SMOKE_DIAGNOSTICS requires BUILD_TESTING")
    endif()
    target_compile_definitions(shader-gles PUBLIC HYPRIMATE_SMOKE_DIAGNOSTICS=1)
endif()

option(HYPRIMATE_COMPUTE_BENCH_ADAPTER "Build the nested CPU comparator into a test-only plugin" OFF)
if(HYPRIMATE_COMPUTE_BENCH_ADAPTER)
    if(NOT BUILD_TESTING)
        message(FATAL_ERROR "HYPRIMATE_COMPUTE_BENCH_ADAPTER requires BUILD_TESTING")
    endif()
    target_sources(shader-gles PRIVATE src/compute/tests/NestedCpuAdapter.cpp)
    target_compile_definitions(shader-gles PUBLIC HYPRIMATE_COMPUTE_BENCH_ADAPTER)
    target_compile_definitions(shader-gles PRIVATE
        HYPRIMATE_SHADER_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/sdk/examples/shaders")
endif()

if(BUILD_TESTING)
    if(HYPRIMATE_BUILD_GLES2_COMPILER)
        add_executable(gles2-compiler-tests src/shader/tests/Gles2CompilerTests.cpp)
        target_link_libraries(gles2-compiler-tests PRIVATE
            hyprimate-gles2-compiler glslang::SPIRV glslang-default-resource-limits)
        add_test(NAME gles2-compiler-tests COMMAND gles2-compiler-tests)

        add_executable(gles2-feature-lowering-tests src/shader/tests/Gles2FeatureLoweringTests.cpp)
        target_link_libraries(gles2-feature-lowering-tests PRIVATE
            hyprimate-gles2-compiler glslang::SPIRV glslang-default-resource-limits PkgConfig::TEST_EGL)
        add_test(NAME gles2-feature-lowering-tests COMMAND gles2-feature-lowering-tests)
        # Runs on a real Mesa GLES 2.0 context; forks its own GLES 3.0 reference.
        hyprimate_configure_software_egl_test(2.0 gles2-feature-lowering-tests)

        add_executable(gles2-uint-lowering-tests src/shader/tests/Gles2UintLoweringTests.cpp)
        target_link_libraries(gles2-uint-lowering-tests PRIVATE
            hyprimate-gles2-compiler glslang::SPIRV glslang-default-resource-limits PkgConfig::TEST_EGL)
        target_include_directories(gles2-uint-lowering-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        add_test(NAME gles2-uint-lowering-tests COMMAND gles2-uint-lowering-tests)
        hyprimate_configure_software_egl_test(2.0 gles2-uint-lowering-tests)

        add_executable(gles2-source-frontend-tests src/shader/tests/Gles2SourceFrontendTests.cpp)
        target_link_libraries(gles2-source-frontend-tests PRIVATE
            hyprimate-gles2-source-frontend hyprimate-gles2-compiler shader-package)
        add_test(NAME gles2-source-frontend-tests COMMAND gles2-source-frontend-tests "${CMAKE_CURRENT_SOURCE_DIR}/sdk/examples/shaders")

        add_executable(gles2-admission-tests src/shader/tests/Gles2AdmissionTests.cpp)
        target_link_libraries(gles2-admission-tests PRIVATE
            hyprimate-gles2-compiler glslang::SPIRV glslang-default-resource-limits)
        add_test(NAME gles2-admission-tests COMMAND gles2-admission-tests)

        add_executable(gles2-mrt-split-tests src/shader/tests/Gles2MrtSplitTests.cpp)
        target_link_libraries(gles2-mrt-split-tests PRIVATE
            hyprimate-gles2-compiler glslang::SPIRV glslang-default-resource-limits PkgConfig::TEST_EGL)
        add_test(NAME gles2-mrt-split-tests COMMAND gles2-mrt-split-tests)
        hyprimate_configure_software_egl_test(2.0 gles2-mrt-split-tests)

        add_executable(gles2-sidecar-tests
            src/shader/tests/Gles2SidecarTests.cpp)
        target_link_libraries(gles2-sidecar-tests PRIVATE
            shader-package glslang::SPIRV glslang-default-resource-limits gles2-sidecar-loader)
        add_dependencies(gles2-sidecar-tests hyprimate-gles2-compat)
        add_test(NAME gles2-sidecar-tests COMMAND gles2-sidecar-tests
            $<TARGET_FILE:hyprimate-gles2-compat> "${CMAKE_CURRENT_SOURCE_DIR}/sdk/examples/shaders")

        add_executable(gles2-volume-lowering-tests src/shader/tests/Gles2VolumeLoweringTests.cpp
            src/gl/Gles2TextureAtlas.cpp)
        target_link_libraries(gles2-volume-lowering-tests PRIVATE hyprimate-gles2-compiler
            glslang::SPIRV glslang-default-resource-limits PkgConfig::TEST_EGL)
        add_test(NAME gles2-volume-lowering-tests COMMAND gles2-volume-lowering-tests)
        hyprimate_configure_software_egl_test(2.0 gles2-volume-lowering-tests)

        add_executable(gles2-raster-execution-tests
            src/shader/tests/Gles2RasterExecutionTests.cpp)
        target_include_directories(gles2-raster-execution-tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests
            ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
        target_link_libraries(gles2-raster-execution-tests PRIVATE shader-gles PkgConfig::TEST_EGL)
        add_dependencies(gles2-raster-execution-tests hyprimate-gles2-compat)
        add_test(NAME gles2-raster-execution-tests COMMAND gles2-raster-execution-tests
            "${CMAKE_CURRENT_SOURCE_DIR}/sdk/examples/shaders/fade/effect.json"
            $<TARGET_FILE:hyprimate-gles2-compat>)
        hyprimate_configure_software_egl_test(2.0 gles2-raster-execution-tests)
        set_property(TEST gles2-raster-execution-tests APPEND PROPERTY ENVIRONMENT
            "XDG_CACHE_HOME=${CMAKE_CURRENT_BINARY_DIR}/test-cache/gles2-raster")
        add_test(NAME gles2-raster-mrt-split-tests COMMAND gles2-raster-execution-tests
            "${CMAKE_CURRENT_SOURCE_DIR}/sdk/examples/shaders/fade/effect.json"
            $<TARGET_FILE:hyprimate-gles2-compat> --require-mrt-split)
        hyprimate_configure_software_egl_test(2.0 gles2-raster-mrt-split-tests)
        set_property(TEST gles2-raster-mrt-split-tests APPEND PROPERTY ENVIRONMENT
            "MESA_EXTENSION_OVERRIDE=-GL_EXT_draw_buffers"
            "XDG_CACHE_HOME=${CMAKE_CURRENT_BINARY_DIR}/test-cache/gles2-raster-split")

        # The GLES 3.0 runtime renders the authored effects; the GLES 2.0 path
        # must reproduce them.
        set(GLES2_EFFECT_REFERENCE "${CMAKE_CURRENT_BINARY_DIR}/gles2-effect-reference.bin")
        add_test(NAME gles2-effect-es30-ref COMMAND gles2-raster-execution-tests
            "${CMAKE_CURRENT_SOURCE_DIR}/sdk/examples/shaders/fade/effect.json"
            $<TARGET_FILE:hyprimate-gles2-compat> --parity-reference "${GLES2_EFFECT_REFERENCE}")
        hyprimate_configure_software_egl_test(3.0 gles2-effect-es30-ref)
        set_tests_properties(gles2-effect-es30-ref PROPERTIES FIXTURES_SETUP gles2-effect-reference)
        set_property(TEST gles2-effect-es30-ref APPEND PROPERTY ENVIRONMENT
            "XDG_CACHE_HOME=${CMAKE_CURRENT_BINARY_DIR}/test-cache/gles2-effect-ref")
        add_test(NAME gles2-effect-parity-tests COMMAND gles2-raster-execution-tests
            "${CMAKE_CURRENT_SOURCE_DIR}/sdk/examples/shaders/fade/effect.json"
            $<TARGET_FILE:hyprimate-gles2-compat> --parity "${GLES2_EFFECT_REFERENCE}")
        hyprimate_configure_software_egl_test(2.0 gles2-effect-parity-tests)
        set_tests_properties(gles2-effect-parity-tests PROPERTIES
            FIXTURES_REQUIRED gles2-effect-reference)
        set_property(TEST gles2-effect-parity-tests APPEND PROPERTY ENVIRONMENT
            "XDG_CACHE_HOME=${CMAKE_CURRENT_BINARY_DIR}/test-cache/gles2-effect-parity")

    endif()

    add_executable(worker-handoff-witness-protocol-tests
        tests/nested/fixtures/worker-handoff-witness/ProtocolTests.cpp)
    target_include_directories(worker-handoff-witness-protocol-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
    add_test(NAME worker-handoff-witness-protocol-tests COMMAND worker-handoff-witness-protocol-tests)

    add_executable(compute-package-example-tests src/compute/tests/PackageExampleProof.cpp)
    target_link_libraries(compute-package-example-tests PRIVATE shader-gles PkgConfig::TEST_EGL)
    target_include_directories(compute-package-example-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME compute-package-example-tests COMMAND compute-package-example-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/examples/shaders")
    set_tests_properties(compute-package-example-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)

    add_executable(compute-extended-state-tests src/compute/tests/ExtendedStateTests.cpp)
    target_link_libraries(compute-extended-state-tests PRIVATE shader-gles PkgConfig::TEST_EGL)
    target_link_options(compute-extended-state-tests PRIVATE "LINKER:--wrap=glTexStorage2D")
    target_include_directories(compute-extended-state-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME compute-extended-state-tests COMMAND compute-extended-state-tests)
    set_tests_properties(compute-extended-state-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)

    add_executable(shader-package-tests src/shader/tests/PackageTests.cpp)
    target_link_libraries(shader-package-tests PRIVATE shader-package)
    target_include_directories(shader-package-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME shader-package-tests COMMAND shader-package-tests)

    add_executable(presentation-tracker-tests src/shader/tests/PresentationTrackerTests.cpp)
    target_include_directories(presentation-tracker-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME presentation-tracker-tests COMMAND presentation-tracker-tests)

    add_executable(gles2-shader-cache-tests
        src/shader/tests/Gles2ShaderCacheTests.cpp src/shader/Gles2ShaderCache.cpp)
    target_include_directories(gles2-shader-cache-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(gles2-shader-cache-tests PRIVATE picosha2)
    add_test(NAME gles2-shader-cache-tests COMMAND gles2-shader-cache-tests)

    add_executable(effect-catalog-tests src/shader/tests/EffectCatalogTests.cpp)
    target_link_libraries(effect-catalog-tests PRIVATE shader-package nlohmann_json::nlohmann_json)
    add_test(NAME effect-catalog-tests COMMAND effect-catalog-tests)

    add_executable(backend-parameter-values-tests src/shader/tests/BackendParameterValuesTests.cpp)
    target_link_libraries(backend-parameter-values-tests PRIVATE shader-package)
    target_compile_definitions(backend-parameter-values-tests PRIVATE
        HYPRIMATE_SHADER_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/effects")
    add_test(NAME backend-parameter-values-tests COMMAND backend-parameter-values-tests)

    add_executable(shader-package-selection-tests src/shader/tests/PackageSelectionTests.cpp)
    target_link_libraries(shader-package-selection-tests PRIVATE shader-package)
    add_dependencies(shader-package-selection-tests hyprimate-packages)
    target_include_directories(shader-package-selection-tests PRIVATE
        ${CONFIG_SNAPSHOT_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/effects)
    add_executable(registered-effects-tests src/shader/tests/RegisteredEffectsTests.cpp)
    target_link_libraries(registered-effects-tests PRIVATE shader-package)
    target_include_directories(registered-effects-tests PRIVATE
        ${CONFIG_SNAPSHOT_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_dependencies(registered-effects-tests hyprimate-packages)
    add_test(NAME shader-package-installation-tests COMMAND ${CMAKE_COMMAND}
        "-Dbuild_dir=${CMAKE_CURRENT_BINARY_DIR}"
        "-Dstaging=${CMAKE_CURRENT_BINARY_DIR}/shader-install-test"
        "-Dshader_dir=${HYPRIMATE_BUNDLED_SHADER_DIR}"
        "-Dgenerated=$<JOIN:$<TARGET_PROPERTY:hyprimate-packages,HYPRIMATE_GENERATED_SHADER_CHECKS>,$<COMMA>>"
        "-Dtest_executable=$<TARGET_FILE:shader-package-selection-tests>"
        "-Dsettings_executable=$<TARGET_FILE:registered-effects-tests>"
        "-Dconfig=$<CONFIG>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/src/shader/tests/PackageInstallationTest.cmake")

    add_executable(shader-gles-tests src/shader/tests/GlesRuntimeTests.cpp)
    target_link_libraries(shader-gles-tests PRIVATE shader-gles PkgConfig::TEST_EGL)
    target_include_directories(shader-gles-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_definitions(shader-gles-tests PRIVATE
        HYPRIMATE_SHADER_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/sdk/examples/shaders")
    add_test(NAME shader-gles-tests COMMAND shader-gles-tests)
    set_tests_properties(shader-gles-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    add_test(NAME shader-gles-es30-tests COMMAND shader-gles-tests --require-es30)
    hyprimate_configure_es30_test(shader-gles-es30-tests)

    add_executable(shader-workspace-stack-tests src/shader/tests/WorkspaceStackTests.cpp)
    target_link_libraries(shader-workspace-stack-tests PRIVATE shader-gles PkgConfig::TEST_EGL)
    target_include_directories(shader-workspace-stack-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME shader-workspace-stack-tests COMMAND shader-workspace-stack-tests)
    set_tests_properties(shader-workspace-stack-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    add_test(NAME shader-workspace-stack-es30-tests COMMAND shader-workspace-stack-tests --require-es30)
    hyprimate_configure_es30_test(shader-workspace-stack-es30-tests)

    function(stage_wasm_package source_root name guest target_suffix)
        set(source "${CMAKE_CURRENT_SOURCE_DIR}/${source_root}/${name}")
        set(staged "${CMAKE_CURRENT_BINARY_DIR}/${name}")
        file(MAKE_DIRECTORY "${staged}")
        foreach(asset effect.json ${ARGN})
            configure_file("${source}/${asset}" "${staged}/${asset}" COPYONLY)
        endforeach()
        compile_wasm_guest("${staged}/${guest}.wasm" "${source}/${guest}.c")
        add_custom_target("shader-${name}-${target_suffix}" DEPENDS "${staged}/${guest}.wasm")
        set_property(GLOBAL APPEND PROPERTY HYPRIMATE_BUILT_PACKAGES "${name}=${staged}")
        set_property(GLOBAL APPEND PROPERTY HYPRIMATE_BUILT_PACKAGE_TARGETS "shader-${name}-${target_suffix}")
    endfunction()
    stage_wasm_package(src/shader/tests/fixtures compute simulation fixture signal.glsl compose.vert compose.frag)
    stage_wasm_package(src/shader/tests/fixtures mesh simulation fixture cards.vert cards.frag source.frag)
    stage_wasm_package(src/shader/tests/fixtures indexed simulation fixture geometry.vert material.frag)
    stage_wasm_package(sdk/examples/shaders window-compute aperture example advance.glsl reveal.frag)
    stage_wasm_package(sdk/examples/shaders worker simulation example common.glsl triangle.vert triangle.frag)
    add_executable(shader-wasm-package-tests src/shader/tests/WasmPackageTests.cpp)
    add_dependencies(shader-wasm-package-tests
        shader-compute-fixture shader-mesh-fixture shader-indexed-fixture
        shader-wasm-test-guest)
    target_compile_definitions(shader-wasm-package-tests PRIVATE
        HYPRIMATE_WASM_TEST_GUEST="${wasm_test_guest}")
    target_link_libraries(shader-wasm-package-tests PRIVATE shader-gles PkgConfig::TEST_EGL)
    target_link_options(shader-wasm-package-tests PRIVATE "LINKER:--wrap=glTexSubImage2D")
    target_include_directories(shader-wasm-package-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    set(compute_fixture "${CMAKE_CURRENT_BINARY_DIR}/compute")
    set(mesh_fixture "${CMAKE_CURRENT_BINARY_DIR}/mesh")
    set(index_fixture "${CMAKE_CURRENT_BINARY_DIR}/indexed")
    add_test(NAME shader-wasm-package-tests COMMAND shader-wasm-package-tests "${compute_fixture}")
    add_test(NAME shader-wasm-package-es30-tests COMMAND shader-wasm-package-tests
        "${compute_fixture}" --require-es30)
    add_test(NAME shader-wasm-mesh-tests COMMAND shader-wasm-package-tests --mesh "${mesh_fixture}")
    add_test(NAME shader-wasm-mesh-es30-tests COMMAND shader-wasm-package-tests
        --mesh "${mesh_fixture}" --require-es30)
    add_test(NAME shader-wasm-index-tests COMMAND shader-wasm-package-tests
        --index "${index_fixture}")
    add_test(NAME shader-wasm-index-es30-tests COMMAND shader-wasm-package-tests
        --index "${index_fixture}" --require-es30)

    set(window_lifecycle_guest "${CMAKE_CURRENT_BINARY_DIR}/shader-window-lifecycle.wasm")
    compile_wasm_guest("${window_lifecycle_guest}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/shader/tests/WindowLifecycleGuest.c")
    set(capture_lifecycle_guest "${CMAKE_CURRENT_BINARY_DIR}/shader-capture-lifecycle.wasm")
    set(capture_large_guest "${CMAKE_CURRENT_BINARY_DIR}/shader-capture-large.wasm")
    set(capture_unbounded_guest "${CMAKE_CURRENT_BINARY_DIR}/shader-capture-unbounded.wasm")
    compile_wasm_guest("${capture_unbounded_guest}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/shader/tests/CaptureLifecycleGuest.c")
    foreach(pair IN ITEMS "capture_lifecycle_guest;16777216" "capture_large_guest;16842752")
        list(GET pair 0 guest_variable)
        list(GET pair 1 memory_limit)
        set(output "${${guest_variable}}")
        add_custom_command(OUTPUT "${output}"
            COMMAND "${WASM_CLANG}" --target=wasm32 -O2 -ffreestanding
                -I "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include"
                -MMD -MF "${output}.d" -MT "${output}" -c
                "${CMAKE_CURRENT_SOURCE_DIR}/src/shader/tests/CaptureLifecycleGuest.c" -o "${output}.o"
            COMMAND "${WASM_LD}" --no-entry --export-memory --max-memory=${memory_limit}
                "${output}.o" -o "${output}"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/shader/tests/CaptureLifecycleGuest.c"
            DEPFILE "${output}.d"
            BYPRODUCTS "${output}.o"
            VERBATIM)
    endforeach()
    set(window_worker_guest "${CMAKE_CURRENT_BINARY_DIR}/shader-window-worker.wasm")
    compile_wasm_guest("${window_worker_guest}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/shader/tests/WorkerLifecycleGuest.c")
    set(window_handoff_guest "${CMAKE_CURRENT_BINARY_DIR}/shader-window-handoff.wasm")
    compile_wasm_guest("${window_handoff_guest}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/shader/tests/WindowHandoffGuest.c")
    set(window_close_guest "${CMAKE_CURRENT_BINARY_DIR}/shader-window-close.wasm")
    compile_wasm_guest("${window_close_guest}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/shader/tests/WindowCloseGuest.c")
    add_custom_target(shader-window-lifecycle-test-guest DEPENDS
        "${window_lifecycle_guest}" "${window_worker_guest}" "${window_handoff_guest}" "${window_close_guest}"
        "${capture_lifecycle_guest}" "${capture_large_guest}" "${capture_unbounded_guest}")
    add_executable(shader-window-lifecycle-tests src/shader/tests/WindowLifecycleTests.cpp)
    target_compile_definitions(shader-window-lifecycle-tests PRIVATE
        HYPRIMATE_CAPTURE_GUEST="${capture_lifecycle_guest}"
        HYPRIMATE_CAPTURE_LARGE_GUEST="${capture_large_guest}"
        HYPRIMATE_CAPTURE_UNBOUNDED_GUEST="${capture_unbounded_guest}")
    add_dependencies(shader-window-lifecycle-tests shader-window-lifecycle-test-guest)
    target_link_libraries(shader-window-lifecycle-tests PRIVATE shader-gles PkgConfig::TEST_EGL)
    target_link_options(shader-window-lifecycle-tests PRIVATE
        "LINKER:--wrap=glBufferSubData" "LINKER:--wrap=glDrawArrays"
        "LINKER:--wrap=glDrawElements" "LINKER:--wrap=glTexStorage2D" "LINKER:--wrap=glRenderbufferStorage"
        "LINKER:--wrap=glFinish" "LINKER:--wrap=glCheckFramebufferStatus"
        "LINKER:--wrap=glBindRenderbuffer")
    target_include_directories(shader-window-lifecycle-tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/effects" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    add_test(NAME shader-window-lifecycle-tests COMMAND shader-window-lifecycle-tests
        "${window_lifecycle_guest}" "${window_worker_guest}" "${window_handoff_guest}" "${window_close_guest}")
    add_test(NAME shader-window-lifecycle-es30-tests COMMAND shader-window-lifecycle-tests
        "${window_lifecycle_guest}" "${window_worker_guest}" "${window_handoff_guest}" "${window_close_guest}" --require-es30)

    set(continuation_guest "${CMAKE_CURRENT_BINARY_DIR}/shader-continuation.wasm")
    compile_wasm_guest("${continuation_guest}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/shader/tests/ContinuationGuest.c")
    add_custom_target(shader-continuation-test-guest DEPENDS "${continuation_guest}")
    add_executable(shader-continuation-tests src/shader/tests/ContinuationRuntimeTests.cpp)
    add_dependencies(shader-continuation-tests shader-continuation-test-guest)
    target_link_libraries(shader-continuation-tests PRIVATE shader-gles PkgConfig::TEST_EGL)
    target_include_directories(shader-continuation-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    add_test(NAME shader-continuation-tests COMMAND shader-continuation-tests "${continuation_guest}")
    add_test(NAME shader-continuation-es30-tests COMMAND shader-continuation-tests
        "${continuation_guest}" --require-es30)
    add_executable(shader-continuation-consumer-tests src/shader/tests/ContinuationConsumerTests.cpp)
    add_dependencies(shader-continuation-consumer-tests shader-continuation-test-guest)
    target_link_libraries(shader-continuation-consumer-tests PRIVATE shader-gles hyprimate-core PkgConfig::TEST_EGL)
    target_include_directories(shader-continuation-consumer-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    add_test(NAME shader-continuation-consumer-tests COMMAND shader-continuation-consumer-tests "${continuation_guest}")
    add_test(NAME shader-continuation-consumer-es30-tests COMMAND shader-continuation-consumer-tests
        "${continuation_guest}" --require-es30)
    set_tests_properties(shader-continuation-tests shader-continuation-consumer-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    hyprimate_configure_es30_test(shader-continuation-es30-tests shader-continuation-consumer-es30-tests)

    set(window_edge_sides_guest "${CMAKE_CURRENT_BINARY_DIR}/shader-window-edge-sides.wasm")
    compile_wasm_guest("${window_edge_sides_guest}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/shader/tests/WindowEdgeSidesGuest.c")
    add_custom_target(shader-window-edge-sides-guest DEPENDS "${window_edge_sides_guest}")
    add_executable(shader-window-edge-sides-tests src/shader/tests/WindowEdgeSidesTests.cpp)
    add_dependencies(shader-window-edge-sides-tests shader-window-edge-sides-guest)
    target_link_libraries(shader-window-edge-sides-tests PRIVATE shader-gles PkgConfig::TEST_EGL)
    target_include_directories(shader-window-edge-sides-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    add_test(NAME shader-window-edge-sides-tests COMMAND shader-window-edge-sides-tests "${window_edge_sides_guest}")
    set_tests_properties(shader-window-edge-sides-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    set_tests_properties(shader-wasm-package-tests shader-wasm-mesh-tests shader-wasm-index-tests
        shader-window-lifecycle-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    hyprimate_configure_es30_test(shader-wasm-package-es30-tests shader-wasm-mesh-es30-tests
        shader-wasm-index-es30-tests shader-window-lifecycle-es30-tests)

    add_executable(shader-liquid-package-replay src/shader/tests/LiquidPackageReplay.cpp)
    target_link_libraries(shader-liquid-package-replay PRIVATE shader-gles liquid-oracle PkgConfig::TEST_EGL)
    target_include_directories(shader-liquid-package-replay PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")

    if(EXISTS "${WASI_SDK_PATH}/bin/clang++" AND EXISTS "${WASI_SDK_PATH}/share/wasi-sysroot")
        set(claw_package "${CMAKE_CURRENT_BINARY_DIR}/claw")
        set(claw_source "sdk/examples/shaders/claw")
        hyprimate_add_wasm_package(claw OUTPUT_DIR "${claw_package}" TARGET shader-claw-package
            SOURCES "${claw_source}/simulation.cpp" "${claw_source}/ClawModel.cpp"
            ASSETS "${claw_source}/effect.json" "${claw_source}/claw.glsl" "${claw_source}/rest.frag"
                "${claw_source}/shreds.vert" "${claw_source}/shreds.frag"
            LINK_OPTIONS -Wl,--strip-all)
        add_executable(shader-claw-package-replay src/shader/tests/ClawPackageReplay.cpp)
        add_dependencies(shader-claw-package-replay shader-claw-package)
        target_link_libraries(shader-claw-package-replay PRIVATE shader-gles PkgConfig::TEST_EGL)
        target_include_directories(shader-claw-package-replay PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
        add_test(NAME shader-claw-package-replay COMMAND shader-claw-package-replay "${claw_package}/effect.json")
        add_test(NAME shader-claw-package-es30-replay COMMAND shader-claw-package-replay
            "${claw_package}/effect.json" --require-es30)
        set_tests_properties(shader-claw-package-replay PROPERTIES
            SKIP_RETURN_CODE 77 ENVIRONMENT "EGL_PLATFORM=surfaceless")
        hyprimate_configure_es30_test(shader-claw-package-es30-replay)
    endif()

    add_executable(shader-runtime-bench src/shader/tests/RuntimeBench.cpp)
    target_link_libraries(shader-runtime-bench PRIVATE shader-gles PkgConfig::TEST_EGL)
    target_include_directories(shader-runtime-bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_definitions(shader-runtime-bench PRIVATE
        HYPRIMATE_SHADER_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/sdk/examples/shaders")
endif()
