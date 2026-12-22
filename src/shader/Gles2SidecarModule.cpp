// Implementation of the GLES 2.0 sidecar ABI (libhyprimate-gles2-compat.so).
// Only the hyprimate_gles2_* symbols are exported; build with hidden
// visibility. Single-stage translation goes through the Phase B compiler and
// admission through the C2 admit_gles2_package; paired-source translation
// first runs the production frontend (compile_gles2_sources) and then the
// same admission, so this unit adds no policy of its own. The MRT split
// additionally lowers the paired fragment through split_gles2_mrt.

#include <cstdint>
#include <cstring>
#include <exception>
#include <expected>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gl/Gles2Sidecar.h"
#include "shader/Gles2MrtSplit.hpp"
#include "shader/Gles2Runtime.hpp"
#include "shader/Gles2ShaderCache.hpp"
#include "shader/Gles2SourceFrontend.hpp"

#define HYPRIMATE_GLES2_EXPORT __attribute__((visibility("default")))

namespace {
    using hyprimate::gl::Gles2Capabilities;
    using hyprimate::gl::Gles2ExtensionCapability;
    using hyprimate::gl::Gles2VolumeFilter;
    using hyprimate::gl::Gles2VolumeWrap;
    using hyprimate::shader::admit_gles2_package;
    using hyprimate::shader::compile_gles2_sources;
    using hyprimate::shader::Gles2AdmittedShader;
    using hyprimate::shader::Gles2Attribute;
    using hyprimate::shader::Gles2PackageShader;
    using hyprimate::shader::Gles2PackedFieldInput;
    using hyprimate::shader::Gles2PairBindingRecord;
    using hyprimate::shader::Gles2PairPackedFieldRecord;
    using hyprimate::shader::Gles2PairSourceCache;
    using hyprimate::shader::Gles2PairSourceCacheEntry;
    using hyprimate::shader::Gles2PairSourceCacheKey;
    using hyprimate::shader::Gles2PairStageEntry;
    using hyprimate::shader::Gles2PairVolumeRecord;
    using hyprimate::shader::Gles2Reflection;
    using hyprimate::shader::Gles2Sampler;
    using hyprimate::shader::Gles2Stage;
    using hyprimate::shader::Gles2Translation;
    using hyprimate::shader::Gles2Uniform;
    using hyprimate::shader::Gles2UniformRole;
    using hyprimate::shader::Gles2VolumeAtlasInput;
    using hyprimate::shader::split_gles2_mrt;

    // Sidecar-owned heap strings. result_destroy (also compiled into this
    // library) releases them; keeping both sides in one module keeps the
    // allocator consistent.
    [[nodiscard]] char *clone_string(const std::string &value) {
        char *buffer = new (std::nothrow) char[value.size() + 1];
        if (!buffer) return nullptr;
        memcpy(buffer, value.data(), value.size());
        buffer[value.size()] = '\0';
        return buffer;
    }

    void release_string(const char *value) {
        delete[] const_cast<char *>(value);
    }

    [[nodiscard]] Gles2Stage to_stage(int32_t stage) {
        return stage == HYPRIMATE_GLES2_STAGE_FRAGMENT ? Gles2Stage::Fragment : Gles2Stage::Vertex;
    }

    [[nodiscard]] Gles2Capabilities make_capabilities(uint8_t is_es,
        uint8_t major_version,
        uint8_t minor_version,
        uint8_t fragment_highp_float,
        uint8_t vertex_uint32_prelude_supported,
        uint8_t fragment_uint32_prelude_supported,
        uint8_t standard_derivatives_available,
        uint8_t shader_texture_lod_available,
        uint8_t draw_buffers_available) {
        Gles2Capabilities capabilities;
        capabilities.is_es = is_es != 0;
        capabilities.major_version = major_version;
        capabilities.minor_version = minor_version;
        capabilities.fragment_highp_float = fragment_highp_float != 0;
        capabilities.vertex_uint32_prelude_supported = vertex_uint32_prelude_supported != 0;
        capabilities.fragment_uint32_prelude_supported = fragment_uint32_prelude_supported != 0;
        const auto available = [](uint8_t fact) {
            const Gles2ExtensionCapability capability{fact != 0, fact != 0};
            return capability;
        };
        capabilities.standard_derivatives = available(standard_derivatives_available);
        capabilities.shader_texture_lod = available(shader_texture_lod_available);
        capabilities.draw_buffers = available(draw_buffers_available);
        return capabilities;
    }

    [[nodiscard]] Gles2Capabilities to_capabilities(const hyprimate_gles2_request &request) {
        return make_capabilities(request.is_es,
            request.major_version,
            request.minor_version,
            request.fragment_highp_float,
            request.vertex_uint32_prelude_supported,
            request.fragment_uint32_prelude_supported,
            request.standard_derivatives_available,
            request.shader_texture_lod_available,
            request.draw_buffers_available);
    }

    [[nodiscard]] Gles2Capabilities to_capabilities(const hyprimate_gles2_source_request &request) {
        return make_capabilities(request.is_es,
            request.major_version,
            request.minor_version,
            request.fragment_highp_float,
            request.vertex_uint32_prelude_supported,
            request.fragment_uint32_prelude_supported,
            request.standard_derivatives_available,
            request.shader_texture_lod_available,
            request.draw_buffers_available);
    }

