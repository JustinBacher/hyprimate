// Sidecar ABI tests: loads the built libhyprimate-gles2-compat.so through the
// host loader from an explicit path. The single-stage cases compile GLSL to
// SPIR-V with glslang (like the other GLES2 tests); the paired-source cases
// author an ESSL 300 es pair with the production recipe and let the sidecar's
// frontend compile it. The loader under test itself has no glslang/SPIRV-Cross
// dependency. argv[1] is the sidecar library; argv[2] (or HYPRIMATE_EFFECTS_DIR)
// is the effects root for the authored Fade pair.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <dlfcn.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "gl/Gles2Sidecar.h"
#include "gl/Gles2SidecarLoader.hpp"
#include "shader/Package.hpp"

namespace {
    using hyprimate::shader::Gles2SidecarBindingKind;
    using hyprimate::shader::Gles2SidecarLoader;
    using hyprimate::shader::Gles2SidecarOutcome;
    using hyprimate::shader::Gles2SidecarPackedFieldBinding;
    using hyprimate::shader::Gles2SidecarRequest;
    using hyprimate::shader::Gles2SidecarSourceRequest;
    using hyprimate::shader::Gles2SidecarStage;
    using hyprimate::shader::Gles2SidecarStatus;
    using hyprimate::shader::Gles2SidecarVolumeBinding;
    using hyprimate::shader::load_package;
    using hyprimate::shader::Package;
    using hyprimate::shader::raster_sources;
    using hyprimate::shader::validate_package;

    void check(bool condition, std::string_view message) {
        if (!condition) throw std::runtime_error(std::string{message});
    }

    [[nodiscard]] std::vector<std::uint32_t> compile_shader(
        const char *source, EShLanguage language) {
        glslang::TShader shader{language};
        shader.setStrings(&source, 1);
        shader.setEnvInput(glslang::EShSourceGlsl, language, glslang::EShClientOpenGL, 310);
        shader.setEnvClient(glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
        shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
        if (!shader.parse(GetDefaultResources(), 310, ENoProfile, false, false, EShMsgSpvRules))
            throw std::runtime_error(shader.getInfoLog());
        const auto *intermediate = shader.getIntermediate();
        if (!intermediate) throw std::runtime_error("glslang did not produce shader SPIR-V");
        std::vector<std::uint32_t> words;
        glslang::GlslangToSpv(*intermediate, words);
        return words;
    }

    constexpr const char *K_VERTEX_SOURCE = R"(#version 310 es
layout(location = 0) in vec2 position;
layout(location = 0) uniform float gain;
void main() { gl_Position = vec4(position * gain, 0.0, 1.0); }
)";

    constexpr const char *K_DERIVATIVE_FRAGMENT = R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 color;
void main() { color = vec4(dFdx(gl_FragCoord.x), dFdy(gl_FragCoord.y), fwidth(gl_FragCoord.x), 1.0); }
)";

    // A minimal hand-authored ESSL 300 es pair: the frontend trusts sources
    // that open with the generated '#version 300 es' line, and the matched
    // hypr_value varying links cleanly.
    constexpr const char *K_PAIR_VERTEX = R"(#version 300 es
in vec2 hypr_position;
out float hypr_value;
void main() { gl_Position = vec4(hypr_position, 0.0, 1.0); hypr_value = hypr_position.x; }
)";

    constexpr const char *K_PAIR_FRAGMENT = R"(#version 300 es
precision highp float;
in float hypr_value;
out vec4 hypr_color;
void main() { hypr_color = vec4(hypr_value); }
)";

    // The same pair with different fragment bytes: a valid program, a
    // different cache key.
    constexpr std::string_view K_PAIR_FRAGMENT_TOUCH =
        "#version 300 es\nprecision highp float;\nin float hypr_value;\n"
        "out vec4 hypr_color;\nvoid main() { hypr_color = vec4(hypr_value); }\n// touched\n";

    // A hand-authored ESSL 300 es pair whose fragment samples a sampler3D:
    // admitted only when the request pairs the sampler with a volume-atlas
    // binding, and the translation injects the generated atlas helper.
    constexpr std::string_view K_PAIR_FRAGMENT_VOLUME = R"(#version 300 es
