#include <bit>
#include <cmath>
#include <cstdint>
#include <span>
#include <utility>

#include "PackageWasm.hpp"

namespace hyprimate::shader {
    namespace {
        static_assert(sizeof(HyprimateParameterV1) == wasm::PARAMETER_BYTES);

        std::uint32_t type_code(ValueType type) {
            switch (type) {
                case ValueType::Float:
                    return HyprimateFloat;
                case ValueType::Int:
                    return HyprimateInt;
                case ValueType::Bool:
                    return HyprimateBool;
                case ValueType::Vec2:
                    return HyprimateVeC2;
                case ValueType::Vec3:
                    return HyprimateVeC3;
                case ValueType::Vec4:
                    return HyprimateVeC4;
            }
            std::unreachable();
        }

        unsigned lanes(ValueType type) {
            switch (type) {
                case ValueType::Vec2:
                    return 2;
                case ValueType::Vec3:
                    return 3;
                case ValueType::Vec4:
                    return 4;
                default:
                    return 1;
            }
        }

        HyprimateParameterV1 encode(const Value &value) {
            HyprimateParameterV1 wire{.type = type_code(value.type), .reserved = 0, .words = {}};
            if (value.type == ValueType::Int || value.type == ValueType::Bool)
                wire.words[0] = std::bit_cast<std::uint32_t>(value.integer);
            else
                for (unsigned i = 0; i < lanes(value.type); ++i)
                    wire.words[i] = std::bit_cast<std::uint32_t>(value.numbers[i]);
            return wire;
        }

        bool decode(const HyprimateParameterV1 &wire, const Parameter &parameter, Value &value) {
            const auto type = parameter.initial.type;
            if (wire.type != type_code(type) || wire.reserved != 0) return false;
            const auto n = lanes(type);
            for (unsigned i = n; i < 4; ++i)
                if (wire.words[i] != 0) return false;
            const auto inRange = [&](double x) {
                return std::isfinite(x) && x >= parameter.minimum && x <= parameter.maximum;
            };
            Value result{.type = type};
            if (type == ValueType::Int || type == ValueType::Bool) {
                result.integer = std::bit_cast<std::int32_t>(wire.words[0]);
                if (type == ValueType::Bool ? (result.integer != 0 && result.integer != 1)
                                            : !inRange(result.integer))
                    return false;
            } else {
                for (unsigned i = 0; i < n; ++i) {
                    result.numbers[i] = std::bit_cast<float>(wire.words[i]);
                    if (!inRange(result.numbers[i])) return false;
                }
            }
            value = result;
            return true;
        }
    }  // namespace

    std::expected<PreparedPackageWasm, std::string> prepare_package_wasm(const Package &package) {
        PreparedPackageWasm prepared;
        if (package.wasm.empty()) return prepared;
        prepared.module = std::make_shared<wasm::Module>();
        std::array<std::string_view, MAX_PASSES + 1> exports{};
        unsigned count = 0;
        for (std::size_t i = 0; i < package.passes.size(); ++i) {
            if (package.passes[i].cpu.empty()) continue;
            prepared.pass_exports[i] = count;
            exports[count++] = package.passes[i].cpu;
        }
        if (package.window_lifecycle && package.window_lifecycle->capture_projection) {
            prepared.capture_export = count;
            exports[count++] = package.window_lifecycle->capture_projection->project;
        }
        const auto importProfile =
            package.window_lifecycle
                ? (package.window_lifecycle->worker_version == 3
                          ? (package.window_lifecycle->worker_obstacles
                                    ? wasm::ImportProfile::WindowWorkerV3Obstacles
                                    : wasm::ImportProfile::WindowWorkerV3)
                      : package.window_lifecycle->worker_version == 2
                          ? wasm::ImportProfile::WindowWorkerResizeV2
                      : package.window_lifecycle->worker_version
                          ? wasm::ImportProfile::WindowWorkerV1
                      : package.window_lifecycle->handoff_bytes
                          ? (package.window_lifecycle->edge_sides
                                    ? wasm::ImportProfile::WindowLifecycleHandoffEdgeSidesV1
                                    : wasm::ImportProfile::WindowLifecycleHandoffV1)
                      : package.window_lifecycle->edge_sides
                          ? wasm::ImportProfile::WindowLifecycleEdgeSidesV1
                          : wasm::ImportProfile::WindowLifecycleV1)
                : wasm::ImportProfile::Legacy;
        if (auto ready = prepared.module->prepare(std::as_bytes(std::span(package.wasm)),
                {exports.data(), count},
                importProfile,
                !package.continuations.empty());
            !ready)
            return std::unexpected{"WASM module: " + ready.error()};
        if (prepared.capture_export) {
            const auto maximum = prepared.module->declared_max_memory_bytes();
            if (!maximum || *maximum > 16ULL * 1024 * 1024)
                return std::unexpected{
                    std::string{"capture WASM memory must declare a maximum of at most 16 MiB"}};
        }
        return prepared;
    }

    HyprimateParameterV1 encode_window_parameter(const Value &value) {
        return encode(value);
    }

    bool decode_window_parameter(
        const HyprimateParameterV1 &wire, const Parameter &parameter, Value &value) {
        return decode(wire, parameter, value);
    }

    std::size_t window_worker_output_specs(
        const Package &package, std::span<wasm::WorkerOutputSpec, wasm::WORKER_MAX_OUTPUTS> specs) {
        const auto &outputs = package.passes[package.window_lifecycle->project_pass()].outputs;
        for (std::size_t i = 0; i < outputs.size(); ++i) {
            const auto ref = outputs[i];
            if (ref.kind == ResourceKind::MeshIndices) {
                const auto &mesh = package.meshes[ref.index];
                const auto &stream = *mesh.index_stream;
                specs[i] = {stream.format == IndexFormat::U16 ? wasm::WorkerOutputFormat::U16
                                                              : wasm::WorkerOutputFormat::U32,
                    static_cast<std::uint32_t>(stream.bytes()),
                    mesh.count};
            } else {
                specs[i] = {wasm::WorkerOutputFormat::F32,
                    static_cast<std::uint32_t>(package.buffers[ref.index].bytes),
                    0};
            }
        }
        return outputs.size();
    }
}  // namespace hyprimate::shader
