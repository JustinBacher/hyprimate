#pragma once

// Offline semantic shader validation for hyprimate-validate.
//
// This header intentionally pulls in no GL/EGL or glslang headers: glslang is
// an implementation detail of OfflineShaders.cpp, and no device context
// exists on this path. A successful result is a glslang parse/link proof over
// the production-generated sources only -- it is not device reflection,
// allocation, or execution proof.

#include <cstddef>
#include <expected>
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
    // carries no SPIR-V rules (that is a separate later step).
    //
    // On failure the error names the package pass (name and index), its
    // phase, the route, the stage, the source version profile, and carries
    // the original glslang log verbatim.
    [[nodiscard]] std::expected<OfflineReport, std::string> validate_offline(
        const shader::Package &, Route);
}  // namespace hyprimate::sdk
