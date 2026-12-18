#define SPV_ENABLE_UTILITY_CODE

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Gles2Compiler.hpp"
#include "Gles2UintLowering.hpp"

namespace hyprimate::shader {
    namespace {
        using spirv_cross::EmbeddedInstruction;
        using spirv_cross::Instruction;
        using spirv_cross::ParsedIR;
        using spirv_cross::SPIRConstant;
        using spirv_cross::SPIRConstantOp;
        using spirv_cross::SPIRExpression;
        using spirv_cross::SPIRType;
        using spirv_cross::SPIRVariable;
        using spirv_cross::variant_set;
        using spv::Op;

        constexpr std::string_view scalar_pair_marker = "hyprimate_gles2_uint32_scalar_pair";
        constexpr std::array<std::string_view, 5> vector_pair_markers = {"",
            "",
            "hyprimate_gles2_uint32_vector_pair_2",
            "hyprimate_gles2_uint32_vector_pair_3",
            "hyprimate_gles2_uint32_vector_pair_4"};

        [[nodiscard]] bool is_uint32_type(const SPIRType &type) noexcept {
            return type.basetype == SPIRType::UInt && type.width == 32 && type.columns == 1 &&
                   type.vecsize >= 1 && type.vecsize <= 4 && type.array.empty();
        }

        [[nodiscard]] std::string_view synthetic_pair_marker(
            const ParsedIR &ir, const SPIRType &type) {
            const auto name = ir.get_name(type.self);
            if (name == scalar_pair_marker) return scalar_pair_marker;
            for (std::size_t lanes = 2; lanes < vector_pair_markers.size(); ++lanes)
                if (name == vector_pair_markers[lanes]) return vector_pair_markers[lanes];
            return {};
        }

        [[nodiscard]] bool is_synthetic_pair_type(const ParsedIR &ir, const SPIRType &type) {
            return !synthetic_pair_marker(ir, type).empty();
        }

        [[nodiscard]] std::optional<std::uint32_t> uint_lane_count(
            const ParsedIR &ir, const SPIRType &type) {
            if (is_uint32_type(type)) return type.vecsize;
            const auto marker = synthetic_pair_marker(ir, type);
            if (marker == scalar_pair_marker && type.columns == 1 && type.vecsize == 2) return 1;
            if (!marker.empty() && type.columns >= 2 && type.columns <= 4 &&
                type.columns == type.vecsize && type.vecsize >= 2)
                return type.columns;
            return std::nullopt;
        }

        [[nodiscard]] const SPIRType *logical_value_type(const ParsedIR &ir, std::uint32_t id) {
            if (id >= ir.ids.size()) return nullptr;
            const auto variant_type = ir.ids[id].get_type();
            if (variant_type == spirv_cross::TypeConstant) {
                const auto &constant = ir.get<SPIRConstant>(id);
                return &ir.get<SPIRType>(constant.constant_type);
            }
            if (variant_type == spirv_cross::TypeExpression) {
                const auto &expression = ir.get<SPIRExpression>(id);
                return expression.expression_type ? &ir.get<SPIRType>(expression.expression_type)
                                                  : nullptr;
            }
            if (variant_type == spirv_cross::TypeVariable) {
                const auto &variable = ir.get<SPIRVariable>(id);
                if (!variable.basetype || variable.basetype >= ir.ids.size() ||
                    ir.ids[variable.basetype].get_type() != spirv_cross::TypeType)
                    return nullptr;
                return &ir.get<SPIRType>(variable.basetype);
            }
            return nullptr;
        }

        [[nodiscard]] bool is_logical_uint32(const ParsedIR &ir, std::uint32_t id) {
            const auto *type = logical_value_type(ir, id);
            return type && uint_lane_count(ir, *type).has_value();
        }

        [[nodiscard]] std::uint32_t logical_value_lanes(const ParsedIR &ir, std::uint32_t id) {
            const auto *type = logical_value_type(ir, id);
            if (!type) return 1;
            const auto lanes = uint_lane_count(ir, *type);
            return lanes ? *lanes : std::max<std::uint32_t>(1, type->vecsize);
        }

        // Mirrors the protected Compiler::stream() on the public ParsedIR word
        // stream so the scanning helpers below need no friendship. Out-of-range
        // offsets yield nullptr instead of throwing; callers treat that as
        // "not a uint32 instruction" and let the base class report the fault.
        [[nodiscard]] const std::uint32_t *instruction_ops(
            const ParsedIR &ir, const Instruction &instr) {
            if (!instr.length) return nullptr;
            if (instr.is_embedded())
                return static_cast<const EmbeddedInstruction &>(instr).ops.data();
            if (instr.offset + instr.length > ir.spirv.size()) return nullptr;
            return ir.spirv.data() + instr.offset;
        }

        [[nodiscard]] bool touches_logical_uint(const ParsedIR &ir,
            const std::uint32_t *ops,
            const Instruction &instruction,
            std::uint32_t first,
            std::uint32_t last) {
            first = std::min(first, instruction.length);
            last = std::min(last, instruction.length);
            for (std::uint32_t i = first; i < last; ++i)
                if (is_logical_uint32(ir, ops[i])) return true;
            return false;
        }

        [[nodiscard]] bool uses_logical_uint(const ParsedIR &ir, const Instruction &instruction) {
            const auto *ops = instruction_ops(ir, instruction);
            if (!ops || instruction.length < 3) return false;
            const auto opcode = static_cast<Op>(instruction.op);

            // Access-chain operands are structural: the base pointer and the
            // index constants are never emulated values, and the indices stay
            // untouched so the backend can fold them into swizzles.
            if (opcode == Op::OpAccessChain || opcode == Op::OpInBoundsAccessChain ||
                opcode == Op::OpPtrAccessChain || opcode == Op::OpInBoundsPtrAccessChain)
                return false;

            bool has_result = false, has_result_type = false;
            spv::HasResultAndType(opcode, &has_result, &has_result_type);
            if (has_result_type && ops[0] < ir.ids.size() &&
                ir.ids[ops[0]].get_type() == spirv_cross::TypeType &&
                uint_lane_count(ir, ir.get<SPIRType>(ops[0])))
                return true;

            // ops[0] holds the result type and ops[1] the result id for most
            // instructions. The trailing operands of the opcodes below are
            // literals (memory accesses, component indices, shuffle
            // selectors) and must not be read as ids.
            std::uint32_t id_first = 1;
            std::uint32_t id_last = instruction.length;
            switch (opcode) {
                case Op::OpStore:  // pointer, object, then memory-access literals
                    id_first = 0;
                    id_last = std::min<std::uint32_t>(2, instruction.length);
                    break;
                case Op::OpLoad:  // result id, pointer, then memory-access literals
                case Op::OpCompositeExtract:  // result id, composite, then literal indices
                    id_last = std::min<std::uint32_t>(3, instruction.length);
                    break;
                case Op::OpCompositeInsert:  // result id, object, composite, then literal indices
                case Op::OpVectorShuffle:  // result id, two vectors, then literal selectors
                    id_last = std::min<std::uint32_t>(4, instruction.length);
                    break;
                case Op::OpExtInst:  // result id, set id, instruction literal, argument ids
                    return touches_logical_uint(ir,
                               ops,
                               instruction,
                               1,
                               std::min<std::uint32_t>(3, instruction.length)) ||
                           touches_logical_uint(ir, ops, instruction, 4, instruction.length);
                case Op::OpSwitch:  // selector id, then (case literal, label id) pairs
                    // Only the selector is a value; the case values are
                    // literals and the labels are block ids, none a uint.
                    return is_logical_uint32(ir, ops[0]);
                case Op::OpSpecConstantOp:  // result type, result id, opcode literal, operand
                                            // literals
                    return touches_logical_uint(ir, ops, instruction, 1, 2);
                default:
                    break;
            }
            return touches_logical_uint(ir, ops, instruction, id_first, id_last);
        }

