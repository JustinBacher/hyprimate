set(construction_dir ${CMAKE_CURRENT_LIST_DIR})

if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)
    add_library(construction-oracle STATIC
        ${construction_dir}/ConstructionSite.cpp
        ${construction_dir}/ConstructionCrew.cpp
        ${construction_dir}/ConstructionCloseSite.cpp
        ${construction_dir}/ConstructionCloseSource.cpp
        ${construction_dir}/ConstructionCloseArt.cpp
        ${construction_dir}/ConstructionMotionArt.cpp
        ${construction_dir}/ConstructionCraneArt.cpp
        ${construction_dir}/ConstructionPieceArt.cpp
        ${construction_dir}/ConstructionMotionSite.cpp
        ${construction_dir}/studies/IntactTransport.cpp
        ${construction_dir}/studies/IntactTransportCarry.cpp
        ${construction_dir}/studies/IntactTransportCrane.cpp
        ${construction_dir}/studies/EdgeStretch.cpp
        ${construction_dir}/studies/PieceRelocation.cpp
        ${construction_dir}/studies/RegionalClose.cpp
        ${construction_dir}/studies/RegionalCloseMesh.cpp)
    target_link_libraries(construction-oracle PUBLIC hyprimate-core)
endif()

if(BUILD_TESTING)
    function(add_construction_test target test_source)
        add_executable(${target} ${construction_dir}/${test_source} ${ARGN})
        target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        target_link_libraries(${target} PRIVATE construction-oracle)
        add_test(NAME ${target} COMMAND ${target})
    endfunction()
    add_construction_test(construction-site-tests tests/ConstructionSiteTests.cpp)
    add_construction_test(construction-motion-art-tests tests/ConstructionMotionArtTests.cpp)
    add_construction_test(construction-transport-art-tests tests/ConstructionTransportArtTests.cpp)
    add_construction_test(construction-motion-site-tests tests/ConstructionMotionSiteTests.cpp)
    add_construction_test(construction-intact-transport-tests studies/tests/IntactTransportTests.cpp)
    add_construction_test(construction-edge-stretch-tests studies/tests/EdgeStretchTests.cpp)
    add_construction_test(construction-piece-relocation-tests studies/tests/PieceRelocationTests.cpp)
    add_construction_test(construction-regional-close-tests studies/tests/RegionalCloseTests.cpp)
    add_construction_test(construction-publication-tests tests/ConstructionPublicationTests.cpp)
    add_construction_test(construction-close-site-tests tests/ConstructionCloseSiteTests.cpp)

    hyprimate_wasm_package_is_staged(construction construction_test_staged)
    set(construction_test_manifest "")
    if(construction_test_staged)
        set(construction_test_manifest
            "${HYPRIMATE_STAGED_SHADER_DIR}/construction/effect-unified.json")
    elseif(TARGET construction-package)
        set(construction_test_manifest
            "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/construction/effect-unified.json")
    endif()

    if(construction_test_manifest)
        add_executable(construction-package-tests
            ${construction_dir}/tests/ConstructionPackageTests.cpp)
        if(TARGET construction-package)
            add_dependencies(construction-package-tests construction-package)
        endif()
        target_include_directories(construction-package-tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/tests
            ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
        target_compile_definitions(construction-package-tests PRIVATE
            CONSTRUCTION_GOLDEN_DIR="${construction_dir}/tests/golden")
        target_link_libraries(construction-package-tests PRIVATE
            shader-gles construction-oracle PkgConfig::TEST_EGL PNG::PNG)
        add_test(NAME construction-package-tests
            COMMAND construction-package-tests "${construction_test_manifest}")
        set_tests_properties(construction-package-tests PROPERTIES
            ENVIRONMENT "EGL_PLATFORM=surfaceless"
            SKIP_RETURN_CODE 77)
        add_test(NAME construction-package-es30-tests
            COMMAND construction-package-tests "${construction_test_manifest}" --require-es30)
        hyprimate_configure_es30_test(construction-package-es30-tests)
    endif()
endif()
