// Sidecar ABI tests: loads the built libhyprimate-gles2-compat.so through the
// host loader from an explicit path. The single-stage cases compile GLSL to
// SPIR-V with glslang (like the other GLES2 tests); the paired-source cases
// author an ESSL 300 es pair with the production recipe and let the sidecar's
// frontend compile it. The loader under test itself has no glslang/SPIRV-Cross
// dependency. argv[1] is the sidecar library; argv[2] (or HYPRIMATE_EFFECTS_DIR)
// is the effects root for the authored Fade pair.

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <dlfcn.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>

#include "shader/Gles2Sidecar.h"
#include "shader/Gles2SidecarLoader.hpp"
#include "shader/Package.hpp"

namespace {
    using hyprimate::shader::Gles2SidecarBindingKind;
    using hyprimate::shader::Gles2SidecarLoader;
    using hyprimate::shader::Gles2SidecarRequest;
    using hyprimate::shader::Gles2SidecarSourceRequest;
    using hyprimate::shader::Gles2SidecarStage;
    using hyprimate::shader::Gles2SidecarStatus;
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

    constexpr const char *kVertexSource = R"(#version 310 es
layout(location = 0) in vec2 position;
layout(location = 0) uniform float gain;
void main() { gl_Position = vec4(position * gain, 0.0, 1.0); }
)";

    constexpr const char *kDerivativeFragment = R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 color;
void main() { color = vec4(dFdx(gl_FragCoord.x), dFdy(gl_FragCoord.y), fwidth(gl_FragCoord.x), 1.0); }
)";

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

    void supported_shader_admitted(const std::string &sidecar_path) {
        const std::vector<std::uint32_t> spirv = compile_shader(kVertexSource, EShLangVertex);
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
                compile_shader(kDerivativeFragment, EShLangFragment);
            auto request = capable_request(spirv, Gles2SidecarStage::Fragment);
            request.standard_derivatives_available = false;
            const auto outcome = loader.translate(request);
            check(outcome.status == Gles2SidecarStatus::Declined,
                "an unavailable derivative extension declines the stage");
            check(outcome.reason.find("GL_OES_standard_derivatives") != std::string::npos,
                "the decline names the missing extension exactly");
        }
        {
            const std::vector<std::uint32_t> vertex_spirv =
                compile_shader(kVertexSource, EShLangVertex);
            auto request = capable_request(vertex_spirv, Gles2SidecarStage::Vertex);
            request.is_es = false;
            const auto outcome = loader.translate(request);
            check(outcome.status == Gles2SidecarStatus::Declined,
                "a non-ES2 context never admits a stage");
            check(outcome.reason == "context is not an OpenGL ES 2.0 context",
                "the context decline is exact");
        }
    }

    void absent_library_declined(const std::string &) {
        const std::vector<std::uint32_t> spirv = compile_shader(kVertexSource, EShLangVertex);
        Gles2SidecarLoader loader("/nonexistent/libhyprimate-gles2-compat.so");
        const auto outcome = loader.translate(capable_request(spirv, Gles2SidecarStage::Vertex));
        check(outcome.status == Gles2SidecarStatus::LibraryAbsent,
            "a nonexistent sidecar path declines as LibraryAbsent");
        check(outcome.reason.find("cannot open sidecar") != std::string::npos,
            "the load decline names the path");
    }

    void abi_mismatch_declined(const std::string &sidecar_path) {
        const std::vector<std::uint32_t> spirv = compile_shader(kVertexSource, EShLangVertex);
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
        const std::vector<std::uint32_t> spirv = compile_shader(kVertexSource, EShLangVertex);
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
            const std::string with_nul = sources.fragment + '\0' + "not valid GLSL";
            const auto [vertex, fragment] =
                loader.translate_sources(capable_source_request(sources.vertex, with_nul));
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
        supported_shader_admitted(sidecar_path);
        declined_shader_reason(sidecar_path);
        absent_library_declined(sidecar_path);
        abi_mismatch_declined(sidecar_path);
        symbol_missing_declined(sidecar_path);
        const std::string effects_root = effects_root_from_arguments(argc, argv);
        fade_pair_admitted_and_reflected(sidecar_path, effects_root);
        malformed_pair_declined(sidecar_path, effects_root);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        result = EXIT_FAILURE;
    }
    glslang::FinalizeProcess();
    return result;
}