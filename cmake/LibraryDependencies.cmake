# Prefer system packages, with pinned source fallbacks for either library.
include(FetchContent)

find_package(PNG QUIET)
if(NOT PNG_FOUND)
    message(STATUS "libpng not found -- vendoring it")
    FetchContent_Declare(
        libpng
        GIT_REPOSITORY https://github.com/glennrp/libpng.git
        GIT_TAG ed217e3e601d8e462f7fd1e04bed43ac42212429
    )
    set(PNG_STATIC ON CACHE BOOL "" FORCE)
    set(PNG_SHARED OFF CACHE BOOL "" FORCE)
    set(PNG_TESTS OFF CACHE BOOL "" FORCE)
    set(PNG_EXECUTABLES OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(libpng)
    set_property(DIRECTORY "${libpng_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)
    add_library(PNG::PNG ALIAS png_static)
endif()

find_package(nlohmann_json QUIET)
if(NOT nlohmann_json_FOUND)
    message(STATUS "nlohmann-json not found -- vendoring it")
    FetchContent_Declare(
        nlohmann_json
        GIT_REPOSITORY https://github.com/nlohmann/json.git
        GIT_TAG 9cca280a4d0ccf0c08f47a99aa71d1b0e52f8d03
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif()