        [[nodiscard]] std::string make_uint_result(const ParsedIR &ir,
            std::uint32_t result_type,
            const std::vector<std::string> &components) {
            const auto &type = ir.get<SPIRType>(result_type);
            const auto lanes = type.vecsize;
            if (lanes <= 1) return components.front();
            std::string result = "mat" + std::to_string(lanes) + "(";
            const auto column = "vec" + std::to_string(lanes);
            for (std::uint32_t lane = 0; lane < lanes; ++lane) {
                if (lane != 0) result += ", ";
                result += column + "(" + components[lane];
                for (std::uint32_t component = 2; component < lanes; ++component) result += ", 0.0";
                result += ")";
            }
            return result + ")";
        }

        [[nodiscard]] std::string make_vector_result(
            const SPIRType &type, const std::vector<std::string> &components) {
            if (type.vecsize <= 1) return components.front();
            const auto name = std::string{type.basetype == SPIRType::Boolean ? "bvec"
                                          : type.basetype == SPIRType::Int   ? "ivec"
                                                                             : "vec"} +
                              std::to_string(type.vecsize);
            std::string result = name + "(";
            for (std::size_t i = 0; i < components.size(); ++i) {
                if (i != 0) result += ", ";
                result += components[i];
            }
            return result + ")";
        }

        [[nodiscard]] std::uint32_t ensure_float_scalar(ParsedIR &ir) {
            for (const auto id : ir.ids_for_type[spirv_cross::TypeType]) {
                const auto &type = ir.get<SPIRType>(id);
                if (type.op == Op::OpTypeFloat && type.basetype == SPIRType::Float &&
                    type.width == 32 && type.vecsize == 1 && type.columns == 1 &&
                    type.array.empty())
                    return id;
            }
            const auto id = ir.increase_bound_by(1);
            ir.add_typed_id(spirv_cross::TypeType, id);
            auto &type = variant_set<SPIRType>(ir.ids[id], Op::OpTypeFloat);
            type.self = id;
            type.basetype = SPIRType::Float;
            type.width = 32;
            type.vecsize = 1;
            type.columns = 1;
            return id;
        }

        [[nodiscard]] std::uint32_t ensure_float_vector(ParsedIR &ir, std::uint32_t lanes) {
            const auto scalar = ensure_float_scalar(ir);
            for (const auto id : ir.ids_for_type[spirv_cross::TypeType]) {
                const auto &type = ir.get<SPIRType>(id);
                if (type.op == Op::OpTypeVector && type.basetype == SPIRType::Float &&
                    type.width == 32 && type.vecsize == lanes && type.columns == 1 &&
                    type.parent_type == scalar && type.array.empty())
                    return id;
            }
            const auto id = ir.increase_bound_by(1);
            ir.add_typed_id(spirv_cross::TypeType, id);
            auto &type = variant_set<SPIRType>(ir.ids[id], Op::OpTypeVector);
            type.self = id;
            type.basetype = SPIRType::Float;
            type.width = 32;
            type.vecsize = lanes;
            type.columns = 1;
            type.parent_type = scalar;
            return id;
        }

        [[nodiscard]] std::uint32_t add_synthetic_type(ParsedIR &ir,
            Op op,
            std::uint32_t lanes,
            std::uint32_t parent_type,
            std::string_view marker) {
            for (const auto id : ir.ids_for_type[spirv_cross::TypeType])
                if (ir.get_name(id) == marker) return id;
            const auto id = ir.increase_bound_by(1);
            ir.add_typed_id(spirv_cross::TypeType, id);
            auto &type = variant_set<SPIRType>(ir.ids[id], op);
            type.self = id;
            type.basetype = SPIRType::Float;
            type.width = 32;
            type.vecsize = lanes;
            type.columns = op == Op::OpTypeMatrix ? lanes : 1;
            type.parent_type = parent_type;
            ir.set_name(id, std::string(marker));
            return id;
        }

        [[nodiscard]] std::uint32_t ensure_scalar_pair_type(ParsedIR &ir) {
            return add_synthetic_type(
                ir, Op::OpTypeVector, 2, ensure_float_scalar(ir), scalar_pair_marker);
        }

        [[nodiscard]] std::uint32_t ensure_vector_pair_type(ParsedIR &ir, std::uint32_t lanes) {
            return add_synthetic_type(ir,
                Op::OpTypeMatrix,
                lanes,
                ensure_float_vector(ir, lanes),
                vector_pair_markers[lanes]);
        }

