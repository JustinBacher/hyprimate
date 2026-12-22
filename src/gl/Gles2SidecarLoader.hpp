#pragma once

// Host-side lazy loader for the GLES 2.0 sidecar (libhyprimate-gles2-compat.so).
// Compiled into hyprimate.so: it includes neither glslang nor SPIRV-Cross and
// never touches the GLES 3.x path. Every load failure maps to a distinct
// observable Gles2SidecarStatus; a decline here is never fatal to the caller.
//
// Thread safety: one loader instance is safe for concurrent translate(),
// translate_sources() and translate_mrt_sources() calls. The dlopen/symbol-
// resolution load is attempted at most once per instance and its outcome
// (success or the exact failure) is cached; the failure is not retried. The
// process-wide default_gles2_sidecar_loader instance is thread-safe by C++11
// static initialization.

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gl/Gles2Sidecar.h"
#include "gl/Gles2VolumeAtlas.hpp"

namespace hyprimate::shader {
    // Distinct observable outcomes of one sidecar translation attempt.
    enum class Gles2SidecarStatus {
        Admitted,  // sidecar translated and admitted the stage
        Declined,  // sidecar declined with a precise reason
        LibraryAbsent,  // the sidecar library could not be opened
        SymbolMissing,  // the library opened but an ABI symbol is absent
        AbiMismatch,  // the sidecar reports an incompatible ABI version
        CallFailed,  // the ABI call itself failed (bad request or internal)
    };

    // Mirrors the C ABI enums; values are identical.
    enum class Gles2SidecarStage : std::int32_t {
        Vertex = HYPRIMATE_GLES2_STAGE_VERTEX,
        Fragment = HYPRIMATE_GLES2_STAGE_FRAGMENT,
    };
    enum class Gles2SidecarBindingKind : std::int32_t {
        Attribute = HYPRIMATE_GLES2_BINDING_ATTRIBUTE,
        Uniform = HYPRIMATE_GLES2_BINDING_UNIFORM,
        Sampler = HYPRIMATE_GLES2_BINDING_SAMPLER,
    };

    struct Gles2SidecarBinding {
        Gles2SidecarBindingKind kind = Gles2SidecarBindingKind::Attribute;
        std::string name;
        // The exact synthetic-uniform source name (Gles2Uniform.source) that
        // execution uses to bind texture-size and lowered uint32 uniforms;
        // empty for attributes, samplers, and plain uniforms.
        std::string source;
        std::uint32_t location = 0;
        std::uint32_t descriptor_set = 0;
        std::uint32_t binding = 0;
        std::int32_t scalar_type = HYPRIMATE_GLES2_SCALAR_FLOAT;
        std::int32_t role = HYPRIMATE_GLES2_ROLE_PLAIN;
        std::uint32_t components = 1;
        std::uint32_t columns = 1;
        std::uint32_t array_size = 1;
    };

    // One paired volume-atlas association: the reflected sampler
    // `sampler_name` is a single-level R8 volume described by `volume`, and
    // its repacked 2D atlas layout is `layout`. Both stages of the pair
    // receive the same associations. Borrowed; must outlive the call.
    struct Gles2SidecarVolumeBinding {
        std::string_view sampler_name;
        gl::Gles2VolumeDescriptor volume;
        gl::Gles2TextureAtlasLayout layout;
    };

    // One packed-field association: the reflected sampler `sampler_name` is served through `lanes`
    // packed texel sub-fields. Borrowed; must outlive the call.
    struct Gles2SidecarPackedFieldBinding {
        std::string_view sampler_name;
        std::uint32_t lanes;
    };

    // One shader stage plus the plain capability facts admission needs (the
    // subset of a Gles2Capabilities snapshot the sidecar consumes).
    struct Gles2SidecarRequest {
        std::span<const std::uint32_t> spirv;
        Gles2SidecarStage stage = Gles2SidecarStage::Vertex;
        std::string_view pass;
        std::string_view source;
        bool is_es = false;
        std::uint8_t major_version = 0;
        std::uint8_t minor_version = 0;
        bool fragment_highp_float = false;
        bool vertex_uint32_prelude_supported = false;
        bool fragment_uint32_prelude_supported = false;
        bool standard_derivatives_available = false;
        bool shader_texture_lod_available = false;
        bool draw_buffers_available = false;
    };

