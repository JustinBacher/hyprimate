#pragma once

// GLES 2.0 translated-shader disk cache (P3 Phase C5): a standalone,
// content-addressed cache for ESSL 1.00 translation results. Keys are
// SHA-256 digests over a canonical serialization of every input that can
// change the translation: the SPIR-V content, the translator ABI version,
// the glslang version and SPIRV-Cross commit (pinned by
// cmake/HyprimateShaderToolchain.cmake and passed in by the build), the
// stage and entry point, the compiler options and the required
// extension/capability profile.
//
// Layout: <base>/hyprimate/gles2-v1/<first-two-key-hex>/<full-key>.bin,
// where <base> is $XDG_CACHE_HOME or, when unset, $HOME/.cache. Entries
// carry magic, schema version, the full key, a payload checksum, the
// reflection records, required extensions and the translated source.
// Reads validate everything; any read problem (missing, truncated,
// corrupt, wrong magic/schema/key, unreadable, oversized) is a miss that
// the caller regenerates, never an error. Writes go through a temporary
// file in the target directory and are renamed atomically, so concurrent
// writers of one key leave exactly one complete entry. Write I/O errors
// are reported but non-fatal.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace hyprimate::shader {

    // FIPS 180-4 SHA-256 over one buffer. Pinned by known-answer tests in
    // tests/Gles2ShaderCacheTests.cpp.
    [[nodiscard]] std::array<std::uint8_t, 32> gles2_sha256(
        std::span<const std::byte> data) noexcept;

    // One cache key's inputs. All fields participate in the canonical key
    // serialization; changing any single field changes the key.
    struct Gles2ShaderCacheKey {
        std::span<const std::uint32_t> spirv_words;  // full SPIR-V module content
        std::string translator_abi_version;
        std::string glslang_version;
        std::string spirv_cross_commit;
        std::string stage;
        std::string entry_point;
        std::vector<std::string> compiler_options;  // order preserved verbatim
        std::string extension_profile;  // required extension/capability profile
    };

    // One cached translation result.
    struct Gles2ShaderCacheEntry {
        std::vector<std::string> reflection_records;
        std::vector<std::string> required_extensions;
        std::string translated_source;
    };

    class Gles2ShaderCache {
      public:
        // Entry files above this serialized size are refused on write and
        // treated as a miss on read.
        static constexpr std::size_t MAX_ENTRY_BYTES = 4U * 1024U * 1024U;
        static constexpr std::uint32_t SCHEMA_VERSION = 1U;

        // `<base>` is the cache base directory ($XDG_CACHE_HOME or
        // $HOME/.cache in production; a temporary directory in tests).
        explicit Gles2ShaderCache(std::string base_dir);

        // Resolves the production base: $XDG_CACHE_HOME when set and
        // non-empty, else $HOME/.cache, else empty when neither is usable.
        [[nodiscard]] static std::string resolve_base_dir();

        // The full lowercase hex key for `key`.
        [[nodiscard]] static std::string key_hex(const Gles2ShaderCacheKey &key);

        // The entry for `key`, or nullopt on any read problem. Never throws.
        [[nodiscard]] std::optional<Gles2ShaderCacheEntry> lookup(
            const Gles2ShaderCacheKey &key) const;

        // Stores `entry` under `key`, atomically. Fails only on I/O or
        // size-cap problems; the failure is reported, never fatal.
        [[nodiscard]] std::expected<void, std::string> store(
            const Gles2ShaderCacheKey &key, const Gles2ShaderCacheEntry &entry);

      private:
        // The 32-byte digest behind `key_hex`; shared by lookup and store.
        [[nodiscard]] static std::array<std::uint8_t, 32> key_digest(
            const Gles2ShaderCacheKey &key);
        [[nodiscard]] std::string entry_path(const std::string &key_hex) const;
        std::string m_base_dir;
    };

    // ---- Paired-source translation cache ----
    //
    // The sidecar's hyprimate_gles2_translate_sources path caches the
    // admitted ESSL 1.00 pair (both stages' source, required extensions
    // and flattened reflection) keyed on a canonical serialization of
    // every input that can change the result: the exact bytes of both
    // ESSL 300 es sources, every semantic request option (ES-ness,
    // version, precision profile per stage, extension facts), every
    // volume-atlas association (sampler name and every descriptor/layout
    // semantic field in fixed order), every packed-field association (sampler name and lanes) and
    // the translator revision the build wired (HYPRIMATE_GLES2_TRANSLATOR_REVISION). Pass names and
    // shader labels are deliberately excluded: they reach decline reasons only, and declines are
    // never cached.
    //
    // Layout: <base>/hyprimate/gles2-pair-v1/<first-two-key-hex>/<full-key>.bin.
    // Validation and atomic publication follow Gles2ShaderCache: any read
    // problem (missing, truncated, corrupt, wrong magic/schema/key,
    // unreadable, oversized, incompatible record) is a miss that the
    // caller regenerates, never an error; write problems are reported,
    // never fatal. Entries above MAX_ENTRY_BYTES are refused on write and
    // treated as a miss on read, and parsing is bounds-checked end to
    // end, so a crafted file cannot drive unbounded work.
    // One volume-atlas association inside a pair-cache key: the sampler
    // name and every descriptor/layout semantic field in fixed order. The
    // mipmapped flag is always 0 for admitted pairs (the compiler declines
    // mipmapped volumes), but it stays part of the key so a rejected
    // association can never alias an admitted one.
    struct Gles2PairVolumeRecord {
        std::string sampler_name;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t depth = 0;
        std::uint32_t filter = 0;  // Gles2VolumeFilter ordinal
        std::uint32_t wrap_x = 0;  // Gles2VolumeWrap ordinals, ordered x, y, z
        std::uint32_t wrap_y = 0;
        std::uint32_t wrap_z = 0;
        std::uint32_t mipmapped = 0;
        std::uint32_t tiles_per_row = 0;
        std::uint32_t tiles_per_column = 0;
        std::uint32_t tiles = 0;
        std::uint32_t atlas_width = 0;
        std::uint32_t atlas_height = 0;
    };
    // One packed-field binding record; sampler_name and lanes only.
    struct Gles2PairPackedFieldRecord {
        std::string sampler_name;
        std::uint32_t lanes = 0;
    };

    struct Gles2PairSourceCacheKey {
        std::span<const std::uint8_t> vertex_source;
        std::span<const std::uint8_t> fragment_source;
        std::uint8_t is_es = 0;
        std::uint8_t major_version = 0;
        std::uint8_t minor_version = 0;
        std::uint8_t fragment_highp_float = 0;
        std::uint8_t vertex_uint32_prelude_supported = 0;
        std::uint8_t fragment_uint32_prelude_supported = 0;
        std::uint8_t standard_derivatives_available = 0;
        std::uint8_t shader_texture_lod_available = 0;
        std::uint8_t draw_buffers_available = 0;
        std::span<const Gles2PairVolumeRecord> volume_atlases;
        std::span<const Gles2PairPackedFieldRecord> packed_fields;
        std::string translator_revision;
    };

    // One flattened ABI binding record; `source` is the synthetic-uniform
    // source name and empty when the record has none.
    struct Gles2PairBindingRecord {
        std::uint32_t kind = 0;
        std::uint32_t location = 0;
        std::uint32_t descriptor_set = 0;
        std::uint32_t binding = 0;
        std::uint32_t scalar_type = 0;
        std::uint32_t role = 0;
        std::uint32_t components = 1;
        std::uint32_t columns = 1;
        std::uint32_t array_size = 1;
        std::string name;
        std::string source;
    };

    struct Gles2PairStageEntry {
        std::string source;  // the admitted ESSL 1.00 translation
        std::vector<std::string> required_extensions;
        std::vector<Gles2PairBindingRecord> bindings;
    };

    struct Gles2PairSourceCacheEntry {
        Gles2PairStageEntry vertex;
        Gles2PairStageEntry fragment;
    };

    class Gles2PairSourceCache {
      public:
        static constexpr std::size_t MAX_ENTRY_BYTES = 4U * 1024U * 1024U;
        static constexpr std::uint32_t SCHEMA_VERSION = 2U;

        // `<base>` follows Gles2ShaderCache's resolution rule.
        explicit Gles2PairSourceCache(std::string base_dir);

        // The full lowercase hex key for `key`.
        [[nodiscard]] static std::string key_hex(const Gles2PairSourceCacheKey &key);

        // The entry for `key`, or nullopt on any read problem. Never throws.
        [[nodiscard]] std::optional<Gles2PairSourceCacheEntry> lookup(
            const Gles2PairSourceCacheKey &key) const;

        // Stores `entry` under `key`, atomically. Fails only on I/O or
        // size-cap problems; the failure is reported, never fatal.
        [[nodiscard]] std::expected<void, std::string> store(
            const Gles2PairSourceCacheKey &key, const Gles2PairSourceCacheEntry &entry);

        [[nodiscard]] static std::array<std::uint8_t, 32> key_digest(
            const Gles2PairSourceCacheKey &key);

      private:
        [[nodiscard]] std::string entry_path(const std::string &key_hex) const;
        std::string m_base_dir;
    };

    // ---- MRT-split translation cache ----
    //
    // Caches admitted hyprimate_gles2_translate_mrt_sources results under
    // `<base>/hyprimate/gles2-mrt-v1/<first-two-key-hex>/<full-key>.bin` using
    // magic `HYPG2MC1` and the exact same canonical key as Gles2PairSourceCache.
    struct Gles2MrtVariantEntry {
        std::uint32_t location = 0;
        Gles2PairStageEntry fragment;
    };

    struct Gles2MrtSourceCacheEntry {
        Gles2PairStageEntry vertex;
        std::vector<Gles2MrtVariantEntry> variants;
    };

    class Gles2MrtSourceCache {
      public:
        static constexpr std::size_t MAX_ENTRY_BYTES = 4U * 1024U * 1024U;
        static constexpr std::uint32_t SCHEMA_VERSION = 1U;

        explicit Gles2MrtSourceCache(std::string base_dir);

        [[nodiscard]] static std::string key_hex(const Gles2PairSourceCacheKey &key);

        [[nodiscard]] std::optional<Gles2MrtSourceCacheEntry> lookup(
            const Gles2PairSourceCacheKey &key) const;

        [[nodiscard]] std::expected<void, std::string> store(
            const Gles2PairSourceCacheKey &key, const Gles2MrtSourceCacheEntry &entry);

      private:
        [[nodiscard]] std::string entry_path(const std::string &key_hex) const;
        std::string m_base_dir;
    };

}  // namespace hyprimate::shader