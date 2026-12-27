set(construction_package_dir "${CMAKE_CURRENT_LIST_DIR}/construction")
set(construction_models "${CMAKE_CURRENT_SOURCE_DIR}/effects/construction/model")
set(construction_tests_dir "${CMAKE_CURRENT_LIST_DIR}/tests")

hyprimate_wasm_package_is_staged(construction construction_staged)
if(NOT construction_staged)
    set(construction_output "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/construction")
    set(construction_atlas "${construction_output}/atlas.png")
    set(construction_atlas_source "${construction_models}/art/construction.png")

    add_executable(construction-atlas EXCLUDE_FROM_ALL "${construction_package_dir}/atlas.cpp")
    target_link_libraries(construction-atlas PRIVATE PNG::PNG)

    # Native replay embeds the original straight-alpha PNG and premultiplies it independently.
    add_custom_command(OUTPUT "${construction_atlas}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${construction_output}"
        COMMAND construction-atlas "${construction_atlas_source}" "${construction_atlas}"
        DEPENDS construction-atlas "${construction_atlas_source}"
        VERBATIM)

    hyprimate_add_wasm_package(construction
        OUTPUT_DIR "${construction_output}"
        MANIFEST "${construction_package_dir}/effect.json"
        INSTALL
        SOURCES
            "${construction_package_dir}/simulation.cpp"
            "${construction_models}/ConstructionSite.cpp"
            "${construction_models}/ConstructionCrew.cpp"
            "${construction_models}/ConstructionMotionSite.cpp"
            "${construction_models}/ConstructionMotionArt.cpp"
            "${construction_models}/ConstructionCraneArt.cpp"
            "${construction_models}/ConstructionPieceArt.cpp"
            "${construction_models}/studies/IntactTransport.cpp"
            "${construction_models}/studies/IntactTransportCarry.cpp"
            "${construction_models}/studies/IntactTransportCrane.cpp"
            "${construction_models}/studies/EdgeStretch.cpp"
            "${construction_models}/studies/PieceRelocation.cpp"
            "${construction_models}/ConstructionCloseSite.cpp"
            "${construction_models}/ConstructionCloseSource.cpp"
            "${construction_models}/ConstructionCloseArt.cpp"
            "${construction_models}/studies/RegionalClose.cpp"
            "${construction_models}/studies/RegionalCloseMesh.cpp"
        ASSETS
            "${construction_package_dir}/effect.json"
            "${construction_package_dir}/effect-close.json"
            "${construction_package_dir}/effect-crew-carry.json"
            "${construction_package_dir}/effect-resize.json"
            "${construction_package_dir}/effect-unified.json"
            "${construction_package_dir}/close.vert"
            "${construction_package_dir}/construction.vert"
            "${construction_package_dir}/construction.frag"
        GENERATED_ASSETS "${construction_atlas}"
        LINK_OPTIONS -Wl,--strip-all)
endif()

if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)
    add_library(construction-oracle STATIC
        ${construction_models}/ConstructionSite.cpp
        ${construction_models}/ConstructionCrew.cpp
        ${construction_models}/ConstructionCloseSite.cpp
        ${construction_models}/ConstructionCloseSource.cpp
        ${construction_models}/ConstructionCloseArt.cpp
        ${construction_models}/ConstructionMotionArt.cpp
        ${construction_models}/ConstructionCraneArt.cpp
        ${construction_models}/ConstructionPieceArt.cpp
        ${construction_models}/ConstructionMotionSite.cpp
        ${construction_models}/studies/IntactTransport.cpp
        ${construction_models}/studies/IntactTransportCarry.cpp
        ${construction_models}/studies/IntactTransportCrane.cpp
        ${construction_models}/studies/EdgeStretch.cpp
        ${construction_models}/studies/PieceRelocation.cpp
        ${construction_models}/studies/RegionalClose.cpp
        ${construction_models}/studies/RegionalCloseMesh.cpp)
    target_include_directories(construction-oracle PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/effects")
    target_link_libraries(construction-oracle PUBLIC hyprimate-core)
endif()

if(BUILD_TESTING)
    function(add_construction_test target test_source)
        add_executable(${target} ${construction_tests_dir}/${test_source} ${ARGN})
        target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        target_link_libraries(${target} PRIVATE construction-oracle)
        add_test(NAME ${target} COMMAND ${target})
    endfunction()
    add_construction_test(construction-site-tests ConstructionSiteTests.cpp)
    add_construction_test(construction-motion-art-tests ConstructionMotionArtTests.cpp)
    add_construction_test(construction-transport-art-tests ConstructionTransportArtTests.cpp)
    add_construction_test(construction-motion-site-tests ConstructionMotionSiteTests.cpp)
    add_construction_test(construction-intact-transport-tests IntactTransportTests.cpp)
    add_construction_test(construction-edge-stretch-tests EdgeStretchTests.cpp)
    add_construction_test(construction-piece-relocation-tests PieceRelocationTests.cpp)
    add_construction_test(construction-regional-close-tests RegionalCloseTests.cpp)
    add_construction_test(construction-publication-tests ConstructionPublicationTests.cpp)
    add_construction_test(construction-close-site-tests ConstructionCloseSiteTests.cpp)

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
            ${construction_tests_dir}/ConstructionPackageTests.cpp)
        if(TARGET construction-package)
            add_dependencies(construction-package-tests construction-package)
        endif()
        target_include_directories(construction-package-tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/tests
            ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
        target_compile_definitions(construction-package-tests PRIVATE
            CONSTRUCTION_GOLDEN_DIR="${construction_tests_dir}/golden")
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
