include_guard(GLOBAL)

# Dev wrapper in tools/dev sets HYPRIMATE_SOURCE_DIR to the real checkout and
# CMAKE_SOURCE_DIR to tools/dev; production configures the root directly.
if(NOT HYPRIMATE_SOURCE_DIR)
    set(HYPRIMATE_SOURCE_DIR "${CMAKE_SOURCE_DIR}")
endif()

# Probe the selected SDK once per configure, including its C++ header search.
# Some SDKs accept both target spellings but only have headers for one of them.
function(hyprimate_wasi_target sdk result)
    string(SHA256 sdk_key "${sdk}")
    get_property(target GLOBAL PROPERTY "hyprimate_wasi_target_${sdk_key}")
    if(NOT target)
        set(probe "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/hyprimate-wasi-target.cpp")
        file(WRITE "${probe}" "#include <algorithm>\n#include <bit>\n")
        set(errors "")
        foreach(candidate wasm32-wasip1 wasm32-wasi)
            execute_process(COMMAND "${sdk}/bin/clang++" "--target=${candidate}"
                "--sysroot=${sdk}/share/wasi-sysroot" -std=c++2c -fsyntax-only "${probe}"
                RESULT_VARIABLE status ERROR_VARIABLE diagnostics)
            if(status STREQUAL "0")
                set(target "${candidate}")
                break()
            endif()
            string(APPEND errors "\n${candidate}: ${diagnostics}")
        endforeach()
        if(NOT target)
            message(FATAL_ERROR "No usable WASI Preview 1 target in ${sdk}:${errors}")
        endif()
        set_property(GLOBAL PROPERTY "hyprimate_wasi_target_${sdk_key}" "${target}")
        message(STATUS "WASI SDK ${sdk}: ${target}")
    endif()
    set(${result} "${target}" PARENT_SCOPE)
endfunction()

