#include <span>
#include <utility>

#include "PackageWasm.hpp"

namespace hyprimate::shader {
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
        const auto import_profile =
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
                import_profile,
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
}  // namespace hyprimate::shader
