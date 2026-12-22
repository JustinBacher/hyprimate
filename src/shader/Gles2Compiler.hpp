#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <spirv_glsl.hpp>

#include "gl/Gles2VolumeAtlas.hpp"

namespace hyprimate::shader {
    enum class Gles2Stage : std::uint8_t { Vertex, Fragment };
    enum class Gles2ScalarType : std::uint8_t {
        Float,
        SignedInteger,
        UnsignedInteger,
        Boolean,
        Opaque
    };
    enum class Gles2UniformRole : std::uint8_t { Plain, TextureSize, LoweredUint32 };

    // One admitted 3D-texture atlas per sampler (P3 Phase D3b): the runtime
    // declares that the reflected sampler `sampler_name` is a single-level R8
    // volume whose repacked atlas it uploads. The compiler validates the
    // descriptor/layout pair, declares the sampler as sampler2D under the same
    // name and lowers ordinary implicit texture() samples to the generated
    // ESSL 1.00 atlas helper. Samplers without a matching input keep declining
    // sampler3D; every other use of a lowered sampler3D is declined.
    struct Gles2VolumeAtlasInput {
        std::string sampler_name;
        hyprimate::gl::Gles2VolumeDescriptor volume;
        hyprimate::gl::Gles2TextureAtlasLayout layout;
    };

    // One admitted packed-field input per sampler: the runtime declares that the reflected sampler
    // `sampler_name` is a packed multi-lane field with the given number of lanes.
    struct Gles2PackedFieldInput {
        std::string sampler_name;
        std::uint32_t lanes;
    };

    struct Gles2Options {
        bool emulate_uint32 = true;
        bool require_fragment_highp = true;
        std::vector<Gles2VolumeAtlasInput> volume_atlases;
        std::vector<Gles2PackedFieldInput> packed_fields;
    };

    struct Gles2Attribute {
        std::string name;
        std::uint32_t location = 0;
        Gles2ScalarType type = Gles2ScalarType::Float;
        std::uint32_t components = 1;
        std::uint32_t columns = 1;
        std::uint32_t array_size = 1;
    };

    struct Gles2Uniform {
        std::string name;
        Gles2ScalarType type = Gles2ScalarType::Float;
        std::uint32_t components = 1;
        std::uint32_t array_size = 1;
        Gles2UniformRole role = Gles2UniformRole::Plain;
        std::string source;
        std::uint32_t columns = 1;
    };

    struct Gles2Sampler {
        std::string name;
        std::uint32_t descriptor_set = 0;
        std::uint32_t binding = 0;
    };

    struct Gles2Reflection {
        std::vector<Gles2Attribute> attributes;
        std::vector<Gles2Uniform> uniforms;
        std::vector<Gles2Sampler> samplers;
    };

    struct Gles2Translation {
        std::string source;
        Gles2Reflection reflection;
        std::vector<std::string> required_extensions;
    };

    // B1's CompilerGLSL subclass. Phase B lowering hooks (declared in
    // Gles2FeatureLowering.hpp and Gles2UintLowering.hpp, implemented by the
    // Phase B agents) act through this type's virtual overrides; B1 dispatches
    // features first, uint lowering second, then the SPIRV-Cross base.
    class Gles2CompilerGLSL final : public spirv_cross::CompilerGLSL {
      public:
        explicit Gles2CompilerGLSL(std::span<const std::uint32_t> spirv, Gles2Stage stage)
            : spirv_cross::CompilerGLSL(spirv.data(), spirv.size()), m_stage_value2(stage) {
        }

        std::string type_to_glsl(const spirv_cross::SPIRType &type, uint32_t id = 0) override;
        std::string builtin_to_glsl(
            spirv_cross::BuiltIn builtin, spirv_cross::StorageClass storage) override;
        void emit_instruction(const spirv_cross::Instruction &instr) override;
        void emit_texture_op(const spirv_cross::Instruction &instr, bool sparse) override;
        void emit_header() override;
        bool emit_complex_bitcast(uint32_t result_type, uint32_t id, uint32_t op0) override;
        std::string to_interpolation_qualifiers(const spirv_cross::Bitset &flags) override;
        std::string variable_decl(
            const spirv_cross::SPIRType &type, const std::string &name, uint32_t id = 0) override;
        void cast_to_variable_store(
            uint32_t target_id, std::string &expr, const spirv_cross::SPIRType &expr_type) override;
        void cast_from_variable_load(
            uint32_t source_id, std::string &expr, const spirv_cross::SPIRType &expr_type) override;

        [[nodiscard]] Gles2Stage stage() const noexcept {
            return m_stage_value2;
        }
        [[nodiscard]] const std::optional<std::string> &diagnostic() const noexcept {
            return m_diagnostic;
        }
        void record_diagnostic(std::string message) {
            if (!m_diagnostic) m_diagnostic = std::move(message);
        }

      private:
        Gles2Stage m_stage_value2;
        bool m_emulate_uint32 = true;
        std::optional<std::string> m_diagnostic;

        friend std::expected<void, std::string> configure_gles2_features(
            Gles2CompilerGLSL &, Gles2Stage, const Gles2Options &);
        friend std::expected<bool, std::string> lower_gles2_feature_builtin(
            Gles2CompilerGLSL &, spirv_cross::BuiltIn, spirv_cross::StorageClass, std::string &);
        friend std::expected<bool, std::string> lower_gles2_feature_instruction(
            Gles2CompilerGLSL &, const spirv_cross::Instruction &);
        friend std::expected<bool, std::string> lower_gles2_feature_texture(
            Gles2CompilerGLSL &, const spirv_cross::Instruction &, bool);
        friend std::expected<void, std::string> collect_gles2_feature_resources(
            Gles2CompilerGLSL &, Gles2Reflection &);
        friend std::expected<bool, std::string> lower_gles2_volume_sampler_type(
            Gles2CompilerGLSL &, const spirv_cross::SPIRType &, std::uint32_t, std::string &);

        friend std::expected<void, std::string> configure_gles2_uint32(Gles2CompilerGLSL &, bool);
        friend std::expected<bool, std::string> lower_gles2_uint_type(
            const Gles2CompilerGLSL &, const spirv_cross::SPIRType &, std::uint32_t, std::string &);
        friend std::expected<bool, std::string> lower_gles2_uint_instruction(
            Gles2CompilerGLSL &, const spirv_cross::Instruction &);
        friend std::expected<bool, std::string> lower_gles2_uint_bitcast(
            Gles2CompilerGLSL &, std::uint32_t, std::uint32_t, std::uint32_t);
        friend std::expected<void, std::string> emit_gles2_uint_prelude(Gles2CompilerGLSL &);
        friend std::expected<void, std::string> collect_gles2_uint_resources(
            const Gles2CompilerGLSL &, Gles2Reflection &);
    };

    [[nodiscard]] std::expected<Gles2Translation, std::string> translate_gles2(
        std::span<const std::uint32_t> spirv, Gles2Stage stage, const Gles2Options &options = {});
}  // namespace hyprimate::shader
