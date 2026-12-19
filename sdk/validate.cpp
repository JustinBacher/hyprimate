// Offline semantic validator for hyprimate-validate.
// Uses production-generated sources and glslang parse/link only.
// No EGL/GLES context, no effect execution. --spirv adds the explicit
// SPIR-V emission step on the same sources; --capabilities prints the
// machine-readable GLES2 capability report.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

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

    std::string route_name(sdk::Route route) {
        switch (route) {
            case sdk::Route::Auto:
                return "auto";
            case sdk::Route::Native:
                return "native";
            case sdk::Route::Slibs:
                return "slibs";
        }
        return "auto";
    }

    const char *stage_language_name(sdk::OfflineStage::Language language) {
        switch (language) {
            case sdk::OfflineStage::Language::Vertex:
                return "vertex";
            case sdk::OfflineStage::Language::Fragment:
                return "fragment";
            case sdk::OfflineStage::Language::Compute:
                return "compute";
        }
        return "unknown";
    }

    // Minimal JSON string escaping: manifest paths and pass names are ASCII
    // in practice, but escape every control character regardless.
    std::string json_escape(std::string_view text) {
        std::string out;
        out.reserve(text.size() + 8);
        for (const char c : text) {
            switch (c) {
                case '"':
                    out += "\\\"";
                    break;
                case '\\':
                    out += "\\\\";
                    break;
                case '\b':
                    out += "\\b";
                    break;
                case '\f':
                    out += "\\f";
                    break;
                case '\n':
                    out += "\\n";
                    break;
                case '\r':
                    out += "\\r";
                    break;
                case '\t':
                    out += "\\t";
                    break;
                default:
                    if (static_cast<unsigned char>(c) < 0x20) {
                        static constexpr char hex[] = "0123456789abcdef";
                        out += "\\u00";
                        out += hex[static_cast<unsigned char>(c) >> 4];
                        out += hex[static_cast<unsigned char>(c) & 0xF];
                    } else {
                        out += c;
                    }
            }
        }
        return out;
    }
}  // namespace

int main(int argc, char **argv) {
    const char *usage = "usage: %s [--spirv] [--capabilities] effect.json [auto|native|slibs]\n";
    std::string_view manifest;
    bool manifest_given = false;
    sdk::Route route = sdk::Route::Auto;
    bool route_given = false;
    bool spirv = false;
    bool capabilities = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--spirv") {
            spirv = true;
        } else if (arg == "--capabilities") {
            capabilities = true;
        } else if (!manifest_given) {
            manifest = arg;
            manifest_given = true;
        } else if (!route_given && parse_backend(arg, route)) {
            route_given = true;
        } else {
            std::fprintf(stderr, usage, argv[0]);
            return 2;
        }
    }
    if (!manifest_given) {
        std::fprintf(stderr, usage, argv[0]);
        return 2;
    }

    // Parse and validate package JSON
    auto package = shader::load_package(std::string(manifest));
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

    std::vector<sdk::OfflineStage> stages;
    if (capabilities || spirv) stages = sdk::offline_stages(*package, route);

    if (capabilities) {
        const auto found = sdk::offline_capabilities(stages);
        std::printf("{\n");
        std::printf("  \"package\": \"%s\",\n", json_escape(manifest).c_str());
        std::printf("  \"route\": \"%s\",\n", route_name(route).c_str());
        std::printf("  \"stages\": [\n");
        for (std::size_t i = 0; i < stages.size(); ++i) {
            const auto &stage = stages[i];
            const auto &cap = found[i];
            std::printf(
                "    {\"pass\": \"%s\", \"pass_index\": %zu, \"route\": \"%s\", "
                "\"stage\": \"%s\", \"origin\": \"%s\", \"features\": [",
                json_escape(stage.pass).c_str(),
                stage.pass_index,
                json_escape(stage.route).c_str(),
                stage_language_name(stage.language),
                json_escape(stage.origin).c_str());
            for (std::size_t f = 0; f < cap.features.size(); ++f)
                std::printf("%s\"%s\"", f ? ", " : "", cap.features[f].c_str());
            std::printf("]");
            if (!cap.error.empty())
                std::printf(", \"error\": \"%s\"", json_escape(cap.error).c_str());
            std::printf("}%s\n", i + 1 == stages.size() ? "" : ",");
        }
        std::printf("  ],\n");
        std::printf("  \"counts\": {\"stages\": %zu", stages.size());
        for (const std::string_view key : {"bitwise",
                 "compute",
                 "flat_varying",
                 "gl_vertex_id",
                 "mrt",
                 "texel_fetch",
                 "texture_3d",
                 "texture_size",
                 "transform_feedback",
                 "uint"}) {
            std::size_t count = 0;
            for (const auto &cap : found)
                if (std::ranges::find(cap.features, key) != cap.features.end()) ++count;
            if (count)
                std::printf(", \"%.*s\": %zu", static_cast<int>(key.size()), key.data(), count);
        }
        std::printf("}\n}\n");
    }

    if (spirv) {
        auto compiled = sdk::compile_offline_spirv(stages);
        if (!compiled) {
            std::fprintf(stderr, "error: spirv: %s\n", compiled.error().c_str());
            return 1;
        }
        std::size_t emitted = 0;
        std::size_t unsupported = 0;
        std::uint64_t words = 0;
        for (std::size_t i = 0; i < stages.size(); ++i) {
            const auto &stage = stages[i];
            const auto &result = (*compiled)[i];
            if (result.words.empty()) {
                ++unsupported;
                std::printf("spirv: %s/%s pass '%s' #%zu unsupported: %s\n",
                    stage_language_name(stage.language),
                    stage.route.c_str(),
                    stage.pass.c_str(),
                    stage.pass_index,
                    result.unsupported.c_str());
            } else {
                ++emitted;
                words += result.words.size();
                std::printf("spirv: %s/%s pass '%s' #%zu emitted %zu words\n",
                    stage_language_name(stage.language),
                    stage.route.c_str(),
                    stage.pass.c_str(),
                    stage.pass_index,
                    result.words.size());
            }
        }
        std::printf("spirv: stages=%zu emitted=%zu unsupported=%zu words=%llu\n",
            stages.size(),
            emitted,
            unsupported,
            static_cast<unsigned long long>(words));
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