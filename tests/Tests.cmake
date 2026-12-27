add_test(NAME compositor-selection-tests COMMAND ${CMAKE_COMMAND} -P
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/compositor-selection-tests.cmake)

add_test(NAME config-generated-check
    COMMAND ${Python3_EXECUTABLE} ${CONFIG_GENERATOR} ${CONFIG_GENERATOR_ARGS} --check)
add_test(NAME config-generator-tests COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -p test_config_generator.py)
add_test(NAME style-independence-tests COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -p test_style_independence.py)
add_test(NAME compositor-independence-tests COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -p test_compositor_independence.py)

add_executable(config-inheritance-tests tests/ConfigInheritanceTests.cpp)
target_include_directories(config-inheritance-tests PRIVATE ${CONFIG_SNAPSHOT_DIR})
add_test(NAME config-inheritance-tests COMMAND config-inheritance-tests)