precision highp float;
precision highp sampler3D;
in float hypr_value;
uniform sampler3D hypr_volume;
out vec4 hypr_color;
void main() { hypr_color = texture(hypr_volume, vec3(hypr_value, 0.0, 0.0)); }
)";

    // A hand-authored ESSL 300 es pair whose fragment samples a usampler2D:
    // admitted only when the request pairs the sampler with a packed-field
    // binding.
    constexpr std::string_view K_PAIR_FRAGMENT_PACKED = R"(#version 300 es
    precision highp float;
    precision highp usampler2D;
    in float hypr_value;
    uniform usampler2D hypr_packed;
    out vec4 hypr_color;
    void main() { hypr_color = vec4(float(texelFetch(hypr_packed, ivec2(0, 0), 0).x)); }
    )";

    // A consistent binding for a 4x4x2 volume: tiles_per_row x
    // tiles_per_column 4x4 tiles, atlas tiles_per_row*4 by tiles_per_column*4.
    [[nodiscard]] Gles2SidecarVolumeBinding volume_binding(std::string_view sampler_name,
        std::uint32_t tiles_per_row,
        std::uint32_t tiles_per_column,
        hyprimate::gl::Gles2VolumeFilter filter) {
        Gles2SidecarVolumeBinding binding;
        binding.sampler_name = sampler_name;
        binding.volume.width = 4;
        binding.volume.height = 4;
        binding.volume.depth = 2;
        binding.volume.filter = filter;
        binding.volume.wrap = {hyprimate::gl::Gles2VolumeWrap::Repeat,
            hyprimate::gl::Gles2VolumeWrap::Repeat,
            hyprimate::gl::Gles2VolumeWrap::Repeat};
        binding.layout.tiles_per_row = tiles_per_row;
        binding.layout.tiles_per_column = tiles_per_column;
        binding.layout.tiles = tiles_per_row * tiles_per_column;
        binding.layout.atlas_width = tiles_per_row * binding.volume.width;
        binding.layout.atlas_height = tiles_per_column * binding.volume.height;
        return binding;
    }

    // A request against a fully capable GLES 2.0 context snapshot. The caller
    // owns `spirv`; the request only borrows it.
    [[nodiscard]] Gles2SidecarRequest capable_request(
        const std::vector<std::uint32_t> &spirv, Gles2SidecarStage stage) {
        Gles2SidecarRequest request;
        request.spirv = spirv;
        request.stage = stage;
        request.pass = "scene";
        request.source = stage == Gles2SidecarStage::Vertex ? "scene.vert" : "scene.frag";
        request.is_es = true;
        request.major_version = 2;
        request.minor_version = 0;
        request.fragment_highp_float = true;
        request.vertex_uint32_prelude_supported = true;
        request.fragment_uint32_prelude_supported = true;
        request.standard_derivatives_available = true;
        request.shader_texture_lod_available = true;
        request.draw_buffers_available = true;
        return request;
    }

    // A paired-source request against the same fully capable snapshot. The
    // caller owns the ESSL strings; the request only borrows them.
    [[nodiscard]] Gles2SidecarSourceRequest capable_source_request(
        std::string_view vertex, std::string_view fragment) {
        Gles2SidecarSourceRequest request;
        request.vertex_source = vertex;
        request.fragment_source = fragment;
        request.pass = "render";
        request.vertex_label = "pair.vert";
        request.fragment_label = "pair.frag";
        request.is_es = true;
        request.major_version = 2;
        request.minor_version = 0;
        request.fragment_highp_float = true;
        request.vertex_uint32_prelude_supported = true;
        request.fragment_uint32_prelude_supported = true;
        request.standard_derivatives_available = true;
        request.shader_texture_lod_available = true;
        request.draw_buffers_available = true;
        return request;
    }

    [[nodiscard]] std::string sidecar_path_from_arguments(int argc, char **argv) {
        if (argc > 1) return argv[1];
        if (const char *env = std::getenv("HYPRIMATE_GLES2_SIDECAR")) return env;
        throw std::runtime_error(
            "no sidecar path: pass the built libhyprimate-gles2-compat.so as argv[1] "
            "or set HYPRIMATE_GLES2_SIDECAR");
    }

    [[nodiscard]] std::string effects_root_from_arguments(int argc, char **argv) {
        if (argc > 2) return argv[2];
        if (const char *env = std::getenv("HYPRIMATE_EFFECTS_DIR")) return env;
        throw std::runtime_error(
            "no effects root: pass it as argv[2] or set HYPRIMATE_EFFECTS_DIR "
            "(required by the authored Fade pair cases)");
    }

    [[nodiscard]] Package load_fade(const std::string &effects_root) {
        const auto loaded = load_package(effects_root + "/fade/effect.json");
        check(static_cast<bool>(loaded), loaded ? "" : loaded.error().c_str());
        const auto validated = validate_package(*loaded);
        check(static_cast<bool>(validated), validated ? "" : validated.error().c_str());
        check(loaded->passes.size() == 1, "fade declares one render pass");
        return std::move(*loaded);
    }

    // Points $XDG_CACHE_HOME at `dir` for the duration; the sidecar
    // resolves its cache base per call, so each case sees only its own
    // entries.
    struct ScopedCacheEnv {
        std::optional<std::string> previous;

        explicit ScopedCacheEnv(const std::string &dir) {
            if (const char *old = std::getenv("XDG_CACHE_HOME")) previous = old;
            setenv("XDG_CACHE_HOME", dir.c_str(), 1);
        }

        ~ScopedCacheEnv() {
            if (previous)
                setenv("XDG_CACHE_HOME", previous->c_str(), 1);
            else
                unsetenv("XDG_CACHE_HOME");
        }

        ScopedCacheEnv(const ScopedCacheEnv &) = delete;
        ScopedCacheEnv &operator=(const ScopedCacheEnv &) = delete;
    };

    [[nodiscard]] std::string make_temp_cache_dir() {
        char pattern[] = "/tmp/hyprimate-gles2-pair-cache-XXXXXX";
        if (mkdtemp(pattern) == nullptr)
            throw std::runtime_error("mkdtemp failed for the test cache directory");
        return pattern;
    }

    [[nodiscard]] std::vector<std::string> pair_cache_entries(const std::string &dir) {
        std::vector<std::string> found;
        std::error_code error;
        for (const auto &entry : std::filesystem::recursive_directory_iterator(dir, error)) {
            if (error) break;
            if (entry.is_regular_file() && entry.path().extension() == ".bin")
                found.push_back(entry.path().string());
        }
        std::sort(found.begin(), found.end());
        return found;
    }

    [[nodiscard]] std::uint64_t file_inode(const std::string &path) {
        struct stat info{};
        if (stat(path.c_str(), &info) != 0) throw std::runtime_error("cannot stat " + path);
        return static_cast<std::uint64_t>(info.st_ino);
    }

    [[nodiscard]] std::string read_whole_file(const std::string &path) {
        std::ifstream file(path, std::ios::binary);
        if (!file) throw std::runtime_error("cannot read " + path);
        return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }

    void write_whole_file(const std::string &path, const std::string &bytes) {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file) throw std::runtime_error("cannot write " + path);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }

    [[nodiscard]] bool same_outcome(
        const Gles2SidecarOutcome &lhs, const Gles2SidecarOutcome &rhs) {
        return lhs.status == rhs.status && lhs.reason == rhs.reason && lhs.source == rhs.source &&
               lhs.required_extensions == rhs.required_extensions &&
               lhs.bindings.size() == rhs.bindings.size() &&
               std::equal(lhs.bindings.begin(),
                   lhs.bindings.end(),
                   rhs.bindings.begin(),
                   [](const auto &left, const auto &right) {
                       return left.kind == right.kind && left.name == right.name &&
                              left.source == right.source && left.location == right.location &&
                              left.descriptor_set == right.descriptor_set &&
                              left.binding == right.binding &&
                              left.scalar_type == right.scalar_type && left.role == right.role &&
                              left.components == right.components &&
                              left.columns == right.columns && left.array_size == right.array_size;
                   });
    }

    void supported_shader_admitted(const std::string &sidecar_path) {
        const std::vector<std::uint32_t> spirv = compile_shader(K_VERTEX_SOURCE, EShLangVertex);
        Gles2SidecarLoader loader(sidecar_path);
        const auto outcome = loader.translate(capable_request(spirv, Gles2SidecarStage::Vertex));
        check(outcome.status == Gles2SidecarStatus::Admitted,
            outcome.status == Gles2SidecarStatus::Declined ? outcome.reason
            : outcome.status == Gles2SidecarStatus::LibraryAbsent
                ? outcome.reason
                : "the supported shader is admitted");
        check(outcome.source.starts_with("#version 100"), "the admitted translation is ESSL 1.00");
        check(outcome.reason.empty(), "an admitted outcome carries no decline reason");

        bool has_position = false;
        bool has_gain = false;
        for (const auto &binding : outcome.bindings) {
            if (binding.kind == Gles2SidecarBindingKind::Attribute && binding.name == "position" &&
                binding.location == 0 && binding.components == 2)
                has_position = true;
            if (binding.kind == Gles2SidecarBindingKind::Uniform && binding.name == "gain")
                has_gain = true;
        }
        check(has_position,
            "the reflection carries the position attribute with its location and width");
        check(has_gain, "the reflection carries the gain uniform");
    }

    void declined_shader_reason(const std::string &sidecar_path) {
        Gles2SidecarLoader loader(sidecar_path);
        {
            const std::vector<std::uint32_t> spirv =
                compile_shader(K_DERIVATIVE_FRAGMENT, EShLangFragment);
            auto request = capable_request(spirv, Gles2SidecarStage::Fragment);
            request.standard_derivatives_available = false;
            const auto outcome = loader.translate(request);
            check(outcome.status == Gles2SidecarStatus::Declined,
                "an unavailable derivative extension declines the stage");
            check(outcome.reason.find("GL_OES_standard_derivatives") != std::string::npos,
                "the decline names the missing extension exactly");
        }
        {
            const std::vector<std::uint32_t> vertexSpirv =
                compile_shader(K_VERTEX_SOURCE, EShLangVertex);
            auto request = capable_request(vertexSpirv, Gles2SidecarStage::Vertex);
            request.is_es = false;
            const auto outcome = loader.translate(request);
            check(outcome.status == Gles2SidecarStatus::Declined,
                "a non-ES2 context never admits a stage");
            check(outcome.reason == "context is not an OpenGL ES 2.0 context",
                "the context decline is exact");
        }
    }

    void absent_library_declined(const std::string &) {
        const std::vector<std::uint32_t> spirv = compile_shader(K_VERTEX_SOURCE, EShLangVertex);
        Gles2SidecarLoader loader("/nonexistent/libhyprimate-gles2-compat.so");
        const auto outcome = loader.translate(capable_request(spirv, Gles2SidecarStage::Vertex));
        check(outcome.status == Gles2SidecarStatus::LibraryAbsent,
            "a nonexistent sidecar path declines as LibraryAbsent");
        check(outcome.reason.find("cannot open sidecar") != std::string::npos,
            "the load decline names the path");
    }

    void abi_mismatch_declined(const std::string &sidecar_path) {
        const std::vector<std::uint32_t> spirv = compile_shader(K_VERTEX_SOURCE, EShLangVertex);
        // A deliberately wrong host-side version check: the sidecar reports
        // HYPRIMATE_GLES2_ABI_VERSION, the host demands one more.
        Gles2SidecarLoader loader(sidecar_path, HYPRIMATE_GLES2_ABI_VERSION + 1);
        const auto outcome = loader.translate(capable_request(spirv, Gles2SidecarStage::Vertex));
        check(outcome.status == Gles2SidecarStatus::AbiMismatch,
            "a host requiring a newer ABI declines as AbiMismatch");
        check(outcome.reason.find("ABI version") != std::string::npos,
            "the mismatch decline reports both versions");
    }

    void symbol_missing_declined(const std::string &) {
        const std::vector<std::uint32_t> spirv = compile_shader(K_VERTEX_SOURCE, EShLangVertex);
        // Any library without the ABI symbols exercises SymbolMissing; libm is
        // present on every glibc system.
        void *probe = dlopen("libm.so.6", RTLD_LAZY);
        check(probe != nullptr, "libm.so.6 is available for the symbol-missing probe");
        dlclose(probe);
        Gles2SidecarLoader loader("libm.so.6");
        const auto outcome = loader.translate(capable_request(spirv, Gles2SidecarStage::Vertex));
        check(outcome.status == Gles2SidecarStatus::SymbolMissing,
            "a library without the ABI symbols declines as SymbolMissing");
        check(outcome.reason.find("hyprimate_gles2_abi_version") != std::string::npos,
            "the symbol decline names the missing export");
    }

    // The authored Fade production-generated pair translates through the real
    // frontend into a matched ESSL 1.00 pair, and both stages carry reflection.
    void fade_pair_admitted_and_reflected(
        const std::string &sidecar_path, const std::string &effects_root) {
        const std::string dir = make_temp_cache_dir();
        const ScopedCacheEnv env(dir);
        Package package = load_fade(effects_root);
        const auto sources = raster_sources(package, package.passes.front());
        Gles2SidecarLoader loader(sidecar_path);
        const auto [vertex, fragment] =
            loader.translate_sources(capable_source_request(sources.vertex, sources.fragment));

        check(vertex.status == Gles2SidecarStatus::Admitted,
            vertex.status == Gles2SidecarStatus::Declined ? vertex.reason
                                                          : "the vertex stage is admitted");
        check(fragment.status == Gles2SidecarStatus::Admitted,
            fragment.status == Gles2SidecarStatus::Declined ? fragment.reason
                                                            : "the fragment stage is admitted");
        check(vertex.source.starts_with("#version 100"), "the vertex translation is ESSL 1.00");
        check(fragment.source.starts_with("#version 100"), "the fragment translation is ESSL 1.00");
        check(vertex.reason.empty() && fragment.reason.empty(),
            "an admitted pair carries no decline reason");

        // The fragment's texture-size lowering records the exact sampler source
        // name that the v1 binding record omitted, so execution can bind it.
        // The emitted recipe declares other samplers, so do not compare the last
        // reflected sampler to the last synthetic uniform.
        bool has_source_sampler = false;
        bool has_source_texture_size = false;
        for (const auto &binding : fragment.bindings) {
            if (binding.kind == Gles2SidecarBindingKind::Sampler && binding.name == "hypr_source")
                has_source_sampler = true;
            if (binding.kind == Gles2SidecarBindingKind::Uniform &&
                binding.role == HYPRIMATE_GLES2_ROLE_TEXTURE_SIZE &&
                binding.source == "hypr_source")
                has_source_texture_size = true;
        }
        check(has_source_sampler, "Fade reflects its source sampler");
        check(has_source_texture_size,
            "Fade reflects the source texture-size uniform with its exact sampler name");

        // Both stages produced a reflection payload.
        check(!vertex.bindings.empty(), "the vertex stage reflects bindings");

        const auto entries = pair_cache_entries(dir);
        check(entries.size() == 1, "the real Fade pair was cached");
        const auto inode = file_inode(entries[0]);
        const auto [vertex_hit, fragment_hit] =
            loader.translate_sources(capable_source_request(sources.vertex, sources.fragment));
        check(same_outcome(vertex_hit, vertex) && same_outcome(fragment_hit, fragment) &&
                  file_inode(entries[0]) == inode,
            "the cache hit preserves Fade's sampler and uniform reflection without rewriting");
    }

    void numeric_profiles_admit_only_supported_operations(
        const std::string &sidecar_path, const std::string &effects_root) {
        const auto package = load_fade(effects_root);
        const auto sources = raster_sources(package, package.passes.front());
        Gles2SidecarLoader loader(sidecar_path);
        auto plain = capable_source_request(sources.vertex, sources.fragment);
        plain.vertex_uint32_prelude_supported = false;
        plain.fragment_uint32_prelude_supported = false;
        const auto [plain_v, plain_f] = loader.translate_sources(plain);
        check(plain_v.admitted() && plain_f.admitted(),
            "ordinary Fade does not require uint emulation");

        constexpr std::string_view uintFragment = R"(#version 300 es
precision highp float;
precision highp int;
uniform uint u_input;
out vec4 hypr_color;
void main() { hypr_color = vec4(float((u_input >> 24u) & 255u) / 255.0); }
)";
        constexpr std::string_view uintVertex = R"(#version 300 es
