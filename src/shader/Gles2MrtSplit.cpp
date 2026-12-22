#define SPV_ENABLE_UTILITY_CODE

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <spirv.hpp>
#include <spirv_glsl.hpp>

#include "Gles2MrtSplit.hpp"

namespace hyprimate::shader {
    namespace {
        struct Instruction {
            std::uint32_t opcode = 0;
            std::uint32_t word_count = 0;
            std::uint32_t result_id = 0;  // zero when the instruction defines no id
            std::uint32_t function_id = 0;  // enclosing function id, zero at top level
            bool has_result = false;
            std::span<const std::uint32_t> words;
        };

        struct Module {
            std::vector<Instruction> instructions;
            std::unordered_map<std::uint32_t, std::size_t> definitions;
        };

        [[nodiscard]] std::size_t result_word(const Instruction &instruction) {
            bool has_result = false;
            bool has_result_type = false;
            spv::HasResultAndType(
                static_cast<spv::Op>(instruction.opcode), &has_result, &has_result_type);
            return 1 + (has_result_type ? 1U : 0U);
        }

        [[nodiscard]] std::expected<Module, std::string> parse_module(
            std::span<const std::uint32_t> spirv) {
            if (spirv.size() < 5) return std::unexpected("SPIR-V module is too short");
            if (spirv[0] != spv::MagicNumber)
                return std::unexpected("SPIR-V module does not start with the magic number");
            Module module;
            std::uint32_t function_id = 0;
            std::size_t offset = 5;
            while (offset < spirv.size()) {
                const std::uint32_t word = spirv[offset];
                const std::uint32_t wordCount = word >> 16;
                const std::uint32_t opcode = word & 0xffff;
                if (wordCount == 0 || offset + wordCount > spirv.size())
                    return std::unexpected("SPIR-V instruction stream is truncated");
                Instruction instruction;
                instruction.opcode = opcode;
                instruction.word_count = wordCount;
                instruction.function_id = function_id;
                instruction.words = spirv.subspan(offset, wordCount);
                bool has_result = false;
                bool has_result_type = false;
                spv::HasResultAndType(static_cast<spv::Op>(opcode), &has_result, &has_result_type);
                const std::size_t resultOffset = 1 + (has_result_type ? 1U : 0U);
                instruction.has_result = has_result;
                if (has_result && wordCount > resultOffset)
                    instruction.result_id = spirv[offset + resultOffset];
                if (opcode == spv::OpFunction) function_id = instruction.result_id;
                if (opcode == spv::OpFunctionEnd) function_id = 0;
                if (instruction.result_id != 0 &&
                    !module.definitions.emplace(instruction.result_id, module.instructions.size())
                        .second)
                    return std::unexpected(
                        "SPIR-V module redefines id " + std::to_string(instruction.result_id));
                module.instructions.push_back(instruction);
                offset += wordCount;
            }
            return module;
        }

        struct OutputInfo {
            std::uint32_t variable = 0;
            std::uint32_t location = 0;
            std::string name;
        };

        struct PointerTarget {
            std::uint32_t variable = 0;
            std::uint32_t storage_class = 0;
        };

        // Walks access chains down to the defining OpVariable so callers can
        // classify stores, loads and copies by the variable they address.
        [[nodiscard]] std::optional<PointerTarget> pointer_target(
            const Module &module, std::uint32_t id) {
            for (int hop = 0; hop < 64; ++hop) {
                const auto definition = module.definitions.find(id);
                if (definition == module.definitions.end()) return std::nullopt;
                const Instruction &instruction = module.instructions[definition->second];
                switch (instruction.opcode) {
                    case spv::OpVariable:
                        if (instruction.word_count < 4) return std::nullopt;
                        return PointerTarget{instruction.result_id, instruction.words[3]};
                    case spv::OpAccessChain:
                    case spv::OpPtrAccessChain:
                        if (instruction.word_count < 4) return std::nullopt;
                        id = instruction.words[3];
                        break;
                    default:
                        return std::nullopt;
                }
            }
            return std::nullopt;
        }

