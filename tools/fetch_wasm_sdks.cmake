# Fetch the two build-time WASM SDKs when the machine does not provide them.
#
# Production builds require a WASI SDK (in WASI_SDK_PATH) to compile the guest
# packages and the Wasmtime 51 C API SDK (in WASMTIME_ROOT, or a system install)
# to link the runtime; src/wasm/Wasm.cmake enforces both. Neither is
# packaged by most distros in a usable form, which made `hyprpm add` fail on a
# clean machine. When a usable SDK is already present it is used unchanged;
# otherwise the pinned upstream releases below are downloaded (hash-checked)
# into the build tree and exposed through the same variables, so every later
# include sees them. Downloaded SDKs live under CMAKE_BINARY_DIR/_hyprimate-sdks
# and are reused across reconfigures; deleting the build tree deletes them and
# the next configure fetches them again. Installation bundles Wasmtime beside
# the plugin so it does not depend on the build tree.
#
# Opt out with -DHYPRIMATE_FETCH_WASM_SDKS=OFF to get the previous behaviour:
# configure fails unless both SDKs were provided manually.

option(HYPRIMATE_FETCH_WASM_SDKS
    "Download the Wasmtime 51 C API SDK and WASI SDK 25.0 when not found"
    ON)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    return()
endif()

set(_hyprimate_sdk_root "${CMAKE_BINARY_DIR}/_hyprimate-sdks")

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(_hyprimate_wasi_arch x86_64)
    set(_hyprimate_wasmtime_arch x86_64)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(_hyprimate_wasi_arch arm64)
    set(_hyprimate_wasmtime_arch aarch64)
endif()

function(_hyprimate_fetch_sdk_archive url hash archive_name extracted_name)
    set(archive "${_hyprimate_sdk_root}/downloads/${archive_name}")
    file(MAKE_DIRECTORY "${_hyprimate_sdk_root}/downloads")
    message(STATUS "Downloading ${archive_name} (first build only) ...")
    file(DOWNLOAD "${url}" "${archive}"
        EXPECTED_HASH "SHA256=${hash}"
        STATUS _hyprimate_download_status
        TIMEOUT 600 INACTIVITY_TIMEOUT 120)
    list(GET _hyprimate_download_status 0 _hyprimate_download_code)
    list(GET _hyprimate_download_status 1 _hyprimate_download_message)
    if(NOT _hyprimate_download_code EQUAL 0)
        message(FATAL_ERROR
            "Failed to download ${archive_name}: ${_hyprimate_download_message}\n"
            "Provide the Wasmtime 51 C API SDK (WASMTIME_ROOT) and a WASI SDK "
            "(WASI_SDK_PATH) manually, or configure with "
            "-DHYPRIMATE_FETCH_WASM_SDKS=ON and network access.")
    endif()
    file(REMOVE_RECURSE "${_hyprimate_sdk_root}/${extracted_name}")
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${_hyprimate_sdk_root}")
    file(REMOVE "${archive}")
endfunction()

function(_hyprimate_wasi_sdk_usable path result)
    if(path AND EXISTS "${path}/bin/clang++" AND EXISTS "${path}/share/wasi-sysroot")
        set(${result} TRUE PARENT_SCOPE)
    else()
        set(${result} FALSE PARENT_SCOPE)
    endif()
endfunction()

function(_hyprimate_find_wasmtime_sdk root)
    set(include_dirs "${root}/include")
    set(lib_dirs "${root}/lib" "${root}/lib64")
    if(CMAKE_LIBRARY_ARCHITECTURE)
        list(PREPEND include_dirs "${root}/include/${CMAKE_LIBRARY_ARCHITECTURE}")
        list(PREPEND lib_dirs "${root}/lib/${CMAKE_LIBRARY_ARCHITECTURE}"
            "${root}/lib64/${CMAKE_LIBRARY_ARCHITECTURE}")
    endif()
    find_path(sdk_include wasmtime.h PATHS ${include_dirs} NO_DEFAULT_PATH NO_CACHE)
    find_library(sdk_library NAMES libwasmtime.so PATHS ${lib_dirs} NO_DEFAULT_PATH NO_CACHE)
    if(NOT sdk_include OR NOT sdk_library OR NOT EXISTS "${sdk_library}")
        return()
    endif()
    file(STRINGS "${sdk_include}/wasmtime.h" version
        REGEX "^#define WASMTIME_VERSION_MAJOR[ \t]+51$")
    if(version)
        set(_hyprimate_wasmtime_include "${sdk_include}" PARENT_SCOPE)
        set(_hyprimate_wasmtime_library "${sdk_library}" PARENT_SCOPE)
    endif()
endfunction()

# WASI SDK: environment first, then the cache variable from an earlier
# configure, then a fetched copy. Expose the choice through both so the
# shader/paper/bubble includes agree on it.
set(_hyprimate_wasi_sdk "")
_hyprimate_wasi_sdk_usable("$ENV{WASI_SDK_PATH}" _hyprimate_env_usable)
if(_hyprimate_env_usable)
    set(_hyprimate_wasi_sdk "$ENV{WASI_SDK_PATH}")
elseif(DEFINED WASI_SDK_PATH)
    _hyprimate_wasi_sdk_usable("${WASI_SDK_PATH}" _hyprimate_cache_usable)
    if(_hyprimate_cache_usable)
        set(_hyprimate_wasi_sdk "${WASI_SDK_PATH}")
    endif()
