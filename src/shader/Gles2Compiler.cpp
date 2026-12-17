#include <algorithm>
#include <cstdint>
#include <exception>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <spirv_glsl.hpp>

#include "Gles2Compiler.hpp"
#include "Gles2FeatureLowering.hpp"
#include "Gles2UintLowering.hpp"

namespace hyprimate::shader {
    namespace {
        [[nodiscard]] constexpr std::string_view stage_name(Gles2Stage stage) noexcept {
            switch (stage) {
                case Gles2Stage::Vertex:
                    return "vertex";
                case Gles2Stage::Fragment:
                    return "fragment";
            }
            return "unknown";
        }

        [[nodiscard]] Gles2ScalarType scalar_type(spirv_cross::SPIRType::BaseType type) noexcept {
            switch (type) {
                case spirv_cross::SPIRType::Float:
                    return Gles2ScalarType::Float;
                case spirv_cross::SPIRType::Int:
                    return Gles2ScalarType::SignedInteger;
                case spirv_cross::SPIRType::UInt:
                    return Gles2ScalarType::UnsignedInteger;
                case spirv_cross::SPIRType::Boolean:
                    return Gles2ScalarType::Boolean;
                default:
                    return Gles2ScalarType::Opaque;
            }
        }

        [[nodiscard]] std::string resource_name(
            const spirv_cross::CompilerGLSL &compiler, const spirv_cross::Resource &resource) {
            return resource.name.empty() ? compiler.get_fallback_name(resource.id) : resource.name;
        }

        [[nodiscard]] std::uint32_t reflected_array_size(
            const spirv_cross::CompilerGLSL &compiler, const spirv_cross::SPIRType &type) {
            std::uint32_t size = 1;
            for (std::size_t dimension = 0; dimension < type.array.size(); ++dimension) {
                const std::uint32_t count =
                    type.array_size_literal[dimension]
                        ? type.array[dimension]
                        : compiler.evaluate_constant_u32(type.array[dimension]);
                size *= count;
            }
            return size;
        }

        void reflect_attributes(const spirv_cross::CompilerGLSL &compiler,
            const spirv_cross::ShaderResources &resources,
            Gles2Reflection &reflection) {
            std::vector<std::uint32_t> occupied;
            occupied.reserve(resources.stage_inputs.size());
            for (const auto &resource : resources.stage_inputs) {
                if (compiler.has_decoration(resource.id, spv::DecorationBuiltIn)) continue;
                if (!compiler.has_decoration(resource.id, spv::DecorationLocation)) continue;
                const auto &type = compiler.get_type(resource.base_type_id);
                const auto &declared_type = compiler.get_type(resource.type_id);
                const std::uint32_t slots =
                    type.columns * reflected_array_size(compiler, declared_type);
                const auto location = compiler.get_decoration(resource.id, spv::DecorationLocation);
                for (std::uint32_t slot = 0; slot < slots; ++slot)
                    occupied.push_back(location + slot);
            }

            std::uint32_t next_location = 0;
            for (const auto &resource : resources.stage_inputs) {
                if (compiler.has_decoration(resource.id, spv::DecorationBuiltIn)) continue;
                const auto &type = compiler.get_type(resource.base_type_id);
                const auto &declared_type = compiler.get_type(resource.type_id);
                const std::uint32_t array_size = reflected_array_size(compiler, declared_type);
                const std::uint32_t slots = type.columns * array_size;
                std::uint32_t location = 0;
                if (compiler.has_decoration(resource.id, spv::DecorationLocation)) {
                    location = compiler.get_decoration(resource.id, spv::DecorationLocation);
                } else {
                    for (;;) {
                        bool available = true;
                        for (std::uint32_t slot = 0; slot < slots; ++slot) {
                            if (std::find(occupied.begin(), occupied.end(), next_location + slot) !=
                                occupied.end()) {
                                available = false;
                                break;
                            }
                        }
                        if (available) break;
                        ++next_location;
                    }
                    location = next_location;
                    for (std::uint32_t slot = 0; slot < slots; ++slot)
                        occupied.push_back(location + slot);
                    next_location += slots;
                }
                reflection.attributes.push_back({resource_name(compiler, resource),
                    location,
                    scalar_type(type.basetype),
                    type.vecsize,
                    type.columns,
                    array_size});
            }
        }