        [[nodiscard]] bool is_atomic_opcode(std::uint32_t opcode) {
            switch (opcode) {
                case spv::OpAtomicLoad:
                case spv::OpAtomicStore:
                case spv::OpAtomicExchange:
                case spv::OpAtomicCompareExchange:
                case spv::OpAtomicCompareExchangeWeak:
                case spv::OpAtomicIIncrement:
                case spv::OpAtomicIDecrement:
                case spv::OpAtomicIAdd:
                case spv::OpAtomicISub:
                case spv::OpAtomicSMin:
                case spv::OpAtomicUMin:
                case spv::OpAtomicSMax:
                case spv::OpAtomicUMax:
                case spv::OpAtomicAnd:
                case spv::OpAtomicOr:
                case spv::OpAtomicXor:
                case spv::OpAtomicFAddEXT:
                case spv::OpAtomicFlagClear:
                    return true;
                default:
                    return false;
            }
        }

        [[nodiscard]] bool is_debug_opcode(std::uint32_t opcode) {
            switch (opcode) {
                case spv::OpName:
                case spv::OpMemberName:
                case spv::OpDecorate:
                case spv::OpMemberDecorate:
                case spv::OpString:
                    return true;
                default:
                    return false;
            }
        }

        // Collects built-in decorations, output locations, output names and
        // the single fragment entry point.
        struct Reflection {
            std::unordered_map<std::uint32_t, std::uint32_t> built_ins;  // id -> BuiltIn value
            std::unordered_map<std::uint32_t, std::uint32_t> locations;  // id -> Location value
            std::unordered_map<std::uint32_t, std::string> names;  // id -> name
            std::unordered_set<std::uint32_t> buffer_blocks;  // ids decorated BufferBlock
            std::uint32_t entry_point = 0;
        };

        [[nodiscard]] std::expected<Reflection, std::string> reflect_module(const Module &module) {
            Reflection reflection;
            for (const Instruction &instruction : module.instructions) {
                switch (instruction.opcode) {
                    case spv::OpEntryPoint:
                        if (reflection.entry_point != 0)
                            return std::unexpected("SPIR-V module declares multiple entry points");
                        if (instruction.word_count < 4)
                            return std::unexpected("SPIR-V entry point is truncated");
                        if (instruction.words[1] != spv::ExecutionModelFragment)
                            return std::unexpected("SPIR-V execution model is not Fragment");
                        reflection.entry_point = instruction.words[2];
                        break;
                    case spv::OpDecorate:
                        if (instruction.word_count < 3) break;
                        if (instruction.words[2] == spv::DecorationBuiltIn &&
                            instruction.word_count >= 4)
                            reflection.built_ins[instruction.words[1]] = instruction.words[3];
                        else if (instruction.words[2] == spv::DecorationLocation &&
                                 instruction.word_count >= 4)
                            reflection.locations[instruction.words[1]] = instruction.words[3];
                        else if (instruction.words[2] == spv::DecorationBufferBlock)
                            reflection.buffer_blocks.insert(instruction.words[1]);
                        break;
                    case spv::OpName: {
                        if (instruction.word_count < 3) break;
                        std::string name;
                        for (std::uint32_t word = 2; word < instruction.word_count; ++word) {
                            const std::uint32_t chunk = instruction.words[word];
                            for (unsigned byte = 0; byte < 4; ++byte) {
                                const char value = static_cast<char>((chunk >> (byte * 8)) & 0xff);
                                if (value == '\0') break;
                                name.push_back(value);
                            }
                        }
                        reflection.names[instruction.words[1]] = std::move(name);
                        break;
                    }
                    default:
                        break;
                }
            }
            if (reflection.entry_point == 0)
                return std::unexpected("SPIR-V module declares no entry point");
            return reflection;
        }