# These recipes share the root build graph; the WASI tools are independent of
# the host compiler and the objects never live in an installable package.
function(hyprimate_add_wasm_module output)
    cmake_parse_arguments(PARSE_ARGV 1 module "" "SDK;VARIANT_SOURCE;PARAMETER_HEADER"
        "SOURCES;COMPILE_OPTIONS;C_OPTIONS;LINK_OPTIONS;INCLUDE_DIRS;DEPENDS;VARIANT_OPTIONS;PARAMETER_SOURCES")
    if(NOT module_SDK)
        set(module_SDK "${WASI_SDK_PATH}")
    endif()
    get_filename_component(sdk "${module_SDK}" ABSOLUTE BASE_DIR "${HYPRIMATE_SOURCE_DIR}")
    set(cxx "${sdk}/bin/clang++")
    hyprimate_wasi_target("${sdk}" wasi_target)
    set(target_flags "--target=${wasi_target}" "--sysroot=${sdk}/share/wasi-sysroot")
    # C++ guests keep the exact flag set they always had; C sources
    # compile as C11 with module C_OPTIONS.
    set(cxx_flags -std=c++2c -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit
        "-D_LIBCPP_VERBOSE_ABORT(...)=(__builtin_trap())")
    set(common_flags ${target_flags} -O2 -DNDEBUG -ffreestanding -ffunction-sections -fdata-sections
        "-I${HYPRIMATE_SOURCE_DIR}/src" "-I${HYPRIMATE_SOURCE_DIR}/effects" "-I${HYPRIMATE_SOURCE_DIR}/sdk/include"
        ${module_COMPILE_OPTIONS})
    set(extra_includes)
    foreach(dir IN LISTS module_INCLUDE_DIRS)
        get_filename_component(dir "${dir}" ABSOLUTE BASE_DIR "${HYPRIMATE_SOURCE_DIR}")
        list(APPEND extra_includes "-I${dir}")
    endforeach()

    set(cache_dir "${CMAKE_CURRENT_BINARY_DIR}/wasm-package-build")
    set(objects)
    set(object_targets)
    list(APPEND module_SOURCES sdk/runtime/wasm-cxx-no-io.cpp)
    foreach(source IN LISTS module_SOURCES)
        set(flags ${common_flags})
        set(dependencies)
        if(NOT module_VARIANT_SOURCE OR source STREQUAL module_VARIANT_SOURCE)
            list(APPEND flags ${extra_includes} ${module_VARIANT_OPTIONS})
            set(dependencies ${module_DEPENDS})
        endif()
        if(module_PARAMETER_HEADER AND source IN_LIST module_PARAMETER_SOURCES)
            get_filename_component(parameter_dir "${module_PARAMETER_HEADER}" DIRECTORY)
            list(APPEND flags "-I${parameter_dir}")
            list(APPEND dependencies "${module_PARAMETER_HEADER}")
        endif()
        get_filename_component(source "${source}" ABSOLUTE BASE_DIR "${HYPRIMATE_SOURCE_DIR}")
        get_filename_component(source_ext "${source}" LAST_EXT)
        if(source_ext STREQUAL ".c")
            set(source_compiler "${sdk}/bin/clang")
            list(APPEND flags -std=c11 ${module_C_OPTIONS})
        else()
            set(source_compiler "${cxx}")
            list(APPEND flags ${cxx_flags})
        endif()
        string(SHA256 key "${source};${source_compiler};${flags}")
        get_filename_component(stem "${source}" NAME_WE)
        set(object_dir "${cache_dir}/objects/${key}")
        set(object "${object_dir}/${stem}.o")
        set(object_target "wasm-object-${key}")
        if(NOT TARGET "${object_target}")
            # A relative depfile target avoids embedding the build directory in
            # the makefile syntax emitted by the compiler.
            file(RELATIVE_PATH dep_target "${CMAKE_CURRENT_BINARY_DIR}" "${object}")
            string(REPLACE " " "\\ " dep_target "${dep_target}")
            add_custom_command(OUTPUT "${object}"
                COMMAND "${CMAKE_COMMAND}" -E make_directory "${object_dir}"
                COMMAND "${source_compiler}" ${flags} -MMD -MF "${object}.d" -MT "${dep_target}"
                    -c "${source}" -o "${object}"
                DEPENDS "${source}" "${source_compiler}" ${dependencies}
                DEPFILE "${object}.d"
                VERBATIM)
            # A single owner prevents recursive Make from building the same
            # object concurrently for independent module targets.
            add_custom_target("${object_target}" DEPENDS "${object}")
        elseif(dependencies)
            add_custom_command(OUTPUT "${object}" APPEND DEPENDS ${dependencies})
        endif()
        list(APPEND objects "${object}")
        list(APPEND object_targets "${object_target}")
    endforeach()

    get_filename_component(output_dir "${output}" DIRECTORY)
    set(link_flags ${target_flags} -nostartfiles
        -Wl,--no-entry -Wl,--export-memory -Wl,--gc-sections -Wl,--fatal-warnings
        ${module_LINK_OPTIONS})
    # A stable stamp records the link command and object list so changing or
    # reverting options also relinks with timestamp-only Make generators.
    string(SHA256 link_key "${output}")
    set(link_inputs "${cache_dir}/links/${link_key}.txt")
    file(GENERATE OUTPUT "${link_inputs}" CONTENT "${cxx}\n${link_flags}\n${objects}\n")
    set(link_tools "${cxx}")
    if(EXISTS "${sdk}/bin/wasm-ld")
        list(APPEND link_tools "${sdk}/bin/wasm-ld")
    endif()
    add_custom_command(OUTPUT "${output}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${output_dir}"
        COMMAND "${cxx}" ${link_flags} ${objects} -o "${output}"
        DEPENDS ${object_targets} ${objects} "${link_inputs}" ${link_tools}
        VERBATIM)
endfunction()