        [[nodiscard]] std::expected<std::uint32_t, std::string> constant_u32(
            const ParsedIR &ir, std::uint32_t id, std::uint32_t depth = 0) {
            if (depth > 64)
                return std::unexpected("uint32 constant expression nesting is too deep");
            if (id < ir.ids.size() && ir.ids[id].get_type() == spirv_cross::TypeConstant) {
                const auto &constant = ir.get<SPIRConstant>(id);
                const auto &type = ir.get<SPIRType>(constant.constant_type);
                if (is_synthetic_pair_type(ir, type)) {
                    if (type.columns > 1)
                        return std::unexpected(
                            "vector uint32 constant used where a scalar is required");
                    const auto low = static_cast<std::uint32_t>(constant.scalar_f32(0, 0));
                    const auto high = static_cast<std::uint32_t>(constant.scalar_f32(0, 1));
                    return low | (high << 16U);
                }
                if (!is_uint32_type(type) || type.vecsize != 1 || constant.specialization)
                    return std::unexpected(
                        "uint32 constant expression requires a concrete scalar constant");
                return static_cast<std::uint32_t>(constant.scalar_i32(0, 0));
            }
            if (id < ir.ids.size() && ir.ids[id].get_type() == spirv_cross::TypeConstantOp) {
                const auto &operation = ir.get<SPIRConstantOp>(id);
                if (operation.arguments.size() < 2)
                    return std::unexpected("uint32 constant operation has insufficient operands");
                std::vector<std::uint32_t> args;
                args.reserve(operation.arguments.size());
                for (const auto argument : operation.arguments) {
                    auto value = constant_u32(ir, argument, depth + 1);
                    if (!value) return value;
                    args.push_back(*value);
                }
                switch (operation.opcode) {
                    case Op::OpIAdd:
                        return args[0] + args[1];
                    case Op::OpISub:
                        return args[0] - args[1];
                    case Op::OpIMul:
                        return args[0] * args[1];
                    case Op::OpBitwiseAnd:
                        return args[0] & args[1];
                    case Op::OpBitwiseOr:
                        return args[0] | args[1];
                    case Op::OpBitwiseXor:
                        return args[0] ^ args[1];
                    case Op::OpNot:
                        return ~args[0];
                    case Op::OpShiftLeftLogical:
                        return args[1] >= 32 ? 0U : args[0] << args[1];
                    case Op::OpShiftRightLogical:
                        return args[1] >= 32 ? 0U : args[0] >> args[1];
                    case Op::OpShiftRightArithmetic:
                        if (args[1] >= 32) return (args[0] & 0x80000000U) ? 0xffffffffU : 0U;
                        return static_cast<std::uint32_t>(
                            static_cast<std::int32_t>(args[0]) >> args[1]);
                    case Op::OpUConvert:
                    case Op::OpSConvert:
                        return args[0];
                    default:
                        return std::unexpected("unsupported uint32 constant operation");
                }
            }
            return std::unexpected("uint32 constant expression references a non-constant value");
        }

        [[nodiscard]] std::expected<void, std::string> rewrite_constant_operation(
            ParsedIR &ir, std::uint32_t id, std::uint32_t constant_type, std::uint32_t value) {
            auto &variant = ir.ids[id];
            variant.set_allow_type_rewrite();
            auto *constant = variant.allocate_and_set<SPIRConstant>(
                spirv_cross::TypeConstant, constant_type, value, false);
            constant->self = id;
            ir.remove_typed_id(spirv_cross::TypeConstantOp, id);
            ir.ids_for_type[spirv_cross::TypeConstant].push_back(id);
            return {};
        }

        [[nodiscard]] std::expected<void, std::string> fold_constant_operations(ParsedIR &ir) {
            const auto ids = ir.ids_for_type[spirv_cross::TypeConstantOp];
            for (const auto id : ids) {
                if (ir.ids[id].get_type() != spirv_cross::TypeConstantOp) continue;
                const auto &operation = ir.get<SPIRConstantOp>(id);
                const auto &result_type = ir.get<SPIRType>(operation.basetype);
                bool touches_uint = is_uint32_type(result_type);
                for (const auto argument : operation.arguments)
                    touches_uint = touches_uint || is_logical_uint32(ir, argument);
                if (!touches_uint) continue;

                const auto opcode = operation.opcode;
                if (operation.arguments.size() == 2 &&
                    (opcode == Op::OpIEqual || opcode == Op::OpINotEqual ||
                        opcode == Op::OpULessThan || opcode == Op::OpULessThanEqual ||
                        opcode == Op::OpUGreaterThan || opcode == Op::OpUGreaterThanEqual)) {
                    auto lhs = constant_u32(ir, operation.arguments[0]);
                    auto rhs = constant_u32(ir, operation.arguments[1]);
                    if (!lhs || !rhs) return std::unexpected(!lhs ? lhs.error() : rhs.error());
                    bool value = false;
                    switch (opcode) {
                        case Op::OpIEqual:
                            value = *lhs == *rhs;
                            break;
                        case Op::OpINotEqual:
                            value = *lhs != *rhs;
                            break;
                        case Op::OpULessThan:
                            value = *lhs < *rhs;
                            break;
                        case Op::OpULessThanEqual:
                            value = *lhs <= *rhs;
                            break;
                        case Op::OpUGreaterThan:
                            value = *lhs > *rhs;
                            break;
                        case Op::OpUGreaterThanEqual:
                            value = *lhs >= *rhs;
                            break;
                        default:
                            break;
                    }
                    auto folded =
                        rewrite_constant_operation(ir, id, operation.basetype, value ? 1U : 0U);
                    if (!folded) return folded;
                    continue;
                }
                if (is_uint32_type(result_type)) {
                    auto value = constant_u32(ir, id);
                    if (!value) return std::unexpected(value.error());
                    auto folded = rewrite_constant_operation(ir, id, operation.basetype, *value);
                    if (!folded) return folded;
                    continue;
                }
                return std::unexpected(
                    "unsupported uint32-dependent specialization constant operation");
            }
            return {};
        }

        // One constant ID may be both an index and a uint value. Keep a separate
        // integer constant for the index so SPIRV-Cross can fold access chains.
        void preserve_uint_indices(ParsedIR &ir) {
            std::unordered_map<std::uint32_t, std::uint32_t> indices;
            for (const auto function_id : ir.ids_for_type[spirv_cross::TypeFunction]) {
                auto &function = ir.get<spirv_cross::SPIRFunction>(function_id);
                for (const auto block_id : function.blocks) {
                    auto &block = ir.get<spirv_cross::SPIRBlock>(block_id);
                    for (auto &instruction : block.ops) {
                        switch (static_cast<Op>(instruction.op)) {
                            case Op::OpAccessChain:
                            case Op::OpInBoundsAccessChain:
                            case Op::OpPtrAccessChain:
                            case Op::OpInBoundsPtrAccessChain:
                                break;
                            default:
                                continue;
                        }
                        const auto *words = instruction_ops(ir, instruction);
                        if (!words) continue;
                        // The parsed instructions borrow mutable words from this IR.
                        auto *ops = const_cast<std::uint32_t *>(words);
                        for (std::uint32_t operand = 3; operand < instruction.length; ++operand) {
                            const auto id = ops[operand];
                            if (id >= ir.ids.size() ||
                                ir.ids[id].get_type() != spirv_cross::TypeConstant)
                                continue;
                            const auto &original = ir.get<SPIRConstant>(id);
                            const auto type = original.constant_type;
                            if (!is_uint32_type(ir.get<SPIRType>(type)) || original.specialization)
                                continue;
                            auto [entry, inserted] = indices.try_emplace(id, 0);
                            if (inserted) {
                                const auto value = original.scalar();
                                const auto clone = ir.increase_bound_by(1);
                                ir.add_typed_id(spirv_cross::TypeConstant, clone);
                                auto &constant =
                                    variant_set<SPIRConstant>(ir.ids[clone], type, value, false);
                                constant.self = clone;
                                entry->second = clone;
                            }
                            ops[operand] = entry->second;
                        }
                    }
                }
            }
        }

