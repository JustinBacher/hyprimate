#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

#include <picosha2.h>
#include <unistd.h>

#include "gl/Gles2Sidecar.h"
#include "shader/Gles2ShaderCache.hpp"

namespace hyprimate::shader {
    using std::getenv;

    namespace {
        using std::array;
        using std::uint32_t;

        // ---- Canonical little-endian serialization helpers ----

        void append_u32(std::string &out, std::uint32_t value) {
            for (std::size_t i = 0; i < 4; ++i) {
                out.push_back(static_cast<char>((value >> (8U * i)) & 0xffU));
            }
        }

        void append_u64(std::string &out, std::uint64_t value) {
            for (std::size_t i = 0; i < 8; ++i) {
                out.push_back(static_cast<char>((value >> (8U * i)) & 0xffU));
            }
        }

        void append_string(std::string &out, std::string_view value) {
            append_u32(out, static_cast<std::uint32_t>(value.size()));
            out.append(value);
        }

        constexpr std::array<char, 16> K_HEX_DIGITS{
            '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

        [[nodiscard]] std::string to_hex(std::span<const std::uint8_t> bytes) {
            std::string out;
            out.reserve(bytes.size() * 2);
            for (const std::uint8_t byte : bytes) {
                out.push_back(K_HEX_DIGITS[byte >> 4]);
                out.push_back(K_HEX_DIGITS[byte & 0x0fU]);
            }
            return out;
        }

        // ---- Bounds-checked readers over a validated buffer ----

        class BufferReader {
          public:
            explicit BufferReader(std::span<const std::uint8_t> bytes) : m_bytes(bytes) {
            }

            [[nodiscard]] bool read_u32(std::uint32_t &value) {
                if (m_offset + 4 > m_bytes.size()) {
                    return false;
                }
                value = 0;
                for (std::size_t i = 0; i < 4; ++i) {
                    value |= static_cast<std::uint32_t>(m_bytes[m_offset + i]) << (8U * i);
                }
                m_offset += 4;
                return true;
            }

            [[nodiscard]] bool read_u64(std::uint64_t &value) {
                if (m_offset + 8 > m_bytes.size()) {
                    return false;
                }
                value = 0;
                for (std::size_t i = 0; i < 8; ++i) {
                    value |= static_cast<std::uint64_t>(m_bytes[m_offset + i]) << (8U * i);
                }
                m_offset += 8;
                return true;
            }

            [[nodiscard]] bool read_bytes(std::size_t count, std::string &value) {
                if (count > m_bytes.size() - m_offset) {
                    return false;
                }
                value.assign(reinterpret_cast<const char *>(m_bytes.data() + m_offset), count);
                m_offset += count;
                return true;
            }

            [[nodiscard]] std::size_t offset() const {
                return m_offset;
            }
            [[nodiscard]] std::size_t size() const {
                return m_bytes.size();
            }
            [[nodiscard]] bool at_end() const {
                return m_offset == m_bytes.size();
            }

          private:
            std::span<const std::uint8_t> m_bytes;
            std::size_t m_offset = 0;
        };

        [[nodiscard]] bool read_string_field(BufferReader &reader, std::string &value) {
            std::uint32_t length = 0;
            if (!reader.read_u32(length)) {
                return false;
            }
            return reader.read_bytes(length, value);
        }

        // Entry file layout, all integers little-endian:
        //   magic "HYPG2SC1", schema u32, full key 32 bytes,
        //   payload length u64, SHA-256 over the payload,
        //   payload: record count + records, extension count + extensions,
        //            source length u64 + source.
        constexpr std::array<std::uint8_t, 8> K_ENTRY_MAGIC{'H', 'Y', 'P', 'G', '2', 'S', 'C', '1'};

        [[nodiscard]] std::string serialize_entry(
            const std::array<std::uint8_t, 32> &key, const Gles2ShaderCacheEntry &entry) {
            std::string payload;
            append_u32(payload, static_cast<std::uint32_t>(entry.reflection_records.size()));
            for (const auto &record : entry.reflection_records) {
                append_string(payload, record);
            }
            append_u32(payload, static_cast<std::uint32_t>(entry.required_extensions.size()));
            for (const auto &extension : entry.required_extensions) {
                append_string(payload, extension);
            }
            append_u64(payload, static_cast<std::uint64_t>(entry.translated_source.size()));
            payload.append(entry.translated_source);

            const auto checksum = gles2_sha256(std::as_bytes(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t *>(payload.data()), payload.size())));

            std::string out;
            out.reserve(8 + 4 + 32 + 8 + 32 + payload.size());
            for (const std::uint8_t byte : K_ENTRY_MAGIC) {
                out.push_back(static_cast<char>(byte));
            }
            append_u32(out, Gles2ShaderCache::SCHEMA_VERSION);
            out.append(reinterpret_cast<const char *>(key.data()), key.size());
            append_u64(out, static_cast<std::uint64_t>(payload.size()));
            out.append(reinterpret_cast<const char *>(checksum.data()), checksum.size());
            out.append(payload);
            return out;
        }
        // Pair-cache entry file layout, all integers little-endian:
        //   magic "HYPG2PC1", schema u32, full key 32 bytes,
        //   payload length u64, SHA-256 over the payload,
        //   payload: per stage -- source length u64 + source, extension
        //            count + extensions, binding count + records (nine
        //            u32 fields, then the name and source strings).
        constexpr std::array<std::uint8_t, 8> K_PAIR_ENTRY_MAGIC{
            'H', 'Y', 'P', 'G', '2', 'P', 'C', '1'};
        constexpr std::array<std::uint8_t, 8> K_MRT_ENTRY_MAGIC{
            'H', 'Y', 'P', 'G', '2', 'M', 'C', '1'};

