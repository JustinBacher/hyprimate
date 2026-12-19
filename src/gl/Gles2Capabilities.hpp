#pragma once

#include <array>
#include <charconv>
#include <string_view>
#include <system_error>

#include "gl/GlExtensionTable.hpp"

namespace hyprimate::gl {
    struct SGles2GlApi {
        using GetString = const GLubyte *(GL_APIENTRYP)(GLenum);
        using GetInteger = void(GL_APIENTRYP)(GLenum, GLint *);
        using GetShaderPrecisionFormat = void(GL_APIENTRYP)(GLenum, GLenum, GLint *, GLint *);
        GetString get_string = nullptr;
        GetInteger get_integer = nullptr;
        GetShaderPrecisionFormat get_shader_precision_format = nullptr;
    };

    struct Gles2ExtensionCapability {
        bool advertised = false;
        bool available = false;
    };

    struct Gles2Capabilities {
        bool is_es = false;
        GLint major_version = 0;
        GLint minor_version = 0;
        bool fragment_highp_float = false;
        bool vertex_uint32_prelude_supported = false;
        bool fragment_uint32_prelude_supported = false;
        GLint max_vertex_texture_image_units = 0;
        bool gles2_admitted = false;

        Gles2ExtensionCapability vertex_array_object;
        Gles2ExtensionCapability element_index_uint;
        Gles2ExtensionCapability instanced_arrays;
        bool ext_instanced_arrays_advertised = false;
        bool angle_instanced_arrays_advertised = false;
        Gles2ExtensionCapability texture_half_float;
        Gles2ExtensionCapability texture_half_float_linear;
        Gles2ExtensionCapability texture_float;
        Gles2ExtensionCapability color_buffer_half_float;
        Gles2ExtensionCapability standard_derivatives;
        Gles2ExtensionCapability shader_texture_lod;
        Gles2ExtensionCapability draw_buffers;
        Gles2ExtensionCapability texture_npot;
        Gles2ExtensionCapability blend_minmax;

        SVertexArrayObjectEntryPoints vertex_array_object_entry_points;
        SInstancedArraysEntryPoints instanced_arrays_entry_points;
        SDrawBuffersEntryPoints draw_buffers_entry_points;

        [[nodiscard]] bool is_es2_context() const noexcept {
            return is_es && major_version == 2;
        }
    };

    namespace gles2_detail {
        inline bool parse_version(
            std::string_view version, bool &is_es, GLint &major, GLint &minor) noexcept {
            is_es = version.starts_with("OpenGL ES");
            std::size_t start = 0;
            while (start < version.size() && (version[start] < '0' || version[start] > '9'))
                ++start;
            if (start == version.size()) return false;

            const auto *const end = version.data() + version.size();
            GLint parsed_major = 0, parsed_minor = 0;
            const auto [major_end, major_error] =
                std::from_chars(version.data() + start, end, parsed_major);
            if (major_error != std::errc{} || major_end == end || *major_end != '.') return false;
            const auto [minor_end, minor_error] = std::from_chars(major_end + 1, end, parsed_minor);
            if (minor_error != std::errc{}) return false;
            major = parsed_major;
            minor = parsed_minor;
            return true;
        }

        inline Gles2ExtensionCapability extension_without_procedures(
            std::string_view extensions, std::string_view name) noexcept {
            const bool advertised = has_extension(extensions, name);
            return {advertised, advertised};
        }

        struct ShaderPrecision {
            bool highp_float = false;
            bool uint32_prelude = false;
        };

        inline bool supports_uint32_prelude(GLint float_precision,
            const std::array<GLint, 2> &float_range,
            const std::array<GLint, 2> &int_range) noexcept {
            // Uint-to-float needs the GLES3 highp significand, not just the
            // 16-bit limbs. Conversions also span the full signed int range.
            return float_precision >= 23 && float_range[0] >= 16 && float_range[1] >= 32 &&
                   int_range[0] >= 31 && int_range[1] >= 30;
        }

        inline ShaderPrecision shader_precision(
            SGles2GlApi::GetShaderPrecisionFormat query, GLenum stage) noexcept {
            if (!query) return {};
            std::array<GLint, 2> float_range{}, int_range{};
            GLint float_precision = 0, int_precision = 0;
            query(stage, GL_HIGH_FLOAT, float_range.data(), &float_precision);
            const bool highp = float_range[0] > 0 && float_range[1] > 0 && float_precision > 0;
            if (!highp) return {};
            query(stage, GL_HIGH_INT, int_range.data(), &int_precision);
            return {true, supports_uint32_prelude(float_precision, float_range, int_range)};
        }
    }  // namespace gles2_detail

