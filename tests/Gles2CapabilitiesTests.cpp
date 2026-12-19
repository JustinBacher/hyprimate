#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include <GLES3/gl3.h>

#include "Check.hpp"
#include "gl/Gles2Capabilities.hpp"

namespace {
    using hyprimate::gl::Gles2Capabilities;
    using hyprimate::gl::SGles2GlApi;

    std::string_view current_version;
    std::string_view current_extensions;
    std::array<std::string_view, 2> missing_procedures{};
    std::size_t missing_procedure_count = 0;
    GLint highp_range_min = 127;
    GLint highp_range_max = 127;
    GLint highp_precision = 23;
    GLint highp_int_range_min = 31;
    GLint highp_int_range_max = 30;
    GLint vertex_highp_precision = 23;
    GLint vertex_texture_units = 4;
    int string_queries = 0;
    int extension_queries = 0;
    int integer_queries = 0;
    int precision_queries = 0;
    int resolver_queries = 0;
    int procedure_token = 0;

    const GLubyte *GL_APIENTRY fake_get_string(GLenum name) {
        ++string_queries;
        if (name == GL_VERSION) return reinterpret_cast<const GLubyte *>(current_version.data());
        if (name == GL_EXTENSIONS) {
            ++extension_queries;
            return reinterpret_cast<const GLubyte *>(current_extensions.data());
        }
        return nullptr;
    }

    void GL_APIENTRY fake_get_integer(GLenum name, GLint *value) {
        ++integer_queries;
        *value = name == GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS ? vertex_texture_units : 0;
    }

    void GL_APIENTRY fake_get_shader_precision(
        GLenum shader, GLenum precision_type, GLint *range, GLint *precision) {
        ++precision_queries;
        if (shader == GL_FRAGMENT_SHADER && precision_type == GL_HIGH_FLOAT) {
            range[0] = highp_range_min;
            range[1] = highp_range_max;
            *precision = highp_precision;
        } else if (shader == GL_VERTEX_SHADER && precision_type == GL_HIGH_FLOAT) {
            range[0] = range[1] = 127;
            *precision = vertex_highp_precision;
        } else if (shader == GL_VERTEX_SHADER && precision_type == GL_HIGH_INT) {
            range[0] = 31;
            range[1] = 30;
            *precision = 0;
        } else if (shader == GL_FRAGMENT_SHADER && precision_type == GL_HIGH_INT) {
            range[0] = highp_int_range_min;
            range[1] = highp_int_range_max;
            *precision = 0;
        } else {
            range[0] = 0;
            range[1] = 0;
            *precision = 0;
        }
    }

    void *fake_resolver(const char *name) {
        ++resolver_queries;
        for (std::size_t i = 0; i < missing_procedure_count; ++i) {
            if (name == missing_procedures[i]) return nullptr;
        }
        return &procedure_token;
    }

    void reset(std::string_view version = "OpenGL ES 2.0 fake", std::string_view extensions = {}) {
        current_version = version;
        current_extensions = extensions;
        missing_procedures = {};
        missing_procedure_count = 0;
        highp_range_min = 127;
        highp_range_max = 127;
        highp_precision = 23;
        highp_int_range_min = 31;
        highp_int_range_max = 30;
        vertex_highp_precision = 23;
        vertex_texture_units = 4;
        string_queries = 0;
        extension_queries = 0;
        integer_queries = 0;
        precision_queries = 0;
        resolver_queries = 0;
    }

    [[nodiscard]] Gles2Capabilities snapshot() {
        return hyprimate::gl::query_gles2_capabilities(
            {&fake_get_string, &fake_get_integer, &fake_get_shader_precision}, &fake_resolver);
    }

    [[nodiscard]] Gles2Capabilities snapshot_without_precision() {
        return hyprimate::gl::query_gles2_capabilities(
            {&fake_get_string, &fake_get_integer, nullptr}, &fake_resolver);
    }

