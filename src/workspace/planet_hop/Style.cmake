add_library(planet-scene STATIC src/workspace/planet_hop/PlanetScene.cpp)
target_include_directories(planet-scene PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(planet-scene PRIVATE hyprimate-plugin-options)

add_library(planet-depth STATIC src/workspace/planet_hop/PlanetDepth.cpp)
target_include_directories(planet-depth PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(planet-depth PRIVATE PNG::PNG hyprimate-plugin-options)

add_library(planet-package STATIC src/workspace/planet_hop/PlanetPackage.cpp)
target_include_directories(planet-package PRIVATE ${CONFIG_SNAPSHOT_DIR})
target_link_libraries(planet-package PRIVATE planet-depth shader-package hyprimate-plugin-options)

if(BUILD_TESTING)
    add_executable(planet-depth-io-tests
        src/workspace/planet_hop/tests/PlanetDepthIoTests.cpp)
    target_include_directories(planet-depth-io-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(planet-depth-io-tests PRIVATE planet-depth)
    target_link_options(planet-depth-io-tests PRIVATE "LINKER:--wrap=open"
        "LINKER:--wrap=_ZNSt10filesystem9file_sizeERKNS_7__cxx114pathERSt10error_code")
    add_test(NAME planet-depth-io-tests COMMAND planet-depth-io-tests)
    set_tests_properties(planet-depth-io-tests PROPERTIES TIMEOUT 10)

    add_executable(planet-scene-tests src/workspace/planet_hop/tests/PlanetSceneTests.cpp
        src/workspace/planet_hop/tests/PlanetSceneLayoutTests.cpp
        src/workspace/planet_hop/tests/PlanetSceneSurfaceTests.cpp)
    target_link_libraries(planet-scene-tests PRIVATE planet-scene)
    target_include_directories(planet-scene-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME planet-scene-tests COMMAND planet-scene-tests)

    add_executable(planet-package-tests src/workspace/planet_hop/tests/PlanetPackageTests.cpp)
    target_include_directories(planet-package-tests PRIVATE ${CONFIG_SNAPSHOT_DIR} tests)
    target_compile_definitions(planet-package-tests PRIVATE
        PLANET_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/workspace/planet_hop/tests/golden")
    target_link_libraries(planet-package-tests PRIVATE
        planet-scene planet-package shader-gles hyprimate-core PkgConfig::TEST_EGL PNG::PNG)
    set(PLANET_PACKAGE "${CMAKE_CURRENT_SOURCE_DIR}/effects/planet-hop/effect.json")
    add_test(NAME planet-package-tests COMMAND planet-package-tests "${PLANET_PACKAGE}")
    add_test(NAME planet-package-settings-tests COMMAND planet-package-tests "${PLANET_PACKAGE}" --settings)
    set_tests_properties(planet-package-settings-tests PROPERTIES TIMEOUT 10)
    add_test(NAME planet-package-focused-geometry-tests
        COMMAND planet-package-tests "${PLANET_PACKAGE}" --focused-geometry)
    set_tests_properties(planet-package-focused-geometry-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    set_tests_properties(planet-package-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    add_test(NAME planet-package-es30-tests COMMAND planet-package-tests "${PLANET_PACKAGE}" --require-es30)
    hyprimate_configure_es30_test(planet-package-es30-tests)
endif()
