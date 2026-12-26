include(FetchContent)

# PicoSHA2 v1.0.1. Only use the header; do not configure the upstream project.
FetchContent_Declare(picosha2
    URL https://codeload.github.com/okdshin/PicoSHA2/tar.gz/161cb3fc4170fa7a3eca9e582cebd27cc4d1fe29
    URL_HASH SHA256=6cf473a00c98298d3ddee0aed853e3c799791f49dbc01c996ea46cb248e85802
    SOURCE_SUBDIR headers-only)
FetchContent_MakeAvailable(picosha2)

add_library(picosha2 INTERFACE)
target_include_directories(picosha2 SYSTEM INTERFACE "${picosha2_SOURCE_DIR}")
