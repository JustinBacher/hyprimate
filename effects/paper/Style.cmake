set(paper_worker_source effects/paper/paper-worker)
set(paper_resize_source effects/paper/paper-resize)
set(paper_crumple_source effects/paper/paper-crumple)
set(paper_generated_dir "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders")

hyprimate_wasm_package_is_staged(paper-worker paper_worker_staged)
hyprimate_wasm_package_is_staged(paper-resize paper_resize_staged)
hyprimate_wasm_package_is_staged(paper-crumple paper_crumple_staged)

if(NOT paper_worker_staged OR NOT paper_resize_staged)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(paper_index_name surface-indices.u32le)
    set(paper_index_generator "${CMAKE_CURRENT_SOURCE_DIR}/${paper_worker_source}/generate-indices.py")
    set(paper_index_source "${CMAKE_CURRENT_BINARY_DIR}/paper-assets/${paper_index_name}")
    add_custom_command(OUTPUT "${paper_index_source}"
        COMMAND "${Python3_EXECUTABLE}" "${paper_index_generator}" "${paper_index_source}"
        DEPENDS "${paper_index_generator}"
        VERBATIM)
    add_custom_target(paper-surface-indices DEPENDS "${paper_index_source}")

    foreach(paper_variant IN ITEMS worker resize)
        if(NOT paper_${paper_variant}_staged)
            set(paper_${paper_variant}_output "${paper_generated_dir}/paper-${paper_variant}")
            set(paper_${paper_variant}_indices "${paper_${paper_variant}_output}/${paper_index_name}")
            add_custom_command(OUTPUT "${paper_${paper_variant}_indices}"
                COMMAND "${CMAKE_COMMAND}" -E make_directory "${paper_${paper_variant}_output}"
                COMMAND "${CMAKE_COMMAND}" -E copy "${paper_index_source}" "${paper_${paper_variant}_indices}"
                DEPENDS "${paper_index_source}" paper-surface-indices
                VERBATIM)
        endif()
    endforeach()
endif()

set(paper_interaction_sources
    effects/paper/model/PaperInteraction.cpp
    effects/paper/model/PaperBounds.cpp)
set(paper_grid_shared_assets
    ${paper_worker_source}/paper-common.glsl
    ${paper_worker_source}/paper.vert
    ${paper_worker_source}/shadow-depth.frag
    ${paper_worker_source}/desktop-shadow.vert
    ${paper_worker_source}/desktop-shadow.frag)

if(NOT paper_worker_staged)
    hyprimate_add_wasm_package(paper-worker INSTALL
        MANIFEST "${paper_worker_source}/effect.json"
        OUTPUT_DIR "${paper_worker_output}"
        SOURCES ${paper_worker_source}/simulation.cpp ${paper_interaction_sources}
            ${HYPRIMATE_MUSL_MATH_SOURCES}
        ASSETS
            ${paper_worker_source}/effect.json
            ${paper_worker_source}/paper.frag
            ${paper_worker_source}/present.frag
            ${paper_worker_source}/shadow-depth.vert
            ${paper_grid_shared_assets}
        GENERATED_ASSETS "${paper_worker_indices}"
        COMPILE_OPTIONS -ffp-contract=off
        C_OPTIONS ${HYPRIMATE_MUSL_MATH_C_OPTIONS}
        LINK_OPTIONS -Wl,--strip-all)
endif()

if(NOT paper_resize_staged)
    hyprimate_add_wasm_package(paper-resize INSTALL
        MANIFEST "${paper_resize_source}/effect.json"
        OUTPUT_DIR "${paper_resize_output}"
        SOURCES ${paper_resize_source}/simulation.cpp ${paper_interaction_sources}
            ${HYPRIMATE_MUSL_MATH_SOURCES}
        ASSETS
            ${paper_resize_source}/effect.json
            ${paper_resize_source}/paper.frag
            ${paper_resize_source}/present.frag
            ${paper_resize_source}/shadow-depth.vert
            ${paper_grid_shared_assets}
        GENERATED_ASSETS "${paper_resize_indices}"
        COMPILE_OPTIONS -ffp-contract=off
        C_OPTIONS ${HYPRIMATE_MUSL_MATH_C_OPTIONS}
        LINK_OPTIONS -Wl,--strip-all)
