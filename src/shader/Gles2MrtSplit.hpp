#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace hyprimate::shader {
    // One split variant: a complete fragment SPIR-V module that writes exactly
    // one of the original fragment outputs, with that output remapped to
    // location 0. `location` and `name` describe the original output the
    // variant writes, so the runtime can run the K passes in declaration
    // (attachment) order.
    struct Gles2MrtVariant {
        std::vector<std::uint32_t> spirv;
        std::uint32_t location = 0;
        std::string name;
    };

    // One entry per original fragment output, sorted by ascending location.
    using Gles2MrtSplit = std::vector<Gles2MrtVariant>;

    // Splits a fragment SPIR-V module with K > 1 outputs into K single-output
    // modules: each variant keeps its target output variable (location
    // remapped to 0), drops the other outputs' stores and every computation
    // that becomes dead, and is validated with SPIRV-Cross parsing plus
    // structural checks before it is returned.
    //
    // Splitting is only semantics-preserving for side-effect-free shaders;
    // the split is declined (with a precise reason) when the module discards
    // (OpKill), writes gl_FragDepth or any other built-in output, reads a
    // fragment output, or performs image, atomic or buffer writes.
    [[nodiscard]] std::expected<Gles2MrtSplit, std::string> split_gles2_mrt(
        std::span<const std::uint32_t> spirv);
}  // namespace hyprimate::shader
