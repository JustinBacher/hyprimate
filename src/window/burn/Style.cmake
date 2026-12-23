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

    add_executable(burn-material-tests
        src/window/burn/tests/BurnMaterialTests.cpp
        src/window/burn/BurnGroundDebris.cpp
        src/window/burn/BurnMaterial.cpp
        src/gl/GlProgram.cpp)
    target_include_directories(burn-material-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(burn-material-tests PRIVATE burn-oracle PkgConfig::TEST_EGL gl-allocation-fault)
    target_link_options(burn-material-tests PRIVATE "LINKER:--wrap=glDeleteProgram")
    add_test(NAME burn-material-tests COMMAND burn-material-tests)
    set_tests_properties(burn-material-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless")

    add_executable(shader-burn-package-replay EXCLUDE_FROM_ALL
        src/window/burn/tests/BurnPackageReplay.cpp
        src/window/burn/BurnMaterial.cpp
        src/gl/GlProgram.cpp)
    target_link_libraries(shader-burn-package-replay PRIVATE
        shader-gles burn-oracle PkgConfig::TEST_EGL)
    target_include_directories(shader-burn-package-replay PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests")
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
endif()
