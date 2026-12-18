#pragma once

// Stable C ABI for the GLES 2.0 compatibility sidecar. The host translates a
// shader stage to SPIR-V (or authors an ESSL 300 es pair), the sidecar lowers
// it to ESSL 1.00 and reflects its bindings, and the result owns every heap
// allocation it returns.
//
// ABI 5 adds the paired-source MRT split operation
// (hyprimate_gles2_translate_mrt_sources) on the unchanged ABI 4 request
// shape; ABI 4 added paired volume-atlas bindings to
// hyprimate_gles2_source_request; ABI 3 carried separate vertex and fragment
// numeric capability facts.
// ABI 6 adds the paired packed-uint field association (hyprimate_gles2_packed_field_binding) on the
// unchanged ABI 5 entry points; a host rejects a sidecar whose reported ABI differs from the
// version it was compiled against.

#include <stddef.h>
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

#define HYPRIMATE_GLES2_ABI_VERSION 6

#define HYPRIMATE_GLES2_OK 0
#define HYPRIMATE_GLES2_ERR_BAD_REQUEST 1
#define HYPRIMATE_GLES2_ERR_INTERNAL 2
#define HYPRIMATE_GLES2_ERR_UNSUPPORTED 3

#define HYPRIMATE_GLES2_STAGE_VERTEX 0
#define HYPRIMATE_GLES2_STAGE_FRAGMENT 1

#define HYPRIMATE_GLES2_RESULT_DECLINED 0
#define HYPRIMATE_GLES2_RESULT_ADMITTED 1

#define HYPRIMATE_GLES2_SCALAR_FLOAT 0
#define HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER 1
#define HYPRIMATE_GLES2_SCALAR_UNSIGNED_INTEGER 2
#define HYPRIMATE_GLES2_SCALAR_BOOLEAN 3
#define HYPRIMATE_GLES2_SCALAR_OPAQUE 4

#define HYPRIMATE_GLES2_ROLE_PLAIN 0
#define HYPRIMATE_GLES2_ROLE_TEXTURE_SIZE 1
#define HYPRIMATE_GLES2_ROLE_LOWERED_UINT32 2

#define HYPRIMATE_GLES2_BINDING_ATTRIBUTE 0
#define HYPRIMATE_GLES2_BINDING_UNIFORM 1
#define HYPRIMATE_GLES2_BINDING_SAMPLER 2

// Volume sampler facts, mirroring the host's Gles2VolumeFilter and
// Gles2VolumeWrap ordinals exactly.
#define HYPRIMATE_GLES2_VOLUME_FILTER_NEAREST 0
#define HYPRIMATE_GLES2_VOLUME_FILTER_LINEAR 1

#define HYPRIMATE_GLES2_VOLUME_WRAP_REPEAT 0
#define HYPRIMATE_GLES2_VOLUME_WRAP_CLAMP_TO_EDGE 1
#define HYPRIMATE_GLES2_VOLUME_WRAP_MIRRORED_REPEAT 2

// The largest number of volume-atlas associations one paired request may
// carry. The loader and the sidecar both enforce this bound.
#define HYPRIMATE_GLES2_MAX_VOLUME_ATLASES 64

// The largest number of packed fields one paired request may carry. The loader and the sidecar both
// enforce this bound.
#define HYPRIMATE_GLES2_MAX_PACKED_FIELDS 64

// One paired volume-atlas association: the reflected sampler `sampler_name`
// is a single-level R8 volume described by the dimension, filter, per-axis
// wrap and mipmapped facts, served through the repacked 2D atlas described
// by the layout fields. `sampler_name` is borrowed, must be a valid GLSL
// identifier, and must outlive the call. Every field is wire-validated; the
// sidecar declines unsupported or inconsistent associations precisely rather
// than guessing.
typedef struct hyprimate_gles2_volume_binding {
    const char *sampler_name;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint8_t filter;
    uint8_t wrap_x;
    uint8_t wrap_y;
    uint8_t wrap_z;
    uint8_t mipmapped;
    uint32_t tiles_per_row;
    uint32_t tiles_per_column;
    uint32_t tiles;
    uint32_t atlas_width;
    uint32_t atlas_height;
} hyprimate_gles2_volume_binding;

