#include <string>
#include <utility>

#include "Gles2Runtime.hpp"

namespace hyprimate::shader {
    namespace {
        [[nodiscard]] constexpr std::string_view stage_label(Gles2Stage stage) noexcept {
            return stage == Gles2Stage::Vertex ? "vertex" : "fragment";
        }

        // Shader translation only ever requires the extensions listed here;
        // the snapshot's remaining extensions (vertex array object, uint
        // indices, instancing, half float) are resource/draw capabilities
        // owned by the C3 paths and never appear in required_extensions.
        // Unlisted names fail closed as unavailable.
        [[nodiscard]] bool required_extension_available(
            std::string_view extension, const gl::Gles2Capabilities &capabilities) noexcept {
            if (extension == "GL_OES_standard_derivatives")
                return capabilities.standard_derivatives.available;
            if (extension == "GL_EXT_shader_texture_lod")
                return capabilities.shader_texture_lod.available;
            if (extension == "GL_EXT_draw_buffers") return capabilities.draw_buffers.available;
            return false;
        }
    }  // namespace

    std::expected<std::vector<Gles2AdmittedShader>, std::string> admit_gles2_package(
        std::span<const Gles2PackageShader> shaders,
        const gl::Gles2Capabilities &capabilities,
        std::span<const Gles2VolumeAtlasInput> volume_atlases,
        std::span<const Gles2PackedFieldInput> packed_fields) {
        if (!capabilities.is_es2_context())
            return std::unexpected(std::string{"context is not an OpenGL ES 2.0 context"});

        std::vector<Gles2AdmittedShader> admitted;
        admitted.reserve(shaders.size());
        for (const auto &entry : shaders) {
            std::string origin{"pass '"};
            origin += entry.pass;
            origin += "' ";
            origin += stage_label(entry.stage);
            origin += " '";
            origin += entry.source;
            origin += "': ";

            if (entry.stage == Gles2Stage::Fragment && !capabilities.fragment_highp_float)
                return std::unexpected(origin +
                                       "fragment highp float is unsupported "
                                       "(GL_FRAGMENT_PRECISION_HIGH / glGetShaderPrecisionFormat)");

            Gles2Options options;
            options.emulate_uint32 = entry.stage == Gles2Stage::Vertex
                                         ? capabilities.vertex_uint32_prelude_supported
                                         : capabilities.fragment_uint32_prelude_supported;
            options.volume_atlases.assign(volume_atlases.begin(), volume_atlases.end());
            options.packed_fields.assign(packed_fields.begin(), packed_fields.end());
            // NOLINTNEXTLINE(misc-const-correctness): moved from below
            auto translation = translate_gles2(entry.spirv, entry.stage, options);
            if (!translation) return std::unexpected(origin + translation.error());

            for (const auto &extension : translation->required_extensions) {
                if (!required_extension_available(extension, capabilities))
                    return std::unexpected(origin + "missing extension " + std::string{extension});
            }
            admitted.push_back(Gles2AdmittedShader{
                .pass = entry.pass,
                .source = entry.source,
                .stage = entry.stage,
                .translation = std::move(*translation),
            });
        }
        return admitted;
    }
}  // namespace hyprimate::shader