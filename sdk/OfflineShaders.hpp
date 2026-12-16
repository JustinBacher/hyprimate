#pragma once

// Offline semantic shader validation for hyprimate-validate.
//
// This header intentionally pulls in no GL/EGL or glslang headers: glslang is
// an implementation detail of OfflineShaders.cpp, and no device context
// exists on this path. A successful validate_offline result is a glslang
// parse/link proof over the production-generated sources only -- it is not
// device reflection, allocation, or execution proof. compile_offline_spirv
// adds the explicit SPIR-V emission step on the same sources; the pinned
// glslang only targets SPIR-V from ESSL 310 up, and earlier profiles are
// reported unsupported rather than given a fabricated target.

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "../src/shader/Package.hpp"

namespace hyprimate::sdk {
    // Positional route argument of hyprimate-validate: effect.json [auto|native|slibs].
    enum class Route { Auto, Native, Slibs };

    struct OfflineReport {
        // Programs that passed glslang parse/link on this path.
        std::size_t raster_programs = 0;  // vertex+fragment pairs from shader::raster_sources
        std::size_t slibs_kernels = 0;  // slibs vertex + portable fragment pairs
        std::size_t native_kernels = 0;  // native ESSL 310 compute shaders
        // Transform-feedback passes whose manifest varyings were all found
        // among the glslang linked vertex outputs.
        std::size_t feedback_proofs = 0;
        // Non-fatal diagnostics: in the Auto route a native kernel failure
        // that the runtime backend fallback would cover with SLIBS is
        // reported here instead of rejecting the package.
        std::vector<std::string> notes;
    };

    // Parse and link every shader the production runtime would compile for
    // this package, using only the production-generated sources:
    //   raster passes  -> shader::raster_sources (vertex+fragment)
    //   kernel passes  -> compute::detail::slibs_vertex_source() paired with
    //                     compute::detail::kernel_source(desc, Slibs), always
    //                     checked, plus kernel_source(desc, Native) as an
    //                     ESSL 310 compute shader -- fatal in the Native
    //                     route, a reported note in Auto when SLIBS passes.
    // CPU passes are skipped exactly as production preparation skips them.
    // No effect is executed and no device state is touched; this step
    // carries no SPIR-V rules (compile_offline_spirv is that separate step).
    //
    // On failure the error names the package pass (name and index), its
    // phase, the route, the stage, the source version profile, and carries
    // the original glslang log verbatim.
    [[nodiscard]] std::expected<OfflineReport, std::string> validate_offline(
        const shader::Package &, Route);

    // One production-generated shader stage from the same traversal that
    // validate_offline drives, with the provenance a capability report
    // needs. The package must already have passed validate_package and
    // validate_offline, exactly as for validate_offline.
    struct OfflineStage {
        enum class Language { Vertex, Fragment, Compute };
        Language language = Language::Vertex;
        std::string route;  // "raster", "slibs", or "native"
        std::string source;
        std::string pass;  // package pass name
        std::size_t pass_index = 0;
        // Which production input the source was generated from; generated
        // preludes, wrappers and placeholders are labelled as such.
        std::string origin;
        bool transform_feedback = false;
    };

    // Every stage source validate_offline would compile for this package,
    // in traversal order; CPU passes are skipped exactly as production
    // preparation skips them.
    [[nodiscard]] std::vector<OfflineStage> offline_stages(const shader::Package &, Route);

    // SPIR-V emission for one stage source.
    struct OfflineSpirvStage {
        std::vector<unsigned int> words;  // SPIR-V module words; empty when unsupported
        std::string unsupported;  // reason when no module was emitted
    };

    // Compile each stage source to SPIR-V with glslang's GlslangToSpv,
    // targeting ESSL 310 and later. The unexpected error is reserved for
    // toolchain-level failure (glslang initialization); a stage the pinned
    // glslang cannot target -- an ESSL profile older than 310, or a source
    // it rejects -- carries the reason in its result instead.
    [[nodiscard]] std::expected<std::vector<OfflineSpirvStage>, std::string> compile_offline_spirv(
        std::span<const OfflineStage>);

    // GLES2-relevant feature findings for one stage source, derived from
    // the parsed glslang representation (AST symbols, operators and types),
    // never from a token scan of the source text. Feature keys: bitwise,
    // compute, gl_vertex_id, mrt, texel_fetch, texture_3d, texture_size,
    // transform_feedback, uint.
    struct OfflineCapabilities {
        std::vector<std::string> features;  // sorted feature keys
        std::string error;  // diagnostic when the stage could not be parsed or linked
    };

    // One result per input stage, in order. A stage that fails to parse or
    // link carries the glslang diagnostic in error instead of features, so
    // a package whose native kernel only passes through the Auto-route
    // note still reports for it.
    [[nodiscard]] std::vector<OfflineCapabilities> offline_capabilities(
        std::span<const OfflineStage>);
}  // namespace hyprimate::sdk