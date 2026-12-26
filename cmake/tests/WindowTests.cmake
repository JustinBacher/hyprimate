# Hyprimate-core-only window tests (identical declarations, in original order):
foreach(_hyprimate_window_test IN ITEMS
        window-tracker-tests|tests/WindowTrackerTests.cpp
        tracked-windows-tests|tests/TrackedWindowsTests.cpp
        window-animation-core-tests|tests/WindowAnimationCoreTests.cpp
        window-warp-lifetime-tests|tests/WindowWarpLifetimeTests.cpp
        window-close-draw-tests|tests/WindowCloseDrawTests.cpp
        window-close-bind-tests|tests/WindowCloseBindTests.cpp
        window-close-admission-tests|tests/WindowCloseAdmissionTests.cpp
        window-mapped-admission-tests|tests/WindowMappedAdmissionTests.cpp
        window-mapped-draw-admission-tests|tests/WindowMappedDrawAdmissionTests.cpp
        window-mapped-presentation-tests|tests/WindowMappedPresentationTests.cpp
        window-dying-frame-tests|tests/WindowDyingFrameTests.cpp
)
    string(REPLACE "|" ";" _hyprimate_window_test_parts "${_hyprimate_window_test}")
    list(GET _hyprimate_window_test_parts 0 _hyprimate_window_test_target)
    list(GET _hyprimate_window_test_parts 1 _hyprimate_window_test_source)
    add_executable(${_hyprimate_window_test_target} ${_hyprimate_window_test_source})
    target_link_libraries(${_hyprimate_window_test_target} PRIVATE hyprimate-core)
    add_test(NAME ${_hyprimate_window_test_target} COMMAND ${_hyprimate_window_test_target})
    unset(_hyprimate_window_test_parts)
    unset(_hyprimate_window_test_target)
    unset(_hyprimate_window_test_source)
endforeach()

add_executable(presentation-tracker-tests tests/PresentationTrackerTests.cpp)
target_include_directories(presentation-tracker-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME presentation-tracker-tests COMMAND presentation-tracker-tests)

add_executable(window-animations-tests tests/WindowAnimationsTests.cpp)
if(HYPRIMATE_DIAGNOSTICS)
    target_compile_definitions(window-animations-tests PRIVATE HYPRIMATE_DIAGNOSTICS=1)
endif()
target_link_libraries(window-animations-tests PRIVATE hyprimate-core)
target_include_directories(window-animations-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests ${CONFIG_SNAPSHOT_DIR})
add_test(NAME window-animations-tests COMMAND window-animations-tests)


add_executable(sheet-mesh-tests tests/SheetMeshTests.cpp)
target_link_libraries(sheet-mesh-tests PRIVATE sheet-oracle liquid-oracle)
target_include_directories(sheet-mesh-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME sheet-mesh-tests COMMAND sheet-mesh-tests)

add_executable(slot-pool-tests tests/SlotPoolTests.cpp)
target_include_directories(slot-pool-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME slot-pool-tests COMMAND slot-pool-tests)