        [[nodiscard]] std::expected<void, std::string> remap_uint_constants(ParsedIR &ir) {
            const auto ids = ir.ids_for_type[spirv_cross::TypeConstant];
            preserve_uint_indices(ir);
            for (const auto id : ids) {
                if (ir.ids[id].get_type() != spirv_cross::TypeConstant) continue;
                auto *constant = &ir.get<SPIRConstant>(id);
                const auto &type = ir.get<SPIRType>(constant->constant_type);
                if (!is_uint32_type(type) || type.vecsize == 1) continue;
                if (constant->specialization)
                    return std::unexpected(
                        "uint32 vector specialization constants are not supported by GLES2 "
                        "emulation");
                const auto lanes = type.vecsize;
                std::array<std::uint32_t, 4> values{};
                for (std::uint32_t lane = 0; lane < lanes; ++lane)
                    values[lane] = constant->scalar(0, lane);
                constant->constant_type = ensure_vector_pair_type(ir, lanes);
                constant->subconstants.clear();
                constant->replicated = false;
                constant->m = {};
                constant->m.columns = lanes;
                for (std::uint32_t lane = 0; lane < lanes; ++lane) {
                    constant->m.c[lane].vecsize = lanes;
                    constant->m.c[lane].r[0].f32 = static_cast<float>(values[lane] & 0xffffU);
                    constant->m.c[lane].r[1].f32 = static_cast<float>(values[lane] >> 16U);
                }
            }
            for (const auto id : ids) {
                if (ir.ids[id].get_type() != spirv_cross::TypeConstant) continue;
                auto *constant = &ir.get<SPIRConstant>(id);
                const auto &type = ir.get<SPIRType>(constant->constant_type);
                if (!is_uint32_type(type) || type.vecsize != 1) continue;
                if (constant->specialization)
                    return std::unexpected(
                        "uint32 specialization constants are not supported by GLES2 emulation");
                const auto value = static_cast<std::uint32_t>(constant->scalar_i32(0, 0));
                constant->constant_type = ensure_scalar_pair_type(ir);
                constant->subconstants.clear();
                constant->replicated = false;
                constant->m = {};
                constant->m.columns = 1;
                constant->m.c[0].vecsize = 2;
                constant->m.c[0].r[0].f32 = static_cast<float>(value & 0xffffU);
                constant->m.c[0].r[1].f32 = static_cast<float>(value >> 16U);
            }
            return {};
        }
    }  // namespace

    std::expected<void, std::string> configure_gles2_uint32(
        Gles2CompilerGLSL &compiler, bool emulate) {
        compiler.emulate_uint32_ = emulate;
        bool has_uint = false;
        bool has_unsupported_width = false;
        for (const auto id : compiler.ir.ids_for_type[spirv_cross::TypeType]) {
            const auto &type = compiler.get<SPIRType>(id);
            if (type.basetype != SPIRType::UInt) continue;
            has_uint = true;
            if (type.width != 32) has_unsupported_width = true;
            if (type.width == 32 &&
                (type.columns != 1 || type.vecsize < 1 || type.vecsize > 4 || !type.array.empty()))
                return std::unexpected(
                    "GLES2 uint32 emulation supports non-array uint32 scalars and vectors of up to "
                    "four components only");
        }
        if (!has_uint) return {};
        if (has_unsupported_width)
            return std::unexpected(
                "GLES2 uint32 emulation does not support unsigned integer types with widths other "
                "than 32");
        if (compiler.stage() == Gles2Stage::Fragment &&
            compiler.get_common_options().fragment.default_float_precision !=
                spirv_cross::CompilerGLSL::Options::Highp)
            return std::unexpected(
                "GLES2 uint32 emulation requires fragment highp float precision");

        if (auto folded = fold_constant_operations(compiler.ir); !folded) return folded;
        return remap_uint_constants(compiler.ir);
    }

    namespace {
        constexpr auto uint_precision_decline =
            "uint32 emulation is disabled: uint use requires a qualified highp precision profile";
    }

    std::expected<bool, std::string> lower_gles2_uint_type(
        Gles2CompilerGLSL &compiler, const SPIRType &type, std::uint32_t, std::string &emitted) {
        if (type.basetype != SPIRType::UInt) return false;
        if (!compiler.emulate_uint32_) return std::unexpected(uint_precision_decline);
        if (type.width != 32)
            return std::unexpected(
                "GLES2 uint lowering only supports 32-bit unsigned integer types");
        if (type.columns != 1 || type.vecsize < 1 || type.vecsize > 4 || !type.array.empty())
            return std::unexpected(
                "GLES2 uint32 emulation supports non-array uint32 scalars and vectors of up to "
                "four components only");
        emitted = "@hyprimate_u32_" + std::to_string(type.vecsize) + "@";
        return true;
    }

    void resolve_gles2_uint_types(std::string &source) {
        // SPIRV-Cross emits lowp for legacy-ES uints because its fallback uses
        // bool. Our packed lanes need highp; don't promote authored floats.
        constexpr std::string_view marker = "@hyprimate_u32_";
        constexpr std::array<std::string_view, 4> types{"vec2", "mat2", "mat3", "mat4"};
        constexpr std::size_t marker_size = marker.size() + 2;
        for (std::size_t pos = source.find(marker); pos != std::string::npos;
            pos = source.find(marker, pos + marker_size)) {
            if (source.size() - pos < marker_size || source[pos + marker_size - 1] != '@') continue;
            const auto lane = static_cast<unsigned>(source[pos + marker.size()] - '1');
            if (lane >= types.size()) continue;
            const auto type = types[lane];
            const bool declaration = pos >= 5 && source.compare(pos - 5, 5, "lowp ") == 0;
            auto out = source.begin() + (declaration ? pos - 5 : pos);
            if (declaration) {
                constexpr std::string_view highp = "highp ";
                out = std::copy(highp.begin(), highp.end(), out);
            }
            out = std::copy(type.begin(), type.end(), out);
            std::fill(out, source.begin() + pos + marker_size, ' ');
        }
    }

