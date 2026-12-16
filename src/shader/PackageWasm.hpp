#pragma once

#include <array>
#include <expected>
#include <memory>
#include <optional>
#include <string>

#include "../wasm/WasmRuntime.hpp"
#include "Package.hpp"

namespace hyprimate::shader {
    struct PreparedPackageWasm {
        std::shared_ptr<wasm::Module> module;
        std::array<unsigned, MAX_PASSES> pass_exports{};
        std::optional<unsigned> capture_export;
    };

    // The package must already have passed validate_package. An empty
    // package.wasm yields an empty record (no module).
    std::expected<PreparedPackageWasm, std::string> prepare_package_wasm(const Package &package);
}  // namespace hyprimate::shader
