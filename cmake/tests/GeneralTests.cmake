add_test(NAME compositor-selection-tests COMMAND ${CMAKE_COMMAND} -P
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/compositor-selection-tests.cmake)
add_executable(live-profiler-probe tests/LiveProfilerProbe.cpp)
target_link_libraries(live-profiler-probe PRIVATE hyprimate-core)
target_link_options(live-profiler-probe PRIVATE "LINKER:--wrap=fopen" "LINKER:--wrap=clock_gettime")
add_test(NAME live-profiler-tests COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_live_profiler.py $<TARGET_FILE:live-profiler-probe>)
add_executable(output-timing-pair-tests tests/OutputTimingPairTests.cpp)
target_include_directories(output-timing-pair-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME output-timing-pair-tests COMMAND output-timing-pair-tests)

add_executable(corner-radii-tests tests/CornerRadiiTests.cpp)
target_include_directories(corner-radii-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME corner-radii-tests COMMAND corner-radii-tests)

add_test(NAME config-generated-check
    COMMAND ${Python3_EXECUTABLE} ${CONFIG_GENERATOR} ${CONFIG_GENERATOR_ARGS} --check)
add_test(NAME config-generator-tests COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -p test_config_generator.py)
add_test(NAME style-independence-tests COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -p test_style_independence.py)
add_test(NAME compositor-independence-tests COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -p test_compositor_independence.py)
add_executable(config-inheritance-tests tests/ConfigInheritanceTests.cpp)
target_include_directories(config-inheritance-tests PRIVATE ${CONFIG_SNAPSHOT_DIR})
add_test(NAME config-inheritance-tests COMMAND config-inheritance-tests)

add_executable(edge-transition-tests tests/EdgeTransitionTests.cpp)
target_link_libraries(edge-transition-tests PRIVATE liquid-oracle)
target_include_directories(edge-transition-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME edge-transition-tests COMMAND edge-transition-tests)