precision highp float;
precision highp int;
uniform uint u_input;
out float hypr_value;
void main() {
    hypr_value = float((u_input >> 24u) & 255u) / 255.0;
    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
}
)";
        auto frag = capable_source_request(K_PAIR_VERTEX, uintFragment);
        auto vert = capable_source_request(uintVertex, K_PAIR_FRAGMENT);
        frag.vertex_uint32_prelude_supported = false;
        vert.fragment_uint32_prelude_supported = false;
        const auto [strong_fv, strong_ff] = loader.translate_sources(frag);
        check(strong_fv.admitted() && strong_ff.admitted(),
            "qualified fragment can use uint emulation");
        const auto [strong_vv, strong_vf] = loader.translate_sources(vert);
        check(strong_vv.admitted() && strong_vf.admitted(),
            "qualified vertex can use uint emulation");
        frag.fragment_uint32_prelude_supported = false;
        vert.vertex_uint32_prelude_supported = false;
        for (const auto *request : {&frag, &vert}) {
            const auto [vertex, fragment] = loader.translate_sources(*request);
            check(vertex.status == Gles2SidecarStatus::Declined &&
                      fragment.status == Gles2SidecarStatus::Declined &&
                      vertex.reason.find("highp precision profile") != std::string::npos,
                "weaker numeric profile declines uint instead of reusing its qualified cached "
                "pair: statuses " +
                    std::to_string(static_cast<int>(vertex.status)) + "/" +
                    std::to_string(static_cast<int>(fragment.status)) + "; " + vertex.reason +
                    " / " + fragment.reason);
        }
    }

    // A malformed shader or a broken vertex/fragment interface declines the
    // whole pair: one stage is never published alone.
    void malformed_pair_declined(const std::string &sidecar_path, const std::string &effects_root) {
        Package package = load_fade(effects_root);
        const auto sources = raster_sources(package, package.passes.front());
        Gles2SidecarLoader loader(sidecar_path);

        {
            // An undeclared identifier fails the frontend compile.
            const std::string broken =
                "#version 300 es\nprecision highp float;\nout vec4 color;\n"
                "void main() { color = vec4(hypr_nope); }\n";
            const auto [vertex, fragment] =
                loader.translate_sources(capable_source_request(sources.vertex, broken));
            check(vertex.status == Gles2SidecarStatus::Declined,
                "a malformed fragment declines the vertex stage too (atomic pair)");
            check(fragment.status == Gles2SidecarStatus::Declined,
                "a malformed fragment declines the pair");
            check(!fragment.reason.empty(), "the malformed-pair decline carries a reason");
        }
        {
            // The fragment reads hypr_uv as a float while the vertex writes it
            // as a vec2, so the link fails.
            const std::string mismatched =
                "#version 300 es\nprecision highp float;\nin float hypr_uv;\n"
                "out vec4 color;\nvoid main() { color = vec4(hypr_uv); }\n";
            const auto [vertex, fragment] =
                loader.translate_sources(capable_source_request(sources.vertex, mismatched));
            check(vertex.status == Gles2SidecarStatus::Declined,
                "an interface mismatch declines the vertex stage too");
            check(fragment.status == Gles2SidecarStatus::Declined,
                "an interface mismatch declines the pair");
        }
        {
            // An embedded NUL in the fragment source is detected by the
            // length-aware helper and declines both stages.
            const std::string withNul = sources.fragment + '\0' + "not valid GLSL";
            const auto [vertex, fragment] =
                loader.translate_sources(capable_source_request(sources.vertex, withNul));
            check(vertex.status == Gles2SidecarStatus::Declined,
                "an embedded NUL declines the vertex stage too");
            check(fragment.status == Gles2SidecarStatus::Declined,
                "an embedded NUL declines the pair");
            check(fragment.reason.find("embedded NUL") != std::string::npos,
                "the embedded-NUL decline carries a reason");
            check(vertex.reason == fragment.reason,
                "both stages carry the same decline reason for the embedded NUL");
        }
    }

    // A cold paired-source call stores one entry; an identical hit returns
    // the same pair without rewriting, pass and labels stay out of the key,
    // and changed source bytes or a semantic option change start a new
    // entry.
    void pair_source_cache_round_trip(const std::string &sidecar_path) {
        const std::string dir = make_temp_cache_dir();
        const ScopedCacheEnv env(dir);
        Gles2SidecarLoader loader(sidecar_path);
        const auto request = capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT);

        const auto [vertex_cold, fragment_cold] = loader.translate_sources(request);
        check(vertex_cold.status == Gles2SidecarStatus::Admitted,
            vertex_cold.status == Gles2SidecarStatus::Declined ? vertex_cold.reason
                                                               : "the cold pair is admitted");
        check(fragment_cold.status == Gles2SidecarStatus::Admitted,
            fragment_cold.status == Gles2SidecarStatus::Declined ? fragment_cold.reason
                                                                 : "the cold fragment is admitted");
        check(vertex_cold.source.starts_with("#version 100"),
            "the cold pair translates to ESSL 1.00");
        auto entries = pair_cache_entries(dir);
        check(entries.size() == 1, "the cold call stored exactly one pair-cache entry");
        const std::uint64_t inode = file_inode(entries[0]);

        const auto [vertex_hit, fragment_hit] = loader.translate_sources(request);
        check(same_outcome(vertex_hit, vertex_cold) && same_outcome(fragment_hit, fragment_cold),
            "the cache hit returns the cold pair unchanged");
        entries = pair_cache_entries(dir);
        check(entries.size() == 1 && file_inode(entries[0]) == inode, "the hit rewrote nothing");

        // Pass and labels are not semantic: they reach decline reasons only.
        auto relabeled = request;
        relabeled.pass = "elsewhere";
        relabeled.vertex_label = "other.vert";
        relabeled.fragment_label = "other.frag";
        const auto [vertex_relabel, fragment_relabel] = loader.translate_sources(relabeled);
        check(same_outcome(vertex_relabel, vertex_cold) &&
                  same_outcome(fragment_relabel, fragment_cold),
            "relabeled requests hit the same entry");
        entries = pair_cache_entries(dir);
        check(entries.size() == 1 && file_inode(entries[0]) == inode,
            "the relabeled hit rewrote nothing");

        // Different fragment bytes are a different key.
        const auto [vertex_src, fragment_src] =
            loader.translate_sources(capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT_TOUCH));
        check(vertex_src.status == Gles2SidecarStatus::Admitted &&
                  fragment_src.status == Gles2SidecarStatus::Admitted,
            "the touched pair is admitted");
        entries = pair_cache_entries(dir);
        check(entries.size() == 2, "changed source bytes store a second entry");

        // A semantic option the pair does not exercise changes the key but
        // not the result.
        auto flipped = request;
        flipped.draw_buffers_available = false;
        const auto [vertex_flip, fragment_flip] = loader.translate_sources(flipped);
        check(same_outcome(vertex_flip, vertex_cold) && same_outcome(fragment_flip, fragment_cold),
            "the capability flip returns the same pair");
        entries = pair_cache_entries(dir);
        check(entries.size() == 3, "a semantic option change stores another entry");
    }

    // Every corrupt shape of the entry file is a miss: the pair still
    // publishes identically, regenerated through the live path.
    void pair_source_cache_corruption_rejected(const std::string &sidecar_path) {
        const std::string dir = make_temp_cache_dir();
        const ScopedCacheEnv env(dir);
        Gles2SidecarLoader loader(sidecar_path);
        const auto request = capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT);
        const auto [vertex_ref, fragment_ref] = loader.translate_sources(request);
        check(vertex_ref.status == Gles2SidecarStatus::Admitted &&
                  fragment_ref.status == Gles2SidecarStatus::Admitted,
            "the reference pair is admitted");
        auto entries = pair_cache_entries(dir);
        check(entries.size() == 1, "the reference call stored exactly one entry");
        const std::string original = read_whole_file(entries[0]);
        check(original.size() > 84, "the entry carries a payload past the header");

        // Header layout: magic 0..7, schema 8..11, key echo 12..43,
        // payload length 44..51, checksum 52..83, payload from 84.
        std::vector<std::string> corrupt;
        {
            auto bytes = original;
            bytes.resize(bytes.size() - 5);
            corrupt.push_back(std::move(bytes));  // truncated payload
        }
        {
            auto bytes = original;
            const std::size_t at = 84 + (bytes.size() - 84) / 2;
            bytes[at] = static_cast<char>(static_cast<unsigned char>(bytes[at]) ^ 0xffU);
            corrupt.push_back(std::move(bytes));  // payload bit flip
        }
        {
            auto bytes = original;
            bytes[0] = static_cast<char>(static_cast<unsigned char>(bytes[0]) ^ 0xffU);
            corrupt.push_back(std::move(bytes));  // wrong magic
        }
        {
            auto bytes = original;
            bytes[8] = static_cast<char>(static_cast<unsigned char>(bytes[8]) ^ 0xffU);
            corrupt.push_back(std::move(bytes));  // wrong schema
        }
        {
            auto bytes = original;
            bytes[12] = static_cast<char>(static_cast<unsigned char>(bytes[12]) ^ 0xffU);
            corrupt.push_back(std::move(bytes));  // wrong key echo
        }
        {
            auto bytes = original;
            bytes.append(4U * 1024U * 1024U + 1U, '\0');
            corrupt.push_back(std::move(bytes));  // oversized
        }

        for (std::size_t index = 0; index < corrupt.size(); ++index) {
            write_whole_file(entries[0], corrupt[index]);
            const auto [vertex, fragment] = loader.translate_sources(request);
            check(same_outcome(vertex, vertex_ref) && same_outcome(fragment, fragment_ref),
                "variant " + std::to_string(index) +
                    ": a corrupt entry falls back to the live translation");
            const auto after = pair_cache_entries(dir);
            check(after.size() == 1,
                "variant " + std::to_string(index) + ": the fallback regenerates one entry");
        }
    }

    // Two processes racing the cold store leave exactly one complete entry
    // and no temporaries; the next call is a hit.
    void pair_source_cache_concurrent_writers(const std::string &sidecar_path) {
        const std::string dir = make_temp_cache_dir();
        const ScopedCacheEnv env(dir);
        Gles2SidecarLoader loader(sidecar_path);
        const auto request = capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT);

        constexpr int kWriters = 2;
        for (int writer = 0; writer < kWriters; ++writer) {
            const pid_t pid = fork();
            if (pid < 0) throw std::runtime_error("fork failed");
            if (pid == 0) {
                const auto [vertex, fragment] = loader.translate_sources(request);
                _exit(vertex.status == Gles2SidecarStatus::Admitted &&
                              fragment.status == Gles2SidecarStatus::Admitted
                          ? EXIT_SUCCESS
                          : EXIT_FAILURE);
            }
        }
        int status = 0;
        for (int writer = 0; writer < kWriters; ++writer) {
            const pid_t pid = wait(&status);
            check(pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == EXIT_SUCCESS,
                "both concurrent writers admitted the pair");
        }

        auto entries = pair_cache_entries(dir);
        check(entries.size() == 1, "concurrent writers leave exactly one entry");
        std::error_code error;
        for (const auto &entry : std::filesystem::recursive_directory_iterator(dir, error)) {
            if (error) break;
            check(entry.path().string().find(".tmp.") == std::string::npos,
                "no temporary file survived the race");
        }

        const std::uint64_t inode = file_inode(entries[0]);
        const auto [vertex, fragment] = loader.translate_sources(request);
        check(vertex.status == Gles2SidecarStatus::Admitted &&
                  fragment.status == Gles2SidecarStatus::Admitted,
            "the post-race pair is admitted");
        entries = pair_cache_entries(dir);
        check(entries.size() == 1 && file_inode(entries[0]) == inode,
            "the post-race call hits the surviving entry");
    }

    // The paired sampler3D lifecycle through the C ABI: a matching binding is
    // admitted with the generated helper injected, an absent or mismatched
    // binding declines the whole pair precisely, and a layout or filter change
    // starts a new cache entry instead of hitting the previous pair key.
    void volume_atlas_pair_translation(const std::string &sidecar_path) {
        Gles2SidecarLoader loader(sidecar_path);

        // Matching association: admitted, helper injected, sampler reflected
        // as sampler2D under its own name.
        {
            auto request = capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT_VOLUME);
            const Gles2SidecarVolumeBinding matching =
                volume_binding("hypr_volume", 2, 1, hyprimate::gl::Gles2VolumeFilter::Nearest);
            request.volume_atlases = std::span<const Gles2SidecarVolumeBinding>(&matching, 1);
            const auto [vertex, fragment] = loader.translate_sources(request);
            check(vertex.status == Gles2SidecarStatus::Admitted &&
                      fragment.status == Gles2SidecarStatus::Admitted,
                fragment.status == Gles2SidecarStatus::Declined
                    ? fragment.reason
                    : "the paired sampler3D is admitted");
            check(
                fragment.source.starts_with("#version 100"), "the paired translation is ESSL 1.00");
            check(fragment.source.find("hypr_volume3_hypr_volume") != std::string::npos,
                "the generated volume atlas helper is injected");
            check(fragment.source.find("sampler2D hypr_volume") != std::string::npos,
                "the sampler is declared as sampler2D under its own name");
            check(fragment.source.find("sampler3D") == std::string::npos,
                "no sampler3D survives the translation");
            bool reflected = false;
            for (const auto &binding : fragment.bindings)
                if (binding.kind == Gles2SidecarBindingKind::Sampler &&
                    binding.name == "hypr_volume")
                    reflected = true;
            check(reflected, "the lowered sampler is reflected by name");
        }

        // Absent binding: the unpaired sampler3D declines both stages and the
        // reason names the exact lowering.
        {
            auto request = capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT_VOLUME);
            const auto [vertex, fragment] = loader.translate_sources(request);
            check(vertex.status == Gles2SidecarStatus::Declined &&
                      fragment.status == Gles2SidecarStatus::Declined &&
                      vertex.reason == fragment.reason &&
                      vertex.reason.find("texture for sampler 'hypr_volume': requires an admitted "
                                         "volume atlas input") != std::string::npos,
                "an absent binding declines the pair naming the sampler3D lowering");
        }

        // Mismatched binding: a different sampler name leaves hypr_volume
        // unpaired, so the pair declines the same way.
        {
            auto request = capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT_VOLUME);
            const Gles2SidecarVolumeBinding other =
                volume_binding("hypr_other", 2, 1, hyprimate::gl::Gles2VolumeFilter::Nearest);
            request.volume_atlases = std::span<const Gles2SidecarVolumeBinding>(&other, 1);
            const auto [vertex, fragment] = loader.translate_sources(request);
            check(vertex.status == Gles2SidecarStatus::Declined &&
                      fragment.status == Gles2SidecarStatus::Declined &&
                      fragment.reason.find("texture for sampler 'hypr_volume': requires an "
                                           "admitted volume atlas input") != std::string::npos,
                "a mismatched binding declines the pair");
        }

        // Wire-level declines: an invalid sampler identifier is declined
        // before any shader work, and an oversized association array fails at
        // the loader bound.
        {
            auto request = capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT_VOLUME);
            const Gles2SidecarVolumeBinding bad =
                volume_binding("hypr-vol", 2, 1, hyprimate::gl::Gles2VolumeFilter::Nearest);
            request.volume_atlases = std::span<const Gles2SidecarVolumeBinding>(&bad, 1);
            const auto [vertex, fragment] = loader.translate_sources(request);
            check(vertex.status == Gles2SidecarStatus::Declined &&
                      fragment.reason.find("is not a GLSL identifier") != std::string::npos,
                "an invalid sampler identifier declines precisely");
        }
        {
            auto request = capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT_VOLUME);
            std::vector<Gles2SidecarVolumeBinding> too_many(HYPRIMATE_GLES2_MAX_VOLUME_ATLASES + 1);
            for (std::size_t index = 0; index < too_many.size(); ++index)
                too_many[index] = volume_binding(
                    "s" + std::to_string(index), 2, 1, hyprimate::gl::Gles2VolumeFilter::Nearest);
            request.volume_atlases = too_many;
            const auto [vertex, fragment] = loader.translate_sources(request);
            check(vertex.status == Gles2SidecarStatus::CallFailed &&
                      vertex.reason.find("exceeds ABI maximum") != std::string::npos,
                "an oversized association array fails at the loader bound");
        }

        // Cache identity: the layout and the filter are semantic. The
        // identical request hits the stored pair; a layout or filter change
        // bakes different constants and stores a new entry.
        {
            const std::string dir = make_temp_cache_dir();
            const ScopedCacheEnv env(dir);
            auto request = capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT_VOLUME);
            const Gles2SidecarVolumeBinding layoutA =
                volume_binding("hypr_volume", 2, 1, hyprimate::gl::Gles2VolumeFilter::Nearest);
            request.volume_atlases = std::span<const Gles2SidecarVolumeBinding>(&layoutA, 1);
            const auto [vertex_a, fragment_a] = loader.translate_sources(request);

            check(vertex_a.status == Gles2SidecarStatus::Admitted &&
                      fragment_a.status == Gles2SidecarStatus::Admitted,
                "the cold paired call is admitted");
            auto entries = pair_cache_entries(dir);
            check(entries.size() == 1, "the cold call stored exactly one pair-cache entry");
            const std::uint64_t inodeA = file_inode(entries[0]);

            const auto [vertex_hit, fragment_hit] = loader.translate_sources(request);
            entries = pair_cache_entries(dir);
            check(same_outcome(vertex_hit, vertex_a) && same_outcome(fragment_hit, fragment_a) &&
                      entries.size() == 1 && file_inode(entries[0]) == inodeA,
                "the identical request hits the stored entry without rewriting");

            auto layout_request = request;
            const Gles2SidecarVolumeBinding layoutB =
                volume_binding("hypr_volume", 1, 2, hyprimate::gl::Gles2VolumeFilter::Nearest);
            layout_request.volume_atlases = std::span<const Gles2SidecarVolumeBinding>(&layoutB, 1);
            const auto [vertex_b, fragment_b] = loader.translate_sources(layout_request);
            check(vertex_b.status == Gles2SidecarStatus::Admitted &&
                      fragment_b.status == Gles2SidecarStatus::Admitted &&
                      fragment_b.source != fragment_a.source,
                "the layout change translates with different baked constants");
            entries = pair_cache_entries(dir);
            check(entries.size() == 2, "the layout change stores a second entry");

            auto filter_request = request;
            const Gles2SidecarVolumeBinding layoutC =
                volume_binding("hypr_volume", 2, 1, hyprimate::gl::Gles2VolumeFilter::Linear);
            filter_request.volume_atlases = std::span<const Gles2SidecarVolumeBinding>(&layoutC, 1);
            const auto [vertex_c, fragment_c] = loader.translate_sources(filter_request);
            check(vertex_c.status == Gles2SidecarStatus::Admitted &&
                      fragment_c.status == Gles2SidecarStatus::Admitted &&
                      fragment_c.source != fragment_a.source,
                "the filter change translates with different baked constants");
            entries = pair_cache_entries(dir);
            check(entries.size() == 3, "the filter change stores a third entry");
        }
    }
    // An authored ESSL 300 es pair whose fragment writes two outputs at
    // explicit locations: the MRT split translates the vertex once and the
    // fragment into one single-output variant per original attachment.
    constexpr const char *K_MRT_PAIR_VERTEX = R"(#version 300 es
