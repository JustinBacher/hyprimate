# GLES 2.0 sidecar loader: compiled into hyprimate.so and compute-gles; carries
# zero glslang or SPIRV-Cross dependencies and never runs on GLES 3.x contexts.
add_library(gles2-sidecar-loader STATIC src/gl/Gles2SidecarLoader.cpp)
target_include_directories(gles2-sidecar-loader PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(gles2-sidecar-loader PRIVATE hyprimate-plugin-options ${CMAKE_DL_LIBS})
