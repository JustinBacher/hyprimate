#pragma once

// GLES 2.0 runtime admission (P3 Phase C2): translates a package's shader
// stages through the Phase B compiler and admits the package only when the
// context capability snapshot covers every requirement the translation
// reports. Standalone unit gated by HYPRIMATE_BUILD_GLES2_COMPILER; the
// GLES 3.x fast path never includes this header.

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "gl/Gles2Capabilities.hpp"
#include "shader/Gles2Compiler.hpp"

namespace hyprimate::shader {
    // One shader stage of a package pass. `pass` and `source` identify the
    // stage inside stable decline reasons; `spirv` is the stage's SPIR-V
    // module.
    struct Gles2PackageShader {
        std::string_view pass;
        std::string_view source;
        Gles2Stage stage = Gles2Stage::Vertex;
        std::span<const std::uint32_t> spirv;
    };

    // A translated stage carried through admission for the runtime caller.
    struct Gles2AdmittedShader {
        std::string_view pass;
        std::string_view source;
        Gles2Stage stage = Gles2Stage::Vertex;
        Gles2Translation translation;
    };

    // Admits a package's shader set on the GLES 2.0 context described by
    // `capabilities`: every stage must translate through the Phase B API and
    // every requirement the translation reports (required extension names,
    // fragment highp) must be available per the snapshot. Stages are checked
    // in input order and the first decline wins; the decline reason names the
    // pass, stage, source, and the missing requirement. `volume_atlases` are
    // the paired volume-atlas associations applied to every stage translation
    // (Gles2Options::volume_atlases); empty by default. `packed_fields` are the packed-field
    // associations applied to every stage translation (Gles2Options::packed_fields); empty by
    // default.
    [[nodiscard]] std::expected<std::vector<Gles2AdmittedShader>, std::string> admit_gles2_package(
        std::span<const Gles2PackageShader> shaders,
        const gl::Gles2Capabilities &capabilities,
        std::span<const Gles2VolumeAtlasInput> volume_atlases = {},
        std::span<const Gles2PackedFieldInput> packed_fields = {});
}  // namespace hyprimate::shader