# Packages that belong to one effect install in its directory. Keep in step with
# INSTALLED_AS in src/shader/PackageSelection.cpp.
function(hyprimate_installed_package_dir name result)
    set(directory_burn-v2 burn/v2)
    set(directory_cloth-gpu cloth/move)
    set(directory_cloth-resize cloth/resize)
    set(directory_cloth-transition cloth/transition)
    set(directory_paper-crumple paper/crumple)
    set(directory_paper-resize paper/resize)
    set(directory_paper-worker paper/move)
    set(directory_planet-hop planet_hop)
    if(DEFINED "directory_${name}")
        set(${result} "${directory_${name}}" PARENT_SCOPE)
    else()
        set(${result} "${name}" PARENT_SCOPE)
    endif()
endfunction()

function(hyprimate_wasm_package_is_staged name result)
    if(HYPRIMATE_STAGED_SHADER_DIR AND EXISTS "${HYPRIMATE_STAGED_SHADER_DIR}/${name}")
        set(${result} TRUE PARENT_SCOPE)
    else()
        set(${result} FALSE PARENT_SCOPE)
    endif()
endfunction()

# Generate the deterministic parameter index header of one package. The tool
# records the manifest in a depfile keyed by the header path, so manifest edits
# rebuild the header and, through each source's compiler depfile, every
# consumer of it. The header is a compile input only; it is never installed or
# listed as a package asset.
function(hyprimate_generate_parameter_indices output manifest)
    cmake_parse_arguments(indices "" "PREFIX" "EXTRA_DEPENDS;DEFINES;ALIAS_GROUPS" ${ARGN})
    if(NOT Python3_EXECUTABLE)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
    endif()
    if(NOT indices_PREFIX)
        set(indices_PREFIX "PARAM_")
    endif()
    set(indices_args)
    foreach(define IN LISTS indices_DEFINES)
        list(APPEND indices_args --define "${define}")
    endforeach()
    foreach(group IN LISTS indices_ALIAS_GROUPS)
        list(APPEND indices_args --alias-group "${group}")
    endforeach()
    get_filename_component(manifest "${manifest}" ABSOLUTE BASE_DIR "${HYPRIMATE_SOURCE_DIR}")
    string(SHA256 dep_key "${output}")
    string(SUBSTRING "${dep_key}" 0 16 dep_stem)
    set(depfile "${CMAKE_CURRENT_BINARY_DIR}/parameter-indices/${dep_stem}.d")
    add_custom_command(OUTPUT "${output}"
        COMMAND "${Python3_EXECUTABLE}" "${HYPRIMATE_SOURCE_DIR}/tools/generate_parameter_indices.py"
            "${manifest}" --output "${output}" --prefix "${indices_PREFIX}" ${indices_args} --depfile "${depfile}"
        DEPENDS "${manifest}" "${HYPRIMATE_SOURCE_DIR}/tools/generate_parameter_indices.py" ${indices_EXTRA_DEPENDS}
        DEPFILE "${depfile}"
        VERBATIM)
    set(hyprimate_parameter_indices "${output}" PARENT_SCOPE)
endfunction()

