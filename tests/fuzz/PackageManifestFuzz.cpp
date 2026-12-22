// libFuzzer harness for the shader package manifest boundary
// (src/shader/Package.cpp): raw JSON syntax, nesting/size limits, schema and
// the package-relative asset path policy, exercised through the real
// hyprimate::shader::load_package entry point.
//
// libFuzzer drives one process serially, so a single process-private scratch
// package is created once (function-static RAII owner below): its fixed
// sibling assets are written on first use and only effect.json is rewritten
// per input. The scratch directory is removed when the process exits.
// Infrastructure failures (cannot create the directory or write a file) abort
// loudly instead of silently skipping the parser, so a broken fuzz setup
// fails the smoke run rather than reporting empty coverage as success.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

#include "shader/Package.hpp"

namespace {
    // Mirror the production bound in read_manifest()/parse() so an oversized
    // input is refused before it touches disk. Inputs at the bound still go
    // through the real parser, which applies the same limit.
    constexpr std::size_t K_MAX_MANIFEST_BYTES = 65536;
    constexpr std::string_view K_FRAGMENT_BODY =
        "layout(location=0) out vec4 color; void main() { "
        "color=hypr_sample_source(hypr_uv); }\n";
    constexpr std::string_view K_VERTEX_BODY =
        "out vec2 hypr_uv; out vec4 nextPosition; void main() { hypr_uv=vec2(0.0); "
        "nextPosition=vec4(0.0); gl_Position=vec4(0.0); }\n";
    constexpr std::string_view K_HELPER_BODY = "float fuzz_helper(float x) { return x * x; }\n";
    // A valid empty WASM module: magic + version, no sections.
    constexpr char K_EMPTY_MODULE[] = {'\0', 'a', 's', 'm', '\x01', '\0', '\0', '\0'};
    // Known-good 1x1 RGBA PNG (8-bit, single red pixel row).
    constexpr unsigned char K_TINY_PNG[] = {0x89,
        0x50,
        0x4E,
        0x47,
        0x0D,
        0x0A,
        0x1A,
        0x0A,
        0x00,
        0x00,
        0x00,
        0x0D,
        0x49,
        0x48,
        0x44,
        0x52,
        0x00,
        0x00,
        0x00,
        0x01,
        0x00,
        0x00,
        0x00,
        0x01,
        0x08,
        0x06,
        0x00,
        0x00,
        0x00,
        0x1F,
        0x15,
        0xC4,
        0x89,
        0x00,
        0x00,
        0x00,
        0x0D,
        0x49,
        0x44,
        0x41,
        0x54,
        0x78,
        0x9C,
        0x63,
        0xF8,
        0xEF,
        0xC0,
        0xF0,
        0x1F,
        0x00,
        0x05,
        0xC0,
        0x02,
        0x3F,
        0x2A,
        0x8E,
        0xB8,
        0x8D,
        0x00,
        0x00,
        0x00,
        0x00,
        0x49,
        0x45,
        0x4E,
        0x44,
        0xAE,
        0x42,
        0x60,
        0x82};

    [[noreturn]] void fail_infrastructure(const char *what) {
        std::fprintf(stderr, "PackageManifestFuzz: infrastructure failure: %s\n", what);
        std::fflush(stderr);
        std::abort();
    }

    void write_file_or_fail(
        const std::filesystem::path &path, std::string_view bytes, const char *what) {
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        if (!stream) fail_infrastructure(what);
        stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        stream.close();
        if (!stream) fail_infrastructure(what);
    }

    void write_assets_or_fail(const std::filesystem::path &directory) {
        std::error_code error;
        if (!std::filesystem::create_directory(directory / "assets", error) || error)
            fail_infrastructure("create assets directory");
        const std::string_view png(reinterpret_cast<const char *>(K_TINY_PNG), sizeof(K_TINY_PNG));
        const std::string_view module(K_EMPTY_MODULE, sizeof(K_EMPTY_MODULE));
        write_file_or_fail(directory / "simple.frag", K_FRAGMENT_BODY, "write simple.frag");
        write_file_or_fail(directory / "custom.vert", K_VERTEX_BODY, "write custom.vert");
        write_file_or_fail(directory / "helpers.glsl", K_HELPER_BODY, "write helpers.glsl");
        write_file_or_fail(directory / "guest.wasm", module, "write guest.wasm");
        write_file_or_fail(directory / "art.png", png, "write art.png");
        write_file_or_fail(
            directory / "assets" / "nested.frag", K_FRAGMENT_BODY, "write assets/nested.frag");
        write_file_or_fail(directory / "assets" / "art.png", png, "write assets/art.png");
    }

    // The one scratch package for this fuzz process. Construction (first
    // in-bound input) creates the unique mkdtemp directory and its fixed
    // assets; destruction at process exit removes the whole tree.
    struct ScratchPackage {
        std::filesystem::path directory;

        ScratchPackage() {
            std::error_code error;
            const auto base = std::filesystem::temp_directory_path(error);
            if (error) fail_infrastructure("locate temporary directory");
            auto pattern = (base / "hyprimate-package-manifest-fuzz-XXXXXX").string();
            char *result = ::mkdtemp(pattern.data());
            if (!result) fail_infrastructure("create scratch directory");
            directory = result;
            write_assets_or_fail(directory);
        }
        ScratchPackage(const ScratchPackage &) = delete;
        ScratchPackage &operator=(const ScratchPackage &) = delete;
        ScratchPackage(ScratchPackage &&) = delete;
        ScratchPackage &operator=(ScratchPackage &&) = delete;
        ~ScratchPackage() {
            if (!directory.empty()) {
                std::error_code error;
                std::filesystem::remove_all(directory, error);
            }
        }
    };
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    // Bound first: oversized inputs never reach the filesystem. Empty inputs
    // still go through the real loader.
    if (size > K_MAX_MANIFEST_BYTES || (!data && size != 0)) return 0;
    // One process-private scratch package per fuzz process (libFuzzer is
    // serial per process): assets are created once, effect.json is the only
    // file rewritten per iteration.
    static const ScratchPackage scratch;
    const std::uint8_t empty_input = 0;
    const std::uint8_t *input = data ? data : &empty_input;
    const auto manifest = scratch.directory / "effect.json";
    write_file_or_fail(
        manifest, {reinterpret_cast<const char *>(input), size}, "write effect.json");
    // Accept and reject are both interesting outcomes: the parser must return
    // an expected either way and may only read inside the scratch package.
    const auto package = hyprimate::shader::load_package(manifest.string());
    (void)package;
    return 0;
}