    [[nodiscard]] int32_t scalar_kind(hyprimate::shader::Gles2ScalarType type) noexcept {
        switch (type) {
            case hyprimate::shader::Gles2ScalarType::SignedInteger:
                return HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER;
            case hyprimate::shader::Gles2ScalarType::UnsignedInteger:
                return HYPRIMATE_GLES2_SCALAR_UNSIGNED_INTEGER;
            case hyprimate::shader::Gles2ScalarType::Boolean:
                return HYPRIMATE_GLES2_SCALAR_BOOLEAN;
            case hyprimate::shader::Gles2ScalarType::Opaque:
                return HYPRIMATE_GLES2_SCALAR_OPAQUE;
            case hyprimate::shader::Gles2ScalarType::Float:
                break;
        }
        return HYPRIMATE_GLES2_SCALAR_FLOAT;
    }

    [[nodiscard]] int32_t uniform_role(Gles2UniformRole role) noexcept {
        switch (role) {
            case Gles2UniformRole::TextureSize:
                return HYPRIMATE_GLES2_ROLE_TEXTURE_SIZE;
            case Gles2UniformRole::LoweredUint32:
                return HYPRIMATE_GLES2_ROLE_LOWERED_UINT32;
            case Gles2UniformRole::Plain:
                break;
        }
        return HYPRIMATE_GLES2_ROLE_PLAIN;
    }

    // Flattens the reflected bindings into sidecar-owned C records. The uniform
    // source name (Gles2Uniform.source) is carried so execution can bind
    // texture-size and lowered uint32 uniforms; attributes and samplers leave it
    // NULL. Returns false on allocation failure so the caller declines rather
    // than half-fill the result.
    bool fill_bindings(
        const Gles2Reflection &reflection, std::vector<hyprimate_gles2_binding> &out) {
        out.clear();
        out.reserve(
            reflection.attributes.size() + reflection.uniforms.size() + reflection.samplers.size());
        for (const auto &attribute : reflection.attributes) {
            hyprimate_gles2_binding record{};
            record.kind = HYPRIMATE_GLES2_BINDING_ATTRIBUTE;
            record.name = clone_string(attribute.name);
            record.location = attribute.location;
            record.scalar_type = scalar_kind(attribute.type);
            record.components = attribute.components;
            record.columns = attribute.columns;
            record.array_size = attribute.array_size;
            if (!record.name) return false;
            out.push_back(record);
        }
        for (const auto &uniform : reflection.uniforms) {
            hyprimate_gles2_binding record{};
            record.kind = HYPRIMATE_GLES2_BINDING_UNIFORM;
            record.name = clone_string(uniform.name);
            record.scalar_type = scalar_kind(uniform.type);
            record.role = uniform_role(uniform.role);
            record.components = uniform.components;
            record.columns = uniform.columns;
            record.array_size = uniform.array_size;
            if (!record.name) return false;
            if (!uniform.source.empty()) {
                record.source = clone_string(uniform.source);
                if (!record.source) {
                    release_string(record.name);
                    return false;
                }
            }
            out.push_back(record);
        }
        for (const auto &sampler : reflection.samplers) {
            hyprimate_gles2_binding record{};
            record.kind = HYPRIMATE_GLES2_BINDING_SAMPLER;
            record.name = clone_string(sampler.name);
            record.descriptor_set = sampler.descriptor_set;
            record.binding = sampler.binding;
            if (!record.name) return false;
            out.push_back(record);
        }
        return true;
    }

    void reset_result(hyprimate_gles2_result &result) {
        result.struct_size = static_cast<uint32_t>(sizeof(hyprimate_gles2_result));
        result.abi_version = HYPRIMATE_GLES2_ABI_VERSION;
        result.status = HYPRIMATE_GLES2_RESULT_DECLINED;
        result.decline_reason = nullptr;
        result.source = nullptr;
        result.extension_count = 0;
        result.required_extensions = nullptr;
        result.binding_count = 0;
        result.bindings = nullptr;
    }

    void reset_mrt_result(hyprimate_gles2_mrt_result &result) {
        result.struct_size = static_cast<uint32_t>(sizeof(hyprimate_gles2_mrt_result));
        result.abi_version = HYPRIMATE_GLES2_ABI_VERSION;
        reset_result(result.vertex);
        result.variant_count = 0;
        result.variants = nullptr;
    }

    // Owns the flattened payload while it is copied into the result.
    struct PendingPayload {
        std::vector<char *> owned_extensions;
        std::vector<hyprimate_gles2_binding> bindings;
    };

    void release_payload(PendingPayload &payload) {
        for (const char *extension : payload.owned_extensions) delete[] extension;
        for (const auto &binding : payload.bindings) {
            release_string(binding.name);
            release_string(binding.source);
        }
        payload.owned_extensions.clear();
        payload.bindings.clear();
    }

    // Copies one admitted stage's translation into `result`. On any allocation
    // failure the payload is released, `result` is left exactly as the caller
    // reset it, and false is returned so the caller declines without publishing
    // a partial result. On success the payload's strings belong to `result`.
    bool publish_result(
        const char *source, hyprimate_gles2_result &result, PendingPayload &payload);

