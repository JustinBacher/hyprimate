add_library(planet-package STATIC src/workspace/planet_hop/PlanetPackage.cpp)
target_include_directories(planet-package PRIVATE ${CONFIG_SNAPSHOT_DIR})
target_link_libraries(planet-package PRIVATE shader-package hyprimate-plugin-options)

if(BUILD_TESTING)
    add_executable(planet-package-tests effects/planet-hop/tests/PlanetPackageTests.cpp)
    target_include_directories(planet-package-tests PRIVATE ${CONFIG_SNAPSHOT_DIR} tests)
    target_compile_definitions(planet-package-tests PRIVATE
        PLANET_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/effects/planet-hop/tests/golden")
    target_link_libraries(planet-package-tests PRIVATE
        planet-package shader-gles hyprimate-core PkgConfig::TEST_EGL PNG::PNG)
    set(PLANET_PACKAGE "${CMAKE_CURRENT_SOURCE_DIR}/effects/planet-hop/planet-hop/effect.json")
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