        void append_pair_stage(std::string &payload, const Gles2PairStageEntry &stage) {
            append_u64(payload, static_cast<std::uint64_t>(stage.source.size()));
            payload.append(stage.source);
            append_u32(payload, static_cast<std::uint32_t>(stage.required_extensions.size()));
            for (const auto &extension : stage.required_extensions) {
                append_string(payload, extension);
            }
            append_u32(payload, static_cast<std::uint32_t>(stage.bindings.size()));
            for (const auto &record : stage.bindings) {
                append_u32(payload, record.kind);
                append_u32(payload, record.location);
                append_u32(payload, record.descriptor_set);
                append_u32(payload, record.binding);
                append_u32(payload, record.scalar_type);
                append_u32(payload, record.role);
                append_u32(payload, record.components);
                append_u32(payload, record.columns);
                append_u32(payload, record.array_size);
                append_string(payload, record.name);
                append_string(payload, record.source);
            }
        }

        [[nodiscard]] std::string serialize_pair_entry(
            const std::array<std::uint8_t, 32> &key, const Gles2PairSourceCacheEntry &entry) {
            std::string payload;
            append_pair_stage(payload, entry.vertex);
            append_pair_stage(payload, entry.fragment);

            const auto checksum = gles2_sha256(std::as_bytes(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t *>(payload.data()), payload.size())));

            std::string out;
            out.reserve(8 + 4 + 32 + 8 + 32 + payload.size());
            for (const std::uint8_t byte : K_PAIR_ENTRY_MAGIC) {
                out.push_back(static_cast<char>(byte));
            }
            append_u32(out, Gles2PairSourceCache::SCHEMA_VERSION);
            out.append(reinterpret_cast<const char *>(key.data()), key.size());
            append_u64(out, static_cast<std::uint64_t>(payload.size()));
            out.append(reinterpret_cast<const char *>(checksum.data()), checksum.size());
            out.append(payload);
            return out;
        }

        [[nodiscard]] std::string serialize_mrt_entry(
            const std::array<std::uint8_t, 32> &key, const Gles2MrtSourceCacheEntry &entry) {
            std::string payload;
            append_pair_stage(payload, entry.vertex);
            append_u32(payload, static_cast<std::uint32_t>(entry.variants.size()));
            for (const auto &variant : entry.variants) {
                append_u32(payload, variant.location);
                append_pair_stage(payload, variant.fragment);
            }

            const auto checksum = gles2_sha256(std::as_bytes(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t *>(payload.data()), payload.size())));