endif()
if(NOT _hyprimate_wasi_sdk AND HYPRIMATE_FETCH_WASM_SDKS AND _hyprimate_wasi_arch)
    set(_hyprimate_wasi_sdk "${_hyprimate_sdk_root}/wasi-sdk-25.0-${_hyprimate_wasi_arch}-linux")
    _hyprimate_wasi_sdk_usable("${_hyprimate_wasi_sdk}" _hyprimate_fetched_usable)
    if(NOT _hyprimate_fetched_usable)
        if(_hyprimate_wasi_arch STREQUAL "x86_64")
            set(_hyprimate_wasi_hash "52640dde13599bf127a95499e61d6d640256119456d1af8897ab6725bcf3d89c")
        else()
            set(_hyprimate_wasi_hash "47fccad8b2498f2239e05e1115c3ffc652bf37e7de2f88fb64b2d663c976ce2d")
        endif()
        _hyprimate_fetch_sdk_archive(
            "https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-25/wasi-sdk-25.0-${_hyprimate_wasi_arch}-linux.tar.gz"
            "${_hyprimate_wasi_hash}"
            "wasi-sdk-25.0-${_hyprimate_wasi_arch}-linux.tar.gz"
            "wasi-sdk-25.0-${_hyprimate_wasi_arch}-linux")
    endif()
    _hyprimate_wasi_sdk_usable("${_hyprimate_wasi_sdk}" _hyprimate_fetched_usable)
    if(_hyprimate_fetched_usable)
        message(STATUS "Using fetched WASI SDK: ${_hyprimate_wasi_sdk}")
    else()
        set(_hyprimate_wasi_sdk "")
    endif()
endif()
if(_hyprimate_wasi_sdk)
    set(ENV{WASI_SDK_PATH} "${_hyprimate_wasi_sdk}")
    set(WASI_SDK_PATH "${_hyprimate_wasi_sdk}" CACHE PATH "WASI SDK for the WASM guest packages" FORCE)
endif()

# Wasmtime 51 C API SDK: explicit root first, then a system install found by
# CMake's default search paths (a wrong-version system copy is not usable and
# falls through to the fetch), then a fetched copy.
set(WASMTIME_ROOT "$ENV{WASMTIME_ROOT}" CACHE PATH "Path to the Wasmtime 51 C API SDK")
if(WASMTIME_ROOT)
    _hyprimate_find_wasmtime_sdk("${WASMTIME_ROOT}")
endif()
if(NOT _hyprimate_wasmtime_library)
    find_path(_hyprimate_wasmtime_system_include wasmtime.h NO_CACHE)
    if(_hyprimate_wasmtime_system_include)
        # Use the header's installation prefix for the library search too.
        get_filename_component(_hyprimate_wasmtime_system_root "${_hyprimate_wasmtime_system_include}" DIRECTORY)
        if(CMAKE_LIBRARY_ARCHITECTURE AND _hyprimate_wasmtime_system_include MATCHES "/include/${CMAKE_LIBRARY_ARCHITECTURE}$")
            get_filename_component(_hyprimate_wasmtime_system_root "${_hyprimate_wasmtime_system_root}" DIRECTORY)
        endif()
        _hyprimate_find_wasmtime_sdk("${_hyprimate_wasmtime_system_root}")
    endif()
endif()
if(NOT _hyprimate_wasmtime_library AND HYPRIMATE_FETCH_WASM_SDKS AND _hyprimate_wasmtime_arch)
    set(_hyprimate_fetched_root "${_hyprimate_sdk_root}/wasmtime-v51.0.0-${_hyprimate_wasmtime_arch}-linux-c-api")
    _hyprimate_find_wasmtime_sdk("${_hyprimate_fetched_root}")
    if(NOT _hyprimate_wasmtime_library)
        if(_hyprimate_wasmtime_arch STREQUAL "x86_64")
            set(_hyprimate_wasmtime_hash "515694e57d8b376f536280a7343a69b976e83d1ce6fb57bdb87c658b18b356d3")
        else()
            set(_hyprimate_wasmtime_hash "d18377afebb814a356119bb1b4de6b9aac7fec3151bf3d7ba112532c58b1506c")
        endif()
        _hyprimate_fetch_sdk_archive(
            "https://github.com/bytecodealliance/wasmtime/releases/download/v51.0.0/wasmtime-v51.0.0-${_hyprimate_wasmtime_arch}-linux-c-api.tar.xz"
            "${_hyprimate_wasmtime_hash}"
            "wasmtime-v51.0.0-${_hyprimate_wasmtime_arch}-linux-c-api.tar.xz"
            "wasmtime-v51.0.0-${_hyprimate_wasmtime_arch}-linux-c-api")
    endif()
    _hyprimate_find_wasmtime_sdk("${_hyprimate_fetched_root}")
    if(_hyprimate_wasmtime_library)
        message(STATUS "Using fetched Wasmtime 51 C API SDK: ${_hyprimate_fetched_root}")
        set(WASMTIME_ROOT "${_hyprimate_fetched_root}" CACHE PATH
            "Path to the Wasmtime 51 C API SDK" FORCE)
    endif()
endif()
set(WASMTIME_INCLUDE_DIR "${_hyprimate_wasmtime_include}")
set(WASMTIME_LIBRARY "${_hyprimate_wasmtime_library}")
