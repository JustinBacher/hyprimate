target_sources(hyprimate-core PRIVATE
    src/window/liquid/EdgeTransition.cpp
    src/window/liquid/LiquidLifecycle.cpp
    src/window/liquid/LiquidPose.cpp
    src/window/liquid/LiquidMesh.cpp
)

if(BUILD_TESTING)
    add_executable(liquid-mesh-tests src/window/liquid/tests/LiquidMeshTests.cpp)
    target_link_libraries(liquid-mesh-tests PRIVATE hyprimate-core)
    target_include_directories(liquid-mesh-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME liquid-mesh-tests COMMAND liquid-mesh-tests)
endif()
