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
        static constexpr std::size_t max_entry_bytes = 4U * 1024U * 1024U;
        static constexpr std::uint32_t schema_version = 1U;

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

}  // namespace hyprimate::shader