        // Collects the non-built-in fragment outputs in declaration order.
        [[nodiscard]] std::expected<std::vector<OutputInfo>, std::string> collect_outputs(
            const Module &module, const Reflection &reflection) {
            std::vector<OutputInfo> outputs;
            std::unordered_set<std::uint32_t> used_locations;
            std::uint32_t next_location = 0;
            for (const Instruction &instruction : module.instructions) {
                if (instruction.opcode != spv::OpVariable || instruction.word_count < 4) continue;
                if (instruction.words[3] != spv::StorageClassOutput) continue;
                if (reflection.built_ins.count(instruction.result_id)) continue;
                OutputInfo output;
                output.variable = instruction.result_id;
                const auto location = reflection.locations.find(instruction.result_id);
                if (location != reflection.locations.end()) {
                    output.location = location->second;
                    if (!used_locations.insert(output.location).second)
                        return std::unexpected(
                            "fragment outputs share location " + std::to_string(output.location));
                } else {
                    while (!used_locations.insert(next_location).second) ++next_location;
                    output.location = next_location;
                }
                const auto name = reflection.names.find(instruction.result_id);
                output.name = name != reflection.names.end() ? name->second : std::string{};
                outputs.push_back(output);
            }
            return outputs;
        }

        // Declines every construct whose per-pass replication would not be
        // semantics-preserving (and which ESSL 1.00 cannot express anyway).
        [[nodiscard]] std::optional<std::string> find_unsplittable_construct(
            const Module &module, const Reflection &reflection) {
            for (const Instruction &instruction : module.instructions) {
                switch (instruction.opcode) {
                    case spv::OpKill:
                        return "fragment shader discards fragments (OpKill); an MRT split "
                               "cannot preserve discard across per-output passes";
                    case spv::OpImageWrite:
                        return "fragment shader writes to an image; an MRT split cannot "
                               "preserve image side effects";
                    default:
                        break;
                }
                if (is_atomic_opcode(instruction.opcode))
                    return "fragment shader performs atomic operations; an MRT split cannot "
                           "preserve atomic side effects";
                if (instruction.opcode == spv::OpStore || instruction.opcode == spv::OpCopyMemory ||
                    instruction.opcode == spv::OpCopyMemorySized) {
                    if (instruction.word_count < 2) continue;
                    const auto target = pointer_target(module, instruction.words[1]);
                    if (!target) continue;
                    // BufferBlock decorates the block's structure type (and the
                    // variable's type is what glslang's OpenGL client emits
                    // alongside a Uniform storage class), so check both the
                    // storage class and the decorated type.
                    bool buffer_write =
                        target->storage_class == spv::StorageClassStorageBuffer ||
                        target->storage_class == spv::StorageClassPhysicalStorageBuffer ||
                        target->storage_class == spv::StorageClassAtomicCounter;
                    if (!buffer_write) {
                        // glslang's OpenGL client emits an SSBO as a Uniform
                        // pointer to a BufferBlock-decorated struct; resolve
                        // the variable -> pointer type -> pointee struct.
                        const auto definition = module.definitions.find(target->variable);
                        if (definition != module.definitions.end()) {
                            const Instruction &variable = module.instructions[definition->second];
                            if (variable.word_count >= 2) {
                                const auto pointerDef = module.definitions.find(variable.words[1]);
                                if (pointerDef != module.definitions.end()) {
                                    const Instruction &pointer =
                                        module.instructions[pointerDef->second];
                                    // OpTypePointer: word1 = result id, word2
                                    // = storage class, word3 = pointee type.
                                    buffer_write =
                                        pointer.opcode == spv::OpTypePointer &&
                                        pointer.word_count >= 4 &&
                                        reflection.buffer_blocks.count(pointer.words[3]) != 0;
                                }
                            }
                        }
                    }
                    if (buffer_write)
                        return "fragment shader writes to a buffer; an MRT split cannot "
                               "preserve buffer side effects";
                    if (target->storage_class == spv::StorageClassOutput) {
                        const auto builtIn = reflection.built_ins.find(target->variable);
                        if (builtIn == reflection.built_ins.end()) continue;
                        if (builtIn->second == spv::BuiltInFragDepth)
                            return "fragment shader writes gl_FragDepth; an MRT split cannot "
                                   "preserve depth writes";
                        return "fragment shader writes a built-in fragment output; an MRT "
                               "split cannot preserve built-in output writes";
                    }
                    continue;
                }
                if (instruction.opcode == spv::OpLoad && instruction.word_count >= 2) {
                    const auto target = pointer_target(module, instruction.words[1]);
                    if (target && target->storage_class == spv::StorageClassOutput)
                        return "fragment shader reads a fragment output; an MRT split cannot "
                               "preserve output reads";
                }
            }
            return std::nullopt;
        }