    std::expected<bool, std::string> lower_gles2_uint_instruction(
        Gles2CompilerGLSL &compiler, const spirv_cross::Instruction &instruction) {
        const auto *ops = compiler.stream(instruction);
        if (!ops || instruction.length == 0) return false;
        const auto opcode = static_cast<Op>(instruction.op);
        // A logical vector component is a column of the packed matrix, not
        // a scalar swizzle. Let the backend record the pointer dependencies
        // before replacing just its expression with the packed lvalue.
        if ((opcode == Op::OpAccessChain || opcode == Op::OpInBoundsAccessChain) &&
            instruction.length == 4) {
            const auto *base = logical_value_type(compiler.ir, ops[2]);
            const auto lanes = base ? uint_lane_count(compiler.ir, *base) : std::nullopt;
            if (lanes && *lanes > 1) {
                const auto *index = compiler.maybe_get<SPIRConstant>(ops[3]);
                if (!index || index->specialization || index->scalar() >= *lanes)
                    return std::unexpected(
                        "GLES2 needs a static component index in a packed uint vector");
                compiler.spirv_cross::CompilerGLSL::emit_instruction(instruction);
                const auto expression = compiler.to_expression(ops[2]);
                compiler.get<SPIRExpression>(ops[1]).expression =
                    expression + "[" + std::to_string(index->scalar()) + "].xy";
                return true;
            }
        }
        // These operations preserve the lowered representation. The backend
        // must track both reads and writes to infer and invalidate inout args.
        if (opcode == Op::OpBitcast || opcode == Op::OpFunctionCall || opcode == Op::OpLoad ||
            opcode == Op::OpStore || opcode == Op::OpImageFetch ||
            // Image-sampling opcodes are routed to emit_texture_op by the base
            // emit_instruction; the uint lowering must not intercept them.
            opcode == Op::OpImageSampleExplicitLod || opcode == Op::OpImageSampleProjExplicitLod ||
            opcode == Op::OpImageSampleDrefExplicitLod ||
            opcode == Op::OpImageSampleProjDrefExplicitLod ||
            opcode == Op::OpImageSampleImplicitLod || opcode == Op::OpImageSampleProjImplicitLod ||
            opcode == Op::OpImageSampleDrefImplicitLod ||
            opcode == Op::OpImageSampleProjDrefImplicitLod || opcode == Op::OpImageGather ||
            opcode == Op::OpImageDrefGather || opcode == Op::OpImageSparseSampleExplicitLod ||
            opcode == Op::OpImageSparseSampleProjExplicitLod ||
            opcode == Op::OpImageSparseSampleDrefExplicitLod ||
            opcode == Op::OpImageSparseSampleProjDrefExplicitLod ||
            opcode == Op::OpImageSparseSampleImplicitLod ||
            opcode == Op::OpImageSparseSampleProjImplicitLod ||
            opcode == Op::OpImageSparseSampleDrefImplicitLod ||
            opcode == Op::OpImageSparseSampleProjDrefImplicitLod ||
            opcode == Op::OpImageSparseGather || opcode == Op::OpImageSparseDrefGather ||
            !uses_logical_uint(compiler.ir, instruction))
            return false;

        const auto result_type = ops[0];
        const auto result_id = ops[1];
        const auto result_is_uint =
            result_type < compiler.ir.ids.size() &&
            compiler.ir.ids[result_type].get_type() == spirv_cross::TypeType &&
            is_uint32_type(compiler.get<SPIRType>(result_type));
        const auto source_is_uint =
            instruction.length > 2 && is_logical_uint32(compiler.ir, ops[2]);
        const auto second_is_uint =
            instruction.length > 3 && is_logical_uint32(compiler.ir, ops[3]);
        if (!result_is_uint && !source_is_uint && !second_is_uint) return false;

        // to_expression()/to_extract_component_expression() are protected; the
        // lambdas below live inside this friend function and inherit its access.
        const auto uint_component = [&](std::uint32_t id, std::uint32_t lane) -> std::string {
            const auto *type = logical_value_type(compiler.ir, id);
            const auto lanes = type ? uint_lane_count(compiler.ir, *type) : std::nullopt;
            const auto expression = compiler.to_expression(id);
            if (lanes && *lanes > 1) return "(" + expression + ")[" + std::to_string(lane) + "].xy";
            return expression;
        };
        const auto ordinary_component = [&](std::uint32_t id, std::uint32_t lane) -> std::string {
            const auto *type = logical_value_type(compiler.ir, id);
            if (type && type->vecsize > 1)
                return compiler.to_extract_component_expression(id, lane);
            return compiler.to_expression(id);
        };
        const auto emit_pair_op = [&](std::uint32_t op_result_type,
                                      std::uint32_t op_result_id,
                                      const std::string &helper,
                                      std::uint32_t lhs,
                                      std::optional<std::uint32_t> rhs,
                                      bool unary) {
            const auto lanes = compiler.get<SPIRType>(op_result_type).vecsize;
            std::vector<std::string> values;
            values.reserve(lanes);
            for (std::uint32_t lane = 0; lane < lanes; ++lane) {
                auto value = helper + "(" + uint_component(lhs, lane);
                if (!unary && rhs) value += ", " + uint_component(*rhs, lane);
                values.push_back(value + ")");
            }
            compiler.emit_op(op_result_type,
                op_result_id,
                make_uint_result(compiler.ir, op_result_type, values),
                false);
        };
        const auto emit_compare_op = [&](std::uint32_t op_result_type,
                                         std::uint32_t op_result_id,
                                         const std::string &helper,
                                         std::uint32_t lhs,
                                         std::uint32_t rhs) {
            const auto lanes = logical_value_lanes(compiler.ir, lhs);
            std::vector<std::string> values;
            values.reserve(lanes);
            for (std::uint32_t lane = 0; lane < lanes; ++lane)
                values.push_back(helper + "(" + uint_component(lhs, lane) + ", " +
                                 uint_component(rhs, lane) + ")");
            compiler.emit_op(op_result_type,
                op_result_id,
                make_vector_result(compiler.get<SPIRType>(op_result_type), values),
                false);
        };
        const auto emit_conversion =
            [&](Op op,
                std::uint32_t op_result_type,
                std::uint32_t op_result_id,
                std::uint32_t operand) -> std::expected<void, std::string> {
            const auto &target = compiler.get<SPIRType>(op_result_type);
            const auto *source = logical_value_type(compiler.ir, operand);
            if (!source) return std::unexpected("uint32 conversion has an invalid source type");
            const auto source_lanes = uint_lane_count(compiler.ir, *source);
            const auto lanes = source_lanes ? *source_lanes : target.vecsize;
            std::vector<std::string> values;
            values.reserve(lanes);

            if (is_uint32_type(target)) {
                for (std::uint32_t lane = 0; lane < lanes; ++lane) {
                    if (op == Op::OpConvertFToU)
                        values.push_back("g_f_to_u(" + ordinary_component(operand, lane) + ")");
                    else if (source_lanes)
                        values.push_back(uint_component(operand, lane));
                    else if (source->basetype == SPIRType::Int && source->width == 32)
                        values.push_back("g_s_to_u(" + ordinary_component(operand, lane) + ")");
                    else
                        return std::unexpected("unsupported source type for uint32 conversion");
                }
                compiler.emit_op(op_result_type,
                    op_result_id,
                    make_uint_result(compiler.ir, op_result_type, values),
                    false);
                return {};
            }
            if (!source_lanes)
                return std::unexpected(
                    "uint32 conversion hook received no emulated uint32 operand");
            for (std::uint32_t lane = 0; lane < lanes; ++lane) {
                if (op == Op::OpConvertUToF)
                    values.push_back("g_u_to_f(" + uint_component(operand, lane) + ")");
                else if (op == Op::OpSConvert && target.basetype == SPIRType::Int &&
                         target.width == 32)
                    values.push_back("g_u_to_s(" + uint_component(operand, lane) + ")");
                else
                    return std::unexpected("unsupported destination type for uint32 conversion");
            }
            compiler.emit_op(
                op_result_type, op_result_id, make_vector_result(target, values), false);
            return {};
        };
        const auto lower_vector_operation =
            [&](Op op,
                const std::uint32_t *op_ops,
                std::uint32_t length) -> std::expected<void, std::string> {
            const auto op_result_type = op_ops[0];
            const auto op_result_id = op_ops[1];
            const auto &result = compiler.get<SPIRType>(op_result_type);
            const auto lanes = result.vecsize;
            std::vector<std::string> values;
            values.reserve(lanes);

            if (op == Op::OpCompositeConstruct) {
                if (length != lanes + 2)
                    return std::unexpected("unsupported nested uint32 composite construction");
                for (std::uint32_t lane = 0; lane < lanes; ++lane)
                    values.push_back(uint_component(op_ops[lane + 2], 0));
            } else if (op == Op::OpCompositeExtract) {
                if (length != 4)
                    return std::unexpected("unsupported nested uint32 composite extraction");
                const auto index = op_ops[3];
                if (index >= logical_value_lanes(compiler.ir, op_ops[2]))
                    return std::unexpected("uint32 composite extraction index is out of range");
                compiler.emit_op(
                    op_result_type, op_result_id, uint_component(op_ops[2], index), true);
                return {};
            } else if (op == Op::OpCompositeInsert) {
                if (length != 5 || lanes <= 1)
                    return std::unexpected("unsupported nested uint32 composite insertion");
                const auto index = op_ops[4];
                if (index >= lanes)
                    return std::unexpected("uint32 composite insertion index is out of range");
                for (std::uint32_t lane = 0; lane < lanes; ++lane)
                    values.push_back(lane == index ? uint_component(op_ops[2], 0)
                                                   : uint_component(op_ops[3], lane));
            } else if (op == Op::OpVectorShuffle) {
                if (length < lanes + 4)
                    return std::unexpected("unsupported uint32 vector shuffle shape");
                const auto first_lanes = logical_value_lanes(compiler.ir, op_ops[2]);
                const auto second_lanes = logical_value_lanes(compiler.ir, op_ops[3]);
                for (std::uint32_t lane = 0; lane < lanes; ++lane) {
                    const auto selector = op_ops[lane + 4];
                    if (selector == 0xffffffffU)
                        values.push_back("vec2(0.0)");
                    else if (selector < first_lanes)
                        values.push_back(uint_component(op_ops[2], selector));
                    else if (selector - first_lanes < second_lanes)
                        values.push_back(uint_component(op_ops[3], selector - first_lanes));
                    else
                        return std::unexpected("uint32 vector shuffle selector is out of range");
                }
            } else {
                return std::unexpected("unsupported uint32 vector operation");
            }
            compiler.emit_op(op_result_type,
                op_result_id,
                make_uint_result(compiler.ir, op_result_type, values),
                false);
            return {};
        };

        switch (opcode) {
            case Op::OpCopyObject:
                if (!result_is_uint) break;
                compiler.emit_op(result_type, result_id, compiler.to_expression(ops[2]), true);
                return true;
            case Op::OpIAdd:
                emit_pair_op(result_type, result_id, "g_u_add", ops[2], ops[3], false);
                return true;
            case Op::OpISub:
                emit_pair_op(result_type, result_id, "g_u_sub", ops[2], ops[3], false);
                return true;
            case Op::OpIMul:
                emit_pair_op(result_type, result_id, "g_u_mul", ops[2], ops[3], false);
                return true;
            case Op::OpBitwiseAnd:
                emit_pair_op(result_type, result_id, "g_u_and", ops[2], ops[3], false);
                return true;
            case Op::OpBitwiseOr:
                emit_pair_op(result_type, result_id, "g_u_or", ops[2], ops[3], false);
                return true;
            case Op::OpBitwiseXor:
                emit_pair_op(result_type, result_id, "g_u_xor", ops[2], ops[3], false);
                return true;
            case Op::OpNot:
                emit_pair_op(result_type, result_id, "g_u_not", ops[2], std::nullopt, true);
                return true;
            case Op::OpShiftLeftLogical:
                emit_pair_op(result_type, result_id, "g_u_shl", ops[2], ops[3], false);
                return true;
            case Op::OpShiftRightLogical:
                emit_pair_op(result_type, result_id, "g_u_shr", ops[2], ops[3], false);
                return true;
            case Op::OpShiftRightArithmetic:
                emit_pair_op(result_type, result_id, "g_u_sar", ops[2], ops[3], false);
                return true;
            case Op::OpIEqual:
                emit_compare_op(result_type, result_id, "g_u_eq", ops[2], ops[3]);
                return true;
            case Op::OpINotEqual:
                emit_compare_op(result_type, result_id, "g_u_ne", ops[2], ops[3]);
                return true;
            case Op::OpULessThan:
                emit_compare_op(result_type, result_id, "g_u_lt", ops[2], ops[3]);
                return true;
            case Op::OpULessThanEqual:
                emit_compare_op(result_type, result_id, "g_u_le", ops[2], ops[3]);
                return true;
            case Op::OpUGreaterThan:
                emit_compare_op(result_type, result_id, "g_u_gt", ops[2], ops[3]);
                return true;
            case Op::OpUGreaterThanEqual:
                emit_compare_op(result_type, result_id, "g_u_ge", ops[2], ops[3]);
                return true;
            case Op::OpUConvert:
            case Op::OpSConvert:
            case Op::OpConvertUToF:
            case Op::OpConvertFToU:
                if (auto lowered = emit_conversion(opcode, result_type, result_id, ops[2]);
                    !lowered)
                    return std::unexpected(lowered.error());
                return true;
            case Op::OpSelect: {
                if (!result_is_uint || instruction.length != 5)
                    return std::unexpected("unsupported uint32 select operation");
                const auto lanes = compiler.get<SPIRType>(result_type).vecsize;
                std::vector<std::string> values;
                values.reserve(lanes);
                for (std::uint32_t lane = 0; lane < lanes; ++lane)
                    values.push_back("(" + ordinary_component(ops[2], lane) + " ? " +
                                     uint_component(ops[3], lane) + " : " +
                                     uint_component(ops[4], lane) + ")");
                compiler.emit_op(result_type,
                    result_id,
                    make_uint_result(compiler.ir, result_type, values),
                    false);
                return true;
            }
            case Op::OpCompositeConstruct:
            case Op::OpCompositeExtract:
            case Op::OpCompositeInsert:
            case Op::OpVectorShuffle:
                if (auto lowered = lower_vector_operation(opcode, ops, instruction.length);
                    !lowered)
                    return std::unexpected(lowered.error());
                return true;
            default:
                break;
        }
        return std::unexpected("uint32 instruction is not supported by GLES2 lowering");
    }