        void reflect_uniforms(const spirv_cross::CompilerGLSL &compiler,
            const spirv_cross::ShaderResources &resources,
            Gles2Reflection &reflection) {
            for (const auto &resource : resources.gl_plain_uniforms) {
                const auto &type = compiler.get_type(resource.base_type_id);
                const auto &declared_type = compiler.get_type(resource.type_id);
                const std::uint32_t array_size = reflected_array_size(compiler, declared_type);
                reflection.uniforms.push_back({resource_name(compiler, resource),
                    scalar_type(type.basetype),
                    static_cast<std::uint32_t>(type.vecsize) * type.columns,
                    array_size,
                    Gles2UniformRole::Plain,
                    {}});
            }
        }

        void reflect_samplers(const spirv_cross::CompilerGLSL &compiler,
            const spirv_cross::ShaderResources &resources,
            Gles2Reflection &reflection) {
            reflection.samplers.reserve(resources.sampled_images.size());
            for (const auto &resource : resources.sampled_images) {
                const std::uint32_t descriptor_set =
                    compiler.has_decoration(resource.id, spv::DecorationDescriptorSet)
                        ? compiler.get_decoration(resource.id, spv::DecorationDescriptorSet)
                        : 0;
                const std::uint32_t binding =
                    compiler.has_decoration(resource.id, spv::DecorationBinding)
                        ? compiler.get_decoration(resource.id, spv::DecorationBinding)
                        : 0;
                reflection.samplers.push_back(
                    {resource_name(compiler, resource), descriptor_set, binding});
            }
        }
    }  // namespace

    std::string Gles2CompilerGLSL::type_to_glsl(
        const spirv_cross::SPIRType &type, std::uint32_t id) {
        std::string emitted;
        const auto lowered = lower_gles2_uint_type(*this, type, id, emitted);
        if (!lowered) {
            record_diagnostic(lowered.error());
            return spirv_cross::CompilerGLSL::type_to_glsl(type, id);
        }
        if (*lowered) return emitted;
        const auto volume = lower_gles2_volume_sampler_type(*this, type, id, emitted);
        if (!volume) {
            record_diagnostic(volume.error());
            return spirv_cross::CompilerGLSL::type_to_glsl(type, id);
        }
        return *volume ? emitted : spirv_cross::CompilerGLSL::type_to_glsl(type, id);
    }

    std::string Gles2CompilerGLSL::builtin_to_glsl(
        spirv_cross::BuiltIn builtin, spirv_cross::StorageClass storage) {
        std::string emitted;
        const auto lowered = lower_gles2_feature_builtin(*this, builtin, storage, emitted);
        if (!lowered) {
            record_diagnostic(lowered.error());
            return spirv_cross::CompilerGLSL::builtin_to_glsl(builtin, storage);
        }
        return *lowered ? emitted : spirv_cross::CompilerGLSL::builtin_to_glsl(builtin, storage);
    }

    void Gles2CompilerGLSL::emit_instruction(const spirv_cross::Instruction &instr) {
        const auto feature = lower_gles2_feature_instruction(*this, instr);
        if (!feature) {
            record_diagnostic(feature.error());
            return;
        }
        if (*feature) return;

        const auto uint_lowering = lower_gles2_uint_instruction(*this, instr);
        if (!uint_lowering) {
            record_diagnostic(uint_lowering.error());
            return;
        }
        if (*uint_lowering) return;
        spirv_cross::CompilerGLSL::emit_instruction(instr);
    }