        struct RebuildState {
            const Module *module = nullptr;
            std::uint32_t target_output = 0;
            std::unordered_set<std::uint32_t> other_outputs;
            std::unordered_set<std::uint32_t> kept_functions;
            std::unordered_set<std::uint32_t> live;
            std::vector<char> keep;
        };

        [[nodiscard]] bool keep_instruction(const RebuildState &state, std::size_t index) {
            const Instruction &instruction = state.module->instructions[index];
            // Instructions of a dropped function never survive, whatever they
            // compute. OpFunction itself carries the enclosing id at parse
            // time and is decided by its own result id below.
            if (instruction.opcode != spv::OpFunction && instruction.function_id != 0 &&
                state.kept_functions.count(instruction.function_id) == 0)
                return false;
            switch (instruction.opcode) {
                case spv::OpCapability:
                case spv::OpExtension:
                case spv::OpSourceContinued:
                case spv::OpSource:
                case spv::OpSourceExtension:
                case spv::OpModuleProcessed:
                case spv::OpEntryPoint:
                    return true;
                case spv::OpFunction:
                    // The instruction carries the enclosing function's id at
                    // parse time; a function survives on its own identity.
                    return state.kept_functions.count(instruction.result_id) != 0;
                case spv::OpFunctionParameter:
                case spv::OpFunctionEnd:
                case spv::OpLabel:
                case spv::OpBranch:
                case spv::OpBranchConditional:
                case spv::OpSwitch:
                case spv::OpReturn:
                case spv::OpLoopMerge:
                case spv::OpSelectionMerge:
                case spv::OpUnreachable:
                    return state.kept_functions.count(instruction.function_id) != 0;
                case spv::OpStore: {
                    if (instruction.word_count < 2) return true;
                    const auto target = pointer_target(*state.module, instruction.words[1]);
                    if (!target) return true;
                    if (target->variable == state.target_output) return true;
                    return state.other_outputs.count(target->variable) == 0;
                }
                case spv::OpFunctionCall: {
                    if (instruction.word_count < 4) return true;
                    if (instruction.result_id != 0 && state.live.count(instruction.result_id))
                        return true;
                    // Keep a call whose result is dead only when its callee is
                    // kept anyway; the callee id is word 3.
                    return state.kept_functions.count(instruction.words[3]) != 0;
                }
                default:
                    break;
            }
            // Debug instructions are decided in a post pass so that decoration
            // references never keep dead variables alive. Every other
            // result-less instruction (memory model, execution modes, lines)
            // must survive; result-bearing ones survive when their result is
            // live.
            if (is_debug_opcode(instruction.opcode)) return false;
            if (instruction.result_id == 0) return true;
            return state.live.count(instruction.result_id) != 0;
        }