    std::expected<bool, std::string> lower_gles2_uint_bitcast(Gles2CompilerGLSL &compiler,
        std::uint32_t result_type_id,
        std::uint32_t result_id,
        std::uint32_t operand) {
        const auto &target = compiler.get<SPIRType>(result_type_id);
        const auto &source = compiler.expression_type(operand);
        const auto target_uint = is_uint32_type(target);
        const auto source_lanes = uint_lane_count(compiler.ir, source);
        const auto source_uint = source_lanes.has_value();
        if (!target_uint && !source_uint) return false;
        if ((target_uint && source.basetype == SPIRType::Float && !source_uint) ||
            (source_uint && target.basetype == SPIRType::Float))
            return std::unexpected("GLES2 uint32 emulation cannot reinterpret floating-point bits");

        if (target.columns != 1 || target.vecsize > 4 || source.columns != 1 || source.vecsize > 4)
            return std::unexpected("unsupported uint32 bitcast shape in GLES2 emulation");

        // Protected expression accessors are reachable through the lambdas of
        // this friend function only.
        const auto uint_component = [&](std::uint32_t id, std::uint32_t lane) -> std::string {
            const auto *type = logical_value_type(compiler.ir, id);
            const auto lanes = type ? uint_lane_count(compiler.ir, *type) : std::nullopt;
            const auto expression = compiler.to_expression(id);
            if (lanes && *lanes > 1) return "(" + expression + ")[" + std::to_string(lane) + "].xy";
            return expression;
        };
        const auto ordinary_component = [&](std::uint32_t id, std::uint32_t lane) -> std::string {
            const auto *type = logical_value_type(compiler.ir, id);
            if (type && type->vecsize > 1)
                return compiler.to_extract_component_expression(id, lane);
            return compiler.to_expression(id);
        };

        std::vector<std::string> values;
        values.reserve(std::max(target.vecsize, source.vecsize));
        if (target_uint) {
            for (std::uint32_t lane = 0; lane < target.vecsize; ++lane) {
                if (source_uint)
                    values.push_back(uint_component(operand, lane));
                else if (source.basetype == SPIRType::Int && source.width == 32)
                    values.push_back("g_s_to_u(" + ordinary_component(operand, lane) + ")");
                else
                    return std::unexpected("unsupported source type for uint32 bitcast");
            }
            compiler.emit_op(result_type_id,
                result_id,
                make_uint_result(compiler.ir, result_type_id, values),
                false);
            return true;
        }
        if (source_uint && target.basetype == SPIRType::Int && target.width == 32) {
            for (std::uint32_t lane = 0; lane < source_lanes; ++lane)
                values.push_back("g_u_to_s(" + uint_component(operand, lane) + ")");
        } else {
            return std::unexpected("unsupported destination type for uint32 bitcast");
        }
        compiler.emit_op(result_type_id, result_id, make_vector_result(target, values), false);
        return true;
    }

