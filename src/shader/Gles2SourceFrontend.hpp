#pragma once

// Isolated ESSL frontend for the GLES 2.0 sidecar: compiles a production
// generated vertex+fragment source pair (the shader::raster_sources recipe)
// to one SPIR-V module per stage. The trusted generated ESSL 300 header is
// promoted to ESSL 310 here -- the pinned glslang only targets SPIR-V from
// ESSL 310 up -- before the glslang OpenGL-client parse; no other byte of
// either source is touched.
//
// Translator dependencies (glslang, SPIR-V) live in this unit and the
// sidecar libraries that link it; hyprimate.so never includes this header.

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace hyprimate::shader {
    // The SPIR-V word vector of each stage of one generated raster pair.
    struct Gles2FrontendSpirv {
        std::vector<std::uint32_t> vertex;
        std::vector<std::uint32_t> fragment;
    };

    // Compiles a generated vertex+fragment source pair to SPIR-V.
    //
    // Both sources must open with the exact trusted generated header line
    // "#version 300 es" (the shader::raster_sources recipe); anything else
    // is rejected as untrusted. The frontend promotes that header to
    // "#version 310 es" -- same line, same length, so the recipe's "#line 1"
    // keeps every authored body line number -- parses both stages through
    // glslang's OpenGL client, links them together with automatic location
    // and binding mapping, and emits one SPIR-V module per stage.
    //
    // Failures are stage-qualified diagnostics: a non-generated header,
    // "vertex compile"/"fragment compile" with the verbatim glslang log,
    // "vertex+fragment link" for a link or interface failure with the
    // verbatim glslang log, or a per-stage SPIR-V emission failure.
    [[nodiscard]] std::expected<Gles2FrontendSpirv, std::string> compile_gles2_sources(
        std::string_view vertex_source, std::string_view fragment_source);
}  // namespace hyprimate::shader