    void full_es2_with_extensions() {
        reset("OpenGL ES 2.0 fake",
            "GL_OES_vertex_array_object GL_OES_element_index_uint "
            "GL_EXT_instanced_arrays GL_ANGLE_instanced_arrays "
            "GL_OES_texture_half_float GL_OES_texture_half_float_linear "
            "GL_OES_texture_float GL_EXT_color_buffer_half_float "
            "GL_OES_standard_derivatives GL_EXT_shader_texture_lod GL_EXT_draw_buffers "
            "GL_OES_texture_npot GL_EXT_blend_minmax");

        const auto caps = snapshot();
        CHECK(caps.is_es);
        CHECK(caps.is_es2_context());
        CHECK(caps.major_version == 2);
        CHECK(caps.minor_version == 0);
        CHECK(caps.fragment_highp_float);
        CHECK(caps.fragment_uint32_prelude_supported);
        CHECK(caps.vertex_uint32_prelude_supported);
        CHECK(caps.gles2_admitted);
        CHECK(caps.max_vertex_texture_image_units == 4);

        CHECK(caps.vertex_array_object.advertised && caps.vertex_array_object.available);
        CHECK(caps.vertex_array_object_entry_points.valid());
        CHECK(caps.element_index_uint.advertised && caps.element_index_uint.available);
        CHECK(caps.instanced_arrays.advertised && caps.instanced_arrays.available);
        CHECK(caps.ext_instanced_arrays_advertised);
        CHECK(caps.angle_instanced_arrays_advertised);
        CHECK(caps.instanced_arrays_entry_points.path ==
              hyprimate::gl::SInstancedArraysEntryPoints::Path::ext);
        CHECK(caps.instanced_arrays_entry_points.valid());
        CHECK(caps.texture_half_float.advertised && caps.texture_half_float.available);
        CHECK(
            caps.texture_half_float_linear.advertised && caps.texture_half_float_linear.available);
        CHECK(caps.texture_float.advertised && caps.texture_float.available);
        CHECK(caps.color_buffer_half_float.advertised && caps.color_buffer_half_float.available);
        CHECK(caps.standard_derivatives.advertised && caps.standard_derivatives.available);
        CHECK(caps.shader_texture_lod.advertised && caps.shader_texture_lod.available);
        CHECK(caps.draw_buffers.advertised && caps.draw_buffers.available);
        CHECK(caps.draw_buffers_entry_points.valid());
        CHECK(caps.texture_npot.advertised && caps.texture_npot.available);
        CHECK(caps.blend_minmax.advertised && caps.blend_minmax.available);
        CHECK(precision_queries == 4);
        CHECK(integer_queries == 1);
    }

    void advertised_missing_procedure_fails_closed() {
        reset("OpenGL ES 2.0 fake",
            "GL_OES_vertex_array_object GL_EXT_instanced_arrays "
            "GL_ANGLE_instanced_arrays GL_EXT_draw_buffers");
        missing_procedures[0] = "glBindVertexArrayOES";
        missing_procedures[1] = "glDrawElementsInstancedEXT";
        missing_procedure_count = 2;

        const auto caps = snapshot();
        CHECK(caps.vertex_array_object.advertised);
        CHECK(!caps.vertex_array_object.available);
        CHECK(!caps.vertex_array_object_entry_points.valid());
        CHECK(caps.vertex_array_object_entry_points.generate == nullptr);
        CHECK(caps.instanced_arrays.advertised && caps.instanced_arrays.available);
        CHECK(caps.instanced_arrays_entry_points.path ==
              hyprimate::gl::SInstancedArraysEntryPoints::Path::angle);
        CHECK(caps.instanced_arrays_entry_points.valid());
        CHECK(caps.draw_buffers.advertised && caps.draw_buffers.available);
        CHECK(!caps.element_index_uint.advertised && !caps.element_index_uint.available);
        CHECK(!caps.texture_half_float.advertised && !caps.texture_half_float.available);
        CHECK(!caps.texture_half_float_linear.advertised &&
              !caps.texture_half_float_linear.available);
        CHECK(!caps.texture_float.advertised && !caps.texture_float.available);
        CHECK(!caps.color_buffer_half_float.advertised && !caps.color_buffer_half_float.available);
        CHECK(!caps.standard_derivatives.advertised && !caps.standard_derivatives.available);
        CHECK(!caps.shader_texture_lod.advertised && !caps.shader_texture_lod.available);
        CHECK(!caps.texture_npot.advertised && !caps.texture_npot.available);
        CHECK(!caps.blend_minmax.advertised && !caps.blend_minmax.available);
    }