    std::expected<void, std::string> emit_gles2_uint_prelude(Gles2CompilerGLSL &compiler) {
        bool needed = false;
        for (const auto function_id : compiler.ir.ids_for_type[spirv_cross::TypeFunction]) {
            const auto *function = compiler.maybe_get<spirv_cross::SPIRFunction>(function_id);
            if (!function) continue;
            for (const auto block_id : function->blocks) {
                const auto *block = compiler.maybe_get<spirv_cross::SPIRBlock>(block_id);
                if (!block) continue;
                for (const auto &instruction : block->ops) {
                    if (!uses_logical_uint(compiler.ir, instruction)) continue;
                    const auto *ops = compiler.stream(instruction);
                    const auto opcode = ops ? static_cast<Op>(instruction.op) : static_cast<Op>(0);
                    if (opcode != Op::OpLoad && opcode != Op::OpCopyObject) {
                        needed = true;
                        break;
                    }
                }
                if (needed) break;
            }
            if (needed) break;
        }
        if (!needed) return {};
        if (!compiler.emulate_uint32_) return std::unexpected(uint_precision_decline);

        const std::string helpers = R"GLSL(precision highp float;

highp vec2 g_u_add(highp vec2 a, highp vec2 b) {
    highp float lo = a.x + b.x;
    highp float carry = floor(lo / 65536.0);
    return vec2(mod(lo, 65536.0), mod(a.y + b.y + carry, 65536.0));
}
highp vec2 g_u_sub(highp vec2 a, highp vec2 b) {
    highp float borrow = (a.x < b.x) ? 1.0 : 0.0;
    return vec2(a.x - b.x + borrow * 65536.0, mod(a.y - b.y - borrow, 65536.0));
}
highp vec2 g_u_mul16(highp float a, highp float b) {
    highp float a0 = mod(a, 256.0);
    highp float a1 = floor(a / 256.0);
    highp float b0 = mod(b, 256.0);
    highp float b1 = floor(b / 256.0);
    highp float p0 = a0 * b0;
    highp float p1 = a0 * b1 + a1 * b0;
    highp float p2 = a1 * b1;
    highp float low_carry = floor(p0 / 256.0) + mod(p1, 256.0);
    highp float lo = mod(p0, 256.0) + mod(low_carry, 256.0) * 256.0;
    highp float hi = mod(p2 + floor(p1 / 256.0) + floor(low_carry / 256.0), 65536.0);
    return vec2(lo, hi);
}
highp vec2 g_u_mul(highp vec2 a, highp vec2 b) {
    highp vec2 p = g_u_mul16(a.x, b.x);
    highp vec2 q = g_u_mul16(a.x, b.y);
    highp vec2 r = g_u_mul16(a.y, b.x);
    return vec2(p.x, mod(p.y + q.x + r.x, 65536.0));
}
highp float g_u_bit16(highp float a, highp float b, highp float mode) {
    highp float result = 0.0;
    highp float place = 1.0;
    for (int i = 0; i < 16; ++i) {
        highp float x = mod(a, 2.0);
        highp float y = mod(b, 2.0);
        highp float bit_value = mode < 0.5 ? x * y :
            (mode < 1.5 ? 1.0 - (1.0 - x) * (1.0 - y) : abs(x - y));
        result += bit_value * place;
        place *= 2.0;
        a = floor(a * 0.5);
        b = floor(b * 0.5);
    }
    return result;
}
highp vec2 g_u_and(highp vec2 a, highp vec2 b) { return vec2(g_u_bit16(a.x, b.x, 0.0), g_u_bit16(a.y, b.y, 0.0)); }
highp vec2 g_u_or(highp vec2 a, highp vec2 b) { return vec2(g_u_bit16(a.x, b.x, 1.0), g_u_bit16(a.y, b.y, 1.0)); }
highp vec2 g_u_xor(highp vec2 a, highp vec2 b) { return vec2(g_u_bit16(a.x, b.x, 2.0), g_u_bit16(a.y, b.y, 2.0)); }
highp vec2 g_u_not(highp vec2 a) { return vec2(65535.0 - a.x, 65535.0 - a.y); }
highp vec2 g_u_shift(highp vec2 a, highp vec2 count, highp float direction, highp float arithmetic) {
    if (count.y > 0.0 || count.x >= 32.0) {
        if (direction < 0.0 && arithmetic > 0.5 && a.y >= 32768.0) return vec2(0.0, 65535.0);
        return vec2(0.0);
    }
    int n = int(count.x);
    for (int i = 0; i < 32; ++i) {
        if (i < n) {
            if (direction > 0.0) {
                highp float carry = floor(a.x / 32768.0);
                a = vec2(mod(a.x * 2.0, 65536.0), mod(a.y * 2.0 + carry, 65536.0));
            } else {
                highp float carry = mod(a.y, 2.0);
                highp float sign_fill = arithmetic > 0.5 && a.y >= 32768.0 ? 32768.0 : 0.0;
                a = vec2(floor(a.x / 2.0) + carry * 32768.0, floor(a.y / 2.0) + sign_fill);
            }
        }
    }
    return a;
}
highp vec2 g_u_shl(highp vec2 a, highp vec2 n) { return g_u_shift(a, n, 1.0, 0.0); }
highp vec2 g_u_shr(highp vec2 a, highp vec2 n) { return g_u_shift(a, n, -1.0, 0.0); }
highp vec2 g_u_sar(highp vec2 a, highp vec2 n) { return g_u_shift(a, n, -1.0, 1.0); }
bool g_u_eq(highp vec2 a, highp vec2 b) { return a.x == b.x && a.y == b.y; }
bool g_u_ne(highp vec2 a, highp vec2 b) { return a.x != b.x || a.y != b.y; }
bool g_u_lt(highp vec2 a, highp vec2 b) { return a.y < b.y || (a.y == b.y && a.x < b.x); }
bool g_u_le(highp vec2 a, highp vec2 b) { return g_u_lt(a, b) || g_u_eq(a, b); }
bool g_u_gt(highp vec2 a, highp vec2 b) { return g_u_lt(b, a); }
bool g_u_ge(highp vec2 a, highp vec2 b) { return g_u_le(b, a); }
highp float g_u_to_f(highp vec2 a) { return a.x + a.y * 65536.0; }
highp vec2 g_f_to_u(highp float value) {
    highp float v = floor(max(value, 0.0));
    highp float hi = floor(v / 65536.0);
    return vec2(v - hi * 65536.0, mod(hi, 65536.0));
}
highp vec2 g_s_to_u(highp int value) {
    highp int hi = value / 65536;
    highp int lo = value - hi * 65536;
    if (lo < 0) { lo += 65536; hi -= 1; }
    return vec2(float(lo), float(hi < 0 ? hi + 65536 : hi));
}
highp int g_u_to_s(highp vec2 value) {
    highp int lo = int(value.x);
    highp int hi = int(value.y);
    if (hi >= 32768) return (hi - 65536) * 65536 + lo;
    return hi * 65536 + lo;
}
)GLSL";
        if (std::find(compiler.header_lines.begin(), compiler.header_lines.end(), helpers) ==
            compiler.header_lines.end())
            compiler.header_lines.push_back(helpers);
        return {};
    }

    std::expected<void, std::string> collect_gles2_uint_resources(
        Gles2CompilerGLSL &compiler, Gles2Reflection &reflection) {
        const auto resources = compiler.get_shader_resources();
        for (const auto &resource : resources.gl_plain_uniforms) {
            const auto &type = compiler.get_type(resource.base_type_id);
            if (!is_uint32_type(type)) continue;
            const auto name =
                resource.name.empty() ? compiler.get_fallback_name(resource.id) : resource.name;
            auto found = std::find_if(reflection.uniforms.begin(),
                reflection.uniforms.end(),
                [&](const Gles2Uniform &uniform) { return uniform.name == name; });
            if (found == reflection.uniforms.end())
                return std::unexpected("uint32 uniform is missing from GLES2 reflection");
            found->type = Gles2ScalarType::UnsignedInteger;
            found->role = Gles2UniformRole::LoweredUint32;
            found->source = name;
        }
        return {};
    }
}  // namespace hyprimate::shader
