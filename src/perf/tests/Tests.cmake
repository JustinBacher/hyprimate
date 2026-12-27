add_executable(gpu-timer-tests src/perf/tests/GpuTimerTests.cpp src/perf/GpuTimer.cpp)
target_include_directories(gpu-timer-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(gpu-timer-tests PRIVATE PkgConfig::TEST_EGL Threads::Threads)
target_link_options(gpu-timer-tests PRIVATE "LINKER:--wrap=glGetIntegerv")
add_test(NAME gpu-timer-tests COMMAND gpu-timer-tests)
set_tests_properties(gpu-timer-tests PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)

add_executable(live-profiler-probe src/perf/tests/LiveProfilerProbe.cpp)
target_link_libraries(live-profiler-probe PRIVATE hyprimate-core)
target_link_options(live-profiler-probe PRIVATE "LINKER:--wrap=fopen" "LINKER:--wrap=clock_gettime")
add_test(NAME live-profiler-tests COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_live_profiler.py $<TARGET_FILE:live-profiler-probe>)

add_executable(output-timing-pair-tests src/perf/tests/OutputTimingPairTests.cpp)
target_include_directories(output-timing-pair-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME output-timing-pair-tests COMMAND output-timing-pair-tests)
