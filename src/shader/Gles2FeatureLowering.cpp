#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <spirv_glsl.hpp>

#include "Gles2FeatureLowering.hpp"
#include "gl/Gles2VolumeAtlas.hpp"

namespace hyprimate::shader {
    namespace {
        struct SamplerInfo {
            std::uint32_t variable_id = 0;
            std::string name;
            std::string texture_size_name;
            bool packed = false;
            std::uint32_t lanes = 0;
        };

        struct VolumeSamplerInfo {
            std::uint32_t variable_id = 0;
            std::string name;
            std::string function_name;
        };

        struct FeatureState {
            std::map<std::uint32_t, SamplerInfo> used_samplers;
            std::unordered_set<std::uint32_t> fetched_samplers;
            std::unordered_map<std::uint32_t, SamplerInfo> operation_samplers;
            std::unordered_map<std::uint32_t, VolumeSamplerInfo> volume_samplers;
            std::unordered_map<std::uint32_t, VolumeSamplerInfo> volume_samples;
            std::unordered_map<std::uint32_t, std::uint32_t> packed_samplers;
            std::unordered_map<std::uint32_t, std::uint32_t> vertex_id_left_shifts;
            bool vertex_id_used = false;
        };

        struct FeatureStateStore {
            Gles2CompilerGLSL *owner = nullptr;
            FeatureState state;
        };

        [[nodiscard]] FeatureStateStore &feature_state_store() {
            static thread_local FeatureStateStore store;
            return store;
        }

        [[nodiscard]] FeatureState &feature_state(Gles2CompilerGLSL &compiler) {
            auto &store = feature_state_store();
            if (store.owner != &compiler) {
                store.owner = &compiler;
                store.state = FeatureState{};
            }
            return store.state;
        }

        [[nodiscard]] std::string sampler_identifier(std::string_view sampler_name) {
            std::string result;
            result.reserve(sampler_name.size());
            for (const char character : sampler_name) {
                if ((character >= 'a' && character <= 'z') ||
                    (character >= 'A' && character <= 'Z') ||
                    (character >= '0' && character <= '9') || character == '_') {
                    result.push_back(character);
                } else {
                    result.push_back('_');
                }
            }
            if (result.empty()) result = "sampler";
            return result;
        }

        [[nodiscard]] bool is_glsl_identifier(std::string_view name) noexcept {
            if (name.empty()) return false;
            if (!((name[0] >= 'a' && name[0] <= 'z') || (name[0] >= 'A' && name[0] <= 'Z') ||
                    name[0] == '_'))
                return false;
            for (size_t i = 1; i < name.size(); ++i) {
                if (!((name[i] >= 'a' && name[i] <= 'z') || (name[i] >= 'A' && name[i] <= 'Z') ||
                        (name[i] >= '0' && name[i] <= '9') || name[i] == '_'))
                    return false;
            }
            return true;
        }

        [[nodiscard]] std::string texture_size_uniform_name(std::string_view sampler_name) {
            return "hypr_texsize_" + sampler_identifier(sampler_name);
        }

        [[nodiscard]] std::string diagnostic(
            std::string_view construct, std::string_view sampler, std::string_view reason) {
            std::string result{construct};
            if (!sampler.empty()) {
                result += " for sampler '";
                result += sampler;
                result += '\'';
            }
            result += ": ";
            result += reason;
            return result;
        }

        [[nodiscard]] std::string fallback_sampler_name(
            const Gles2CompilerGLSL &compiler, std::uint32_t id) {
            const auto &name = compiler.get_name(id);
            return name.empty() ? compiler.get_fallback_name(id) : name;
        }

        [[nodiscard]] bool is_texture_size_operation(spv::Op op) noexcept {
            return op == spv::Op::OpImageQuerySize || op == spv::Op::OpImageQuerySizeLod;
        }

        [[nodiscard]] bool is_texture_fetch_operation(spv::Op op) noexcept {
            return op == spv::Op::OpImageFetch || op == spv::Op::OpImageSparseFetch;
        }

        // Index of the image operand for every instruction that consumes a
        // sampler image, or nullopt when the instruction does not. OpImageWrite
        // has no result id (the image is operand 0); OpImageSparseTexelsResident
        // takes only the image (operand 1).
        [[nodiscard]] std::optional<std::uint32_t> image_operand_index(spv::Op op) noexcept {
            switch (op) {
                case spv::Op::OpImageTexelPointer:
                case spv::Op::OpImageSampleImplicitLod:
                case spv::Op::OpImageSampleExplicitLod:
                case spv::Op::OpImageSampleDrefImplicitLod:
                case spv::Op::OpImageSampleDrefExplicitLod:
                case spv::Op::OpImageSampleProjImplicitLod:
                case spv::Op::OpImageSampleProjExplicitLod:
                case spv::Op::OpImageSampleProjDrefImplicitLod:
                case spv::Op::OpImageSampleProjDrefExplicitLod:
                case spv::Op::OpImageFetch:
                case spv::Op::OpImageGather:
                case spv::Op::OpImageDrefGather:
                case spv::Op::OpImageRead:
                case spv::Op::OpImageQueryFormat:
                case spv::Op::OpImageQueryOrder:
                case spv::Op::OpImageQuerySizeLod:
                case spv::Op::OpImageQuerySize:
                case spv::Op::OpImageQueryLod:
                case spv::Op::OpImageQueryLevels:
                case spv::Op::OpImageQuerySamples:
                case spv::Op::OpImageSparseSampleImplicitLod:
                case spv::Op::OpImageSparseSampleExplicitLod:
                case spv::Op::OpImageSparseSampleDrefImplicitLod:
                case spv::Op::OpImageSparseSampleDrefExplicitLod:
                case spv::Op::OpImageSparseSampleProjImplicitLod:
                case spv::Op::OpImageSparseSampleProjExplicitLod:
                case spv::Op::OpImageSparseSampleProjDrefImplicitLod:
                case spv::Op::OpImageSparseSampleProjDrefExplicitLod:
                case spv::Op::OpImageSparseFetch:
                case spv::Op::OpImageSparseGather:
                case spv::Op::OpImageSparseDrefGather:
                case spv::Op::OpImageSparseRead:
                    return 2;
                case spv::Op::OpImageWrite:
                    return 0;
                case spv::Op::OpImageSparseTexelsResident:
                    return 1;
                default:
                    return std::nullopt;
            }
        }