    bool fill_result(const Gles2AdmittedShader &shader,
        hyprimate_gles2_result &result,
        PendingPayload &payload) {
        const Gles2Translation &translation = shader.translation;
        for (const auto &extension : translation.required_extensions) {
            char *clone = clone_string(extension);
            if (!clone) {
                release_payload(payload);
                return false;
            }
            payload.owned_extensions.push_back(clone);
        }
        if (!fill_bindings(translation.reflection, payload.bindings)) {
            release_payload(payload);
            return false;
        }

        const char *source = clone_string(translation.source);
        if (!source) {
            release_payload(payload);
            return false;
        }
        return publish_result(source, result, payload);
    }

    // Hands the cloned payload over to `result`: the arrays take the
    // payload's strings and the payload is left empty, so one payload can
    // serve every stage of a split. On allocation failure everything is
    // released, `result` is left exactly as the caller reset it, and false
    // is returned.
    bool publish_result(
        const char *source, hyprimate_gles2_result &result, PendingPayload &payload) {
        const auto extensions = payload.owned_extensions.empty()
                                    ? nullptr
                                    : new (std::nothrow)
                                          const char *[payload.owned_extensions.size()];
        if (!extensions && !payload.owned_extensions.empty()) {
            delete[] source;
            release_payload(payload);
            return false;
        }
        for (std::size_t index = 0; index < payload.owned_extensions.size(); ++index)
            extensions[index] = payload.owned_extensions[index];

        const auto bindings = payload.bindings.empty()
                                  ? nullptr
                                  : new (std::nothrow)
                                        hyprimate_gles2_binding[payload.bindings.size()];
        if (!bindings && !payload.bindings.empty()) {
            delete[] extensions;
            delete[] source;
            release_payload(payload);
            return false;
        }
        for (std::size_t index = 0; index < payload.bindings.size(); ++index)
            bindings[index] = payload.bindings[index];

        result.status = HYPRIMATE_GLES2_RESULT_ADMITTED;
        result.source = source;
        result.extension_count = static_cast<uint32_t>(payload.owned_extensions.size());
        result.required_extensions = extensions;
        result.binding_count = static_cast<uint32_t>(payload.bindings.size());
        result.bindings = bindings;
        payload.owned_extensions.clear();
        payload.bindings.clear();
        return true;
    }

    // The paired-source cache is wired only when the build defined a
    // non-empty HYPRIMATE_GLES2_TRANSLATOR_REVISION; an unwired build (or
    // an unusable cache base) behaves as if no cache existed.
#if defined(HYPRIMATE_GLES2_TRANSLATOR_REVISION)
    constexpr std::string_view PAIR_CACHE_REVISION = HYPRIMATE_GLES2_TRANSLATOR_REVISION;
#else
    constexpr std::string_view PAIR_CACHE_REVISION{};
#endif

    [[nodiscard]] std::string pair_cache_base_dir() {
        if (PAIR_CACHE_REVISION.empty()) return {};
        return hyprimate::shader::Gles2ShaderCache::resolve_base_dir();
    }

    // Wire validation of the paired volume-atlas associations: the count
    // bound, pointer/count consistency, GLSL identifier shape, enum ranges
    // and duplicate names are declined here, before cache or admission.
    // Descriptor/layout semantics (mipmapped, dimensions, tile consistency)
    // belong to the compiler, which declines them precisely.
    [[nodiscard]] bool is_glsl_identifier(std::string_view name) noexcept {
        if (name.empty()) return false;
        const auto letter = [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        };
        const auto digit = [](char c) { return c >= '0' && c <= '9'; };
        if (!letter(name[0])) return false;
        for (const char c : name)
            if (!letter(c) && !digit(c)) return false;
        return true;
    }

    [[nodiscard]] std::expected<std::vector<Gles2VolumeAtlasInput>, std::string> to_volume_inputs(
        const hyprimate_gles2_source_request &request) {
        if (request.volume_atlas_count == 0) {
            if (request.volume_atlases)
                return std::unexpected("volume_atlases pointer set with zero volume_atlas_count");
            return std::vector<Gles2VolumeAtlasInput>{};
        }
        if (request.volume_atlas_count > HYPRIMATE_GLES2_MAX_VOLUME_ATLASES)
            return std::unexpected(
                "volume atlas count " + std::to_string(request.volume_atlas_count) +
                " exceeds the ABI maximum " + std::to_string(HYPRIMATE_GLES2_MAX_VOLUME_ATLASES));
        if (!request.volume_atlases)
            return std::unexpected("volume_atlas_count " +
                                   std::to_string(request.volume_atlas_count) +
                                   " set without a volume_atlases array");

        std::vector<Gles2VolumeAtlasInput> inputs;
        inputs.reserve(request.volume_atlas_count);
        for (uint32_t index = 0; index < request.volume_atlas_count; ++index) {
            const auto &record = request.volume_atlases[index];
            const std::string label = "volume atlas " + std::to_string(index);
            if (!record.sampler_name) return std::unexpected(label + " has no sampler name");
            const std::string_view name(record.sampler_name);
            if (name.empty()) return std::unexpected(label + " has an empty sampler name");
            if (!is_glsl_identifier(name))
                return std::unexpected(
                    label + " sampler name '" + std::string{name} + "' is not a GLSL identifier");
            if (record.filter > HYPRIMATE_GLES2_VOLUME_FILTER_LINEAR)
                return std::unexpected(label + " filter is not a known enum value");
            for (const uint8_t wrap : {record.wrap_x, record.wrap_y, record.wrap_z})
                if (wrap > HYPRIMATE_GLES2_VOLUME_WRAP_MIRRORED_REPEAT)
                    return std::unexpected(label + " wrap is not a known enum value");
            if (record.mipmapped > 1)
                return std::unexpected(label + " mipmapped flag is not 0 or 1");
            for (const auto &existing : inputs)
                if (existing.sampler_name == name)
                    return std::unexpected(
                        "duplicate volume atlas sampler name '" + std::string{name} + "'");

            Gles2VolumeAtlasInput input;
            input.sampler_name = name;
            input.volume.width = record.width;
            input.volume.height = record.height;
            input.volume.depth = record.depth;
            input.volume.filter = static_cast<Gles2VolumeFilter>(record.filter);
            input.volume.wrap = {static_cast<Gles2VolumeWrap>(record.wrap_x),
                static_cast<Gles2VolumeWrap>(record.wrap_y),
                static_cast<Gles2VolumeWrap>(record.wrap_z)};
            input.volume.mipmapped = record.mipmapped != 0;
            input.layout.tiles_per_row = record.tiles_per_row;
            input.layout.tiles_per_column = record.tiles_per_column;
            input.layout.tiles = record.tiles;
            input.layout.atlas_width = record.atlas_width;
            input.layout.atlas_height = record.atlas_height;
            inputs.push_back(std::move(input));
        }
        return inputs;
    }