function(hyprimate_add_wasm_package name)
    cmake_parse_arguments(PARSE_ARGV 1 package "INSTALL" "OUTPUT_DIR;TARGET;VARIANT_SOURCE;MANIFEST"
        "SOURCES;ASSETS;GENERATED_ASSETS;GENERATED_ASSET_TARGETS;COMPILE_OPTIONS;C_OPTIONS;LINK_OPTIONS;INCLUDE_DIRS;DEPENDS;EXTRA_OUTPUTS;VARIANT_OPTIONS;PARAMETER_SOURCES;PARAMETER_DEFINES;PARAMETER_ALIAS_GROUPS;PARAMETER_EXTRA_DEPENDS")
    if(package_INSTALL)
        hyprimate_wasm_package_is_staged("${name}" staged)
        if(staged)
            return()
        endif()
    endif()
    if(NOT package_OUTPUT_DIR)
        set(package_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/${name}")
    endif()
    if(NOT package_TARGET)
        set(package_TARGET "${name}-package")
    endif()
    set(module "${package_OUTPUT_DIR}/simulation.wasm")
    set(variant)
    if(package_VARIANT_SOURCE)
        set(variant VARIANT_SOURCE "${package_VARIANT_SOURCE}" VARIANT_OPTIONS ${package_VARIANT_OPTIONS})
    endif()
    if(package_MANIFEST)
        set(indices_header "${package_OUTPUT_DIR}-build/parameter_indices.hpp")
        hyprimate_generate_parameter_indices("${indices_header}" "${package_MANIFEST}"
            EXTRA_DEPENDS ${package_PARAMETER_EXTRA_DEPENDS}
            DEFINES ${package_PARAMETER_DEFINES}
            ALIAS_GROUPS ${package_PARAMETER_ALIAS_GROUPS})
        if(NOT package_PARAMETER_SOURCES)
            list(GET package_SOURCES 0 package_PARAMETER_SOURCES)
        endif()
        list(APPEND variant PARAMETER_SOURCES ${package_PARAMETER_SOURCES} PARAMETER_HEADER "${indices_header}")
    endif()
    hyprimate_add_wasm_module("${module}"
        SOURCES ${package_SOURCES} COMPILE_OPTIONS ${package_COMPILE_OPTIONS}
        C_OPTIONS ${package_C_OPTIONS}
        LINK_OPTIONS ${package_LINK_OPTIONS} INCLUDE_DIRS ${package_INCLUDE_DIRS}
        DEPENDS ${package_DEPENDS} ${variant})

    # The option descriptor is package data: changing it never rebuilds the module.
    if(EXISTS "${HYPRIMATE_SOURCE_DIR}/effects/${name}/config.json")
        list(APPEND package_ASSETS "effects/${name}/config.json")
    endif()
    set(outputs "${module}")
    foreach(asset IN LISTS package_ASSETS)
        get_filename_component(source "${asset}" ABSOLUTE BASE_DIR "${HYPRIMATE_SOURCE_DIR}")
        get_filename_component(basename "${source}" NAME)
        set(destination "${package_OUTPUT_DIR}/${basename}")
        add_custom_command(OUTPUT "${destination}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${package_OUTPUT_DIR}"
            COMMAND "${CMAKE_COMMAND}" -E copy "${source}" "${destination}"
            DEPENDS "${source}"
            VERBATIM)
        list(APPEND outputs "${destination}")
    endforeach()
    set(package_inputs ${outputs} ${package_EXTRA_OUTPUTS})
    # Explicit stage targets own their generated assets. Pulling those files
    # into the package target too would give their custom commands two owners.
    if(NOT package_GENERATED_ASSET_TARGETS)
        list(APPEND package_inputs ${package_GENERATED_ASSETS})
    endif()
    add_custom_target("${package_TARGET}" DEPENDS ${package_inputs})
    if(package_GENERATED_ASSET_TARGETS)
        add_dependencies("${package_TARGET}" ${package_GENERATED_ASSET_TARGETS})
    endif()
    # offline-shader-validation checks every package registered here.
    set_property(GLOBAL APPEND PROPERTY HYPRIMATE_BUILT_PACKAGES "${name}=${package_OUTPUT_DIR}")
    set_property(GLOBAL APPEND PROPERTY HYPRIMATE_BUILT_PACKAGE_TARGETS "${package_TARGET}")
    if(package_INSTALL)
        add_dependencies(hyprimate-packages "${package_TARGET}")
        hyprimate_installed_package_dir("${name}" installed_dir)
        install(FILES ${outputs} ${package_GENERATED_ASSETS}
            DESTINATION "${CMAKE_INSTALL_DATADIR}/hyprimate/shaders/${installed_dir}"
            COMPONENT shader-packages)
        set_property(TARGET hyprimate-packages APPEND PROPERTY
            HYPRIMATE_GENERATED_SHADER_CHECKS "${name}=${package_OUTPUT_DIR}")
    endif()
endfunction()