        // Every opcode that CompilerGLSL::emit_instruction routes to
        // emit_texture_op: image sampling (sample/fetch/gather, dref/proj,
        // sparse variants). Derived from image_operand_index, not hand-copied.
        // Excludes OpImageWrite/Read/Query*/TexelPointer/TexelsResident and
        // OpImageFetch (the one served path for packed fields).
        [[nodiscard]] bool is_image_sampling_operation(spv::Op op) noexcept {
            if (!image_operand_index(op)) return false;
            switch (op) {
                case spv::Op::OpImageWrite:
                case spv::Op::OpImageRead:
                case spv::Op::OpImageSparseRead:
                case spv::Op::OpImageQueryFormat:
                case spv::Op::OpImageQueryOrder:
                case spv::Op::OpImageQuerySizeLod:
                case spv::Op::OpImageQuerySize:
                case spv::Op::OpImageQueryLod:
                case spv::Op::OpImageQueryLevels:
                case spv::Op::OpImageQuerySamples:
                case spv::Op::OpImageTexelPointer:
                case spv::Op::OpImageSparseTexelsResident:
                case spv::Op::OpImageFetch:
                    return false;
                default:
                    return true;
            }
        }

        [[nodiscard]] std::string image_op_construct(spv::Op op) {
            switch (op) {
                case spv::Op::OpImageSampleExplicitLod:
                    return "textureLod";
                case spv::Op::OpImageFetch:
                case spv::Op::OpImageSparseFetch:
                    return "texelFetch";
                case spv::Op::OpImageGather:
                case spv::Op::OpImageDrefGather:
                case spv::Op::OpImageSparseGather:
                case spv::Op::OpImageSparseDrefGather:
                    return "textureGather";
                case spv::Op::OpImageRead:
                case spv::Op::OpImageSparseRead:
                    return "textureRead";
                case spv::Op::OpImageWrite:
                    return "imageStore";
                case spv::Op::OpImageQuerySize:
                case spv::Op::OpImageQuerySizeLod:
                    return "textureSize";
                case spv::Op::OpImageQueryLod:
                    return "textureQueryLod";
                case spv::Op::OpImageQueryLevels:
                    return "textureQueryLevels";
                case spv::Op::OpImageQuerySamples:
                    return "textureQuerySamples";
                case spv::Op::OpImageQueryFormat:
                    return "textureQueryFormat";
                case spv::Op::OpImageQueryOrder:
                    return "textureQueryOrder";
                case spv::Op::OpImageTexelPointer:
                    return "texelPointer";
                case spv::Op::OpImageSparseTexelsResident:
                    return "sparseTexelsResident";
                default:
                    return "texture";
            }
        }

        [[nodiscard]] bool is_vertex_derivative(spv::Op op) noexcept {
            return op == spv::Op::OpDPdx || op == spv::Op::OpDPdy || op == spv::Op::OpFwidth ||
                   op == spv::Op::OpDPdxFine || op == spv::Op::OpDPdyFine ||
                   op == spv::Op::OpFwidthFine || op == spv::Op::OpDPdxCoarse ||
                   op == spv::Op::OpDPdyCoarse || op == spv::Op::OpFwidthCoarse;
        }

        [[nodiscard]] std::string_view derivative_name(spv::Op op) noexcept {
            switch (op) {
                case spv::Op::OpDPdx:
                    return "dFdx";
                case spv::Op::OpDPdy:
                    return "dFdy";
                case spv::Op::OpFwidth:
                    return "fwidth";
                case spv::Op::OpDPdxFine:
                    return "dFdxFine";
                case spv::Op::OpDPdyFine:
                    return "dFdyFine";
                case spv::Op::OpFwidthFine:
                    return "fwidthFine";
                case spv::Op::OpDPdxCoarse:
                    return "dFdxCoarse";
                case spv::Op::OpDPdyCoarse:
                    return "dFdyCoarse";
                case spv::Op::OpFwidthCoarse:
                    return "fwidthCoarse";
                default:
                    return "derivative";
            }
        }
    }  // namespace