    [[nodiscard]] std::expected<std::vector<Gles2PackedFieldInput>, std::string>
    to_packed_field_inputs(const hyprimate_gles2_source_request &request) {
        if (request.packed_field_count == 0) {
            if (request.packed_fields)
                return std::unexpected("packed_fields pointer set with zero packed_field_count");
            return std::vector<Gles2PackedFieldInput>{};
        }
        if (request.packed_field_count > HYPRIMATE_GLES2_MAX_PACKED_FIELDS)
            return std::unexpected(
                "packed field count " + std::to_string(request.packed_field_count) +
                " exceeds the ABI maximum " + std::to_string(HYPRIMATE_GLES2_MAX_PACKED_FIELDS));
        if (!request.packed_fields)
            return std::unexpected("packed_field_count " +
                                   std::to_string(request.packed_field_count) +
                                   " set without a packed_fields array");

        std::vector<Gles2PackedFieldInput> inputs;
        inputs.reserve(request.packed_field_count);
        for (uint32_t index = 0; index < request.packed_field_count; ++index) {
            const auto &record = request.packed_fields[index];
            const std::string label = "packed field " + std::to_string(index);
            if (!record.sampler_name) return std::unexpected(label + " has no sampler name");
            const std::string_view name(record.sampler_name);
            if (name.empty()) return std::unexpected(label + " has an empty sampler name");
            if (!is_glsl_identifier(name))
                return std::unexpected(
                    label + " sampler name '" + std::string{name} + "' is not a GLSL identifier");
            if (record.lanes < 1 || record.lanes > 4)
                return std::unexpected(
                    label + " lanes " + std::to_string(record.lanes) + " is outside 1..4");
            for (const auto &existing : inputs)
                if (existing.sampler_name == name)
                    return std::unexpected(
                        "duplicate packed field sampler name '" + std::string{name} + "'");

            Gles2PackedFieldInput input;
            input.sampler_name = name;
            input.lanes = record.lanes;
            inputs.push_back(std::move(input));
        }
        return inputs;
    }

    // The validated associations as pair-cache key records: name plus every
    // descriptor/layout semantic field in fixed order.
    [[nodiscard]] std::vector<Gles2PairVolumeRecord> to_pair_volume_records(
        std::span<const Gles2VolumeAtlasInput> inputs) {
        std::vector<Gles2PairVolumeRecord> records;
        records.reserve(inputs.size());
        for (const auto &input : inputs) {
            Gles2PairVolumeRecord record;
            record.sampler_name = input.sampler_name;
            record.width = input.volume.width;
            record.height = input.volume.height;
            record.depth = input.volume.depth;
            record.filter = static_cast<uint32_t>(input.volume.filter);
            record.wrap_x = static_cast<uint32_t>(input.volume.wrap[0]);
            record.wrap_y = static_cast<uint32_t>(input.volume.wrap[1]);
            record.wrap_z = static_cast<uint32_t>(input.volume.wrap[2]);
            record.mipmapped = input.volume.mipmapped ? 1U : 0U;
            record.tiles_per_row = input.layout.tiles_per_row;
            record.tiles_per_column = input.layout.tiles_per_column;
            record.tiles = input.layout.tiles;
            record.atlas_width = input.layout.atlas_width;
            record.atlas_height = input.layout.atlas_height;
            records.push_back(std::move(record));
        }
        return records;
    }

    [[nodiscard]] std::vector<Gles2PairPackedFieldRecord> to_pair_packed_records(
        std::span<const Gles2PackedFieldInput> inputs) {
        std::vector<Gles2PairPackedFieldRecord> records;
        records.reserve(inputs.size());
        for (const auto &input : inputs) {
            Gles2PairPackedFieldRecord record;
            record.sampler_name = input.sampler_name;
            record.lanes = input.lanes;
            records.push_back(std::move(record));
        }
        return records;
    }

