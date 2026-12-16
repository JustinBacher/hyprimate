// Offline semantic validator for hyprimate-validate.
// Uses production-generated sources and glslang parse/link only.
// No EGL/GLES context, no SPIR-V rules, no effect execution.
#include <cstdio>
#include <string>
#include <string_view>

#include "OfflineShaders.hpp"
#include "shader/Package.hpp"
#include "shader/PackageWasm.hpp"

namespace {
    using namespace hyprimate;

    bool parse_backend(std::string_view arg, sdk::Route &route) {
        if (arg == "auto")
            route = sdk::Route::Auto;
        else if (arg == "native")
            route = sdk::Route::Native;
        else if (arg == "slibs")
            route = sdk::Route::Slibs;
        else
            return false;
        return true;
    }
}  // namespace

int main(int argc, char **argv) {
    if (argc < 2 || argc > 3) {
        std::fprintf(stderr, "usage: %s effect.json [auto|native|slibs]\n", argv[0]);
        return 2;
    }

    sdk::Route route = sdk::Route::Auto;
    if (argc == 3) {
        if (!parse_backend(argv[2], route)) {
            std::fprintf(stderr, "invalid backend\n");
            return 2;
        }
    }

    // Parse and validate package JSON
    auto package = shader::load_package(argv[1]);
    if (!package) {
        std::fprintf(stderr, "error: package: %s\n", package.error().c_str());
        return 1;
    }

    // Resolve parameter values (no overrides in CLI)
    auto values = shader::parameter_values(*package);
    if (!values) {
        std::fprintf(stderr, "error: parameters: %s\n", values.error().c_str());
        return 1;
    }

    // Offline semantic validation: glslang parse/link on production-generated sources
    auto report = sdk::validate_offline(*package, route);
    if (!report) {
        std::fprintf(stderr, "error: validate: %s\n", report.error().c_str());
        return 1;
    }

    // WASM module preparation proof (production path, no guest memory retained)
    auto prepared = shader::prepare_package_wasm(*package);
    if (!prepared) {
        std::fprintf(stderr, "error: wasm: %s\n", prepared.error().c_str());
        return 1;
    }

    // Emit validation report
    const auto &r = *report;
    std::printf("raster_programs=%zu slibs_kernels=%zu native_kernels=%zu feedback_proofs=%zu",
        r.raster_programs,
        r.slibs_kernels,
        r.native_kernels,
        r.feedback_proofs);
    if (!r.notes.empty()) {
        std::printf(" notes=");
        for (size_t i = 0; i < r.notes.size(); ++i) {
            if (i) std::printf(";");
            std::printf("%s", r.notes[i].c_str());
        }
    }
    std::printf("\n");

    // WASM preparation result
    if (prepared->module) {
        std::printf("wasm: module prepared (%zu pass exports)\n", prepared->pass_exports.size());
    } else {
        std::printf("wasm: no module (empty package.wasm)\n");
    }

    std::printf(
        "PASS: package parsed, validated and prepared; shaders passed offline glslang parse/link; "
        "no EGL/GLES context, guest stages and draws not executed\n");
    return 0;
}