    // An authored ESSL 300 es vertex/fragment pair submitted together through
    // the production frontend. The single capability profile describes the
    // caller's GLES 2.0 context for both stages, using the same facts as
    // Gles2SidecarRequest. `pass` names the shared pass; `vertex_label` and
    // `fragment_label` identify each stage in decline reasons.
    // `volume_atlases` pairs each volume sampler the shaders declare with
    // the host-prepared descriptor/layout it is served through; empty keeps
    // the no-atlas behaviour (an unpaired sampler3D declines).
    // `packed_fields` pairs each packed sampler the shaders declare with the lane count it is
    // served through; empty keeps the no-packed behaviour.
    struct Gles2SidecarSourceRequest {
        std::string_view vertex_source;
        std::string_view fragment_source;
        std::string_view pass;
        std::string_view vertex_label;
        std::string_view fragment_label;
        bool is_es = false;
        std::uint8_t major_version = 0;
        std::uint8_t minor_version = 0;
        bool fragment_highp_float = false;
        bool vertex_uint32_prelude_supported = false;
        bool fragment_uint32_prelude_supported = false;
        bool standard_derivatives_available = false;
        bool shader_texture_lod_available = false;
        bool draw_buffers_available = false;
        std::span<const Gles2SidecarVolumeBinding> volume_atlases;
        std::span<const Gles2SidecarPackedFieldBinding> packed_fields;
    };

    struct Gles2SidecarOutcome {
        Gles2SidecarStatus status = Gles2SidecarStatus::LibraryAbsent;
        // Declined: the sidecar's decline reason. Load failures: the loader's
        // detail. Empty when admitted.
        std::string reason;
        // Admitted only: the translated ESSL 1.00 source.
        std::string source;
        std::vector<std::string> required_extensions;
        std::vector<Gles2SidecarBinding> bindings;

        [[nodiscard]] bool admitted() const noexcept {
            return status == Gles2SidecarStatus::Admitted;
        }
    };

    // One split fragment variant of a paired-source MRT translation: the
    // original GLSL attachment `location` and the variant's single-output
    // fragment outcome.
    struct Gles2SidecarMrtVariant {
        std::uint32_t location = 0;
        Gles2SidecarOutcome fragment;
    };

    // The paired-source MRT split outcome. On admit `vertex` is admitted and
    // `variants` carries exactly one entry per pass output, sorted by
    // ascending original location; on any decline `variants` is empty and
    // `vertex` carries the precise paired failure (a load failure yields the
    // same failure for the vertex).
    struct Gles2SidecarMrtOutcome {
        Gles2SidecarOutcome vertex;
        std::vector<Gles2SidecarMrtVariant> variants;
    };

    class Gles2SidecarLoader {
      public:
        // `path` selects the sidecar library; empty resolves it next to the
        // module containing this loader (hyprimate.so). `expected_abi` exists
        // so tests can exercise the mismatch decline; production callers keep
        // the default.
        explicit Gles2SidecarLoader(
            std::string path = {}, std::int32_t expected_abi = HYPRIMATE_GLES2_ABI_VERSION);
        ~Gles2SidecarLoader();

        Gles2SidecarLoader(const Gles2SidecarLoader &) = delete;
        Gles2SidecarLoader &operator=(const Gles2SidecarLoader &) = delete;

        // Loads at most once, then translates through the ABI. Never throws.
        [[nodiscard]] Gles2SidecarOutcome translate(const Gles2SidecarRequest &request);

        // Loads at most once, then translates an ESSL 300 es pair through the
        // ABI. Returns (vertex, fragment) outcomes; the pair is atomic, so both
        // are Admitted or both are Declined (a load failure yields the same
        // failure for both). Never throws.
        [[nodiscard]] std::pair<Gles2SidecarOutcome, Gles2SidecarOutcome> translate_sources(
            const Gles2SidecarSourceRequest &request);

        // Loads at most once, then translates an ESSL 300 es pair whose
        // fragment writes more than one output through the ABI's MRT split.
        // The split is atomic: on admit the vertex and every variant are
        // admitted with variants sorted by original attachment location; on
        // any decline `variants` is empty and `vertex` carries the failure (a
        // load failure yields the same failure for the vertex). Never throws.
        [[nodiscard]] Gles2SidecarMrtOutcome translate_mrt_sources(
            const Gles2SidecarSourceRequest &request);

      private:
        struct Abi;
        void translate_impl();
        std::string m_path;
        std::int32_t m_expected_abi;
        std::once_flag m_load_once;
        // Valid once m_load_once has run: either the loaded ABI or the cached
        // load failure outcome (status one of LibraryAbsent/SymbolMissing/
        // AbiMismatch, reason set).
        Abi *m_abi = nullptr;
        Gles2SidecarOutcome cached_load_failure;
    };

    // Process-wide default loader (sidecar next to hyprimate.so, header ABI).
    [[nodiscard]] Gles2SidecarLoader &default_gles2_sidecar_loader();

    // Translates through the default loader.
    [[nodiscard]] Gles2SidecarOutcome translate_gles2_via_sidecar(
        const Gles2SidecarRequest &request);

    // Translates an ESSL 300 es pair through the default loader.
    [[nodiscard]] std::pair<Gles2SidecarOutcome, Gles2SidecarOutcome>
    translate_gles2_sources_via_sidecar(const Gles2SidecarSourceRequest &request);

    // Translates a split MRT pair through the default loader.
    [[nodiscard]] Gles2SidecarMrtOutcome translate_gles2_mrt_sources_via_sidecar(
        const Gles2SidecarSourceRequest &request);
}  // namespace hyprimate::shader