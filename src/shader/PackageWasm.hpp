#pragma once

#include <array>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "../wasm/WasmRuntime.hpp"
#include "Package.hpp"
#include "hyprimate_wasm_v1.h"

namespace hyprimate::shader {
    struct PreparedPackageWasm {
        std::shared_ptr<wasm::Module> module;
        std::array<unsigned, MAX_PASSES> pass_exports{};
        std::optional<unsigned> capture_export;
    };

    // The package must already have passed validate_package. An empty
    // package.wasm yields an empty record (no module).
    std::expected<PreparedPackageWasm, std::string> prepare_package_wasm(const Package &package);

    // Typed window-ABI parameter wire form, shared by the GL and package-only paths.
    HyprimateParameterV1 encode_window_parameter(const Value &value);
    bool decode_window_parameter(
        const HyprimateParameterV1 &wire, const Parameter &parameter, Value &value);

    // Writes the project-pass worker output specs and returns how many were written. The
    // package must have passed validate_package and declare window_lifecycle.
    std::size_t window_worker_output_specs(
        const Package &package, std::span<wasm::WorkerOutputSpec, wasm::WORKER_MAX_OUTPUTS> specs);
}  // namespace hyprimate::shader
