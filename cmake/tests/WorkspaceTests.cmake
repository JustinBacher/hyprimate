foreach(_hyprimate_workspace_test IN ITEMS
        workspace-transition-tests|src/workspace/tests/WorkspaceTransitionTests.cpp
        workspace-turn-tests|src/workspace/tests/WorkspaceTurnTests.cpp
        workspace-hook-lifetime-tests|src/workspace/tests/WorkspaceHookLifetimeTests.cpp
        workspace-capture-activity-tests|src/workspace/tests/WorkspaceCaptureActivityTests.cpp
        workspace-inventory-tests|src/workspace/tests/WorkspaceInventoryTests.cpp
        workspace-inventory-package-tests|src/workspace/tests/WorkspaceInventoryPackageTests.cpp)
    string(REPLACE "|" ";" _hyprimate_workspace_test_parts "${_hyprimate_workspace_test}")
    list(GET _hyprimate_workspace_test_parts 0 _hyprimate_workspace_test_target)
    list(GET _hyprimate_workspace_test_parts 1 _hyprimate_workspace_test_source)
    add_executable(${_hyprimate_workspace_test_target} ${_hyprimate_workspace_test_source})
    target_link_libraries(${_hyprimate_workspace_test_target} PRIVATE hyprimate-core)
    target_include_directories(${_hyprimate_workspace_test_target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME ${_hyprimate_workspace_test_target} COMMAND ${_hyprimate_workspace_test_target})
    unset(_hyprimate_workspace_test_parts)
    unset(_hyprimate_workspace_test_target)
    unset(_hyprimate_workspace_test_source)
endforeach()
