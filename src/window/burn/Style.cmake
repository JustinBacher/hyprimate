if(BUILD_TESTING)
    add_library(burn-oracle STATIC
        src/window/burn/BurnDynamics.cpp
        src/window/burn/BurnGround.cpp
        src/window/burn/BurnGroundMovement.cpp)
    target_link_libraries(burn-oracle PUBLIC hyprimate-core)

    foreach(kind IN ITEMS Dynamics Ground)
        string(TOLOWER "${kind}" target)
        add_executable(burn-${target}-tests src/window/burn/tests/Burn${kind}Tests.cpp)
        target_include_directories(burn-${target}-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        target_link_libraries(burn-${target}-tests PRIVATE burn-oracle)
        add_test(NAME burn-${target}-tests COMMAND burn-${target}-tests)
    endforeach()
    add_executable(burn-ground-routed-tests src/window/burn/tests/BurnGroundRoutedTests.cpp)
    target_include_directories(burn-ground-routed-tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")
    target_link_libraries(burn-ground-routed-tests PRIVATE burn-oracle)
    add_test(NAME burn-ground-routed-tests COMMAND burn-ground-routed-tests)

    add_executable(shader-burn-ground-package-replay EXCLUDE_FROM_ALL
        src/window/burn/tests/BurnGroundPackageReplay.cpp)
    target_link_libraries(shader-burn-ground-package-replay PRIVATE
        shader-gles burn-oracle PkgConfig::TEST_EGL)
    target_include_directories(shader-burn-ground-package-replay PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")
    add_executable(shader-burn-v2-package-replay EXCLUDE_FROM_ALL
        src/window/burn/tests/BurnV2PackageReplay.cpp)
    target_link_libraries(shader-burn-v2-package-replay PRIVATE
        shader-gles burn-oracle PkgConfig::TEST_EGL)
    target_include_directories(shader-burn-v2-package-replay PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")
    add_executable(shader-burn-v2-ground-package-replay EXCLUDE_FROM_ALL
        src/window/burn/tests/BurnV2GroundPackageReplay.cpp)
    target_link_libraries(shader-burn-v2-ground-package-replay PRIVATE
        shader-gles burn-oracle PkgConfig::TEST_EGL)
    target_include_directories(shader-burn-v2-ground-package-replay PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")

    hyprimate_wasm_package_is_staged(burn burn_test_staged)
    set(burn_test_manifest "")
    if(burn_test_staged)
        set(burn_test_manifest "${HYPRIMATE_STAGED_SHADER_DIR}/burn/effect.json")
    elseif(TARGET burn-package)
        set(burn_test_manifest "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/burn/effect.json")
    endif()
    if(burn_test_manifest)
        add_executable(burn-package-tests src/window/burn/tests/BurnPackageTests.cpp)
        if(TARGET burn-package)
            add_dependencies(burn-package-tests burn-package)
        endif()
        target_include_directories(burn-package-tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/tests"
            "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")
        target_compile_definitions(burn-package-tests PRIVATE
            BURN_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/window/burn/tests/golden")
        target_link_libraries(burn-package-tests PRIVATE
            shader-gles burn-oracle PkgConfig::TEST_EGL PNG::PNG)
        add_test(NAME burn-package-tests COMMAND burn-package-tests "${burn_test_manifest}")
        set_tests_properties(burn-package-tests PROPERTIES
            ENVIRONMENT "EGL_PLATFORM=surfaceless"
            SKIP_RETURN_CODE 77)
        add_test(NAME burn-package-es30-tests
            COMMAND burn-package-tests "${burn_test_manifest}" --require-es30)
        hyprimate_configure_es30_test(burn-package-es30-tests)
    endif()
endif()