    [[nodiscard]] Gles2PairSourceCacheKey make_pair_cache_key(
        const hyprimate_gles2_source_request &request,
        std::span<const Gles2PairVolumeRecord> volume_records,
        std::span<const Gles2PairPackedFieldRecord> packed_records) {
        Gles2PairSourceCacheKey key;
        key.vertex_source = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t *>(request.vertex_source), request.vertex_length);
        key.fragment_source = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t *>(request.fragment_source),
            request.fragment_length);
        key.is_es = request.is_es;
        key.major_version = request.major_version;
        key.minor_version = request.minor_version;
        key.fragment_highp_float = request.fragment_highp_float;
        key.vertex_uint32_prelude_supported = request.vertex_uint32_prelude_supported;
        key.fragment_uint32_prelude_supported = request.fragment_uint32_prelude_supported;
        key.standard_derivatives_available = request.standard_derivatives_available;
        key.shader_texture_lod_available = request.shader_texture_lod_available;
        key.draw_buffers_available = request.draw_buffers_available;
        key.volume_atlases = volume_records;
        key.packed_fields = packed_records;
        key.translator_revision = PAIR_CACHE_REVISION;
        return key;
    }

    // Cache exactly what the cold ABI call published, including sentinel
    // shape fields that aren't meaningful for every binding kind.
    [[nodiscard]] Gles2PairStageEntry make_pair_stage_entry(const hyprimate_gles2_result &result) {
        Gles2PairStageEntry stage;
        stage.source = result.source;
        stage.required_extensions.reserve(result.extension_count);
        for (std::uint32_t i = 0; i < result.extension_count; ++i)
            stage.required_extensions.emplace_back(result.required_extensions[i]);
        stage.bindings.reserve(result.binding_count);
        for (const auto &binding : std::span(result.bindings, result.binding_count)) {
            Gles2PairBindingRecord record;
            record.kind = binding.kind;
            record.location = binding.location;
            record.descriptor_set = static_cast<std::uint32_t>(binding.descriptor_set);
            record.binding = binding.binding;
            record.scalar_type = binding.scalar_type;
            record.role = binding.role;
            record.components = binding.components;
            record.columns = binding.columns;
            record.array_size = binding.array_size;
            record.name = binding.name;
            if (binding.source) record.source = binding.source;
            stage.bindings.push_back(std::move(record));
        }
        return stage;
    }

    // Rebuilds one stage's result from a cache entry. Same allocation
    // discipline as fill_result: on failure the payload is released and the
    // result is left exactly as the caller reset it.
    bool fill_result_from_pair(const Gles2PairStageEntry &stage_entry,
        hyprimate_gles2_result &result,
        PendingPayload &payload) {
        for (const auto &extension : stage_entry.required_extensions) {
            char *clone = clone_string(extension);
            if (!clone) {
                release_payload(payload);
                return false;
            }
            payload.owned_extensions.push_back(clone);
        }
        for (const auto &record : stage_entry.bindings) {
            hyprimate_gles2_binding binding{};
            binding.kind = record.kind;
            binding.name = clone_string(record.name);
            if (!binding.name) {
                release_payload(payload);
                return false;
            }
            binding.location = record.location;
            binding.descriptor_set = static_cast<int32_t>(record.descriptor_set);
            binding.binding = record.binding;
            binding.scalar_type = static_cast<int32_t>(record.scalar_type);
            binding.role = static_cast<int32_t>(record.role);
            binding.components = record.components;
            binding.columns = record.columns;
            binding.array_size = record.array_size;
            if (!record.source.empty()) {
                binding.source = clone_string(record.source);
                if (!binding.source) {
                    release_string(binding.name);
                    release_payload(payload);
                    return false;
                }
            }
            payload.bindings.push_back(binding);
        }
        const char *source = clone_string(stage_entry.source);
        if (!source) {
            release_payload(payload);
            return false;
        }
        return publish_result(source, result, payload);
    }
}  // namespace

