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

add_executable(got-redirect-tests tests/GotRedirectTests.cpp tests/GotRedirect.cpp)
target_include_directories(got-redirect-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_compile_definitions(got-redirect-tests PRIVATE HYPRIMATE_GOT_REDIRECT_TESTING=1)
target_compile_options(got-redirect-tests PRIVATE -fplt)
target_link_options(got-redirect-tests PRIVATE -Wl,-z,now,-z,relro)
target_link_libraries(got-redirect-tests PRIVATE ${CMAKE_DL_LIBS})
add_test(NAME got-redirect-tests COMMAND got-redirect-tests)

# -fsemantic-interposition: clang at -O2 otherwise inlines
# hyprimate_import_value/hyprimate_import_bias into hyprimate_import_consumer
# and constant-folds it (mov $10), leaving no PLT/JUMP_SLOT entries for
# writable_plugin_imports to find; GCC calls through the PLT by default.
add_library(plugin-import-fixture SHARED tests/PluginImportFixture.cpp)
target_compile_options(plugin-import-fixture PRIVATE -fsemantic-interposition)
target_link_options(plugin-import-fixture PRIVATE -Wl,-z,lazy,-z,relro)
add_library(plugin-import-protected-fixture SHARED tests/PluginImportFixture.cpp)
target_compile_options(plugin-import-protected-fixture PRIVATE -fsemantic-interposition)
target_link_options(plugin-import-protected-fixture PRIVATE -Wl,-z,now,-z,relro)
add_executable(plugin-import-tests tests/PluginImportTests.cpp)
target_include_directories(plugin-import-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(plugin-import-tests PRIVATE ${CMAKE_DL_LIBS})
add_dependencies(plugin-import-tests plugin-import-fixture plugin-import-protected-fixture)
add_test(NAME plugin-import-tests COMMAND plugin-import-tests
    $<TARGET_FILE:plugin-import-fixture> $<TARGET_FILE:plugin-import-protected-fixture>)

add_executable(slot-pool-tests tests/SlotPoolTests.cpp)
target_include_directories(slot-pool-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME slot-pool-tests COMMAND slot-pool-tests)