    std::expected<void, std::string> configure_gles2_features(
        Gles2CompilerGLSL &compiler, Gles2Stage stage, const Gles2Options &options) {
        auto &state = feature_state(compiler);
        state = FeatureState{};
        if (stage != compiler.stage())
            return std::unexpected("feature configuration stage does not match compiler stage");

        const auto resources = compiler.get_shader_resources();
        const auto active = compiler.get_active_interface_variables();
        if (stage == Gles2Stage::Fragment && resources.stage_outputs.size() > 1)
            compiler.require_extension_internal("GL_EXT_draw_buffers");

        std::map<std::string, hyprimate::gl::Gles2VolumeSamplerRewrite> volume_inputs;
        std::unordered_set<std::string> volume_helper_names;
        for (const auto &input : options.volume_atlases) {
            if (volume_inputs.contains(input.sampler_name))
                return std::unexpected(
                    diagnostic("volume atlas", input.sampler_name, "duplicate sampler name"));
            // NOLINTNEXTLINE(misc-const-correctness): moved from below
            auto rewrite = hyprimate::gl::generate_gles2_volume_sampler(
                input.volume, input.layout, input.sampler_name);
            if (!rewrite)
                return std::unexpected(
                    diagnostic("volume atlas", input.sampler_name, rewrite.error()));
            if (!volume_helper_names.insert(rewrite->function_name).second)
                return std::unexpected(diagnostic("volume atlas",
                    input.sampler_name,
                    "helper name collides after GLSL identifier sanitization"));
            for (const auto &uniform : resources.gl_plain_uniforms) {
                if (fallback_sampler_name(compiler, uniform.id) == rewrite->function_name)
                    return std::unexpected(diagnostic("volume atlas",
                        input.sampler_name,
                        "helper name conflicts with a user uniform"));
            }
            volume_inputs.emplace(input.sampler_name, std::move(*rewrite));
        }
        auto volume_input_for = [&](const std::string &name) {
            const auto entry = volume_inputs.find(name);
            return entry == volume_inputs.end() ? nullptr : &entry->second;
        };

        std::map<std::string, std::uint32_t> packed_inputs;
        for (const auto &input : options.packed_fields) {
            if (packed_inputs.contains(input.sampler_name))
                return std::unexpected(
                    diagnostic("packed field", input.sampler_name, "duplicate sampler name"));
            if (input.lanes < 1 || input.lanes > 4)
                return std::unexpected(
                    diagnostic("packed field", input.sampler_name, "lane count out of range 1..4"));
            if (input.sampler_name.empty() || !is_glsl_identifier(input.sampler_name))
                return std::unexpected(
                    diagnostic("packed field", input.sampler_name, "not a valid GLSL identifier"));
            packed_inputs.emplace(input.sampler_name, input.lanes);
        }
        auto packed_input_for = [&](const std::string &name) {
            const auto entry = packed_inputs.find(name);
            return entry == packed_inputs.end() ? nullptr : &entry->second;
        };

        for (const auto id : active) {
            const auto &variable = compiler.get<spirv_cross::SPIRVariable>(id);
            if (variable.storage != spv::StorageClassInput ||
                !compiler.has_decoration(id, spv::DecorationBuiltIn) ||
                compiler.get_decoration(id, spv::DecorationBuiltIn) != spv::BuiltInVertexId)
                continue;
            if (stage != Gles2Stage::Vertex)
                return std::unexpected(
                    diagnostic("gl_VertexID", {}, "is only available in the vertex stage"));
            state.vertex_id_used = true;
        }

        if (state.vertex_id_used) {
            for (const auto &input : resources.stage_inputs) {
                if (fallback_sampler_name(compiler, input.id) == "a_vertex_id")
                    return std::unexpected(diagnostic(
                        "gl_VertexID", {}, "synthetic attribute name conflicts with a user input"));
            }
            compiler.add_header_line("attribute highp float a_vertex_id;");
        }

        // A helper's sampler parameter can use a synthetic size uniform only when
        // every call supplies the same binding. Collect calls before resolving
        // operations so traversal order cannot hide a conflicting call site.
        std::unordered_map<std::uint32_t, std::uint32_t> sampler_arguments;
        compiler.ir.for_each_typed_id<spirv_cross::SPIRFunction>(
            [&](std::uint32_t, const spirv_cross::SPIRFunction &caller) {
                for (const auto block : caller.blocks) {
                    for (const auto &op : compiler.get<spirv_cross::SPIRBlock>(block).ops) {
                        if (op.op != spv::OpFunctionCall || op.length < 4) continue;
                        const auto *args = compiler.stream(op);
                        const auto &callee = compiler.get<spirv_cross::SPIRFunction>(args[2]);
                        for (std::size_t i = 0; i < callee.arguments.size() && i + 3 < op.length;
                            ++i) {
                            const auto &param = callee.arguments[i];
                            if (compiler.get<spirv_cross::SPIRType>(param.type).basetype !=
                                spirv_cross::SPIRType::SampledImage)
                                continue;
                            auto [it, inserted] = sampler_arguments.emplace(param.id, args[i + 3]);
                            if (!inserted && it->second != args[i + 3]) it->second = 0;
                        }
                    }
                }
            });
        std::unordered_map<std::uint32_t, std::uint32_t> image_sources;
        const auto resolveSampler =
            [&](std::uint32_t image_id,
                std::string_view construct,
                bool allow_cube) -> std::expected<SamplerInfo, std::string> {
            if (const auto it = image_sources.find(image_id); it != image_sources.end())
                image_id = it->second;
            for (std::size_t depth = 0; depth < sampler_arguments.size(); ++depth) {
                const auto arg = sampler_arguments.find(image_id);
                if (arg == sampler_arguments.end() || !arg->second) break;
                image_id = arg->second;
            }
            std::string name;
            const auto *variable = compiler.maybe_get_backing_variable(image_id);
            if (variable)
                name = fallback_sampler_name(compiler, variable->self);
            else
                name = fallback_sampler_name(compiler, image_id);

            if (!variable || variable->storage != spv::StorageClassUniformConstant)
                return std::unexpected(
                    diagnostic(construct, name, "non-global samplers are not supported"));
            const auto &image = compiler.expression_type(image_id);
            if (image.basetype != spirv_cross::SPIRType::Image &&
                image.basetype != spirv_cross::SPIRType::SampledImage)
                return std::unexpected(
                    diagnostic(construct, name, "expected a global sampled image"));
            if (image.image.depth)
                return std::unexpected(
                    diagnostic(construct, name, "shadow samplers are not supported in GLES 2.0"));
            if (image.image.arrayed)
                return std::unexpected(
                    diagnostic(construct, name, "array samplers are not supported in GLES 2.0"));
            if (image.image.dim == spv::Dim3D) {
                if (volume_input_for(name))
                    return std::unexpected(diagnostic(
                        construct, name, "is not served by the 3D texture atlas lowering"));
                return std::unexpected(diagnostic(
                    construct, name, "sampler3D requires the Phase D texture-atlas lowering"));
            }
            if (image.image.ms)
                return std::unexpected(diagnostic(
                    construct, name, "multisample samplers are not supported in GLES 2.0"));
            if (image.image.sampled == 2)
                return std::unexpected(diagnostic(
                    construct, name, "storage images are not supported by this GLES 2.0 lowering"));
            if (image.image.type == 0)
                return std::unexpected(
                    diagnostic(construct, name, "image component type is missing"));
            const auto &component_type = compiler.get<spirv_cross::SPIRType>(image.image.type);
            if (component_type.basetype == spirv_cross::SPIRType::Int)
                return std::unexpected(diagnostic(
                    construct, name, "isampler types require integer texture packing (Phase D)"));
            if (component_type.basetype == spirv_cross::SPIRType::UInt) {
                if (const auto *packed = packed_input_for(name);
                    packed && image.image.dim == spv::Dim2D)
                    return SamplerInfo{
                        variable->self, name, texture_size_uniform_name(name), true, *packed};
                return std::unexpected(diagnostic(
                    construct, name, "usampler types require integer texture packing (Phase D)"));
            }
            if (component_type.basetype != spirv_cross::SPIRType::Float)
                return std::unexpected(
                    diagnostic(construct, name, "only floating-point samplers are supported"));
            if (image.image.dim != spv::Dim2D && !(allow_cube && image.image.dim == spv::DimCube))
                return std::unexpected(diagnostic(construct,
                    name,
                    allow_cube ? "only sampler2D and samplerCube are supported"
                               : "texelFetch requires sampler2D"));

            return SamplerInfo{variable->self, name, texture_size_uniform_name(name)};
        };

        const auto rememberSampler =
            [&](const SamplerInfo &sampler,
                std::uint32_t result_id,
                std::string_view construct) -> std::expected<void, std::string> {
            for (const auto &[id, existing] : state.used_samplers) {
                if (id != sampler.variable_id &&
                    existing.texture_size_name == sampler.texture_size_name)
                    return std::unexpected(diagnostic(construct,
                        sampler.name,
                        "sampler name collides after GLSL identifier sanitization"));
            }
            for (const auto &uniform : resources.gl_plain_uniforms) {
                if (fallback_sampler_name(compiler, uniform.id) == sampler.texture_size_name)
                    return std::unexpected(diagnostic(construct,
                        sampler.name,
                        "texture-size uniform name conflicts with a user uniform"));
            }
            const auto [entry, inserted] =
                state.used_samplers.try_emplace(sampler.variable_id, sampler);
            if (inserted)
                compiler.add_header_line(
                    "uniform highp vec2 " + entry->second.texture_size_name + ";");
            if (stage == Gles2Stage::Fragment && construct == "texelFetch" && !sampler.packed &&
                state.fetched_samplers.insert(sampler.variable_id).second) {
                const auto bias = "hypr_grid_bias_" + sampler_identifier(sampler.name);
                compiler.add_header_line("#ifndef " + bias + "\n#define " + bias + " 0.0\n#endif");
            }
            state.operation_samplers[result_id] = sampler;
            return {};
        };

        std::vector<std::uint32_t> pending_functions;
        std::unordered_set<std::uint32_t> visited_functions;
        if (compiler.ir.default_entry_point != 0)
            pending_functions.push_back(compiler.ir.default_entry_point);
        while (!pending_functions.empty()) {
            const auto functionId = pending_functions.back();
            pending_functions.pop_back();
            if (!visited_functions.insert(functionId).second) continue;
            const auto *function = compiler.maybe_get<spirv_cross::SPIRFunction>(functionId);
            if (!function) continue;
            for (const auto blockId : function->blocks) {
                const auto &block = compiler.get<spirv_cross::SPIRBlock>(blockId);
                for (const auto &instruction : block.ops) {
                    const auto op = static_cast<spv::Op>(instruction.op);
                    const auto *operands = compiler.stream(instruction);
                    if (!operands) continue;
                    if (op == spv::Op::OpFunctionCall && instruction.length >= 3) {
                        pending_functions.push_back(operands[2]);
                        continue;
                    }
                    // Expression types only exist after emission. Follow image loads to globals.
                    if (op == spv::Op::OpLoad && instruction.length >= 3) {
                        const auto &type = compiler.get<spirv_cross::SPIRType>(operands[0]);
                        if (type.basetype == spirv_cross::SPIRType::Image ||
                            type.basetype == spirv_cross::SPIRType::SampledImage)
                            image_sources.emplace(operands[1], operands[2]);
                        continue;
                    }
                    if (op == spv::Op::OpImage && instruction.length >= 3) {
                        const auto load = image_sources.find(operands[2]);
                        image_sources.emplace(
                            operands[1], load != image_sources.end() ? load->second : operands[2]);
                        continue;
                    }
                    // 3D images are only admissible through the volume-atlas
                    // lowering; classify every other image use here so fetch
                    // and size keep their dedicated messages below.
                    const auto imageIndex = image_operand_index(op);
                    if (imageIndex && instruction.length > *imageIndex &&
                        !is_texture_fetch_operation(op) && !is_texture_size_operation(op)) {
                        auto image_id = operands[*imageIndex];
                        if (const auto it = image_sources.find(image_id); it != image_sources.end())
                            image_id = it->second;
                        const auto &image_type = compiler.expression_type(image_id);
                        if ((image_type.basetype == spirv_cross::SPIRType::Image ||
                                image_type.basetype == spirv_cross::SPIRType::SampledImage) &&
                            image_type.image.dim == spv::Dim3D) {
                            const auto construct = image_op_construct(op);
                            const auto *variable = compiler.maybe_get_backing_variable(image_id);
                            if (!variable || variable->storage != spv::StorageClassUniformConstant)
                                return std::unexpected(diagnostic(construct,
                                    fallback_sampler_name(compiler, image_id),
                                    "non-global samplers are not supported"));
                            const std::string name =
                                fallback_sampler_name(compiler, variable->self);
                            if (!volume_input_for(name))
                                return std::unexpected(diagnostic(
                                    construct, name, "requires an admitted volume atlas input"));
                            // The vertex stage lowers texture() to an explicit LOD of zero and
                            // the atlas is single-level, so that sampling is served as-is.
                            const bool implicitLod = (op == spv::Op::OpImageSampleImplicitLod &&
                                                      instruction.length == 4);
                            const auto *lod_constant =
                                (op == spv::Op::OpImageSampleExplicitLod && instruction.length >= 6)
                                    ? compiler.maybe_get<spirv_cross::SPIRConstant>(operands[5])
                                    : nullptr;
                            const bool explicitLodZero =
                                (op == spv::Op::OpImageSampleExplicitLod &&
                                    instruction.length >= 6 &&
                                    (operands[4] & ~std::uint32_t{spv::ImageOperandsLodMask}) ==
                                        0 &&
                                    lod_constant != nullptr && lod_constant->scalar() == 0U);
                            if (!implicitLod && !explicitLodZero)
                                return std::unexpected(diagnostic(construct,
                                    name,
                                    "is not served by the 3D texture atlas lowering"));
                            state.volume_samples[operands[1]] = VolumeSamplerInfo{
                                variable->self, name, volume_input_for(name)->function_name};
                            continue;
                        }
                    }
                    if (!is_texture_fetch_operation(op) && !is_texture_size_operation(op)) continue;
                    if (instruction.length < 3)
                        return std::unexpected(
                            diagnostic(op == spv::Op::OpImageFetch ? "texelFetch" : "textureSize",
                                {},
                                "malformed image operation"));
                    const bool fetch = is_texture_fetch_operation(op);
                    const auto construct =
                        fetch ? std::string_view{"texelFetch"} : std::string_view{"textureSize"};
                    auto sampler = resolveSampler(operands[2], construct, !fetch);
                    if (!sampler) return std::unexpected(sampler.error());
                    if (op == spv::Op::OpImageSparseFetch)
                        return std::unexpected(diagnostic("sparse texelFetch",
                            sampler->name,
                            "sparse texture operations are not supported"));
                    if (fetch) {
                        if (instruction.length < 4)
                            return std::unexpected(diagnostic(
                                construct, sampler->name, "texelFetch coordinate is missing"));
                        if (instruction.length >= 5) {
                            const std::uint32_t flags = operands[4];
                            const std::uint32_t offsetFlags = spv::ImageOperandsConstOffsetMask |
                                                              spv::ImageOperandsOffsetMask |
                                                              spv::ImageOperandsConstOffsetsMask;
                            if ((flags & offsetFlags) != 0)
                                return std::unexpected(diagnostic(
                                    construct, sampler->name, "texel offsets are not supported"));
                            if ((flags & ~std::uint32_t{spv::ImageOperandsLodMask}) != 0)
                                return std::unexpected(diagnostic(construct,
                                    sampler->name,
                                    "unsupported texelFetch image operands"));
                            const std::uint32_t expectedLengthValue =
                                (flags & spv::ImageOperandsLodMask) != 0 ? 6U : 5U;
                            if (instruction.length != expectedLengthValue)
                                return std::unexpected(diagnostic(construct,
                                    sampler->name,
                                    "malformed texelFetch image operands"));
                        }
                    } else {
                        const std::uint32_t expectedLengthValue =
                            op == spv::Op::OpImageQuerySizeLod ? 4U : 3U;
                        if (instruction.length != expectedLengthValue)
                            return std::unexpected(diagnostic(
                                construct, sampler->name, "malformed textureSize image operands"));
                    }
                    if (auto remembered = rememberSampler(*sampler, operands[1], construct);
                        !remembered)
                        return remembered;
                }
            }
        }

        for (const auto &[name, rewrite] : volume_inputs) {
            for (const auto &sampler : resources.sampled_images) {
                if (fallback_sampler_name(compiler, sampler.id) != name) continue;
                const auto &image = compiler.get<spirv_cross::SPIRType>(sampler.base_type_id);
                if (image.image.dim != spv::Dim3D)
                    return std::unexpected(
                        diagnostic("volume atlas", name, "declared sampler is not a sampler3D"));
                break;
            }
        }

        // Register every DECLARED packed sampler by name, independent of whether
        // this stage actively samples it. A stage that only declares the sampler
        // (e.g. the vertex shader) must still lower its declaration; the
        // use-driven analysis below only covers active samplers.
        for (const auto &sampler : resources.sampled_images) {
            const std::string name = fallback_sampler_name(compiler, sampler.id);
            if (const auto *packed = packed_input_for(name))
                state.packed_samplers[sampler.id] = *packed;
        }

        for (const auto &sampler : resources.sampled_images) {
            if (!active.contains(sampler.id)) continue;
            const auto &image = compiler.get<spirv_cross::SPIRType>(sampler.base_type_id);
            const auto &component = compiler.get<spirv_cross::SPIRType>(image.image.type);
            if (component.basetype == spirv_cross::SPIRType::Int ||
                component.basetype == spirv_cross::SPIRType::UInt) {
                const std::string name = fallback_sampler_name(compiler, sampler.id);
                if (const auto *packed = packed_input_for(name)) {
                    state.packed_samplers[sampler.id] = *packed;
                    continue;
                }
                return std::unexpected(diagnostic(
                    "texture", name, "integer samplers require integer texture packing (Phase D)"));
            }
            if (image.image.dim == spv::Dim3D) {
                const std::string name = fallback_sampler_name(compiler, sampler.id);
                const auto admitted = volume_inputs.find(name);
                if (admitted == volume_inputs.end())
                    return std::unexpected(diagnostic(
                        "sampler3D", name, "requires the Phase D texture-atlas lowering"));
                state.volume_samplers[sampler.id] =
                    VolumeSamplerInfo{sampler.id, name, admitted->second.function_name};
                compiler.add_header_line("precision highp float;\n" + admitted->second.source);
            }
        }

        return {};
    }