endif()

# Paper Open replay and the install use the same crumple package, including staged overrides.
if(paper_crumple_staged)
    set(paper_open_package "${HYPRIMATE_STAGED_SHADER_DIR}/paper-crumple")
else()
    set(paper_open_package "${paper_generated_dir}/paper-crumple")
    set(paper_crumple_target_options -msimd128 -mbulk-memory -mnontrapping-fptoint)
    hyprimate_add_wasm_package(paper-crumple INSTALL
        MANIFEST "${paper_crumple_source}/effect.json"
        OUTPUT_DIR "${paper_open_package}"
        SOURCES
            ${paper_crumple_source}/simulation.cpp
            effects/paper/model/PaperCrumple.cpp
            effects/paper/model/PaperTopology.cpp
            effects/paper/model/PaperContact.cpp
            ${paper_interaction_sources}
            ${HYPRIMATE_MUSL_MATH_SOURCES}
            effects/paper/model/PaperRenderMesh.cpp
        ASSETS
            ${paper_crumple_source}/effect.json
            ${paper_crumple_source}/paper-common.glsl
            ${paper_crumple_source}/paper.vert
            ${paper_crumple_source}/shadow-depth.vert
            ${paper_crumple_source}/desktop-shadow.vert
            ${paper_worker_source}/paper.frag
            ${paper_worker_source}/shadow-depth.frag
            ${paper_worker_source}/desktop-shadow.frag
            ${paper_worker_source}/present.frag
        COMPILE_OPTIONS -O3 -fhosted -ffp-contract=off ${paper_crumple_target_options}
        C_OPTIONS ${HYPRIMATE_MUSL_MATH_C_OPTIONS}
        LINK_OPTIONS -Wl,--strip-all ${paper_crumple_target_options})
endif()

