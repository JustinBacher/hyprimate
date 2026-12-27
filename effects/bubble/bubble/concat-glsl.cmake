# Concatenate package-owned fragments in argument order; do not preprocess GLSL.
set(source "")
foreach(input IN LISTS GLSL_SOURCES)
    file(READ "${input}" fragment)
    string(APPEND source "${fragment}")
endforeach()
get_filename_component(output_dir "${GLSL_OUTPUT}" DIRECTORY)
file(MAKE_DIRECTORY "${output_dir}")
file(WRITE "${GLSL_OUTPUT}" "${source}")