in vec2 hypr_position;
layout(location = 0) out float hypr_a;
layout(location = 1) out float hypr_b;
void main() {
    gl_Position = vec4(hypr_position, 0.0, 1.0);
    hypr_a = hypr_position.x;
    hypr_b = hypr_position.y;
}
)";

    constexpr const char *K_MRT_PAIR_FRAGMENT = R"(#version 300 es
precision highp float;
in float hypr_a;
in float hypr_b;
layout(location = 0) out vec4 hypr_color_a;
layout(location = 1) out vec4 hypr_color_b;
void main() {
    hypr_color_a = vec4(hypr_a, hypr_a, 0.0, 1.0);
    hypr_color_b = vec4(hypr_b, hypr_b, 0.0, 1.0);
}
)";

    constexpr const char *K_MRT_PAIR_FRAGMENT_DISCARD = R"(#version 300 es
precision highp float;
in float hypr_a;
in float hypr_b;
layout(location = 0) out vec4 hypr_color_a;
layout(location = 1) out vec4 hypr_color_b;
void main() {
    if (hypr_a < 0.0) discard;
    hypr_color_a = vec4(hypr_a, hypr_a, 0.0, 1.0);
    hypr_color_b = vec4(hypr_b, hypr_b, 0.0, 1.0);
}
)";

    void mrt_pair_split_translation(const std::string &sidecar_path) {
        const std::string dir = make_temp_cache_dir();
        const ScopedCacheEnv env(dir);
        Gles2SidecarLoader loader(sidecar_path);
        {
            const auto request = capable_source_request(K_MRT_PAIR_VERTEX, K_MRT_PAIR_FRAGMENT);
            const auto outcome = loader.translate_mrt_sources(request);
            check(outcome.vertex.status == Gles2SidecarStatus::Admitted,
                outcome.vertex.status == Gles2SidecarStatus::Declined
                    ? outcome.vertex.reason
                    : "the split vertex is admitted");
            check(outcome.vertex.source.starts_with("#version 100"),
                "the split vertex translation is ESSL 1.00");
            check(outcome.variants.size() == 2, "the two-output fragment splits into two variants");
            check(outcome.variants[0].location == 0 && outcome.variants[1].location == 1,
                "the variants carry the original attachment locations in ascending order");
            for (const auto &variant : outcome.variants) {
                check(variant.fragment.status == Gles2SidecarStatus::Admitted,
                    "every split variant fragment is admitted");
                check(variant.fragment.source.starts_with("#version 100"),
                    "every split variant translation is ESSL 1.00");
                check(variant.fragment.source.find("gl_FragData[0]") != std::string::npos ||
                          variant.fragment.source.find("gl_FragColor") != std::string::npos,
                    "each variant writes exactly the single color output");
                check(std::find(variant.fragment.required_extensions.begin(),
                          variant.fragment.required_extensions.end(),
                          "GL_EXT_draw_buffers") == variant.fragment.required_extensions.end(),
                    "a single-output variant does not require draw buffers");
            }
            check(outcome.variants[0].fragment.source != outcome.variants[1].fragment.source,
                "the two variants carry different single-output translations");

            // Verify MRT-split disk cache (HYPG2MC1): cold call writes one entry,
            // identical second call hits the stored entry without rewriting.
            const auto mrtRoot = std::filesystem::path(dir) / "hyprimate" / "gles2-mrt-v1";
            std::vector<std::filesystem::path> mrt_entries;
            if (std::filesystem::exists(mrtRoot)) {
                for (const auto &entry : std::filesystem::recursive_directory_iterator(mrtRoot))
                    if (entry.is_regular_file()) mrt_entries.push_back(entry.path());
            }
            check(mrt_entries.size() == 1, "the cold MRT-split call stored one gles2-mrt-v1 entry");
            const std::uint64_t mrtInode = file_inode(mrt_entries[0]);

            const auto hit = loader.translate_mrt_sources(request);
            check(same_outcome(hit.vertex, outcome.vertex) &&
                      hit.variants.size() == outcome.variants.size() &&
                      hit.variants[0].location == outcome.variants[0].location &&
                      hit.variants[1].location == outcome.variants[1].location &&
                      same_outcome(hit.variants[0].fragment, outcome.variants[0].fragment) &&
                      same_outcome(hit.variants[1].fragment, outcome.variants[1].fragment) &&
                      file_inode(mrt_entries[0]) == mrtInode,
                "the MRT-split cache hit returns the identical split without rewriting");
        }
        {
            const auto declined = loader.translate_mrt_sources(
                capable_source_request(K_MRT_PAIR_VERTEX, K_MRT_PAIR_FRAGMENT_DISCARD));
            check(declined.vertex.status == Gles2SidecarStatus::Declined,
                "a discard declines the whole split");
            check(declined.variants.empty(), "a declined split carries no variants");
            check(declined.vertex.reason.find("OpKill") != std::string::npos,
                "the discard decline names the splitter's precise reason");
        }
        {
            const auto declined = loader.translate_mrt_sources(
                capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT));
            check(declined.vertex.status == Gles2SidecarStatus::Declined,
                "a single-output fragment declines the split");
            check(declined.variants.empty(), "the single-output decline carries no variants");
            check(declined.vertex.reason.find("more than one output") != std::string::npos,
                "the single-output decline names the output-count requirement");
        }
    }
    // The packed-field association: the ABI gate refuses a mismatched
    // sidecar on the paired entry point, an unregistered integer sampler
    // declines, the binding is wire-validated precisely, and the association
    // is part of the pair-cache key so two different associations never share
    // an entry.
    void packed_field_association_translation(const std::string &sidecar_path) {
        {
            // ABI gate: a host demanding a newer ABI refuses the sidecar on
            // every entry point, not just the single-stage one.
            Gles2SidecarLoader mismatched(sidecar_path, HYPRIMATE_GLES2_ABI_VERSION + 1);
            const auto [vertex, fragment] = mismatched.translate_sources(
                capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT_PACKED));
            check(vertex.status == Gles2SidecarStatus::AbiMismatch &&
                      fragment.status == Gles2SidecarStatus::AbiMismatch,
                "a mismatched-ABI sidecar declines the paired entry point");
        }
        {
            // No association: the integer sampler declines.
            Gles2SidecarLoader loader(sidecar_path);
            const auto [vertex, fragment] = loader.translate_sources(
                capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT_PACKED));
            check(vertex.status == Gles2SidecarStatus::Declined &&
                      fragment.status == Gles2SidecarStatus::Declined,
                "a usampler2D without a registered association declines");
        }
        {
            // Wire validation of the binding itself.
            const std::string dir = make_temp_cache_dir();
            const ScopedCacheEnv env(dir);
            Gles2SidecarLoader loader(sidecar_path);
            auto request = capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT_PACKED);
            Gles2SidecarPackedFieldBinding zero_lanes;
            zero_lanes.sampler_name = "hypr_packed";
            zero_lanes.lanes = 0;
            request.packed_fields = std::span<const Gles2SidecarPackedFieldBinding>(&zero_lanes, 1);
            const auto [v0, f0] = loader.translate_sources(request);
            check(v0.status == Gles2SidecarStatus::Declined &&
                      f0.status == Gles2SidecarStatus::Declined,
                "a zero-lane binding declines");

            auto duplicate = request;
            std::vector<Gles2SidecarPackedFieldBinding> twice(2);
            twice[0] = zero_lanes;  // lanes 0 would decline first; use a valid pair below
            twice[0].lanes = 1;
            twice[1] = twice[0];
            duplicate.packed_fields =
                std::span<const Gles2SidecarPackedFieldBinding>(twice.data(), 2);
            const auto [v1, f1] = loader.translate_sources(duplicate);
            check(v1.status == Gles2SidecarStatus::Declined &&
                      f1.status == Gles2SidecarStatus::Declined,
                "a duplicate sampler name declines");

            auto oversized = request;
            std::vector<Gles2SidecarPackedFieldBinding> too_many(
                HYPRIMATE_GLES2_MAX_PACKED_FIELDS + 1);
            for (std::size_t index = 0; index < too_many.size(); ++index)
                too_many[index] = Gles2SidecarPackedFieldBinding{"s" + std::to_string(index), 1};
            oversized.packed_fields =
                std::span<const Gles2SidecarPackedFieldBinding>(too_many.data(), too_many.size());
            const auto [v2, f2] = loader.translate_sources(oversized);
            check(v2.status == Gles2SidecarStatus::CallFailed &&
                      f2.status == Gles2SidecarStatus::CallFailed,
                "an oversized association array fails at the loader bound");
        }
        {
            // Cache identity: the association is semantic. The registered
            // binding is admitted and stored; the identical request hits the
            // stored entry; a different lane count stores a second entry with
            // a different inode.
            const std::string dir = make_temp_cache_dir();
            const ScopedCacheEnv env(dir);
            Gles2SidecarLoader loader(sidecar_path);
            auto request = capable_source_request(K_PAIR_VERTEX, K_PAIR_FRAGMENT_PACKED);
            Gles2SidecarPackedFieldBinding binding_a;
            binding_a.sampler_name = "hypr_packed";
            binding_a.lanes = 1;
            request.packed_fields = std::span<const Gles2SidecarPackedFieldBinding>(&binding_a, 1);
            const auto [vertex_a, fragment_a] = loader.translate_sources(request);

            check(vertex_a.status == Gles2SidecarStatus::Admitted &&
                      fragment_a.status == Gles2SidecarStatus::Admitted,
                "the registered binding admits the pair");
            auto entries = pair_cache_entries(dir);
            check(entries.size() == 1, "the cold call stored exactly one pair-cache entry");
            const std::uint64_t inodeA = file_inode(entries[0]);

            const auto [vertex_hit, fragment_hit] = loader.translate_sources(request);
            entries = pair_cache_entries(dir);
            check(same_outcome(vertex_hit, vertex_a) && same_outcome(fragment_hit, fragment_a) &&
                      entries.size() == 1 && file_inode(entries[0]) == inodeA,
                "the identical request hits the stored entry without rewriting");

            auto lanes_request = request;
            Gles2SidecarPackedFieldBinding binding_b;
            binding_b.sampler_name = "hypr_packed";
            binding_b.lanes = 2;
            lanes_request.packed_fields =
                std::span<const Gles2SidecarPackedFieldBinding>(&binding_b, 1);
            const auto [vertex_b, fragment_b] = loader.translate_sources(lanes_request);

            check(vertex_b.status == Gles2SidecarStatus::Admitted &&
                      fragment_b.status == Gles2SidecarStatus::Admitted,
                "the second association is also admitted");
            entries = pair_cache_entries(dir);

            check(entries.size() == 2 && file_inode(entries[0]) != file_inode(entries[1]),
                "a different association never shares a cache entry");
        }
    }
}  // namespace

