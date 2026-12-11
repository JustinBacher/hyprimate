include_guard(GLOBAL)

function(hyprimate_probe_hyprland out_reason)
    find_package(PkgConfig QUIET)
    if(NOT PkgConfig_FOUND)
        set(${out_reason} "pkg-config is required for the Hyprland SDK" PARENT_SCOPE)
        return()
    endif()
    pkg_check_modules(HYPRLAND QUIET IMPORTED_TARGET GLOBAL hyprland)
    if(NOT HYPRLAND_FOUND)
        set(${out_reason} "Hyprland SDK not found by pkg-config" PARENT_SCOPE)
        return()
    endif()

    # A caller may supply an ELF explicitly, including a wrapped or uninstalled host.
    find_program(HYPRLAND_EXECUTABLE NAMES Hyprland)
    if(NOT HYPRLAND_EXECUTABLE)
        set(${out_reason} "Hyprland executable not found" PARENT_SCOPE)
        return()
    elseif(NOT EXISTS "${HYPRLAND_EXECUTABLE}")
        set(${out_reason} "Hyprland executable does not exist: ${HYPRLAND_EXECUTABLE}" PARENT_SCOPE)
        return()
    endif()

    pkg_search_module(HYPRLAND_LUA QUIET IMPORTED_TARGET GLOBAL lua55 lua5.5 lua-55 lua-5.5 lua)
    if(NOT HYPRLAND_LUA_FOUND)
        set(${out_reason} "Lua 5.5 development files not found" PARENT_SCOPE)
        return()
    elseif(HYPRLAND_LUA_VERSION VERSION_LESS 5.5 OR NOT HYPRLAND_LUA_VERSION VERSION_LESS 5.6)
        set(${out_reason} "Lua 5.5 required; found ${HYPRLAND_LUA_VERSION}" PARENT_SCOPE)
        return()
    endif()

    pkg_check_modules(EGL QUIET IMPORTED_TARGET GLOBAL egl)
    if(NOT EGL_FOUND)
        set(${out_reason} "EGL development files not found" PARENT_SCOPE)
        return()
    endif()
    pkg_check_modules(GLES QUIET IMPORTED_TARGET GLOBAL glesv2)
    if(NOT GLES_FOUND)
        set(${out_reason} "OpenGL ES 3.0 development files not found" PARENT_SCOPE)
        return()
    endif()

    include(CheckCXXSourceCompiles)
    include(CMakePushCheckState)
    cmake_push_check_state(RESET)
    set(CMAKE_REQUIRED_LIBRARIES PkgConfig::GLES)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE EXECUTABLE)
    check_cxx_source_compiles([=[
        #include <GLES3/gl3.h>
        int main() {
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
            return 0;
        }
    ]=] HYPRIMATE_HAS_GLES_30)
    cmake_pop_check_state()
    if(NOT HYPRIMATE_HAS_GLES_30)
        set(${out_reason} "OpenGL ES 3.0 headers and library failed the compile/link check" PARENT_SCOPE)
        return()
    endif()
    set(${out_reason} "" PARENT_SCOPE)
endfunction()