    // This explicit query path does no work beyond version detection for ES 3.x
    // or desktop GL. Existing GLES 3.x callers do not use this snapshot.
    [[nodiscard]] inline Gles2Capabilities query_gles2_capabilities(
        const SGles2GlApi &api, ProcResolver resolve = default_proc_address) {
        Gles2Capabilities caps;
        if (api.get_string == nullptr) return caps;

        const auto *raw_version = api.get_string(GL_VERSION);
        if (raw_version == nullptr ||
            !gles2_detail::parse_version(reinterpret_cast<const char *>(raw_version),
                caps.is_es,
                caps.major_version,
                caps.minor_version))
            return caps;
        if (!caps.is_es2_context()) return caps;

        const auto *raw_extensions = api.get_string(GL_EXTENSIONS);
        const std::string_view extensions =
            raw_extensions ? std::string_view(reinterpret_cast<const char *>(raw_extensions))
                           : std::string_view{};

        const auto fragment =
            gles2_detail::shader_precision(api.get_shader_precision_format, GL_FRAGMENT_SHADER);
        caps.fragment_highp_float = fragment.highp_float;
        caps.fragment_uint32_prelude_supported = fragment.uint32_prelude;
        if (fragment.highp_float) {
            caps.vertex_uint32_prelude_supported =
                gles2_detail::shader_precision(api.get_shader_precision_format, GL_VERTEX_SHADER)
                    .uint32_prelude;
        }
        if (api.get_integer != nullptr) {
            api.get_integer(
                GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, &caps.max_vertex_texture_image_units);
        }
        caps.gles2_admitted = caps.fragment_highp_float;

        caps.vertex_array_object.advertised =
            has_extension(extensions, "GL_OES_vertex_array_object");
        const bool vao_resolved = resolve_vertex_array_object(
            caps.vertex_array_object_entry_points, caps.vertex_array_object.advertised, resolve);
        caps.vertex_array_object.available = caps.vertex_array_object.advertised && vao_resolved;

        caps.element_index_uint =
            gles2_detail::extension_without_procedures(extensions, "GL_OES_element_index_uint");

        caps.ext_instanced_arrays_advertised = has_extension(extensions, "GL_EXT_instanced_arrays");
        caps.angle_instanced_arrays_advertised =
            has_extension(extensions, "GL_ANGLE_instanced_arrays");
        caps.instanced_arrays.advertised =
            caps.ext_instanced_arrays_advertised || caps.angle_instanced_arrays_advertised;
        const bool instanced_resolved = resolve_instanced_arrays(caps.instanced_arrays_entry_points,
            caps.ext_instanced_arrays_advertised,
            caps.angle_instanced_arrays_advertised,
            resolve);
        caps.instanced_arrays.available = caps.instanced_arrays.advertised && instanced_resolved;

        caps.texture_half_float =
            gles2_detail::extension_without_procedures(extensions, "GL_OES_texture_half_float");
        caps.texture_half_float_linear = gles2_detail::extension_without_procedures(
            extensions, "GL_OES_texture_half_float_linear");
        caps.texture_float =
            gles2_detail::extension_without_procedures(extensions, "GL_OES_texture_float");
        caps.color_buffer_half_float = gles2_detail::extension_without_procedures(
            extensions, "GL_EXT_color_buffer_half_float");
        caps.standard_derivatives =
            gles2_detail::extension_without_procedures(extensions, "GL_OES_standard_derivatives");
        caps.shader_texture_lod =
            gles2_detail::extension_without_procedures(extensions, "GL_EXT_shader_texture_lod");

        caps.draw_buffers.advertised = has_extension(extensions, "GL_EXT_draw_buffers");
        const bool draw_buffers_resolved = resolve_draw_buffers(
            caps.draw_buffers_entry_points, caps.draw_buffers.advertised, resolve);
        caps.draw_buffers.available = caps.draw_buffers.advertised && draw_buffers_resolved;
        caps.texture_npot =
            gles2_detail::extension_without_procedures(extensions, "GL_OES_texture_npot");
        caps.blend_minmax =
            gles2_detail::extension_without_procedures(extensions, "GL_EXT_blend_minmax");
        return caps;
    }

    [[nodiscard]] inline Gles2Capabilities current_gles2_capabilities(
        ProcResolver resolve = default_proc_address) {
        return query_gles2_capabilities(
            {&glGetString, &glGetIntegerv, &glGetShaderPrecisionFormat}, resolve);
    }
}  // namespace hyprimate::gl