// One packed-uint field association: the reflected sampler `sampler_name` is a usampler2D served
// through a packed RGBA8 byte-decode lowering; `lanes` is the physical texels per logical texel
// (1..4). Borrowed, must outlive the call. NULL with a zero count keeps the pre-ABI-6 behaviour: a
// usampler2D without a matching association declines.
typedef struct hyprimate_gles2_packed_field_binding {
    const char *sampler_name;
    uint32_t lanes;
} hyprimate_gles2_packed_field_binding;

// The GLES 2.0 context snapshot the caller observed. The extension facts are
// each a single supported-and-enabled bit; the sidecar only admits a stage when
// every requirement the translation reports is available in this profile.
// One profile describes a context, shared by every stage of a request.

// One SPIR-V stage submitted for translation. `spirv` and every string are
// borrowed and must outlive the call; `pass` and `source` identify the stage in
// decline reasons and are copied verbatim into reflection output.
typedef struct hyprimate_gles2_request {
    uint32_t struct_size;
    int32_t abi_version;
    const uint32_t *spirv;
    uint32_t spirv_word_count;
    int32_t stage;
    const char *pass;
    const char *source;
    uint8_t is_es;
    uint8_t major_version;
    uint8_t minor_version;
    uint8_t fragment_highp_float;
    uint8_t vertex_uint32_prelude_supported;
    uint8_t fragment_uint32_prelude_supported;
    uint8_t standard_derivatives_available;
    uint8_t shader_texture_lod_available;
    uint8_t draw_buffers_available;
} hyprimate_gles2_request;

// One ESSL 300 es vertex/fragment pair submitted together through the
// production frontend. `vertex_source`/`vertex_length` and
// `fragment_source`/`fragment_length` are borrowed byte spans (length excludes
// any NUL terminator); `pass` names the shared pass and `vertex_label`/
// `fragment_label` identify each stage in decline reasons. The single
// `capabilities` profile below describes the caller's GLES 2.0 context for both
// stages, using the same representation as hyprimate_gles2_request.
//
// `volume_atlases` (ABI 4+) carries zero or more volume-atlas associations,
// each naming one sampler3D the host serves through a repacked R8 atlas; both
// stages of the pair receive the same associations. NULL with a zero count
// keeps the pre-ABI-4 behaviour: a sampler3D without a matching association
// declines. The array is borrowed and every record must outlive the call.
//
// `packed_fields` (ABI 6+) carries zero or more packed-uint field associations, each naming one
// usampler2D the host serves through a packed RGBA8 byte-decode lowering; both stages of the pair
// receive the same associations. NULL with a zero count keeps the pre-ABI-6 behaviour: a usampler2D
// without a matching association declines. The array is borrowed and every record must outlive the
// call.
typedef struct hyprimate_gles2_source_request {
    uint32_t struct_size;
    int32_t abi_version;
    const char *vertex_source;
    uint32_t vertex_length;
    const char *fragment_source;
    uint32_t fragment_length;
    const char *pass;
    const char *vertex_label;
    const char *fragment_label;
    uint8_t is_es;
    uint8_t major_version;
    uint8_t minor_version;
    uint8_t fragment_highp_float;
    uint8_t vertex_uint32_prelude_supported;
    uint8_t fragment_uint32_prelude_supported;
    uint8_t standard_derivatives_available;
    uint8_t shader_texture_lod_available;
    uint8_t draw_buffers_available;
    const hyprimate_gles2_volume_binding *volume_atlases;
    uint32_t volume_atlas_count;
    const hyprimate_gles2_packed_field_binding *packed_fields;
    uint32_t packed_field_count;
} hyprimate_gles2_source_request;

// One reflected binding. `source` is the exact synthetic-uniform source name
// (Gles2Uniform.source) execution uses to bind texture-size and lowered uint32
// uniforms; it is NULL for attributes, samplers, and plain uniforms. Every
// string is owned by the sidecar and released by result_destroy.
typedef struct hyprimate_gles2_binding {
    int32_t kind;
    const char *name;
    const char *source;
    uint32_t location;
    int32_t descriptor_set;
    uint32_t binding;
    int32_t scalar_type;
    int32_t role;
    uint32_t components;
    uint32_t columns;
    uint32_t array_size;
} hyprimate_gles2_binding;