    std::expected<bool, std::string> lower_gles2_feature_builtin(Gles2CompilerGLSL &compiler,
        spirv_cross::BuiltIn builtin,
        spirv_cross::StorageClass storage,
        std::string &emitted) {
        if (builtin != spv::BuiltInVertexId) return false;
        if (compiler.stage() != Gles2Stage::Vertex || storage != spv::StorageClassInput)
            return std::unexpected(
                diagnostic("gl_VertexID", {}, "is only supported as a vertex-stage input"));
        feature_state(compiler).vertex_id_used = true;
        emitted = "int(a_vertex_id)";
        return true;
    }

    std::expected<bool, std::string> lower_gles2_volume_sampler_type(Gles2CompilerGLSL &compiler,
        const spirv_cross::SPIRType &type,
        std::uint32_t variable_id,
        std::string &emitted) {
        if (type.basetype != spirv_cross::SPIRType::Image &&
            type.basetype != spirv_cross::SPIRType::SampledImage)
            return false;
        if (feature_state(compiler).packed_samplers.contains(variable_id)) {
            emitted = "sampler2D";
            return true;
        }
        if (type.image.dim != spv::Dim3D) return false;
        const auto &state = feature_state(compiler);
        if (!state.volume_samplers.contains(variable_id)) return false;
        emitted = "sampler2D";
        return true;
    }

