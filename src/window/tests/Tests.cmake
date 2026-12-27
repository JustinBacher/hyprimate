# Hyprimate-core-only window tests (identical declarations, in original order):
foreach(_hyprimate_window_test IN ITEMS
        window-tracker-tests|src/window/tests/WindowTrackerTests.cpp
        tracked-windows-tests|src/window/tests/TrackedWindowsTests.cpp
        window-animation-core-tests|src/window/tests/WindowAnimationCoreTests.cpp
        window-warp-lifetime-tests|src/window/tests/WindowWarpLifetimeTests.cpp
        window-close-draw-tests|src/window/tests/WindowCloseDrawTests.cpp
        window-close-bind-tests|src/window/tests/WindowCloseBindTests.cpp
        window-close-admission-tests|src/window/tests/WindowCloseAdmissionTests.cpp
        window-mapped-admission-tests|src/window/tests/WindowMappedAdmissionTests.cpp
        window-mapped-draw-admission-tests|src/window/tests/WindowMappedDrawAdmissionTests.cpp
        window-mapped-presentation-tests|src/window/tests/WindowMappedPresentationTests.cpp
        window-dying-frame-tests|src/window/tests/WindowDyingFrameTests.cpp
)
    string(REPLACE "|" ";" _hyprimate_window_test_parts "${_hyprimate_window_test}")
    list(GET _hyprimate_window_test_parts 0 _hyprimate_window_test_target)
    list(GET _hyprimate_window_test_parts 1 _hyprimate_window_test_source)
    add_executable(${_hyprimate_window_test_target} ${_hyprimate_window_test_source})
    target_link_libraries(${_hyprimate_window_test_target} PRIVATE hyprimate-core)
    target_include_directories(${_hyprimate_window_test_target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME ${_hyprimate_window_test_target} COMMAND ${_hyprimate_window_test_target})
    unset(_hyprimate_window_test_parts)
    unset(_hyprimate_window_test_target)
    unset(_hyprimate_window_test_source)
endforeach()

add_executable(window-animations-tests src/window/tests/WindowAnimationsTests.cpp)
if(HYPRIMATE_DIAGNOSTICS)
    target_compile_definitions(window-animations-tests PRIVATE HYPRIMATE_DIAGNOSTICS=1)
endif()
target_link_libraries(window-animations-tests PRIVATE hyprimate-core)
target_include_directories(window-animations-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests ${CONFIG_SNAPSHOT_DIR})
add_test(NAME window-animations-tests COMMAND window-animations-tests)


add_executable(sheet-mesh-tests src/window/tests/SheetMeshTests.cpp)
target_link_libraries(sheet-mesh-tests PRIVATE sheet-oracle liquid-oracle)
target_include_directories(sheet-mesh-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME sheet-mesh-tests COMMAND sheet-mesh-tests)

add_executable(slot-pool-tests src/window/tests/SlotPoolTests.cpp)
target_include_directories(slot-pool-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME slot-pool-tests COMMAND slot-pool-tests)