        [[nodiscard]] std::expected<std::vector<std::uint32_t>, std::string> build_variant(
            const Module &module,
            std::span<const std::uint32_t> spirv,
            const OutputInfo &target,
            const std::unordered_set<std::uint32_t> &other_outputs,
            std::uint32_t entry_point) {
            RebuildState state;
            state.module = &module;
            state.target_output = target.variable;
            state.other_outputs = other_outputs;
            state.keep.assign(module.instructions.size(), 0);
            state.kept_functions.insert(entry_point);
            for (std::size_t index = 0; index < module.instructions.size(); ++index) {
                const Instruction &instruction = module.instructions[index];
                if (instruction.opcode != spv::OpStore || instruction.word_count < 2) continue;
                const auto storeTarget = pointer_target(module, instruction.words[1]);
                if (storeTarget && storeTarget->variable == target.variable &&
                    instruction.function_id != 0)
                    state.kept_functions.insert(instruction.function_id);
            }

            bool changed = true;
            while (changed) {
                changed = false;
                state.live.clear();
                for (std::size_t index = 0; index < module.instructions.size(); ++index) {
                    if (!state.keep[index]) continue;
                    const Instruction &instruction = module.instructions[index];
                    // Entry points and debug instructions are excluded from
                    // liveness: interface and decoration references must not
                    // keep dead variables alive.
                    if (instruction.opcode == spv::OpEntryPoint ||
                        is_debug_opcode(instruction.opcode))
                        continue;
                    // No-result instructions keep every operand word; for
                    // result-bearing ones the result word is not a reference.
                    const std::size_t result =
                        instruction.has_result ? result_word(instruction) : instruction.word_count;
                    for (std::uint32_t word = 1; word < instruction.word_count; ++word) {
                        if (word == result) continue;
                        const auto definition = module.definitions.find(instruction.words[word]);
                        if (definition != module.definitions.end())
                            state.live.insert(instruction.words[word]);
                    }
                }
                for (std::size_t index = 0; index < module.instructions.size(); ++index) {
                    if (!state.keep[index]) continue;
                    const Instruction &instruction = module.instructions[index];
                    // Propagate the callee of a live call: OpFunctionCall is
                    // <result type> <result id> <callee> <arguments...>.
                    if (instruction.opcode == spv::OpFunctionCall && instruction.word_count >= 4)
                        state.kept_functions.insert(instruction.words[3]);
                }
                for (std::size_t index = 0; index < module.instructions.size(); ++index) {
                    const char keep = keep_instruction(state, index) ? 1 : 0;
                    if (keep != state.keep[index]) {
                        state.keep[index] = keep;
                        changed = true;
                    }
                }
            }

            std::unordered_set<std::uint32_t> surviving;
            std::unordered_set<std::uint32_t> dropped;
            for (std::size_t index = 0; index < module.instructions.size(); ++index) {
                const std::uint32_t id = module.instructions[index].result_id;
                if (id == 0) continue;
                if (state.keep[index])
                    surviving.insert(id);
                else
                    dropped.insert(id);
            }

            std::vector<std::uint32_t> words;
            words.reserve(spirv.size());
            words.insert(words.end(), spirv.begin(), spirv.begin() + 5);
            for (std::size_t index = 0; index < module.instructions.size(); ++index) {
                const Instruction &instruction = module.instructions[index];
                // Debug instructions live outside the liveness/keep state;
                // they survive when their target id survives.
                if (is_debug_opcode(instruction.opcode)) {
                    if (instruction.opcode == spv::OpString) continue;
                    if (instruction.word_count < 2 || !surviving.count(instruction.words[1]))
                        continue;
                    if (instruction.opcode == spv::OpDecorate && instruction.word_count >= 4 &&
                        instruction.words[1] == target.variable &&
                        instruction.words[2] == spv::DecorationLocation) {
                        words.insert(
                            words.end(), instruction.words.begin(), instruction.words.end() - 1);
                        words.push_back(0);  // remap the retained location to 0
                        continue;
                    }
                    words.insert(words.end(), instruction.words.begin(), instruction.words.end());
                    continue;
                }
                if (!state.keep[index]) continue;
                if (instruction.opcode == spv::OpEntryPoint) {
                    // Rewrite the interface list so it never references a dropped
                    // id, and fix the instruction's word count accordingly.
                    std::vector<std::uint32_t> entry_words;
                    entry_words.reserve(instruction.word_count);
                    entry_words.push_back(instruction.words[0]);
                    for (std::uint32_t word = 1; word < instruction.word_count; ++word) {
                        if (word >= 4 && dropped.count(instruction.words[word])) continue;
                        entry_words.push_back(instruction.words[word]);
                    }
                    entry_words[0] = (static_cast<std::uint32_t>(entry_words.size()) << 16) |
                                     (instruction.words[0] & 0xffffU);
                    words.insert(words.end(), entry_words.begin(), entry_words.end());
                    continue;
                }
                words.insert(words.end(), instruction.words.begin(), instruction.words.end());
            }
            return words;
        }

