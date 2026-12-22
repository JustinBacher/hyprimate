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
                const std::uint32_t arraySize = reflected_array_size(compiler, declared_type);
                const std::uint32_t slots = type.columns * arraySize;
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
                    arraySize});
            }
        }

        void reflect_uniforms(const spirv_cross::CompilerGLSL &compiler,
            const spirv_cross::ShaderResources &resources,
            Gles2Reflection &reflection) {
            for (const auto &resource : resources.gl_plain_uniforms) {
                const auto &type = compiler.get_type(resource.base_type_id);
                const auto &declared_type = compiler.get_type(resource.type_id);
                const std::uint32_t arraySize = reflected_array_size(compiler, declared_type);
                reflection.uniforms.push_back({resource_name(compiler, resource),
                    scalar_type(type.basetype),
                    static_cast<std::uint32_t>(type.vecsize),
                    arraySize,
                    Gles2UniformRole::Plain,
                    {},
                    static_cast<std::uint32_t>(type.columns)});
            }
        }

        void reflect_samplers(const spirv_cross::CompilerGLSL &compiler,
            const spirv_cross::ShaderResources &resources,
            Gles2Reflection &reflection) {
            reflection.samplers.reserve(resources.sampled_images.size());
            for (const auto &resource : resources.sampled_images) {
                const std::uint32_t descriptorSet =
                    compiler.has_decoration(resource.id, spv::DecorationDescriptorSet)
                        ? compiler.get_decoration(resource.id, spv::DecorationDescriptorSet)
                        : 0;
                const std::uint32_t binding =
                    compiler.has_decoration(resource.id, spv::DecorationBinding)
                        ? compiler.get_decoration(resource.id, spv::DecorationBinding)
                        : 0;
                reflection.samplers.push_back(
                    {resource_name(compiler, resource), descriptorSet, binding});
            }
        }

        [[nodiscard]] std::size_t skip_blank(std::string_view text, std::size_t pos) {
            while (
                pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\n'))
                ++pos;
            return pos;
        }

        [[nodiscard]] std::vector<std::string> split_top_level_commas(std::string_view text) {
            std::vector<std::string> parts;
            std::size_t depth = 0;
            std::size_t start = 0;
            for (std::size_t index = 0; index < text.size(); ++index) {
                const char character = text[index];
                if (character == '(' || character == '[')
                    ++depth;
                else if (character == ')' || character == ']')
                    --depth;
                else if (character == ',' && depth == 0) {
                    parts.emplace_back(text.substr(start, index - start));
                    start = index + 1;
                }
            }
            parts.emplace_back(text.substr(start));
            for (std::string &part : parts) {
                const std::size_t begin = part.find_first_not_of(" \t\n");
                const std::size_t end = part.find_last_not_of(" \t\n");
                part = begin == std::string::npos ? "" : part.substr(begin, end - begin + 1);
            }
            return parts;
        }

        // ESSL 1.00 has no const arrays and no array constructors: a global
        // constant array becomes a plain global array whose elements are
        // assigned individually at the start of main.
        void normalize_gles2_array_constants(std::string &source) {
            struct Rewrite {
                std::size_t start;
                std::size_t end;
                std::string replacement;
                std::string name;
                std::vector<std::string> elements;
            };
            std::vector<Rewrite> rewrites;
            std::size_t scan = 0;
            while ((scan = source.find("const ", scan)) != std::string::npos) {
                const std::size_t pos = scan;
                const std::size_t typeStart = skip_blank(source, pos + 6);
                std::size_t type_end = typeStart;
                while (
                    type_end < source.size() && source[type_end] != ' ' && source[type_end] != '\t')
                    ++type_end;
                const std::size_t nameStart = skip_blank(source, type_end);
                std::size_t name_end = nameStart;
                while (name_end < source.size() && source[name_end] != '[') ++name_end;
                const std::size_t sizeStart = name_end + 1;
                std::size_t size_end = sizeStart;
                while (
                    size_end < source.size() && source[size_end] >= '0' && source[size_end] <= '9')
                    ++size_end;
                if (size_end == sizeStart) {
                    scan = pos + 6;
                    continue;
                }
                if (size_end >= source.size() || source[size_end] != ']') {
                    scan = pos + 6;
                    continue;
                }
                const std::size_t sizeDigitsEnd = size_end;
                ++size_end;
                if (source.compare(size_end, 3, " = ") != 0) {
                    scan = pos + 6;
                    continue;
                }
                const std::size_t initStart = size_end + 3;
                std::size_t end = initStart;
                std::size_t depth = 0;
                while (end < source.size()) {
                    const char character = source[end];
                    if (character == '(' || character == '[')
                        ++depth;
                    else if (character == ')' || character == ']')
                        --depth;
                    else if (character == ';' && depth == 0)
                        break;
                    ++end;
                }
                if (end >= source.size()) {
                    scan = pos + 6;
                    continue;
                }
                ++end;
                const std::string init = source.substr(initStart, end - 1 - initStart);
                const std::size_t parenOpen = init.find('(');
                if (parenOpen == std::string::npos) {
                    scan = pos + 6;
                    continue;
                }
                std::size_t paren_depth = 0;
                std::size_t paren_close = std::string::npos;
                for (std::size_t index = parenOpen; index < init.size(); ++index) {
                    if (init[index] == '(')
                        ++paren_depth;
                    else if (init[index] == ')') {
                        --paren_depth;
                        if (paren_depth == 0) {
                            paren_close = index;
                            break;
                        }
                    }
                }
                if (paren_close == std::string::npos) {
                    scan = pos + 6;
                    continue;
                }
                const auto elements = split_top_level_commas(
                    std::string_view{init}.substr(parenOpen + 1, paren_close - parenOpen - 1));
                const std::uint32_t size = static_cast<std::uint32_t>(
                    std::stoul(source.substr(sizeStart, sizeDigitsEnd - sizeStart)));
                if (elements.size() != size) {
                    scan = pos + 6;
                    continue;
                }
                rewrites.push_back({pos,
                    end,
                    source.substr(typeStart, type_end - typeStart) + " " +
                        source.substr(nameStart, name_end - nameStart) + "[" +
                        std::to_string(size) + "];",
                    source.substr(nameStart, name_end - nameStart),
                    elements});
                scan = end;
            }
            if (rewrites.empty()) return;
            for (auto it = rewrites.rbegin(); it != rewrites.rend(); ++it)
                source.replace(it->start, it->end - it->start, it->replacement);
            const std::size_t mainPosition = source.find("void main()");
            if (mainPosition == std::string::npos) return;
            const std::size_t brace = source.find('{', mainPosition);
            if (brace == std::string::npos) return;
            std::string prologue;
            for (const auto &rewrite : rewrites)
                for (std::size_t index = 0; index < rewrite.elements.size(); ++index)
                    prologue += "    " + rewrite.name + "[" + std::to_string(index) +
                                "] = " + rewrite.elements[index] + ";\n";
            source.insert(brace + 1, "\n" + prologue);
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

        const auto uintLowering = lower_gles2_uint_instruction(*this, instr);
        if (!uintLowering) {
            record_diagnostic(uintLowering.error());
            return;
        }
        if (*uintLowering) return;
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

    std::string Gles2CompilerGLSL::to_interpolation_qualifiers(const spirv_cross::Bitset &flags) {
        (void)flags;
        // ESSL 1.00 has no flat/noperspective/smooth/centroid qualifiers: they
        // are reserved words there, so every interpolated interface variable
        // lowers to the plain per-vertex varying spelling. Stripping `flat`
        // assumes the vertex shader emits a uniform value across all vertices
        // of each triangle (e.g. per-panel IDs in effects/depth); shaders with
        // non-uniform provoking-vertex `flat` values are flagged as
        // `flat_varying` by `hyprimate-validate --capabilities`.
        return {};
    }

    std::string Gles2CompilerGLSL::variable_decl(
        const spirv_cross::SPIRType &type, const std::string &name, std::uint32_t id) {
        // ESSL 1.00 varyings must be float-typed. A vertex-shader int output
        // varying is therefore declared float; the store site casts to float
        // (cast_to_variable_store) and every load reconstructs the int
        // (cast_from_variable_load, plus spirv-cross's legacy int-input
        // lowering on the fragment side).
        if (type.basetype == spirv_cross::SPIRType::Int && m_stage_value2 == Gles2Stage::Vertex &&
            id != 0) {
            if (const auto *var = maybe_get<spirv_cross::SPIRVariable>(id);
                var && var->storage == spirv_cross::StorageClassOutput) {
                spirv_cross::SPIRType float_type = type;
                float_type.basetype = spirv_cross::SPIRType::Float;
                return spirv_cross::CompilerGLSL::variable_decl(float_type, name, id);
            }
        }
        return spirv_cross::CompilerGLSL::variable_decl(type, name, id);
    }

    void Gles2CompilerGLSL::cast_to_variable_store(
        std::uint32_t target_id, std::string &expr, const spirv_cross::SPIRType &expr_type) {
        spirv_cross::CompilerGLSL::cast_to_variable_store(target_id, expr, expr_type);
        // ESSL 1.00 has no implicit int->float assignment: a vertex output
        // varying that is declared float but carries an int value needs an
        // explicit cast at the store site.
        if (expr_type.basetype != spirv_cross::SPIRType::Int ||
            m_stage_value2 != Gles2Stage::Vertex)
            return;
        const auto *var = maybe_get_backing_variable(target_id);
        if (!var || var->storage != spirv_cross::StorageClassOutput) return;
        expr = "float(" + expr + ")";
    }

    void Gles2CompilerGLSL::cast_from_variable_load(
        std::uint32_t source_id, std::string &expr, const spirv_cross::SPIRType &expr_type) {
        spirv_cross::CompilerGLSL::cast_from_variable_load(source_id, expr, expr_type);
        // Mirror of cast_to_variable_store: a load from a vertex output
        // varying that is declared float but carries an int value must
        // reconstruct the int explicitly. The fragment side is already handled
        // by spirv-cross's legacy int-input lowering.
        if (expr_type.basetype != spirv_cross::SPIRType::Int ||
            m_stage_value2 != Gles2Stage::Vertex)
            return;
        const auto *var = maybe_get_backing_variable(source_id);
        if (!var || var->storage != spirv_cross::StorageClassOutput) return;
        expr = "int(" + expr + ")";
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
            const auto expectedModel = stage == Gles2Stage::Vertex ? spv::ExecutionModelVertex
                                                                   : spv::ExecutionModelFragment;
            if (compiler.get_execution_model() != expectedModel)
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
            // The window prelude declares optional inputs even for passes that never sample them.
            reflect_samplers(compiler,
                compiler.get_shader_resources(compiler.get_active_interface_variables()),
                result.reflection);
            result.source = compiler.compile();
            normalize_gles2_array_constants(result.source);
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
