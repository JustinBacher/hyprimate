# Tracy is only populated for development configurations with explicit opt-in.
set(HYPRIMATE_TRACY_AVAILABLE FALSE)

if(HYPRIMATE_TRACY)
    set(_hyprimate_tracy_dev_configuration FALSE)
    if(CMAKE_CONFIGURATION_TYPES)
        foreach(configuration IN LISTS CMAKE_CONFIGURATION_TYPES)
            if(configuration STREQUAL "Debug" OR configuration STREQUAL "RelWithDebInfo")
                set(_hyprimate_tracy_dev_configuration TRUE)
                break()
            endif()
        endforeach()
    elseif(CMAKE_BUILD_TYPE STREQUAL "Debug" OR CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
        set(_hyprimate_tracy_dev_configuration TRUE)
    elseif((BUILD_TESTING OR HYPRIMATE_BUILD_BENCH) AND
           NOT CMAKE_BUILD_TYPE STREQUAL "Release" AND
           NOT CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
        set(_hyprimate_tracy_dev_configuration TRUE)
    endif()

    if(NOT _hyprimate_tracy_dev_configuration)
        message(WARNING
            "HYPRIMATE_TRACY is ignored outside Debug/RelWithDebInfo development configurations")
    else()
        include(FetchContent)

        # Tracy v0.11.1, pinned to its full commit and verified source archive.
        set(HYPRIMATE_TRACY_COMMIT 5d542dc09f3d9378d005092a4ad446bd405f819a)
        FetchContent_Declare(tracy
            URL "https://codeload.github.com/wolfpld/tracy/tar.gz/${HYPRIMATE_TRACY_COMMIT}"
            URL_HASH SHA256=ab47dbd7c7f1364015f0fb2e5afe767bb86997783bbfdd6cb6d366b47f0a94ac
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        )
        # Populate only: TracyClient.cpp is compiled into the hyprimate-tracy
        # static library below, so Tracy's own CMake project must not be added.
        cmake_policy(PUSH)
        if(POLICY CMP0169)
            cmake_policy(SET CMP0169 OLD)
        endif()
        FetchContent_GetProperties(tracy)
        if(NOT tracy_POPULATED)
            FetchContent_Populate(tracy)
        endif()
        cmake_policy(POP)

        # TracyClient.cpp is compiled exactly once, into this static library.
        # Every Tracy-enabled target links it, so tracy:: symbols resolve no
        # matter where the runtime library sits on a link line. TRACY_ON_DEMAND
        # keeps an unattached client from buffering profiler traffic.
        add_library(hyprimate-tracy STATIC)
        target_sources(hyprimate-tracy PRIVATE "${tracy_SOURCE_DIR}/public/TracyClient.cpp")
        target_include_directories(hyprimate-tracy PUBLIC "${tracy_SOURCE_DIR}/public")
        target_compile_definitions(hyprimate-tracy PUBLIC
            "$<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:TRACY_ENABLE=1>"
            "$<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:HYPRIMATE_TRACY_ENABLED=1>"
            "$<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:TRACY_ON_DEMAND=1>"
        )
        set_source_files_properties("${tracy_SOURCE_DIR}/public/TracyClient.cpp"
            PROPERTIES COMPILE_OPTIONS "-w")
        set(HYPRIMATE_TRACY_AVAILABLE TRUE)
    endif()
endif()

# Called after each target that compiles HYPRIMATE_TRACE call sites is created.
# No Tracy source, definition, include path, or link interface is added when the
# option is disabled or not valid for this configuration. TracyClient.cpp lives
# only in the hyprimate-tracy static library, so it is compiled exactly once.
function(hyprimate_enable_tracy target)
    if(NOT HYPRIMATE_TRACY_AVAILABLE)
        return()
    endif()

    target_link_libraries(${target} PRIVATE hyprimate-tracy)
endfunction()