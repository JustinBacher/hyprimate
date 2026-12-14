if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)
    add_library(liquid-oracle STATIC
        src/window/liquid/EdgeTransition.cpp
        src/window/liquid/LiquidLifecycle.cpp
        src/window/liquid/LiquidPose.cpp
        src/window/liquid/LiquidMesh.cpp
    )
    target_link_libraries(liquid-oracle PUBLIC hyprimate-core)
endif()

if(BUILD_TESTING)
    add_executable(liquid-mesh-tests src/window/liquid/tests/LiquidMeshTests.cpp)
    target_link_libraries(liquid-mesh-tests PRIVATE liquid-oracle)
    target_include_directories(liquid-mesh-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME liquid-mesh-tests COMMAND liquid-mesh-tests)
endif()