            std::string out;
            out.reserve(8 + 4 + 32 + 8 + 32 + payload.size());
            for (const std::uint8_t byte : K_MRT_ENTRY_MAGIC) {
                out.push_back(static_cast<char>(byte));
            }
            append_u32(out, Gles2MrtSourceCache::SCHEMA_VERSION);
            out.append(reinterpret_cast<const char *>(key.data()), key.size());
            append_u64(out, static_cast<std::uint64_t>(payload.size()));
            out.append(reinterpret_cast<const char *>(checksum.data()), checksum.size());
            out.append(payload);
            return out;
        }

        // Reads one stage out of a validated payload. Every count and length
        // is checked against the bytes that remain, and the enum-shaped
        // fields are range-checked against the sidecar ABI's binding kinds,
        // scalar kinds and uniform roles, so an incompatible record is a
        // miss rather than a published half-record.
        [[nodiscard]] bool read_pair_stage(BufferReader &reader, Gles2PairStageEntry &stage) {
            std::uint64_t source_length = 0;
            if (!reader.read_u64(source_length)) {
                return false;
            }
            if (!reader.read_bytes(static_cast<std::size_t>(source_length), stage.source)) {
                return false;
            }
            std::uint32_t extension_count = 0;
            if (!reader.read_u32(extension_count)) {
                return false;
            }
            for (std::uint32_t i = 0; i < extension_count; ++i) {
                std::string extension;
                if (!read_string_field(reader, extension)) {
                    return false;
                }
                stage.required_extensions.push_back(std::move(extension));
            }
            std::uint32_t binding_count = 0;
            if (!reader.read_u32(binding_count)) {
                return false;
            }
            for (std::uint32_t i = 0; i < binding_count; ++i) {
                Gles2PairBindingRecord record;
                array<uint32_t, 9> fields{};
                bool fields_ok = true;
                for (std::uint32_t &field : fields) {
                    fields_ok = fields_ok && reader.read_u32(field);
                }
                if (!fields_ok) {
                    return false;
                }
                record.kind = fields[0];
                record.location = fields[1];
                record.descriptor_set = fields[2];
                record.binding = fields[3];
                record.scalar_type = fields[4];
                record.role = fields[5];
                record.components = fields[6];
                record.columns = fields[7];
                record.array_size = fields[8];
                if (record.kind > HYPRIMATE_GLES2_BINDING_SAMPLER ||
                    record.scalar_type > HYPRIMATE_GLES2_SCALAR_OPAQUE ||
                    record.role > HYPRIMATE_GLES2_ROLE_LOWERED_UINT32) {
                    return false;
                }
                // Attributes and uniforms both carry component and matrix column counts (1..4);
                // sampler records do not carry a value shape at all.
                if (record.kind == HYPRIMATE_GLES2_BINDING_SAMPLER) {
                    if ((record.components != 0U) || (record.columns != 0U) ||
                        (record.array_size != 0U)) {
                        return false;
                    }
                } else {
                    if ((record.components == 0U) || record.components > 4 ||
                        (record.array_size == 0U) || (record.columns == 0U) || record.columns > 4) {
                        return false;
                    }
                }
                if (!read_string_field(reader, record.name)) {
                    return false;
                }
                if (!read_string_field(reader, record.source)) {
                    return false;
                }
                stage.bindings.push_back(std::move(record));
            }
            return true;
        }

        // Creates `directory`, writes `serialized` to a temporary file in it
        // and renames it onto `final_path`: readers see either no entry or
        // one complete entry, and concurrent writers of one key leave
        // exactly one of them.
        [[nodiscard]] std::expected<void, std::string> write_entry_atomically(
            const std::filesystem::path &directory,
            const std::string &hex,
            const std::filesystem::path &final_path,
            const std::string &serialized) {
            std::error_code error;
            std::filesystem::create_directories(directory, error);
            if (error) {
                return std::unexpected(
                    "cannot create " + directory.string() + ": " + error.message());
            }

            std::string template_path = directory.string() + "/" + hex + ".bin.tmp.XXXXXX";
            std::vector<char> mutable_template(template_path.begin(), template_path.end());
            mutable_template.push_back('\0');
            const int fd = ::mkstemp(mutable_template.data());
            if (fd < 0) {
                const int error = errno;
                return std::unexpected("cannot create temporary file: " +
                                       std::error_code(error, std::generic_category()).message());
            }
            const std::string temporaryPath = mutable_template.data();
            const auto written = ::write(fd, serialized.data(), serialized.size());
            const int writeError = written < 0 ? errno : 0;

            const int closeResult = ::close(fd);
            const int closeError = closeResult != 0 ? errno : 0;

            if (written < 0) {
                ::unlink(temporaryPath.c_str());
                return std::unexpected(
                    "temporary write failed: " +
                    std::error_code(writeError, std::generic_category()).message());
            }

            if (static_cast<std::size_t>(written) != serialized.size()) {
                ::unlink(temporaryPath.c_str());
                return std::unexpected("temporary write was incomplete");
            }

            if (closeResult != 0) {
                ::unlink(temporaryPath.c_str());
                return std::unexpected(
                    "temporary file close failed: " +
                    std::error_code(closeError, std::generic_category()).message());
            }

            if (::rename(temporaryPath.c_str(), final_path.c_str()) != 0) {
                const int renameError = errno;
                ::unlink(temporaryPath.c_str());
                return std::unexpected(
                    "rename failed: " +
                    std::error_code(renameError, std::generic_category()).message());
            }
            return {};
        }

    }  // namespace

    std::array<std::uint8_t, 32> gles2_sha256(std::span<const std::byte> data) {
        // PicoSHA2 buffers each process() input. Limit the size of that copy.
        constexpr std::size_t K_CHUNK_BYTES = 16U * 1024U;
        picosha2::hash256_one_by_one hasher;
        while (!data.empty()) {
            const auto size = std::min(data.size(), K_CHUNK_BYTES);
            const auto *first = reinterpret_cast<const unsigned char *>(data.data());
            hasher.process(first, first + size);
            data = data.subspan(size);
        }
        hasher.finish();
        std::array<std::uint8_t, picosha2::k_digest_size> digest{};
        hasher.get_hash_bytes(digest.begin(), digest.end());
        return digest;
    }

    Gles2ShaderCache::Gles2ShaderCache(std::string base_dir) : m_base_dir(std::move(base_dir)) {
    }

    // Assumes the process environment is not modified concurrently.
    std::string Gles2ShaderCache::resolve_base_dir() {
        // NOLINTBEGIN(concurrency-mt-unsafe)
        if (const char *xdg = std::getenv("XDG_CACHE_HOME"); xdg != nullptr && xdg[0] != '\0') {
            return xdg;
        }

        if (const char *home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
            return std::string(home) + "/.cache";
        }
        // NOLINTEND(concurrency-mt-unsafe)

        return {};
    }
    std::array<std::uint8_t, 32> Gles2ShaderCache::key_digest(const Gles2ShaderCacheKey &key) {
        // Canonical, versioned serialization: a format tag, then every key
        // input as length-prefixed bytes in a fixed order, then the SPIR-V
        // words as raw little-endian content. The tag keeps later key-format
        // changes from colliding with earlier ones.
        std::string canonical;
        canonical.append("hyprimate-gles2-cache-v1\n");
        append_string(canonical, key.glslang_version);
        append_string(canonical, key.spirv_cross_commit);
        append_string(canonical, key.translator_abi_version);
        append_string(canonical, key.stage);
        append_string(canonical, key.entry_point);
        append_string(canonical, key.extension_profile);
        append_u32(canonical, static_cast<std::uint32_t>(key.compiler_options.size()));
        for (const auto &option : key.compiler_options) {
            append_string(canonical, option);
        }
        append_u64(canonical, static_cast<std::uint64_t>(key.spirv_words.size()));
        canonical.append(reinterpret_cast<const char *>(key.spirv_words.data()),
            key.spirv_words.size() * sizeof(std::uint32_t));
        return gles2_sha256(std::as_bytes(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t *>(canonical.data()), canonical.size())));
    }

    std::string Gles2ShaderCache::key_hex(const Gles2ShaderCacheKey &key) {
        return to_hex(key_digest(key));
    }

    std::string Gles2ShaderCache::entry_path(const std::string &hex) const {
        return m_base_dir + "/hyprimate/gles2-v1/" + hex.substr(0, 2) + "/" + hex + ".bin";
    }

    std::optional<Gles2ShaderCacheEntry> Gles2ShaderCache::lookup(
        const Gles2ShaderCacheKey &key) const {
        try {
            const std::string hex = key_hex(key);
            const std::string path = entry_path(hex);
            std::error_code error;
            const auto size = std::filesystem::file_size(path, error);
            if (error || size > static_cast<std::uintmax_t>(MAX_ENTRY_BYTES)) {
                return std::nullopt;
            }

            std::ifstream file(path, std::ios::binary);
            if (!file) {
                return std::nullopt;
            }

            std::string raw;
            raw.resize(static_cast<std::size_t>(size));
            file.read(raw.data(), static_cast<std::streamsize>(raw.size()));
            const std::streamsize readCount = file.gcount();
            if (std::cmp_not_equal(readCount, raw.size())) {
                return std::nullopt;
            }
            raw.resize(static_cast<std::size_t>(readCount));

            const std::span<const std::uint8_t> bytes(
                reinterpret_cast<const std::uint8_t *>(raw.data()), raw.size());
            BufferReader reader(bytes);

            std::string magic(8, '\0');
            if (!reader.read_bytes(8, magic) ||
                std::memcmp(magic.data(), K_ENTRY_MAGIC.data(), K_ENTRY_MAGIC.size()) != 0) {
                return std::nullopt;
            }

            std::uint32_t schema = 0;
            if (!reader.read_u32(schema) || schema != SCHEMA_VERSION) {
                return std::nullopt;
            }

            std::string stored_key_raw(32, '\0');
            if (!reader.read_bytes(32, stored_key_raw)) {
                return std::nullopt;
            }
            if (to_hex(std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t *>(stored_key_raw.data()), 32)) != hex) {
                return std::nullopt;
            }

            std::uint64_t payload_length = 0;
            if (!reader.read_u64(payload_length)) {
                return std::nullopt;
            }
            std::string checksum(32, '\0');
            if (!reader.read_bytes(32, checksum)) {
                return std::nullopt;
            }
            if (payload_length > MAX_ENTRY_BYTES) {
                return std::nullopt;
            }
            const std::span<const std::uint8_t> payload = bytes.subspan(reader.offset());
            if (payload.size() != payload_length) {
                return std::nullopt;
            }
            std::array<std::uint8_t, 32> stored_digest{};
            std::memcpy(stored_digest.data(), checksum.data(), stored_digest.size());
            if (stored_digest != gles2_sha256(std::as_bytes(payload))) {
                return std::nullopt;
            }

            // Parse the validated payload. Every length is checked against
            // the bytes that remain, so no field can overrun the buffer.
            BufferReader payload_reader(payload);
            Gles2ShaderCacheEntry entry;
            std::uint32_t record_count = 0;
            if (!payload_reader.read_u32(record_count)) {
                return std::nullopt;
            }
            for (std::uint32_t i = 0; i < record_count; ++i) {
                std::string record;
                if (!read_string_field(payload_reader, record)) {
                    return std::nullopt;
                }
                entry.reflection_records.push_back(std::move(record));
            }
            std::uint32_t extension_count = 0;
            if (!payload_reader.read_u32(extension_count)) {
                return std::nullopt;
            }
            for (std::uint32_t i = 0; i < extension_count; ++i) {
                std::string extension;
                if (!read_string_field(payload_reader, extension)) {
                    return std::nullopt;
                }
                entry.required_extensions.push_back(std::move(extension));
            }
            std::uint64_t source_length = 0;
            if (!payload_reader.read_u64(source_length)) {
                return std::nullopt;
            }
            if (source_length != payload_reader.size() - payload_reader.offset()) {
                return std::nullopt;
            }
            if (!payload_reader.read_bytes(
                    static_cast<std::size_t>(source_length), entry.translated_source)) {
                return std::nullopt;
            }
            if (!payload_reader.at_end()) {
                return std::nullopt;
            }
            return entry;
        } catch (const std::exception &) {
            return std::nullopt;
        }
    }

    std::expected<void, std::string> Gles2ShaderCache::store(
        const Gles2ShaderCacheKey &key, const Gles2ShaderCacheEntry &entry) {
        try {
            const auto digest = key_digest(key);
            const std::string hex = to_hex(digest);
            const std::string serialized = serialize_entry(digest, entry);
            if (serialized.size() > MAX_ENTRY_BYTES) {
                return std::unexpected(
                    "cache entry exceeds the " + std::to_string(MAX_ENTRY_BYTES) + "-byte cap");
            }

            const std::filesystem::path finalPath = entry_path(hex);
            return write_entry_atomically(finalPath.parent_path(), hex, finalPath, serialized);
        } catch (const std::exception &error) {
            return std::unexpected(std::string("cache store failed: ") + error.what());
        }
    }

    Gles2PairSourceCache::Gles2PairSourceCache(std::string base_dir)
        : m_base_dir(std::move(base_dir)) {
    }

    std::array<std::uint8_t, 32> Gles2PairSourceCache::key_digest(
        const Gles2PairSourceCacheKey &key) {
        // Canonical, versioned serialization: the translator revision first
        // (a translator change invalidates every entry regardless of the
        // sources), then the semantic request options, then every volume-
        // atlas association (count, then name and descriptor/layout fields
        // in fixed order), then every packed-field association (count, then name and lanes), then
        // both sources as exact length-prefixed bytes.
        std::string canonical;
        canonical.append("hyprimate-gles2-pair-cache-v2\n");
        append_string(canonical, key.translator_revision);
        append_u32(canonical, key.is_es);
        append_u32(canonical, key.major_version);
        append_u32(canonical, key.minor_version);
        append_u32(canonical, key.fragment_highp_float);
        append_u32(canonical, key.vertex_uint32_prelude_supported);
        append_u32(canonical, key.fragment_uint32_prelude_supported);
        append_u32(canonical, key.standard_derivatives_available);
        append_u32(canonical, key.shader_texture_lod_available);
        append_u32(canonical, key.draw_buffers_available);
        append_u32(canonical, static_cast<std::uint32_t>(key.volume_atlases.size()));
        for (const auto &record : key.volume_atlases) {
            append_string(canonical, record.sampler_name);
            append_u32(canonical, record.width);
            append_u32(canonical, record.height);
            append_u32(canonical, record.depth);
            append_u32(canonical, record.filter);
            append_u32(canonical, record.wrap_x);
            append_u32(canonical, record.wrap_y);
            append_u32(canonical, record.wrap_z);
            append_u32(canonical, record.mipmapped);
            append_u32(canonical, record.tiles_per_row);
            append_u32(canonical, record.tiles_per_column);
            append_u32(canonical, record.tiles);
            append_u32(canonical, record.atlas_width);
            append_u32(canonical, record.atlas_height);
        }
        append_u32(canonical, static_cast<std::uint32_t>(key.packed_fields.size()));
        for (const auto &record : key.packed_fields) {
            append_string(canonical, record.sampler_name);
            append_u32(canonical, record.lanes);
        }
        append_u64(canonical, static_cast<std::uint64_t>(key.vertex_source.size()));
        canonical.append(
            reinterpret_cast<const char *>(key.vertex_source.data()), key.vertex_source.size());
        append_u64(canonical, static_cast<std::uint64_t>(key.fragment_source.size()));
        canonical.append(
            reinterpret_cast<const char *>(key.fragment_source.data()), key.fragment_source.size());
        return gles2_sha256(std::as_bytes(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t *>(canonical.data()), canonical.size())));
    }

    std::string Gles2PairSourceCache::key_hex(const Gles2PairSourceCacheKey &key) {
        return to_hex(key_digest(key));
    }

    std::string Gles2PairSourceCache::entry_path(const std::string &hex) const {
        return m_base_dir + "/hyprimate/gles2-pair-v1/" + hex.substr(0, 2) + "/" + hex + ".bin";
    }

    std::optional<Gles2PairSourceCacheEntry> Gles2PairSourceCache::lookup(
        const Gles2PairSourceCacheKey &key) const {
        try {
            const std::string hex = key_hex(key);
            const std::string path = entry_path(hex);
            std::error_code error;
            const auto size = std::filesystem::file_size(path, error);
            if (error || size > static_cast<std::uintmax_t>(MAX_ENTRY_BYTES)) {
                return std::nullopt;
            }

            std::ifstream file(path, std::ios::binary);
            if (!file) {
                return std::nullopt;
            }
            std::string raw;
            raw.resize(static_cast<std::size_t>(size));
            file.read(raw.data(), static_cast<std::streamsize>(raw.size()));
            const std::streamsize readCount = file.gcount();
            if (std::cmp_not_equal(readCount, raw.size())) {
                return std::nullopt;
            }
            raw.resize(static_cast<std::size_t>(readCount));

            const std::span<const std::uint8_t> bytes(
                reinterpret_cast<const std::uint8_t *>(raw.data()), raw.size());
            BufferReader reader(bytes);

            std::string magic(8, '\0');
            if (!reader.read_bytes(8, magic) ||
                std::memcmp(magic.data(), K_PAIR_ENTRY_MAGIC.data(), K_PAIR_ENTRY_MAGIC.size()) !=
                    0) {
                return std::nullopt;
            }

            std::uint32_t schema = 0;
            if (!reader.read_u32(schema) || schema != SCHEMA_VERSION) {
                return std::nullopt;
            }

            std::string stored_key_raw(32, '\0');
            if (!reader.read_bytes(32, stored_key_raw)) {
                return std::nullopt;
            }
            if (to_hex(std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t *>(stored_key_raw.data()), 32)) != hex) {
                return std::nullopt;
            }

            std::uint64_t payload_length = 0;
            if (!reader.read_u64(payload_length)) {
                return std::nullopt;
            }
            std::string checksum(32, '\0');
            if (!reader.read_bytes(32, checksum)) {
                return std::nullopt;
            }
            if (payload_length > MAX_ENTRY_BYTES) {
                return std::nullopt;
            }
            const std::span<const std::uint8_t> payload = bytes.subspan(reader.offset());
            if (payload.size() != payload_length) {
                return std::nullopt;
            }
            std::array<std::uint8_t, 32> stored_digest{};
            std::memcpy(stored_digest.data(), checksum.data(), stored_digest.size());
            if (stored_digest != gles2_sha256(std::as_bytes(payload))) {
                return std::nullopt;
            }

            Gles2PairSourceCacheEntry entry;
            BufferReader payload_reader(payload);
            if (!read_pair_stage(payload_reader, entry.vertex)) {
                return std::nullopt;
            }
            if (!read_pair_stage(payload_reader, entry.fragment)) {
                return std::nullopt;
            }
            if (!payload_reader.at_end()) {
                return std::nullopt;
            }
            return entry;
        } catch (const std::exception &) {
            return std::nullopt;
        }
    }

    std::expected<void, std::string> Gles2PairSourceCache::store(
        const Gles2PairSourceCacheKey &key, const Gles2PairSourceCacheEntry &entry) {
        try {
            const auto digest = key_digest(key);
            const std::string hex = to_hex(digest);
            const std::string serialized = serialize_pair_entry(digest, entry);
            if (serialized.size() > MAX_ENTRY_BYTES) {
                return std::unexpected(
                    "cache entry exceeds the " + std::to_string(MAX_ENTRY_BYTES) + "-byte cap");
            }
            const std::filesystem::path finalPath = entry_path(hex);
            return write_entry_atomically(finalPath.parent_path(), hex, finalPath, serialized);
        } catch (const std::exception &error) {
            return std::unexpected(std::string("cache store failed: ") + error.what());
        }
    }

    Gles2MrtSourceCache::Gles2MrtSourceCache(std::string base_dir)
        : m_base_dir(std::move(base_dir)) {
    }

    std::string Gles2MrtSourceCache::key_hex(const Gles2PairSourceCacheKey &key) {
        return to_hex(Gles2PairSourceCache::key_digest(key));
    }

    std::string Gles2MrtSourceCache::entry_path(const std::string &hex) const {
        return m_base_dir + "/hyprimate/gles2-mrt-v1/" + hex.substr(0, 2) + "/" + hex + ".bin";
    }

    std::optional<Gles2MrtSourceCacheEntry> Gles2MrtSourceCache::lookup(
        const Gles2PairSourceCacheKey &key) const {
        try {
            const std::string hex = key_hex(key);
            const std::string path = entry_path(hex);
            std::error_code error;
            const auto size = std::filesystem::file_size(path, error);
            if (error || size > static_cast<std::uintmax_t>(MAX_ENTRY_BYTES)) {
                return std::nullopt;
            }

            std::ifstream file(path, std::ios::binary);
            if (!file) {
                return std::nullopt;
            }
            std::string raw;
            raw.resize(static_cast<std::size_t>(size));
            file.read(raw.data(), static_cast<std::streamsize>(raw.size()));
            const std::streamsize readCount = file.gcount();
            if (std::cmp_not_equal(readCount, raw.size())) {
                return std::nullopt;
            }
            raw.resize(static_cast<std::size_t>(readCount));

            const std::span<const std::uint8_t> bytes(
                reinterpret_cast<const std::uint8_t *>(raw.data()), raw.size());
            BufferReader reader(bytes);

            std::string magic(8, '\0');
            if (!reader.read_bytes(8, magic) ||
                std::memcmp(magic.data(), K_MRT_ENTRY_MAGIC.data(), K_MRT_ENTRY_MAGIC.size()) !=
                    0) {
                return std::nullopt;
            }

            std::uint32_t schema = 0;
            if (!reader.read_u32(schema) || schema != SCHEMA_VERSION) {
                return std::nullopt;
            }

            std::string stored_key_raw(32, '\0');
            if (!reader.read_bytes(32, stored_key_raw)) {
                return std::nullopt;
            }
            if (to_hex(std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t *>(stored_key_raw.data()), 32)) != hex) {
                return std::nullopt;
            }

            std::uint64_t payload_length = 0;
            if (!reader.read_u64(payload_length)) {
                return std::nullopt;
            }
            std::string checksum(32, '\0');
            if (!reader.read_bytes(32, checksum)) {
                return std::nullopt;
            }
            if (payload_length > MAX_ENTRY_BYTES) {
                return std::nullopt;
            }
            const std::span<const std::uint8_t> payload = bytes.subspan(reader.offset());
            if (payload.size() != payload_length) {
                return std::nullopt;
            }
            std::array<std::uint8_t, 32> stored_digest{};
            std::memcpy(stored_digest.data(), checksum.data(), stored_digest.size());
            if (stored_digest != gles2_sha256(std::as_bytes(payload))) {
                return std::nullopt;
            }

            Gles2MrtSourceCacheEntry entry;
            BufferReader payload_reader(payload);
            if (!read_pair_stage(payload_reader, entry.vertex)) {
                return std::nullopt;
            }
            std::uint32_t variant_count = 0;
            if (!payload_reader.read_u32(variant_count) || variant_count == 0 ||
                variant_count > 16U) {
                return std::nullopt;
            }
            entry.variants.reserve(variant_count);
            for (std::uint32_t i = 0; i < variant_count; ++i) {
                Gles2MrtVariantEntry variant;
                if (!payload_reader.read_u32(variant.location)) {
                    return std::nullopt;
                }
                if (!read_pair_stage(payload_reader, variant.fragment)) {
                    return std::nullopt;
                }
                entry.variants.push_back(std::move(variant));
            }
            if (!payload_reader.at_end()) {
                return std::nullopt;
            }
            return entry;
        } catch (const std::exception &) {
            return std::nullopt;
        }
    }

    std::expected<void, std::string> Gles2MrtSourceCache::store(
        const Gles2PairSourceCacheKey &key, const Gles2MrtSourceCacheEntry &entry) {
        try {
            const auto digest = Gles2PairSourceCache::key_digest(key);
            const std::string hex = to_hex(digest);
            const std::string serialized = serialize_mrt_entry(digest, entry);
            if (serialized.size() > MAX_ENTRY_BYTES) {
                return std::unexpected(
                    "cache entry exceeds the " + std::to_string(MAX_ENTRY_BYTES) + "-byte cap");
            }
            const std::filesystem::path finalPath = entry_path(hex);
            return write_entry_atomically(finalPath.parent_path(), hex, finalPath, serialized);
        } catch (const std::exception &error) {
            return std::unexpected(std::string("cache store failed: ") + error.what());
        }
    }

}  // namespace hyprimate::shader