if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)
    add_library(paper-oracle STATIC
        effects/paper/model/PaperBounds.cpp
        effects/paper/model/PaperCrumple.cpp
        effects/paper/model/PaperInteraction.cpp
        effects/paper/model/PaperTopology.cpp
        effects/paper/model/PaperContact.cpp
    )
    target_include_directories(paper-oracle PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/effects")
    target_link_libraries(paper-oracle PUBLIC hyprimate-core PRIVATE Threads::Threads)
    target_compile_options(paper-oracle PRIVATE -ffp-contract=off)
    target_link_libraries(paper-oracle PRIVATE hyprimate-musl-math)
endif()

if(BUILD_TESTING)
    add_executable(paper-crumple-tests effects/paper/tests/PaperCrumpleTests.cpp)
    target_link_libraries(paper-crumple-tests PRIVATE paper-oracle)
    target_include_directories(paper-crumple-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME paper-crumple-tests COMMAND paper-crumple-tests)

    add_executable(paper-packing-tests effects/paper/tests/PaperPackingTests.cpp)
    target_link_libraries(paper-packing-tests PRIVATE paper-oracle)
    target_include_directories(paper-packing-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME paper-packing-tests COMMAND paper-packing-tests)

    if(TARGET paper-crumple-package OR EXISTS "${paper_open_package}/effect.json")
        add_executable(paper-package-worker-tests effects/paper/tests/PaperPackageWorkerTests.cpp)
        target_link_libraries(paper-package-worker-tests PRIVATE shader-gles PkgConfig::TEST_EGL)
        target_include_directories(paper-package-worker-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        if(TARGET paper-crumple-package)
            add_dependencies(paper-package-worker-tests paper-crumple-package)
        endif()
        add_test(NAME paper-package-worker-tests COMMAND paper-package-worker-tests
            "${paper_open_package}/effect.json")
        set_tests_properties(paper-package-worker-tests PROPERTIES
            ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77 TIMEOUT 30)
    endif()

    foreach(kind IN ITEMS Topology Contact Interaction)
        string(TOLOWER "${kind}" target)
        add_executable(paper-${target}-tests effects/paper/tests/Paper${kind}Tests.cpp)
        target_link_libraries(paper-${target}-tests PRIVATE paper-oracle)
        target_include_directories(paper-${target}-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        add_test(NAME paper-${target}-tests COMMAND paper-${target}-tests)
    endforeach()

    add_executable(paper-contact-meter-tests
        effects/paper/tests/PaperContactMeterTests.cpp
        effects/paper/model/PaperContact.cpp)
    target_compile_definitions(paper-contact-meter-tests PRIVATE HYPRIMATE_PAPER_CONTACT_METER=1)
    target_link_libraries(paper-contact-meter-tests PRIVATE paper-oracle)
    target_include_directories(paper-contact-meter-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
        ${CMAKE_CURRENT_SOURCE_DIR}/effects/paper/tests)
    add_test(NAME paper-contact-meter-tests COMMAND paper-contact-meter-tests)

    add_executable(paper-render-mesh-failure-tests
        effects/paper/tests/PaperRenderMeshFailureTests.cpp
        effects/paper/model/PaperRenderMesh.cpp)
    target_link_libraries(paper-render-mesh-failure-tests PRIVATE hyprimate-core)
    target_include_directories(paper-render-mesh-failure-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/effects
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME paper-render-mesh-failure-tests COMMAND paper-render-mesh-failure-tests)

    option(HYPRIMATE_PAPER_OPEN_REPLAY "Enable the real Paper Open offscreen replay" OFF)
    if(EXISTS "${WASI_SDK_PATH}/bin/clang++" AND
       EXISTS "${WASI_SDK_PATH}/share/wasi-sysroot")
        set(paper_crumple_wasi "${CMAKE_CURRENT_BINARY_DIR}/paper-crumple-wasi/model.wasm")
        hyprimate_add_wasm_module("${paper_crumple_wasi}"
            SDK "${WASI_SDK_PATH}"
            SOURCES
                effects/paper/tests/PaperCrumpleWasiGuest.cpp
                effects/paper/model/PaperCrumple.cpp
                effects/paper/model/PaperTopology.cpp
                effects/paper/model/PaperContact.cpp
                effects/paper/model/PaperInteraction.cpp
                ${HYPRIMATE_MUSL_MATH_SOURCES}
            LINK_OPTIONS -Wl,--strip-all
            COMPILE_OPTIONS -ffp-contract=off
            C_OPTIONS ${HYPRIMATE_MUSL_MATH_C_OPTIONS})
        add_custom_target(paper-crumple-wasi-guest DEPENDS "${paper_crumple_wasi}")
        # This oracle replay uses ImportProfile::PaperOpenFiberProbe, which exists only in the
        # BUILD_TESTING probe runtime, so it links that archive only and never shader-wasm
        # (or shader-gles, which would pull shader-wasm in).
        add_executable(paper-crumple-wasi-replay effects/paper/tests/PaperCrumpleWasiReplay.cpp)
        add_dependencies(paper-crumple-wasi-replay paper-crumple-wasi-guest)
        target_link_libraries(paper-crumple-wasi-replay PRIVATE
            shader-wasm-paper-probe paper-oracle)
        target_include_directories(paper-crumple-wasi-replay PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")
        add_test(NAME paper-crumple-wasi-replay
            COMMAND paper-crumple-wasi-replay "${paper_crumple_wasi}")
    endif()
    if(HYPRIMATE_PAPER_OPEN_REPLAY)
        if(TARGET paper-crumple-package)
            add_custom_target(paper-open-package-guest)
            add_dependencies(paper-open-package-guest paper-crumple-package)
        else()
            add_custom_target(paper-open-package-guest DEPENDS "${paper_open_package}/effect.json")
        endif()
        add_executable(paper-open-package-replay
            effects/paper/tests/PaperOpenPackageReplay.cpp
            effects/paper/model/PaperRenderMesh.cpp)
        add_dependencies(paper-open-package-replay paper-open-package-guest)
        target_link_libraries(paper-open-package-replay PRIVATE
            shader-gles shader-wasm paper-oracle PkgConfig::TEST_EGL)
        target_include_directories(paper-open-package-replay PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/tests")
        add_executable(paper-close-pacing-replay effects/paper/tests/PaperClosePacingReplay.cpp)
        add_dependencies(paper-close-pacing-replay paper-open-package-guest)
        target_link_libraries(paper-close-pacing-replay PRIVATE
            shader-gles shader-wasm hyprimate-core PkgConfig::TEST_EGL)
        target_include_directories(paper-close-pacing-replay PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/tests")
        add_executable(paper-close-cost effects/paper/tests/PaperCloseCost.cpp
            effects/paper/model/PaperRenderMesh.cpp)
        add_dependencies(paper-close-cost paper-open-package-guest)
        target_link_libraries(paper-close-cost PRIVATE
            shader-gles shader-wasm paper-oracle)
        add_test(NAME paper-open-package-replay COMMAND paper-open-package-replay
            "${paper_open_package}/effect.json")
        add_test(NAME paper-large-open-replay COMMAND paper-open-package-replay
            "${paper_open_package}/effect.json" --large-open-probe)
        set_tests_properties(paper-large-open-replay PROPERTIES TIMEOUT 120 LABELS "opt-in;paper-open")
        add_test(NAME paper-fresh-close-seeded-replay COMMAND paper-open-package-replay
            "${paper_open_package}/effect.json" --fresh-close-probe 444 304 5000 627572290321419751)
        set_tests_properties(paper-fresh-close-seeded-replay PROPERTIES TIMEOUT 120 LABELS "opt-in;paper-close")
        add_test(NAME paper-clipped-close-replay COMMAND paper-open-package-replay
            "${paper_open_package}/effect.json" --clipped-close-probe)
        set_tests_properties(paper-clipped-close-replay PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77
            LABELS "opt-in;paper-close" ENVIRONMENT "EGL_PLATFORM=surfaceless")
        add_test(NAME paper-open-package-es30-replay COMMAND paper-open-package-replay
            "${paper_open_package}/effect.json" --require-es30)
        add_test(NAME paper-open-best-effort-close-replay COMMAND paper-open-package-replay
            "${paper_open_package}/effect.json" --best-effort-close)
        add_test(NAME paper-open-best-effort-close-es30-replay COMMAND paper-open-package-replay
            "${paper_open_package}/effect.json" --best-effort-close --require-es30)
        add_test(NAME paper-concurrent-close-replay COMMAND paper-open-package-replay
            "${paper_open_package}/effect.json" --concurrent-close)
        add_test(NAME paper-concurrent-close-es30-replay COMMAND paper-open-package-replay
            "${paper_open_package}/effect.json" --concurrent-close --require-es30)
        set_tests_properties(paper-concurrent-close-replay PROPERTIES
            TIMEOUT 90 SKIP_RETURN_CODE 77 LABELS "opt-in;paper-close"
            ENVIRONMENT "EGL_PLATFORM=surfaceless;LP_NUM_THREADS=2")
        set_tests_properties(paper-open-package-replay PROPERTIES
            TIMEOUT 1200 SKIP_RETURN_CODE 77 LABELS "opt-in;paper-open"
            ENVIRONMENT "EGL_PLATFORM=surfaceless")
        set_tests_properties(paper-open-best-effort-close-replay PROPERTIES
            TIMEOUT 90 SKIP_RETURN_CODE 77 LABELS "opt-in;paper-open;paper-close"
            ENVIRONMENT "EGL_PLATFORM=surfaceless;LP_NUM_THREADS=2")
        set_tests_properties(paper-open-package-es30-replay PROPERTIES
            TIMEOUT 1200 LABELS "opt-in;paper-open")
        set_tests_properties(paper-concurrent-close-es30-replay PROPERTIES
            TIMEOUT 90 LABELS "opt-in;paper-close")
        set_tests_properties(paper-open-best-effort-close-es30-replay PROPERTIES
            TIMEOUT 90 LABELS "opt-in;paper-open;paper-close")
        hyprimate_configure_es30_test(paper-open-package-es30-replay
            paper-concurrent-close-es30-replay paper-open-best-effort-close-es30-replay)
        set_property(TEST paper-concurrent-close-es30-replay
            paper-open-best-effort-close-es30-replay APPEND PROPERTY ENVIRONMENT
            LP_NUM_THREADS=2)
    endif()
    add_executable(shader-paper-resize-package-replay
        effects/paper/tests/PaperResizePackageReplay.cpp)
    target_link_libraries(shader-paper-resize-package-replay PRIVATE
        shader-gles paper-oracle PkgConfig::TEST_EGL)
    target_include_directories(shader-paper-resize-package-replay PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    if(HYPRIMATE_STAGED_SHADER_DIR AND EXISTS "${HYPRIMATE_STAGED_SHADER_DIR}/paper-resize")
        set(paper_resize_package "${HYPRIMATE_STAGED_SHADER_DIR}/paper-resize")
    else()
        set(paper_resize_package "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/paper-resize")
        add_dependencies(shader-paper-resize-package-replay paper-resize-package)
    endif()
    add_test(NAME shader-paper-resize-package-replay
        COMMAND shader-paper-resize-package-replay "${paper_resize_package}/effect.json")
    add_test(NAME shader-paper-resize-package-es30-replay
        COMMAND shader-paper-resize-package-replay
            "${paper_resize_package}/effect.json" --require-es30)
    set_tests_properties(shader-paper-resize-package-replay PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    hyprimate_configure_es30_test(shader-paper-resize-package-es30-replay)

    if(HYPRIMATE_STAGED_SHADER_DIR AND EXISTS "${HYPRIMATE_STAGED_SHADER_DIR}/paper-worker")
        set(paper_worker_package "${HYPRIMATE_STAGED_SHADER_DIR}/paper-worker")
    else()
        set(paper_worker_package "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/paper-worker")
    endif()
    add_executable(paper-package-tests effects/paper/tests/PaperPackageTests.cpp)
    target_compile_definitions(paper-package-tests PRIVATE
        PAPER_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/effects/paper/tests/golden")
    target_include_directories(paper-package-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_include_directories(paper-package-tests SYSTEM PRIVATE "${WASMTIME_INCLUDE_DIR}")
    target_link_libraries(paper-package-tests PRIVATE
        shader-gles paper-oracle PkgConfig::TEST_EGL PNG::PNG)
    foreach(pkg paper-worker-package paper-resize-package paper-crumple-package)
        if(TARGET ${pkg})
            add_dependencies(paper-package-tests ${pkg})
        endif()
    endforeach()
    add_test(NAME paper-package-tests
        COMMAND paper-package-tests
            "${paper_worker_package}/effect.json"
            "${paper_resize_package}/effect.json"
            "${paper_open_package}/effect.json")
    add_test(NAME paper-package-es30-tests
        COMMAND paper-package-tests
            "${paper_worker_package}/effect.json"
            "${paper_resize_package}/effect.json"
            "${paper_open_package}/effect.json"
            --require-es30)
    set_tests_properties(paper-package-tests PROPERTIES
        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    hyprimate_configure_es30_test(paper-package-es30-tests)
endif()