// The translation result. On decline, `status` is
// HYPRIMATE_GLES2_RESULT_DECLINED and `decline_reason` explains the first unmet
// requirement. On admit, `source` is the ESSL 1.00 translation and the
// reflection arrays are populated. `hyprimate_gles2_result_destroy` releases
// everything the sidecar allocated.
typedef struct hyprimate_gles2_result {
    uint32_t struct_size;
    int32_t abi_version;
    int32_t status;
    const char *decline_reason;
    const char *source;
    uint32_t extension_count;
    const char **required_extensions;
    uint32_t binding_count;
    hyprimate_gles2_binding *bindings;
} hyprimate_gles2_result;

// One split fragment variant (ABI 5+): the original GLSL attachment
// `location` and the variant's own single-output ESSL 1.00 fragment result,
// owned and released exactly like any other result.
typedef struct hyprimate_gles2_mrt_variant {
    uint32_t location;
    hyprimate_gles2_result fragment;
} hyprimate_gles2_mrt_variant;

// The paired-source MRT split result. On decline `vertex` is DECLINED with
// the precise paired failure and `variant_count` is 0 with `variants` NULL.
// On admit `vertex` is the admitted vertex result and `variants` carries
// exactly one result per pass output, sorted by ascending original GLSL
// attachment location (the renderer's multipass contract requires dense
// 0..K-1). `hyprimate_gles2_mrt_result_destroy` releases everything.
typedef struct hyprimate_gles2_mrt_result {
    uint32_t struct_size;
    int32_t abi_version;
    hyprimate_gles2_result vertex;
    uint32_t variant_count;
    hyprimate_gles2_mrt_variant *variants;
} hyprimate_gles2_mrt_result;

#if defined(hyprimate_gles2_compat_EXPORTS)
#define HYPRIMATE_GLES2_EXPORT __attribute__((visibility("default")))
#else
#define HYPRIMATE_GLES2_EXPORT
#endif

// Returns the ABI version this sidecar was compiled against.
HYPRIMATE_GLES2_EXPORT int32_t hyprimate_gles2_abi_version(void);

// Translates one SPIR-V stage. Returns HYPRIMATE_GLES2_OK when `result` was
// produced (admitted or declined); otherwise a negative error code and `result`
// is left for the caller to ignore. The caller must always call
// hyprimate_gles2_result_destroy on `result` after a HYPRIMATE_GLES2_OK return.
HYPRIMATE_GLES2_EXPORT int32_t hyprimate_gles2_translate(
    const hyprimate_gles2_request *request, hyprimate_gles2_result *result);

// Translates an ESSL 300 es vertex/fragment pair together through the frontend.
// The pair is atomic: returns HYPRIMATE_GLES2_OK only when both results were
// produced, and then both are ADMITTED or both are DECLINED — one stage is never
// published alone. A negative error code means neither result was produced. The
// caller must call hyprimate_gles2_result_destroy on both results after an OK
// return.
HYPRIMATE_GLES2_EXPORT int32_t hyprimate_gles2_translate_sources(
    const hyprimate_gles2_source_request *request,
    hyprimate_gles2_result *vertex_result,
    hyprimate_gles2_result *fragment_result);

// Translates an ESSL 300 es pair whose fragment writes more than one output
// (the MRT split): the frontend parses and links the pair once, the fragment
// SPIR-V splits into one single-output module per original attachment
// location, and every stage — the vertex and all split fragments — is
// admitted under the same request facts. The split is atomic: returns
// HYPRIMATE_GLES2_OK only when `result` was produced, and then either the
// vertex is ADMITTED with exactly one variant per pass output (sorted by
// ascending original location) or the vertex is DECLINED with the precise
// paired failure and no variants. A negative error code means no result was
// produced. The caller must call hyprimate_gles2_mrt_result_destroy on
// `result` after an OK return.
HYPRIMATE_GLES2_EXPORT int32_t hyprimate_gles2_translate_mrt_sources(
    const hyprimate_gles2_source_request *request, hyprimate_gles2_mrt_result *result);

// Releases every allocation owned by `result` and resets it. Safe on a
// zero-initialized result and on a result produced by either entry point.
HYPRIMATE_GLES2_EXPORT void hyprimate_gles2_result_destroy(hyprimate_gles2_result *result);

// Releases every allocation owned by `result` — the vertex result, every
// variant fragment result, and the variant array — and resets it. Safe on a
// zero-initialized mrt result.
HYPRIMATE_GLES2_EXPORT void hyprimate_gles2_mrt_result_destroy(hyprimate_gles2_mrt_result *result);

#if defined(__cplusplus)
}
#endif