    std::expected<bool, std::string> lower_gles2_feature_instruction(
        Gles2CompilerGLSL &compiler, const spirv_cross::Instruction &instruction) {
        const auto op = static_cast<spv::Op>(instruction.op);
        if (is_vertex_derivative(op)) {
            const auto name = derivative_name(op);
            if (compiler.stage() != Gles2Stage::Fragment)
                return std::unexpected(diagnostic(
                    name, {}, "derivative functions are only available in fragment shaders"));
            if (op == spv::Op::OpDPdxFine || op == spv::Op::OpDPdyFine ||
                op == spv::Op::OpFwidthFine || op == spv::Op::OpDPdxCoarse ||
                op == spv::Op::OpDPdyCoarse || op == spv::Op::OpFwidthCoarse)
                return std::unexpected(diagnostic(name,
                    {},
                    "fine and coarse derivative variants are not available in ESSL 1.00"));
            compiler.require_extension_internal("GL_OES_standard_derivatives");
            return false;
        }

        if (is_texture_size_operation(op)) {
            const auto *operands = compiler.stream(instruction);
            if (!operands || instruction.length < 3)
                return std::unexpected(diagnostic("textureSize", {}, "malformed image operation"));
            const auto entry = feature_state(compiler).operation_samplers.find(operands[1]);
            if (entry == feature_state(compiler).operation_samplers.end())
                return std::unexpected(diagnostic(
                    "textureSize", {}, "sampler was not registered during feature configuration"));
            const auto &sampler = entry->second;
            std::string expression;
            if (op == spv::Op::OpImageQuerySize) {
                expression = "ivec2(" + sampler.texture_size_name + ")";
            } else {
                const auto lod = operands[3];
                const auto *constant = compiler.maybe_get<spirv_cross::SPIRConstant>(lod);
                const bool lodIsZero = constant && constant->scalar_i64() == 0;
                if (lodIsZero) {
                    expression = "ivec2(" + sampler.texture_size_name + ")";
                } else {
                    const std::string lodExpression = compiler.to_expression(lod);
                    expression = "ivec2(max(floor(" + sampler.texture_size_name + " / exp2(float(" +
                                 lodExpression + "))), vec2(1.0)))";
                }
            }
            compiler.emit_op(operands[0], operands[1], expression, false);
            return true;
        }

        if (op == spv::Op::OpSMod) {
            const auto *operands = compiler.stream(instruction);
            if (!operands || instruction.length < 4) return false;
            const auto &result_type = compiler.get<spirv_cross::SPIRType>(operands[0]);
            if (result_type.basetype != spirv_cross::SPIRType::Int) return false;
            // ESSL 1.00 reserves the '%' operator for integer operands. SPIR-V
            // OpSMod takes the sign of the divisor, which is exactly GLSL
            // mod()'s semantics (x - y * floor(x / y)), so the float
            // round-trip preserves the result for every sign combination; the
            // magnitudes involved are small vertex/panel indices where float
            // representation is exact.
            const std::string lhs = compiler.to_expression(operands[2]);
            const std::string rhs = compiler.to_expression(operands[3]);
            compiler.emit_op(
                operands[0], operands[1], "int(mod(float(" + lhs + "), float(" + rhs + ")))", true);
            return true;
        }

        if (op != spv::Op::OpBitwiseAnd && op != spv::Op::OpBitwiseOr &&
            op != spv::Op::OpBitwiseXor && op != spv::Op::OpShiftRightLogical &&
            op != spv::Op::OpShiftRightArithmetic && op != spv::Op::OpShiftLeftLogical)
            return false;
        const auto *operands = compiler.stream(instruction);
        if (!operands || instruction.length < 4) return false;

        auto &state = feature_state(compiler);
        const auto isVertexId = [&](std::uint32_t id) {
            if (state.vertex_id_left_shifts.contains(id)) return true;
            const auto *variable = compiler.maybe_get_backing_variable(id);
            return variable && compiler.has_decoration(variable->self, spv::DecorationBuiltIn) &&
                   compiler.get_decoration(variable->self, spv::DecorationBuiltIn) ==
                       spv::BuiltInVertexId;
        };
        const auto isPlainVertexId = [&](std::uint32_t id) {
            if (state.vertex_id_left_shifts.contains(id)) return false;
            const auto *variable = compiler.maybe_get_backing_variable(id);
            return variable && compiler.has_decoration(variable->self, spv::DecorationBuiltIn) &&
                   compiler.get_decoration(variable->self, spv::DecorationBuiltIn) ==
                       spv::BuiltInVertexId;
        };
        const auto constantInteger = [&](std::uint32_t id) -> std::optional<std::int64_t> {
            const auto *constant = compiler.maybe_get<spirv_cross::SPIRConstant>(id);
            if (!constant) return std::nullopt;
            return constant->scalar_i64();
        };
        const auto maskExponent = [](std::uint64_t mask) -> std::optional<std::uint64_t> {
            const std::uint64_t next = mask + 1U;
            if (next == 0 || (next & (next - 1U)) != 0) return std::nullopt;
            std::uint64_t exponent = 0;
            for (std::uint64_t value = next; value > 1U; value >>= 1U) ++exponent;
            return exponent;
        };

        const std::uint32_t lhs = operands[2];
        const std::uint32_t rhs = operands[3];
        const bool lhsVertexId = isVertexId(lhs);
        const bool rhsVertexId = isVertexId(rhs);
        if (!lhsVertexId && !rhsVertexId) return false;
        const std::uint32_t vertexId = lhsVertexId ? lhs : rhs;
        const std::uint32_t constantId = lhsVertexId ? rhs : lhs;
        const bool plainVertexId = isPlainVertexId(vertexId);
        const std::string vertexExpression = "a_vertex_id";
        const auto resultType = operands[0];
        const auto resultId = operands[1];
        const auto &result_type_info = compiler.get<spirv_cross::SPIRType>(resultType);
        if (result_type_info.vecsize != 1 || result_type_info.columns != 1) return false;

        if (op == spv::Op::OpBitwiseAnd) {
            const auto constant = constantInteger(constantId);
            if (!constant || *constant < 0) return false;
            const auto mask = static_cast<std::uint64_t>(*constant);
            std::string expression;
            if (plainVertexId && mask == 1U) {
                expression = "int(mod(" + vertexExpression + ", 2.0))";
            } else if (plainVertexId && mask == 2U) {
                expression = "int(2.0 * mod(floor(" + vertexExpression + " / 2.0), 2.0))";
            } else if (!plainVertexId && mask == 2U &&
                       state.vertex_id_left_shifts.at(vertexId) == 1U) {
                expression = "int(2.0 * mod(" + vertexExpression + ", 2.0))";
            } else if (plainVertexId) {
                const auto exponent = maskExponent(mask);
                if (!exponent) return false;
                if (*exponent == 1U)
                    expression = "int(mod(" + vertexExpression + ", 2.0))";
                else
                    expression = "int(mod(" + vertexExpression + ", exp2(float(" +
                                 std::to_string(*exponent) + "))))";
            } else {
                return false;
            }
            compiler.emit_op(resultType, resultId, expression, false);
            return true;
        }

        if (op == spv::Op::OpShiftRightLogical || op == spv::Op::OpShiftRightArithmetic ||
            op == spv::Op::OpShiftLeftLogical) {
            if (!lhsVertexId || !plainVertexId) return false;
            const auto shift = constantInteger(rhs);
            if (!shift || *shift < 0 || *shift >= 32) return false;
            const auto shiftValue = static_cast<std::uint32_t>(*shift);
            const std::string exponent = "exp2(float(" + std::to_string(shiftValue) + "))";
            std::string expression;
            if (op == spv::Op::OpShiftRightLogical || op == spv::Op::OpShiftRightArithmetic)
                expression = "int(floor(" + vertexExpression + " / " + exponent + "))";
            else {
                expression = "int(" + vertexExpression + " * " + exponent + ")";
                state.vertex_id_left_shifts[resultId] = shiftValue;
            }
            compiler.emit_op(resultType, resultId, expression, false);
            return true;
        }

        return false;
    }

