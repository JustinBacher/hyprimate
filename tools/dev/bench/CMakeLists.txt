# Older revisions compiled the native models into hyprimate-core.
function(link_benchmark_oracles target)
    foreach(oracle IN LISTS ARGN)
        if(NOT TARGET ${oracle})
            target_link_libraries(${target} PRIVATE hyprimate-core)
            return()
        endif()
    endforeach()
    target_link_libraries(${target} PRIVATE ${ARGN})
endfunction()

# The operator new counting replacement lives only in the throughput benchmark.
add_executable(hyprimate-bench BenchMain.cpp BenchGeometry.cpp BenchBubble.cpp BenchSmoke.cpp BenchSheets.cpp BenchConstruction.cpp
    ${HYPRIMATE_SOURCE_DIR}/src/window/smoke/Smoke.cpp ${HYPRIMATE_SOURCE_DIR}/src/window/smoke/SmokeTransit.cpp)
link_benchmark_oracles(hyprimate-bench liquid-oracle paper-oracle bubble-oracle construction-oracle
    cloth-oracle cloth-threaded sheet-oracle swarm-oracle)
target_compile_options(hyprimate-bench PRIVATE -Wall -Wextra)
target_compile_features(hyprimate-bench PRIVATE cxx_std_26)

# Paced pose publication is not a throughput microbenchmark: the CPU scheduler and wall clock
# are part of the measurement. Keep it out of deterministic checksum/allocation comparisons.
add_executable(paper-cadence PaperCadence.cpp)
target_compile_features(paper-cadence PRIVATE cxx_std_23)
target_compile_options(paper-cadence PRIVATE -Wall -Wextra)
target_link_libraries(paper-cadence PRIVATE shader-package-wasm)
# A staged package already exists; pass its manifest on the command line.
if(TARGET paper-crumple-package)
    add_dependencies(paper-cadence paper-crumple-package)
endif()