    void no_fragment_highp_rejects_es2_admission() {
        reset();
        highp_range_min = 0;
        const auto no_range = snapshot();
        CHECK(no_range.is_es2_context());
        CHECK(!no_range.fragment_highp_float);
        CHECK(!no_range.gles2_admitted);
        CHECK(!no_range.fragment_uint32_prelude_supported);

        reset();
        highp_precision = 0;
        const auto no_precision = snapshot();
        CHECK(!no_precision.fragment_highp_float);
        CHECK(!no_precision.gles2_admitted);
        CHECK(!no_precision.fragment_uint32_prelude_supported);
    }

    void uint32_prelude_qualification() {
        // Mesa-like defaults qualify the prelude.
        reset();
        CHECK(snapshot().fragment_uint32_prelude_supported);

        // Each fact one below its floor disqualifies the prelude while the
        // plain-shader admission floor stays untouched.
        reset();
        highp_precision = 22;
        const auto low_precision = snapshot();
        CHECK(low_precision.fragment_highp_float);
        CHECK(low_precision.gles2_admitted);
        CHECK(!low_precision.fragment_uint32_prelude_supported);

        reset();
        highp_range_min = 15;
        CHECK(!snapshot().fragment_uint32_prelude_supported);

        reset();
        highp_range_max = 31;
        CHECK(!snapshot().fragment_uint32_prelude_supported);

        reset();
        highp_int_range_min = 30;
        CHECK(!snapshot().fragment_uint32_prelude_supported);

        reset();
        highp_int_range_max = 29;
        CHECK(!snapshot().fragment_uint32_prelude_supported);

        // Exact floors qualify.
        reset();
        highp_precision = 23;
        highp_range_min = 16;
        highp_range_max = 32;
        highp_int_range_min = 31;
        highp_int_range_max = 30;
        const auto at_floor = snapshot();
        CHECK(at_floor.fragment_highp_float);
        CHECK(at_floor.gles2_admitted);
        CHECK(at_floor.fragment_uint32_prelude_supported);

        reset();
        vertex_highp_precision = 22;
        const auto low_vertex = snapshot();
        CHECK(low_vertex.gles2_admitted);
        CHECK(low_vertex.fragment_uint32_prelude_supported);
        CHECK(!low_vertex.vertex_uint32_prelude_supported);

        // A missing precision API fails closed on every precision fact.
        reset();
        const auto without_api = snapshot_without_precision();
        CHECK(precision_queries == 0);
        CHECK(!without_api.fragment_highp_float);
        CHECK(!without_api.gles2_admitted);
        CHECK(!without_api.fragment_uint32_prelude_supported);
        CHECK(!without_api.vertex_uint32_prelude_supported);
    }

    void es3_context_skips_es2_queries() {
        reset("OpenGL ES 3.0 fake", "GL_OES_vertex_array_object");

        const auto caps = snapshot();
        CHECK(caps.is_es);
        CHECK(caps.major_version == 3);
        CHECK(caps.minor_version == 0);
        CHECK(!caps.is_es2_context());
        CHECK(!caps.gles2_admitted);
        CHECK(!caps.fragment_uint32_prelude_supported);
        CHECK(!caps.vertex_uint32_prelude_supported);
        CHECK(string_queries == 1);
        CHECK(extension_queries == 0);
        CHECK(precision_queries == 0);
        CHECK(integer_queries == 0);
        CHECK(resolver_queries == 0);
        CHECK(!caps.vertex_array_object.advertised && !caps.vertex_array_object.available);
        CHECK(!caps.texture_half_float_linear.advertised &&
              !caps.texture_half_float_linear.available);
        CHECK(!caps.texture_float.advertised && !caps.texture_float.available);
    }
}  // namespace

int main() {
    full_es2_with_extensions();
    advertised_missing_procedure_fails_closed();
    no_fragment_highp_rejects_es2_admission();
    uint32_prelude_qualification();
    es3_context_skips_es2_queries();
    return g_failures == 0 ? 0 : 1;
}