extern "C" {
HYPRIMATE_GLES2_EXPORT int32_t hyprimate_gles2_abi_version(void) {
    return HYPRIMATE_GLES2_ABI_VERSION;
}

HYPRIMATE_GLES2_EXPORT int32_t hyprimate_gles2_translate(
    const hyprimate_gles2_request *request, hyprimate_gles2_result *result) {
    if (!request || !result) return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (request->struct_size < sizeof(hyprimate_gles2_request))
        return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (request->abi_version != HYPRIMATE_GLES2_ABI_VERSION) return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (request->spirv_word_count != 0 && !request->spirv) return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (request->stage != HYPRIMATE_GLES2_STAGE_VERTEX &&
        request->stage != HYPRIMATE_GLES2_STAGE_FRAGMENT)
        return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (!request->pass || !request->source) return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (result->struct_size < sizeof(hyprimate_gles2_result))
        return HYPRIMATE_GLES2_ERR_BAD_REQUEST;

    reset_result(*result);

    try {
        const std::span<const std::uint32_t> spirv(
            request->spirv, static_cast<std::size_t>(request->spirv_word_count));
        const std::vector<Gles2PackageShader> package = {Gles2PackageShader{
            .pass = request->pass,
            .source = request->source,
            .stage = to_stage(request->stage),
            .spirv = spirv,
        }};
        const auto admitted = admit_gles2_package(package, to_capabilities(*request));
        if (!admitted) {
            result->status = HYPRIMATE_GLES2_RESULT_DECLINED;
            result->decline_reason = clone_string(admitted.error());
            return result->decline_reason ? HYPRIMATE_GLES2_OK : HYPRIMATE_GLES2_ERR_INTERNAL;
        }

        PendingPayload payload;
        if (!fill_result(admitted->front(), *result, payload)) return HYPRIMATE_GLES2_ERR_INTERNAL;
        return HYPRIMATE_GLES2_OK;
    } catch (...) {
        reset_result(*result);
        return HYPRIMATE_GLES2_ERR_INTERNAL;
    }
}

HYPRIMATE_GLES2_EXPORT int32_t hyprimate_gles2_translate_sources(
    const hyprimate_gles2_source_request *request,
    hyprimate_gles2_result *vertex_result,
    hyprimate_gles2_result *fragment_result) {
    if (!request || !vertex_result || !fragment_result || vertex_result == fragment_result)
        return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (request->struct_size < sizeof(hyprimate_gles2_source_request))
        return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (request->abi_version != HYPRIMATE_GLES2_ABI_VERSION) return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (!request->pass || !request->vertex_label || !request->fragment_label)
        return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (!request->vertex_source || !request->fragment_source)
        return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (vertex_result->struct_size < sizeof(hyprimate_gles2_result))
        return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (fragment_result->struct_size < sizeof(hyprimate_gles2_result))
        return HYPRIMATE_GLES2_ERR_BAD_REQUEST;

    reset_result(*vertex_result);
    reset_result(*fragment_result);

    // Declines both stages with one shared reason; returns false (and resets
    // both) if the reason string cannot be allocated so a half-declined pair is
    // never published.
    const auto declinePair = [&](const std::string &reason) -> int32_t {
        vertex_result->status = HYPRIMATE_GLES2_RESULT_DECLINED;
        vertex_result->decline_reason = clone_string(reason);
        fragment_result->status = HYPRIMATE_GLES2_RESULT_DECLINED;
        fragment_result->decline_reason = clone_string(reason);
        if (!vertex_result->decline_reason || !fragment_result->decline_reason) {
            hyprimate_gles2_result_destroy(vertex_result);
            hyprimate_gles2_result_destroy(fragment_result);
            return HYPRIMATE_GLES2_ERR_INTERNAL;
        }
        return HYPRIMATE_GLES2_OK;
    };

    try {
        const std::string_view vertexSource(request->vertex_source, request->vertex_length);
        const std::string_view fragmentSource(request->fragment_source, request->fragment_length);

        // The paired volume-atlas associations are wire-validated before
        // cache or admission; the compiler declines descriptor/layout
        // semantics precisely.
        const auto volumeInputs = to_volume_inputs(*request);
        if (!volumeInputs) return declinePair(volumeInputs.error());
        const std::vector<Gles2PairVolumeRecord> volumeRecords =
            to_pair_volume_records(*volumeInputs);
        const auto packedInputs = to_packed_field_inputs(*request);
        if (!packedInputs) return declinePair(packedInputs.error());
        const std::vector<Gles2PairPackedFieldRecord> packedRecords =
            to_pair_packed_records(*packedInputs);

        // Paired-source cache: a hit publishes the stored pair directly;
        // any miss (including an unusable cache base) falls through to the
        // live frontend + admission path below. Capability gating is part
        // of the key, so a hit was admitted under these same facts.
        const std::string cacheBase = pair_cache_base_dir();
        if (!cacheBase.empty()) {
            const Gles2PairSourceCache cache(cacheBase);
            const auto key = make_pair_cache_key(*request, volumeRecords, packedRecords);
            if (const auto cached = cache.lookup(key)) {
                PendingPayload vertex_payload;
                PendingPayload fragment_payload;
                const bool vertexOk =
                    fill_result_from_pair(cached->vertex, *vertex_result, vertex_payload);
                const bool fragmentOk =
                    fill_result_from_pair(cached->fragment, *fragment_result, fragment_payload);
                if (vertexOk && fragmentOk) return HYPRIMATE_GLES2_OK;
                // Reconstruction ran out of memory: behave as if no cache.
                hyprimate_gles2_result_destroy(vertex_result);
                hyprimate_gles2_result_destroy(fragment_result);
            }
        }

        const auto compiled = compile_gles2_sources(vertexSource, fragmentSource);
        if (!compiled) return declinePair(compiled.error());

        const std::span<const std::uint32_t> vertexSpirv(compiled->vertex);
        const std::span<const std::uint32_t> fragmentSpirv(compiled->fragment);
        const std::vector<Gles2PackageShader> package = {
            Gles2PackageShader{
                .pass = request->pass,
                .source = request->vertex_label,
                .stage = Gles2Stage::Vertex,
                .spirv = vertexSpirv,
            },
            Gles2PackageShader{
                .pass = request->pass,
                .source = request->fragment_label,
                .stage = Gles2Stage::Fragment,
                .spirv = fragmentSpirv,
            },
        };
        const auto admitted =
            admit_gles2_package(package, to_capabilities(*request), *volumeInputs, *packedInputs);
        if (!admitted) return declinePair(admitted.error());
        if (admitted->size() < 2)
            return declinePair("paired translation did not produce both stages");

        PendingPayload vertex_payload;
        PendingPayload fragment_payload;
        const bool vertexOkValue = fill_result((*admitted)[0], *vertex_result, vertex_payload);
        const bool fragmentOkValue =
            fill_result((*admitted)[1], *fragment_result, fragment_payload);
        if (!vertexOkValue || !fragmentOkValue) {
            // Allocation failed mid-pair: release whatever the successful side
            // handed to its result so neither half is published.
            hyprimate_gles2_result_destroy(vertex_result);
            hyprimate_gles2_result_destroy(fragment_result);
            return HYPRIMATE_GLES2_ERR_INTERNAL;
        }
        // Best-effort store: a cache write failure never changes the outcome.
        if (!cacheBase.empty()) {
            try {
                Gles2PairSourceCache cache(cacheBase);
                (void)cache.store(make_pair_cache_key(*request, volumeRecords, packedRecords),
                    {make_pair_stage_entry(*vertex_result),
                        make_pair_stage_entry(*fragment_result)});
            } catch (const std::exception &) {
                // Serialization is optional, even if allocating its buffer fails.
            }
        }
        return HYPRIMATE_GLES2_OK;
    } catch (...) {
        hyprimate_gles2_result_destroy(vertex_result);
        hyprimate_gles2_result_destroy(fragment_result);
        return HYPRIMATE_GLES2_ERR_INTERNAL;
    }
}

HYPRIMATE_GLES2_EXPORT int32_t hyprimate_gles2_translate_mrt_sources(
    const hyprimate_gles2_source_request *request, hyprimate_gles2_mrt_result *result) {
    if (!request || !result) return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (request->struct_size < sizeof(hyprimate_gles2_source_request))
        return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (request->abi_version != HYPRIMATE_GLES2_ABI_VERSION) return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (!request->pass || !request->vertex_label || !request->fragment_label)
        return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (!request->vertex_source || !request->fragment_source)
        return HYPRIMATE_GLES2_ERR_BAD_REQUEST;
    if (result->struct_size < sizeof(hyprimate_gles2_mrt_result))
        return HYPRIMATE_GLES2_ERR_BAD_REQUEST;

    reset_mrt_result(*result);

    // Declines the whole split with one precise reason on `vertex` and no
    // variants; resets everything if the reason string cannot be allocated so
    // a half-declined split is never published.
    const auto declineMrt = [&](const std::string &reason) -> int32_t {
        result->vertex.status = HYPRIMATE_GLES2_RESULT_DECLINED;
        result->vertex.decline_reason = clone_string(reason);
        if (!result->vertex.decline_reason) {
            hyprimate_gles2_mrt_result_destroy(result);
            return HYPRIMATE_GLES2_ERR_INTERNAL;
        }
        return HYPRIMATE_GLES2_OK;
    };

    try {
        const std::string_view vertexSource(request->vertex_source, request->vertex_length);
        const std::string_view fragmentSource(request->fragment_source, request->fragment_length);

        // The paired volume-atlas associations are wire-validated before any
        // shader work; the compiler declines descriptor/layout semantics
        // precisely.
        const auto volumeInputsValue = to_volume_inputs(*request);
        if (!volumeInputsValue) return declineMrt(volumeInputsValue.error());
        const auto packedInputsValue = to_packed_field_inputs(*request);
        if (!packedInputsValue) return declineMrt(packedInputsValue.error());
        const std::vector<Gles2PairVolumeRecord> volumeRecords =
            to_pair_volume_records(*volumeInputsValue);
        const std::vector<Gles2PairPackedFieldRecord> packedRecords =
            to_pair_packed_records(*packedInputsValue);

        // Consult the MRT-split disk cache (HYPG2MC1) before invoking glslang /
        // SPIRV-Cross. Any read error or schema mismatch is a miss.
        const std::string cacheBaseValue = hyprimate::shader::Gles2ShaderCache::resolve_base_dir();
        const Gles2PairSourceCacheKey cacheKey =
            make_pair_cache_key(*request, volumeRecords, packedRecords);
        if (!cacheBaseValue.empty()) {
            const hyprimate::shader::Gles2MrtSourceCache cache(cacheBaseValue);
            if (const auto cached = cache.lookup(cacheKey)) {
                hyprimate_gles2_mrt_variant *slots =
                    new (std::nothrow) hyprimate_gles2_mrt_variant[cached->variants.size()]();
                if (!slots) {
                    hyprimate_gles2_mrt_result_destroy(result);
                    return HYPRIMATE_GLES2_ERR_INTERNAL;
                }
                result->variants = slots;
                result->variant_count = static_cast<uint32_t>(cached->variants.size());

                PendingPayload payload;
                if (!fill_result_from_pair(cached->vertex, result->vertex, payload)) {
                    hyprimate_gles2_mrt_result_destroy(result);
                    return HYPRIMATE_GLES2_ERR_INTERNAL;
                }
                for (std::size_t index = 0; index < cached->variants.size(); ++index) {
                    slots[index].location = cached->variants[index].location;
                    reset_result(slots[index].fragment);
                    if (!fill_result_from_pair(
                            cached->variants[index].fragment, slots[index].fragment, payload)) {
                        hyprimate_gles2_mrt_result_destroy(result);
                        return HYPRIMATE_GLES2_ERR_INTERNAL;
                    }
                }
                return HYPRIMATE_GLES2_OK;
            }
        }

        // The frontend parses and links the pair once; the fragment module
        // then splits into one single-output module per original attachment.
        // The splitter declines unsupported side effects (discard, built-in
        // or depth writes, buffer/image/atomic side effects) precisely, and
        // that decline is the paired failure.
        const auto compiled = compile_gles2_sources(vertexSource, fragmentSource);
        if (!compiled) return declineMrt(compiled.error());

        const std::span<const std::uint32_t> fragmentSpirvValue(compiled->fragment);
        const auto split = split_gles2_mrt(fragmentSpirvValue);
        if (!split) return declineMrt(split.error());

        // Admission precision, required extensions and volume-atlas options
        // apply to the vertex and every split fragment alike (ABI4 request
        // shape). Each variant stage is labelled with its original output so
        // a decline names exactly which variant failed.
        std::vector<Gles2PackageShader> package;
        package.reserve(split->size() + 1);
        package.push_back(Gles2PackageShader{
            .pass = request->pass,
            .source = request->vertex_label,
            .stage = Gles2Stage::Vertex,
            .spirv = std::span<const std::uint32_t>(compiled->vertex),
        });
        std::vector<std::string> variant_labels;
        variant_labels.reserve(split->size());
        for (const auto &variant : *split) {
            std::string label{request->fragment_label};
            label += " MRT variant '";
            label += variant.name;
            label += "' (location ";
            label += std::to_string(variant.location);
            label += ")";
            variant_labels.push_back(std::move(label));
            package.push_back(Gles2PackageShader{
                .pass = request->pass,
                .source = variant_labels.back(),
                .stage = Gles2Stage::Fragment,
                .spirv = std::span<const std::uint32_t>(variant.spirv),
            });
        }
        const auto admitted = admit_gles2_package(
            package, to_capabilities(*request), *volumeInputsValue, *packedInputsValue);
        if (!admitted) return declineMrt(admitted.error());
        if (admitted->size() != split->size() + 1)
            return declineMrt("paired translation did not produce every split stage");

        // Publish atomically through the same bounded reflection/output
        // publication as the pair path: the vertex and every variant slot are
        // filled from their admitted stage, and any allocation failure
        // releases everything and publishes nothing.
        hyprimate_gles2_mrt_variant *slots =
            new (std::nothrow) hyprimate_gles2_mrt_variant[split->size()]();
        if (!slots) {
            hyprimate_gles2_mrt_result_destroy(result);
            return HYPRIMATE_GLES2_ERR_INTERNAL;
        }
        result->variants = slots;
        result->variant_count = static_cast<uint32_t>(split->size());

        PendingPayload payload;
        if (!fill_result((*admitted)[0], result->vertex, payload)) {
            hyprimate_gles2_mrt_result_destroy(result);
            return HYPRIMATE_GLES2_ERR_INTERNAL;
        }
        for (std::size_t index = 0; index < split->size(); ++index) {
            slots[index].location = (*split)[index].location;
            reset_result(slots[index].fragment);
            if (!fill_result((*admitted)[index + 1], slots[index].fragment, payload)) {
                hyprimate_gles2_mrt_result_destroy(result);
                return HYPRIMATE_GLES2_ERR_INTERNAL;
            }
        }
        if (!cacheBaseValue.empty()) {
            hyprimate::shader::Gles2MrtSourceCacheEntry entry;
            entry.vertex = make_pair_stage_entry(result->vertex);
            entry.variants.reserve(split->size());
            for (std::size_t index = 0; index < split->size(); ++index) {
                entry.variants.push_back(hyprimate::shader::Gles2MrtVariantEntry{
                    .location = slots[index].location,
                    .fragment = make_pair_stage_entry(slots[index].fragment),
                });
            }
            hyprimate::shader::Gles2MrtSourceCache cache(cacheBaseValue);
            (void)cache.store(cacheKey, entry);
        }
        return HYPRIMATE_GLES2_OK;
    } catch (...) {
        hyprimate_gles2_mrt_result_destroy(result);
        return HYPRIMATE_GLES2_ERR_INTERNAL;
    }
}

HYPRIMATE_GLES2_EXPORT void hyprimate_gles2_result_destroy(hyprimate_gles2_result *result) {
    if (!result) return;
    release_string(result->decline_reason);
    release_string(result->source);
    if (result->required_extensions) {
        for (uint32_t index = 0; index < result->extension_count; ++index)
            release_string(result->required_extensions[index]);
        delete[] result->required_extensions;
    }
    if (result->bindings) {
        for (uint32_t index = 0; index < result->binding_count; ++index) {
            release_string(result->bindings[index].name);
            release_string(result->bindings[index].source);
        }
        delete[] result->bindings;
    }
    reset_result(*result);
}

HYPRIMATE_GLES2_EXPORT void hyprimate_gles2_mrt_result_destroy(hyprimate_gles2_mrt_result *result) {
    if (!result) return;
    hyprimate_gles2_result_destroy(&result->vertex);
    if (result->variants) {
        for (uint32_t index = 0; index < result->variant_count; ++index)
            hyprimate_gles2_result_destroy(&result->variants[index].fragment);
        delete[] result->variants;
    }
    reset_mrt_result(*result);
}
}