    void Gles2CompilerGLSL::emit_texture_op(const spirv_cross::Instruction &instr, bool sparse) {
        const auto lowered = lower_gles2_feature_texture(*this, instr, sparse);
        if (!lowered) {
            record_diagnostic(lowered.error());
            return;
        }
        if (!*lowered) spirv_cross::CompilerGLSL::emit_texture_op(instr, sparse);
    }

    void Gles2CompilerGLSL::emit_header() {
        const auto prelude = emit_gles2_uint_prelude(*this);
        if (!prelude) record_diagnostic(prelude.error());
        spirv_cross::CompilerGLSL::emit_header();
    }

    bool Gles2CompilerGLSL::emit_complex_bitcast(
        std::uint32_t result_type, std::uint32_t id, std::uint32_t op0) {
        const auto lowered = lower_gles2_uint_bitcast(*this, result_type, id, op0);
        if (!lowered) {
            record_diagnostic(lowered.error());
            return false;
        }
        return *lowered || spirv_cross::CompilerGLSL::emit_complex_bitcast(result_type, id, op0);
    }

    std::expected<Gles2Translation, std::string> translate_gles2(
        std::span<const std::uint32_t> spirv, Gles2Stage stage, const Gles2Options &options) {
        const std::string prefix = std::string{stage_name(stage)} + " stage: ";
        if (spirv.empty()) return std::unexpected(prefix + "empty SPIR-V module");

        std::optional<Gles2CompilerGLSL> compiler_storage;
        try {
            compiler_storage.emplace(spirv, stage);
            auto &compiler = *compiler_storage;
            const auto expected_model = stage == Gles2Stage::Vertex ? spv::ExecutionModelVertex
                                                                    : spv::ExecutionModelFragment;
            if (compiler.get_execution_model() != expected_model)
                return std::unexpected(
                    prefix + "SPIR-V execution model does not match requested stage");

            auto compiler_options = compiler.get_common_options();
            compiler_options.version = 100;
            compiler_options.es = true;
            compiler_options.fragment.default_float_precision =
                options.require_fragment_highp ? spirv_cross::CompilerGLSL::Options::Highp
                                               : spirv_cross::CompilerGLSL::Options::Mediump;
            compiler_options.fragment.default_int_precision =
                spirv_cross::CompilerGLSL::Options::Highp;
            compiler.set_common_options(compiler_options);

            if (auto configured = configure_gles2_features(compiler, stage, options); !configured)
                return std::unexpected(prefix + configured.error());
            if (auto configured = configure_gles2_uint32(compiler, options.emulate_uint32);
                !configured)
                return std::unexpected(prefix + configured.error());

            const auto resources = compiler.get_shader_resources();
            Gles2Translation result;
            if (stage == Gles2Stage::Vertex)
                reflect_attributes(compiler, resources, result.reflection);
            reflect_uniforms(compiler, resources, result.reflection);
            reflect_samplers(compiler, resources, result.reflection);
            result.source = compiler.compile();
            if (compiler.diagnostic()) return std::unexpected(prefix + *compiler.diagnostic());
            resolve_gles2_uint_types(result.source);
            if (auto collected = collect_gles2_feature_resources(compiler, result.reflection);
                !collected)
                return std::unexpected(prefix + collected.error());
            if (auto collected = collect_gles2_uint_resources(compiler, result.reflection);
                !collected)
                return std::unexpected(prefix + collected.error());
            const auto &extensions = compiler.get_required_extensions();
            result.required_extensions.reserve(extensions.size());
            for (const auto &extension : extensions)
                result.required_extensions.push_back(extension);
            return result;
        } catch (const std::exception &error) {
            if (compiler_storage && compiler_storage->diagnostic())
                return std::unexpected(prefix + *compiler_storage->diagnostic());
            return std::unexpected(prefix + error.what());
        }
    }
}  // namespace hyprimate::shader