        // Structural checks plus a SPIRV-Cross parse of one produced variant.
        [[nodiscard]] std::expected<void, std::string> validate_variant(
            const std::vector<std::uint32_t> &words, std::string_view label) {
            if (words.size() < 5 || words[0] != spv::MagicNumber)
                return std::unexpected(std::string{label} + " is not a SPIR-V module");
            const std::uint32_t bound = words[3];
            std::unordered_set<std::uint32_t> defined;
            std::unordered_set<std::uint32_t> output_variables;
            std::unordered_map<std::uint32_t, std::uint32_t> output_locations;
            std::size_t offset = 5;
            while (offset < words.size()) {
                const std::uint32_t word = words[offset];
                const std::uint32_t wordCount = word >> 16;
                const std::uint32_t opcode = word & 0xffff;
                if (wordCount == 0 || offset + wordCount > words.size())
                    return std::unexpected(std::string{label} + " is truncated");
                bool has_result = false;
                bool has_result_type = false;
                spv::HasResultAndType(static_cast<spv::Op>(opcode), &has_result, &has_result_type);
                const std::size_t resultOffset = 1 + (has_result_type ? 1U : 0U);
                if (has_result && wordCount > resultOffset) {
                    const std::uint32_t id = words[offset + resultOffset];
                    if (id >= bound)
                        return std::unexpected(
                            std::string{label} + " defines an id beyond its bound");
                    if (!defined.insert(id).second)
                        return std::unexpected(
                            std::string{label} + " redefines id " + std::to_string(id));
                }
                if (opcode == spv::OpKill)
                    return std::unexpected(std::string{label} + " still discards fragments");
                if (opcode == spv::OpVariable && wordCount >= 4 &&
                    words[offset + 3] == spv::StorageClassOutput)
                    output_variables.insert(words[offset + 2]);
                if (opcode == spv::OpDecorate && wordCount >= 4 &&
                    words[offset + 2] == spv::DecorationLocation)
                    output_locations[words[offset + 1]] = words[offset + 3];
                offset += wordCount;
            }
            std::size_t located_outputs = 0;
            for (const std::uint32_t variable : output_variables) {
                const auto location = output_locations.find(variable);
                if (location == output_locations.end()) continue;
                if (location->second != 0)
                    return std::unexpected(
                        std::string{label} + " retains a non-zero output location");
                ++located_outputs;
            }
            if (located_outputs != 1)
                return std::unexpected(
                    std::string{label} + " does not write exactly one output at location 0");

            const std::vector<std::uint32_t> copy = words;
            try {
                const spirv_cross::CompilerGLSL compiler{copy};
                const auto resources = compiler.get_shader_resources();
                if (resources.stage_outputs.size() != 1)
                    return std::unexpected(std::string{label} + " does not declare one output");
            } catch (const std::exception &error) {
                return std::unexpected(
                    std::string{label} + " could not be parsed by SPIRV-Cross: " + error.what());
            }
            return {};
        }
    }  // namespace

    std::expected<Gles2MrtSplit, std::string> split_gles2_mrt(
        std::span<const std::uint32_t> spirv) {
        const auto module = parse_module(spirv);
        if (!module) return std::unexpected(module.error());
        const auto reflection = reflect_module(*module);
        if (!reflection) return std::unexpected(reflection.error());
        const auto outputs = collect_outputs(*module, *reflection);
        if (!outputs) return std::unexpected(outputs.error());
        if (outputs->size() < 2)
            return std::unexpected("fragment module declares " + std::to_string(outputs->size()) +
                                   " output(s); the MRT split requires more than one output");
        if (const auto construct = find_unsplittable_construct(*module, *reflection))
            return std::unexpected(*construct);

        std::vector<OutputInfo> ordered = *outputs;
        std::stable_sort(
            ordered.begin(), ordered.end(), [](const OutputInfo &left, const OutputInfo &right) {
                return left.location < right.location;
            });

        Gles2MrtSplit split;
        split.reserve(ordered.size());
        for (const OutputInfo &output : ordered) {
            std::unordered_set<std::uint32_t> other_outputs;
            for (const OutputInfo &other : ordered)
                if (other.variable != output.variable) other_outputs.insert(other.variable);
            const std::string label = "split variant for output '" + output.name + "' (location " +
                                      std::to_string(output.location) + ")";
            // NOLINTNEXTLINE(misc-const-correctness): moved from below
            auto words =
                build_variant(*module, spirv, output, other_outputs, reflection->entry_point);
            if (!words) return std::unexpected(label + ": " + words.error());
            if (const auto valid = validate_variant(*words, label); !valid)
                return std::unexpected(valid.error());
            split.push_back(Gles2MrtVariant{
                .spirv = std::move(*words), .location = output.location, .name = output.name});
        }
        return split;
    }
}  // namespace hyprimate::shader