int main(int argc, char **argv) {
    std::string sidecar_path;
    try {
        sidecar_path = sidecar_path_from_arguments(argc, argv);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    if (!glslang::InitializeProcess()) {
        std::cerr << "glslang process initialization failed\n";
        return EXIT_FAILURE;
    }
    int result = EXIT_SUCCESS;
    try {
        // Keep every case hermetic: the sidecar resolves its caches under
        // $XDG_CACHE_HOME; point it at a per-run temporary directory so no
        // case can touch the real user cache.
        const std::string cacheRoot = make_temp_cache_dir();
        const ScopedCacheEnv cacheEnv(cacheRoot);
        supported_shader_admitted(sidecar_path);
        declined_shader_reason(sidecar_path);
        absent_library_declined(sidecar_path);
        abi_mismatch_declined(sidecar_path);
        symbol_missing_declined(sidecar_path);
        const std::string effectsRoot = effects_root_from_arguments(argc, argv);
        fade_pair_admitted_and_reflected(sidecar_path, effectsRoot);
        malformed_pair_declined(sidecar_path, effectsRoot);
        numeric_profiles_admit_only_supported_operations(sidecar_path, effectsRoot);
        pair_source_cache_round_trip(sidecar_path);
        pair_source_cache_corruption_rejected(sidecar_path);
        pair_source_cache_concurrent_writers(sidecar_path);
        volume_atlas_pair_translation(sidecar_path);
        packed_field_association_translation(sidecar_path);
        mrt_pair_split_translation(sidecar_path);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        result = EXIT_FAILURE;
    }
    glslang::FinalizeProcess();
    return result;
}