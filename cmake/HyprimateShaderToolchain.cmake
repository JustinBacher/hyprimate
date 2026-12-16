include(FetchContent)

# Populate the pinned offline shader compiler stack without adding it to the
# runtime plugin's link graph. SDK and optional compiler clients share these
# targets, which are static and position-independent for a future sidecar.
function(hyprimate_fetch_shader_toolchain)
    if(TARGET glslang AND TARGET spirv-cross-glsl)
        return()
    endif()
    if(TARGET glslang OR TARGET spirv-cross-glsl)
        message(FATAL_ERROR "The Hyprimate shader toolchain is only partially available")
    endif()

    set(_hyprimate_saved_shared_libs "${BUILD_SHARED_LIBS}")
    set(_hyprimate_saved_pic "${CMAKE_POSITION_INDEPENDENT_CODE}")
    set(BUILD_SHARED_LIBS OFF)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
    set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
    set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
    set(ENABLE_SPIRV ON CACHE BOOL "" FORCE)
    set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
    set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        glslang
        URL https://codeload.github.com/KhronosGroup/glslang/tar.gz/e1b562a8bed273a02f30b59b66a5d499793cede5
        URL_HASH SHA256=907174a24713c6202c146f164bf81783f1fbc79c8cb821a30f18f159eb980312
    )
    FetchContent_MakeAvailable(glslang)
    set(BUILD_SHARED_LIBS "${_hyprimate_saved_shared_libs}")
    set_property(DIRECTORY "${glslang_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)

    set(SPIRV_CROSS_STATIC ON CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_SHARED OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_CLI OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_GLSL ON CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_HLSL OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_MSL OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_CPP OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_REFLECT OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_C_API OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_UTIL OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_FORCE_PIC ON CACHE BOOL "" FORCE)
    FetchContent_Declare(
        spirv_cross
        URL https://codeload.github.com/KhronosGroup/SPIRV-Cross/tar.gz/refs/tags/vulkan-sdk-1.4.370.0
        URL_HASH SHA256=b18cbcbc564ba21853e2d77956de949157cf70cf50928a7f97a5287e70494093
    )
    FetchContent_MakeAvailable(spirv_cross)
    set_property(DIRECTORY "${spirv_cross_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)

    set(CMAKE_POSITION_INDEPENDENT_CODE "${_hyprimate_saved_pic}")
    set(HYPRIMATE_GLSLANG_SOURCE_DIR "${glslang_SOURCE_DIR}" PARENT_SCOPE)
    set(HYPRIMATE_SPIRV_CROSS_SOURCE_DIR "${spirv_cross_SOURCE_DIR}" PARENT_SCOPE)
endfunction()