    std::expected<bool, std::string> lower_gles2_feature_texture(
        Gles2CompilerGLSL &compiler, const spirv_cross::Instruction &instruction, bool sparse) {
        const auto op = static_cast<spv::Op>(instruction.op);
        // Packed-sampler guard: every image-sampling opcode except OpImageFetch
        // declines on a packed backing variable.
        if (is_image_sampling_operation(op)) {
            const auto *operands = compiler.stream(instruction);
            if (operands) {
                const auto *var = compiler.maybe_get_backing_variable(operands[2]);
                if (var && feature_state(compiler).packed_samplers.contains(var->self))
                    return std::unexpected(
                        diagnostic("texture", {}, "packed fields are served by texelFetch only"));
            }
        }
        if ((op == spv::Op::OpImageSampleImplicitLod || op == spv::Op::OpImageSampleExplicitLod) &&
            !sparse) {
            const auto *operands = compiler.stream(instruction);
            const std::uint32_t expectedLength = op == spv::Op::OpImageSampleImplicitLod ? 4U : 6U;
            if (!operands || instruction.length < expectedLength)
                return std::unexpected(diagnostic("texture", {}, "malformed image operation"));
            const auto &state = feature_state(compiler);
            if (const auto *var = compiler.maybe_get_backing_variable(operands[2]);
                var && state.packed_samplers.contains(var->self))
                return std::unexpected(
                    diagnostic("texture", {}, "packed fields are served by texelFetch only"));
            if (op == spv::OpImageSampleImplicitLod && instruction.length == 4) {
                const auto *var = compiler.maybe_get_backing_variable(operands[2]);
                if (var && state.fetched_samplers.contains(var->self)) {
                    const auto &input = state.used_samplers.at(var->self);
                    const auto expression = "texture2D(" + compiler.to_expression(operands[2]) +
                                            ", " + compiler.to_expression(operands[3]) +
                                            ", -hypr_grid_bias_" + sampler_identifier(input.name) +
                                            ")";
                    compiler.emit_op(operands[0], operands[1], expression, false);
                    return true;
                }
            }
            const auto sample = state.volume_samples.find(operands[1]);
            if (sample == state.volume_samples.end()) return false;
            const auto &sampler = sample->second;
            const auto &coord_type = compiler.expression_type(operands[3]);
            if (coord_type.basetype != spirv_cross::SPIRType::Float || coord_type.vecsize != 3)
                return std::unexpected(
                    diagnostic("texture", sampler.name, "3D texture coordinates must be vec3"));
            const auto &result_type = compiler.get<spirv_cross::SPIRType>(operands[0]);
            if (result_type.vecsize != 4)
                return std::unexpected(
                    diagnostic("texture", sampler.name, "volume sampling expects a vec4 result"));
            const std::string expression = "vec4(" + sampler.function_name + "(" +
                                           compiler.to_expression(operands[2]) + ", " +
                                           compiler.to_expression(operands[3]) + "))";
            compiler.emit_op(operands[0], operands[1], expression, false);
            return true;
        }
        if (!is_texture_fetch_operation(op)) return false;
        const auto *operands = compiler.stream(instruction);
        if (!operands || instruction.length < 4)
            return std::unexpected(diagnostic("texelFetch", {}, "malformed image operation"));
        const auto &state = feature_state(compiler);
        const auto entry = state.operation_samplers.find(operands[1]);
        if (entry == state.operation_samplers.end())
            return std::unexpected(diagnostic(
                "texelFetch", {}, "sampler was not registered during feature configuration"));
        const auto &sampler = entry->second;
        if (sparse || op == spv::Op::OpImageSparseFetch)
            return std::unexpected(diagnostic(
                "sparse texelFetch", sampler.name, "sparse texture operations are not supported"));

        if (sampler.packed) {
            std::optional<std::uint32_t> packed_lod_id;
            if (instruction.length >= 5) {
                const std::uint32_t flags = operands[4];
                const std::uint32_t offsetFlagsValue = spv::ImageOperandsConstOffsetMask |
                                                       spv::ImageOperandsOffsetMask |
                                                       spv::ImageOperandsConstOffsetsMask;
                if ((flags & offsetFlagsValue) != 0)
                    return std::unexpected(
                        diagnostic("texelFetch", sampler.name, "texel offsets are not supported"));
                if ((flags & ~std::uint32_t{spv::ImageOperandsLodMask}) != 0)
                    return std::unexpected(
                        diagnostic("texelFetch", sampler.name, "unsupported image operands"));
                if ((flags & spv::ImageOperandsLodMask) != 0) {
                    if (instruction.length != 6)
                        return std::unexpected(
                            diagnostic("texelFetch", sampler.name, "malformed LOD image operand"));
                    packed_lod_id = operands[5];
                } else if (instruction.length != 5) {
                    return std::unexpected(
                        diagnostic("texelFetch", sampler.name, "malformed image operands"));
                }
            }
            if (packed_lod_id) {
                const auto *lod_constant =
                    compiler.maybe_get<spirv_cross::SPIRConstant>(*packed_lod_id);
                if (!(lod_constant && lod_constant->scalar_i64() == 0))
                    return std::unexpected(
                        diagnostic("texelFetch", sampler.name, "packed fields support LOD 0 only"));
            }
            const std::string tex = compiler.to_expression(operands[2]);
            const std::string size = sampler.texture_size_name;
            const std::string coord = compiler.to_expression(operands[3]);
            const auto texel = [&](std::uint32_t k) {
                const std::string u = "(" + std::to_string(k) + ".0 * " + size +
                                      ".x + clamp(vec2(" + coord + ").x, 0.0, " + size +
                                      ".x - 1.0) + 0.5) / (" + size + ".x * " +
                                      std::to_string(sampler.lanes) + ".0)";
                const std::string v = "(clamp(vec2(" + coord + ").y, 0.0, " + size +
                                      ".y - 1.0) + 0.5) / " + size + ".y";
                return "texture2D(" + tex + ", vec2(" + u + ", " + v + "))";
            };
            const auto byte = [&](const std::string &texel_expr, std::string_view ch) {
                return "floor(" + texel_expr + "." + std::string{ch} + " * 255.0 + 0.5)";
            };
            const auto lanePair = [&](std::uint32_t k) {
                const std::string t = texel(k);
                const std::string lo = byte(t, "r") + " + " + byte(t, "g") + " * 256.0";
                const std::string hi = byte(t, "b") + " + " + byte(t, "a") + " * 256.0";
                return "vec2(" + lo + ", " + hi + ")";
            };
            const auto &result_type = compiler.get<spirv_cross::SPIRType>(operands[0]);
            const std::uint32_t resultLanes = result_type.vecsize;
            std::vector<std::string> columns;
            for (std::uint32_t k = 0; k < resultLanes; ++k) {
                columns.push_back(lanePair(k));
            }
            std::string expression;
            if (resultLanes <= 1) {
                expression = columns.front();
            } else {
                expression = "mat" + std::to_string(resultLanes) + "(";
                const std::string column = "vec" + std::to_string(resultLanes);
                for (std::uint32_t lane = 0; lane < resultLanes; ++lane) {
                    if (lane != 0) expression += ", ";
                    expression += column + "(" + columns[lane];
                    for (std::uint32_t c = 2; c < resultLanes; ++c) expression += ", 0.0";
                    expression += ")";
                }
                expression += ")";
            }
            compiler.emit_op(operands[0], operands[1], expression, false);
            return true;
        }

        std::optional<std::uint32_t> lod_id;
        if (instruction.length >= 5) {
            const std::uint32_t flags = operands[4];
            const std::uint32_t offsetFlagsValue = spv::ImageOperandsConstOffsetMask |
                                                   spv::ImageOperandsOffsetMask |
                                                   spv::ImageOperandsConstOffsetsMask;
            if ((flags & offsetFlagsValue) != 0)
                return std::unexpected(
                    diagnostic("texelFetch", sampler.name, "texel offsets are not supported"));
            if ((flags & ~std::uint32_t{spv::ImageOperandsLodMask}) != 0)
                return std::unexpected(
                    diagnostic("texelFetch", sampler.name, "unsupported image operands"));
            if ((flags & spv::ImageOperandsLodMask) != 0) {
                if (instruction.length != 6)
                    return std::unexpected(
                        diagnostic("texelFetch", sampler.name, "malformed LOD image operand"));
                lod_id = operands[5];
            } else if (instruction.length != 5) {
                return std::unexpected(
                    diagnostic("texelFetch", sampler.name, "malformed image operands"));
            }
        }

        const auto *lod_constant =
            lod_id ? compiler.maybe_get<spirv_cross::SPIRConstant>(*lod_id) : nullptr;
        const bool lodIsZero = !lod_id || (lod_constant && lod_constant->scalar_i64() == 0);
        const std::string samplerExpression = compiler.to_expression(operands[2]);
        const std::string coordinate = "(vec2(" + compiler.to_expression(operands[3]) + ") + 0.5)";
        std::string expression;
        if (lodIsZero) {
            expression = "texture2D(" + samplerExpression + ", " + coordinate + " / " +
                         sampler.texture_size_name;
            if (state.fetched_samplers.contains(sampler.variable_id))
                expression += ", hypr_grid_bias_" + sampler_identifier(sampler.name);
            expression += ")";
        } else {
            const std::string lodExpression = compiler.to_expression(*lod_id);
            const std::string lodFloat = "float(" + lodExpression + ")";
            const std::string levelSize =
                "max(floor(" + sampler.texture_size_name + " / exp2(" + lodFloat + ")), vec2(1.0))";
            const std::string function =
                compiler.stage() == Gles2Stage::Vertex ? "texture2DLod" : "texture2DLodEXT";
            if (compiler.stage() == Gles2Stage::Fragment)
                compiler.require_extension_internal("GL_EXT_shader_texture_lod");
            expression = function + "(" + samplerExpression + ", " + coordinate + " / " +
                         levelSize + ", " + lodFloat + ")";
        }
        compiler.emit_op(operands[0], operands[1], expression, false);
        return true;
    }

    std::expected<void, std::string> collect_gles2_feature_resources(
        Gles2CompilerGLSL &compiler, Gles2Reflection &reflection) {
        auto &state = feature_state(compiler);
        for (const auto &[id, sampler] : state.used_samplers) {
            (void)id;
            reflection.uniforms.push_back({sampler.texture_size_name,
                Gles2ScalarType::Float,
                2,
                1,
                Gles2UniformRole::TextureSize,
                sampler.name});
        }
        if (state.vertex_id_used) {
            std::uint32_t location = 0;
            for (;;) {
                bool occupied = false;
                for (const auto &attribute : reflection.attributes) {
                    if (attribute.location == location) {
                        occupied = true;
                        break;
                    }
                }
                if (!occupied) break;
                ++location;
            }
            reflection.attributes.push_back(
                {"a_vertex_id", location, Gles2ScalarType::Float, 1, 1, 1});
        }
        state = FeatureState{};
        auto &store = feature_state_store();
        if (store.owner == &compiler) store.owner = nullptr;
        return {};
    }
}  // namespace hyprimate::shader