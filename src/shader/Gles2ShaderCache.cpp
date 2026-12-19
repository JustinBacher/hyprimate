#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

#include <unistd.h>

#include "gl/Gles2Sidecar.h"
#include "shader/Gles2ShaderCache.hpp"

namespace hyprimate::shader {
    namespace {
        // ---- SHA-256 (FIPS 180-4) ----

        constexpr std::array<std::uint32_t, 64> k_round_constants = {
            0x428a2f98U,
            0x71374491U,
            0xb5c0fbcfU,
            0xe9b5dba5U,
            0x3956c25bU,
            0x59f111f1U,
            0x923f82a4U,
            0xab1c5ed5U,
            0xd807aa98U,
            0x12835b01U,
            0x243185beU,
            0x550c7dc3U,
            0x72be5d74U,
            0x80deb1feU,
            0x9bdc06a7U,
            0xc19bf174U,
            0xe49b69c1U,
            0xefbe4786U,
            0x0fc19dc6U,
            0x240ca1ccU,
            0x2de92c6fU,
            0x4a7484aaU,
            0x5cb0a9dcU,
            0x76f988daU,
            0x983e5152U,
            0xa831c66dU,
            0xb00327c8U,
            0xbf597fc7U,
            0xc6e00bf3U,
            0xd5a79147U,
            0x06ca6351U,
            0x14292967U,
            0x27b70a85U,
            0x2e1b2138U,
            0x4d2c6dfcU,
            0x53380d13U,
            0x650a7354U,
            0x766a0abbU,
            0x81c2c92eU,
            0x92722c85U,
            0xa2bfe8a1U,
            0xa81a664bU,
            0xc24b8b70U,
            0xc76c51a3U,
            0xd192e819U,
            0xd6990624U,
            0xf40e3585U,
            0x106aa070U,
            0x19a4c116U,
            0x1e376c08U,
            0x2748774cU,
            0x34b0bcb5U,
            0x391c0cb3U,
            0x4ed8aa4aU,
            0x5b9cca4fU,
            0x682e6ff3U,
            0x748f82eeU,
            0x78a5636fU,
            0x84c87814U,
            0x8cc70208U,
            0x90befffaU,
            0xa4506cebU,
            0xbef9a3f7U,
            0xc67178f2U,
        };

        struct Sha256Digest {
            std::array<std::uint32_t, 8> state{0x6a09e667U,
                0xbb67ae85U,
                0x3c6ef372U,
                0xa54ff53aU,
                0x510e527fU,
                0x9b05688cU,
                0x1f83d9abU,
                0x5be0cd19U};
            std::array<std::uint8_t, 64> block{};
            std::size_t block_len = 0;
            std::uint64_t total_bytes = 0;
        };

        [[nodiscard]] constexpr std::uint32_t rotr(
            std::uint32_t value, std::uint32_t bits) noexcept {
            return (value >> bits) | (value << (32U - bits));
        }

        void sha256_compress(Sha256Digest &digest, const std::uint8_t *block) noexcept {
            std::uint32_t schedule[64];
            for (std::size_t i = 0; i < 16; ++i) {
                schedule[i] =
                    (std::uint32_t(block[i * 4]) << 24) | (std::uint32_t(block[i * 4 + 1]) << 16) |
                    (std::uint32_t(block[i * 4 + 2]) << 8) | std::uint32_t(block[i * 4 + 3]);
            }
            for (std::size_t i = 16; i < 64; ++i) {
                const std::uint32_t s0 = rotr(schedule[i - 15], 7) ^ rotr(schedule[i - 15], 18) ^
                                         (schedule[i - 15] >> 3);
                const std::uint32_t s1 =
                    rotr(schedule[i - 2], 17) ^ rotr(schedule[i - 2], 19) ^ (schedule[i - 2] >> 10);
                schedule[i] = schedule[i - 16] + s0 + schedule[i - 7] + s1;
            }
            std::uint32_t a = digest.state[0];
            std::uint32_t b = digest.state[1];
            std::uint32_t c = digest.state[2];
            std::uint32_t d = digest.state[3];
            std::uint32_t e = digest.state[4];
            std::uint32_t f = digest.state[5];
            std::uint32_t g = digest.state[6];
            std::uint32_t h = digest.state[7];
            for (std::size_t i = 0; i < 64; ++i) {
                const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
                const std::uint32_t ch = (e & f) ^ (~e & g);
                const std::uint32_t temp1 = h + s1 + ch + k_round_constants[i] + schedule[i];
                const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
                const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
                const std::uint32_t temp2 = s0 + maj;
                h = g;
                g = f;
                f = e;
                e = d + temp1;
                d = c;
                c = b;
                b = a;
                a = temp1 + temp2;
            }
            digest.state[0] += a;
            digest.state[1] += b;
            digest.state[2] += c;
            digest.state[3] += d;
            digest.state[4] += e;
            digest.state[5] += f;
            digest.state[6] += g;
            digest.state[7] += h;
        }

        void sha256_update(
            Sha256Digest &digest, const std::uint8_t *data, std::size_t size) noexcept {
            digest.total_bytes += size;
            while (size > 0) {
                const std::size_t take = std::min(64U - digest.block_len, size);
                std::memcpy(digest.block.data() + digest.block_len, data, take);
                digest.block_len += take;
                data += take;
                size -= take;
                if (digest.block_len == 64) {
                    sha256_compress(digest, digest.block.data());
                    digest.block_len = 0;
                }
            }
        }

        [[nodiscard]] std::array<std::uint8_t, 32> sha256_finish(Sha256Digest digest) noexcept {
            const std::uint64_t bit_count = digest.total_bytes * 8U;
            // One 0x80 byte, zero padding up to the 8-byte length field,
            // then the 64-bit big-endian bit count. The padding fits in a
            // single 128-byte buffer for every block_len.
            std::uint8_t padding[128] = {0x80};
            // 0x80 then zeros so the block reaches 56 (mod 64) bytes; the
            // 8-byte length field then completes the 64-byte block.
            const std::size_t pad_len = (digest.block_len < 56 ? 56 : 120) - digest.block_len;
            sha256_update(digest, padding, pad_len);
            std::uint8_t length_bytes[8];
            for (std::size_t i = 0; i < 8; ++i)
                length_bytes[i] = std::uint8_t(bit_count >> (56U - 8U * i));
            sha256_update(digest, length_bytes, 8);
            std::array<std::uint8_t, 32> out{};
            for (std::size_t i = 0; i < 8; ++i) {
                out[i * 4] = std::uint8_t(digest.state[i] >> 24);
                out[i * 4 + 1] = std::uint8_t(digest.state[i] >> 16);
                out[i * 4 + 2] = std::uint8_t(digest.state[i] >> 8);
                out[i * 4 + 3] = std::uint8_t(digest.state[i]);
            }
            return out;
        }

        // ---- Canonical little-endian serialization helpers ----

        void append_u32(std::string &out, std::uint32_t value) {
            for (std::size_t i = 0; i < 4; ++i) out.push_back(char((value >> (8U * i)) & 0xffU));
        }

        void append_u64(std::string &out, std::uint64_t value) {
            for (std::size_t i = 0; i < 8; ++i) out.push_back(char((value >> (8U * i)) & 0xffU));
        }

        void append_string(std::string &out, std::string_view value) {
            append_u32(out, static_cast<std::uint32_t>(value.size()));
            out.append(value);
        }

        constexpr std::array<char, 16> k_hex_digits{
            '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

        [[nodiscard]] std::string to_hex(std::span<const std::uint8_t> bytes) {
            std::string out;
            out.reserve(bytes.size() * 2);
            for (const std::uint8_t byte : bytes) {
                out.push_back(k_hex_digits[byte >> 4]);
                out.push_back(k_hex_digits[byte & 0x0fU]);
            }
            return out;
        }

        // ---- Bounds-checked readers over a validated buffer ----

        class BufferReader {
          public:
            explicit BufferReader(std::span<const std::uint8_t> bytes) : m_bytes(bytes) {
            }

            [[nodiscard]] bool read_u32(std::uint32_t &value) {
                if (m_offset + 4 > m_bytes.size()) return false;
                value = 0;
                for (std::size_t i = 0; i < 4; ++i)
                    value |= std::uint32_t(m_bytes[m_offset + i]) << (8U * i);
                m_offset += 4;
                return true;
            }

            [[nodiscard]] bool read_u64(std::uint64_t &value) {
                if (m_offset + 8 > m_bytes.size()) return false;
                value = 0;
                for (std::size_t i = 0; i < 8; ++i)
                    value |= std::uint64_t(m_bytes[m_offset + i]) << (8U * i);
                m_offset += 8;
                return true;
            }

            [[nodiscard]] bool read_bytes(std::size_t count, std::string &value) {
                if (count > m_bytes.size() - m_offset) return false;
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
            if (!reader.read_u32(length)) return false;
            return reader.read_bytes(length, value);
        }

        // Entry file layout, all integers little-endian:
        //   magic "HYPG2SC1", schema u32, full key 32 bytes,
        //   payload length u64, SHA-256 over the payload,
        //   payload: record count + records, extension count + extensions,
        //            source length u64 + source.
        constexpr std::array<std::uint8_t, 8> k_entry_magic{'H', 'Y', 'P', 'G', '2', 'S', 'C', '1'};

        [[nodiscard]] std::string serialize_entry(
            const std::array<std::uint8_t, 32> &key, const Gles2ShaderCacheEntry &entry) {
            std::string payload;
            append_u32(payload, static_cast<std::uint32_t>(entry.reflection_records.size()));
            for (const auto &record : entry.reflection_records) append_string(payload, record);
            append_u32(payload, static_cast<std::uint32_t>(entry.required_extensions.size()));
            for (const auto &extension : entry.required_extensions)
                append_string(payload, extension);
            append_u64(payload, static_cast<std::uint64_t>(entry.translated_source.size()));
            payload.append(entry.translated_source);

            const auto checksum = gles2_sha256(std::as_bytes(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t *>(payload.data()), payload.size())));

            std::string out;
            out.reserve(8 + 4 + 32 + 8 + 32 + payload.size());
            for (const std::uint8_t byte : k_entry_magic) out.push_back(char(byte));
            append_u32(out, Gles2ShaderCache::schema_version);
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
        constexpr std::array<std::uint8_t, 8> k_pair_entry_magic{
            'H', 'Y', 'P', 'G', '2', 'P', 'C', '1'};
        constexpr std::array<std::uint8_t, 8> k_mrt_entry_magic{
            'H', 'Y', 'P', 'G', '2', 'M', 'C', '1'};

        void append_pair_stage(std::string &payload, const Gles2PairStageEntry &stage) {
            append_u64(payload, static_cast<std::uint64_t>(stage.source.size()));
            payload.append(stage.source);
            append_u32(payload, static_cast<std::uint32_t>(stage.required_extensions.size()));
            for (const auto &extension : stage.required_extensions)
                append_string(payload, extension);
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
            for (const std::uint8_t byte : k_pair_entry_magic) out.push_back(char(byte));
            append_u32(out, Gles2PairSourceCache::schema_version);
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
            for (const std::uint8_t byte : k_mrt_entry_magic) out.push_back(char(byte));
            append_u32(out, Gles2MrtSourceCache::schema_version);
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
            if (!reader.read_u64(source_length)) return false;
            if (!reader.read_bytes(static_cast<std::size_t>(source_length), stage.source))
                return false;
            std::uint32_t extension_count = 0;
            if (!reader.read_u32(extension_count)) return false;
            for (std::uint32_t i = 0; i < extension_count; ++i) {
                std::string extension;
                if (!read_string_field(reader, extension)) return false;
                stage.required_extensions.push_back(std::move(extension));
            }
            std::uint32_t binding_count = 0;
            if (!reader.read_u32(binding_count)) return false;
            for (std::uint32_t i = 0; i < binding_count; ++i) {
                Gles2PairBindingRecord record;
                std::uint32_t fields[9];
                bool fields_ok = true;
                for (std::uint32_t &field : fields) fields_ok = fields_ok && reader.read_u32(field);
                if (!fields_ok) return false;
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
                    record.role > HYPRIMATE_GLES2_ROLE_LOWERED_UINT32)
                    return false;
                // Attributes and uniforms both carry component and matrix column counts (1..4);
                // sampler records do not carry a value shape at all.
                if (record.kind == HYPRIMATE_GLES2_BINDING_SAMPLER) {
                    if (record.components || record.columns || record.array_size) return false;
                } else {
                    if (!record.components || record.components > 4 || !record.array_size ||
                        !record.columns || record.columns > 4)
                        return false;
                }
                if (!read_string_field(reader, record.name)) return false;
                if (!read_string_field(reader, record.source)) return false;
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
            if (error)
                return std::unexpected(
                    "cannot create " + directory.string() + ": " + error.message());

            std::string template_path = directory.string() + "/" + hex + ".bin.tmp.XXXXXX";
            std::vector<char> mutable_template(template_path.begin(), template_path.end());
            mutable_template.push_back('\0');
            const int fd = ::mkstemp(mutable_template.data());
            if (fd < 0)
                return std::unexpected(
                    "cannot create temporary file: " + std::string(std::strerror(errno)));
            const std::string temporary_path = mutable_template.data();
            const auto written = ::write(fd, serialized.data(), serialized.size());
            const bool write_ok = written == static_cast<ssize_t>(serialized.size());
            const int close_result = ::close(fd);
            if (!write_ok || close_result != 0) {
                const int write_error = errno;
                ::unlink(temporary_path.c_str());
                return std::unexpected(
                    std::string("temporary write failed: ") + std::strerror(write_error));
            }
            if (::rename(temporary_path.c_str(), final_path.c_str()) != 0) {
                const int rename_error = errno;
                ::unlink(temporary_path.c_str());
                return std::unexpected(
                    std::string("rename failed: ") + std::strerror(rename_error));
            }
            return {};
        }

    }  // namespace

    std::array<std::uint8_t, 32> gles2_sha256(std::span<const std::byte> data) noexcept {
        Sha256Digest digest;
        sha256_update(digest, reinterpret_cast<const std::uint8_t *>(data.data()), data.size());
        return sha256_finish(std::move(digest));
    }

    Gles2ShaderCache::Gles2ShaderCache(std::string base_dir) : m_base_dir(std::move(base_dir)) {
    }

    std::string Gles2ShaderCache::resolve_base_dir() {
        if (const char *xdg = std::getenv("XDG_CACHE_HOME"); xdg != nullptr && xdg[0] != '\0')
            return xdg;
        if (const char *home = std::getenv("HOME"); home != nullptr && home[0] != '\0')
            return std::string(home) + "/.cache";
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
        for (const auto &option : key.compiler_options) append_string(canonical, option);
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
            if (error || size > static_cast<std::uintmax_t>(max_entry_bytes)) return std::nullopt;

            std::ifstream file(path, std::ios::binary);
            if (!file) return std::nullopt;
            std::string raw;
            raw.resize(static_cast<std::size_t>(size));
            file.read(raw.data(), static_cast<std::streamsize>(raw.size()));
            const std::streamsize read_count = file.gcount();
            if (read_count != static_cast<std::streamsize>(raw.size())) return std::nullopt;
            raw.resize(static_cast<std::size_t>(read_count));

            const std::span<const std::uint8_t> bytes(
                reinterpret_cast<const std::uint8_t *>(raw.data()), raw.size());
            BufferReader reader(bytes);

            std::string magic(8, '\0');
            if (!reader.read_bytes(8, magic) ||
                std::memcmp(magic.data(), k_entry_magic.data(), k_entry_magic.size()) != 0)
                return std::nullopt;

            std::uint32_t schema = 0;
            if (!reader.read_u32(schema) || schema != schema_version) return std::nullopt;

            std::string stored_key_raw(32, '\0');
            if (!reader.read_bytes(32, stored_key_raw)) return std::nullopt;
            if (to_hex(std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t *>(stored_key_raw.data()), 32)) != hex)
                return std::nullopt;

            std::uint64_t payload_length = 0;
            if (!reader.read_u64(payload_length)) return std::nullopt;
            std::string checksum(32, '\0');
            if (!reader.read_bytes(32, checksum)) return std::nullopt;
            if (payload_length > max_entry_bytes) return std::nullopt;
            const std::span<const std::uint8_t> payload = bytes.subspan(reader.offset());
            if (payload.size() != payload_length) return std::nullopt;
            std::array<std::uint8_t, 32> stored_digest{};
            std::memcpy(stored_digest.data(), checksum.data(), stored_digest.size());
            if (stored_digest != gles2_sha256(std::as_bytes(payload))) return std::nullopt;

            // Parse the validated payload. Every length is checked against
            // the bytes that remain, so no field can overrun the buffer.
            BufferReader payload_reader(payload);
            Gles2ShaderCacheEntry entry;
            std::uint32_t record_count = 0;
            if (!payload_reader.read_u32(record_count)) return std::nullopt;
            for (std::uint32_t i = 0; i < record_count; ++i) {
                std::string record;
                if (!read_string_field(payload_reader, record)) return std::nullopt;
                entry.reflection_records.push_back(std::move(record));
            }
            std::uint32_t extension_count = 0;
            if (!payload_reader.read_u32(extension_count)) return std::nullopt;
            for (std::uint32_t i = 0; i < extension_count; ++i) {
                std::string extension;
                if (!read_string_field(payload_reader, extension)) return std::nullopt;
                entry.required_extensions.push_back(std::move(extension));
            }
            std::uint64_t source_length = 0;
            if (!payload_reader.read_u64(source_length)) return std::nullopt;
            if (source_length != payload_reader.size() - payload_reader.offset())
                return std::nullopt;
            if (!payload_reader.read_bytes(
                    static_cast<std::size_t>(source_length), entry.translated_source))
                return std::nullopt;
            if (!payload_reader.at_end()) return std::nullopt;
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
            if (serialized.size() > max_entry_bytes)
                return std::unexpected(
                    "cache entry exceeds the " + std::to_string(max_entry_bytes) + "-byte cap");

            const std::filesystem::path final_path = entry_path(hex);
            return write_entry_atomically(final_path.parent_path(), hex, final_path, serialized);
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
            if (error || size > static_cast<std::uintmax_t>(max_entry_bytes)) return std::nullopt;

            std::ifstream file(path, std::ios::binary);
            if (!file) return std::nullopt;
            std::string raw;
            raw.resize(static_cast<std::size_t>(size));
            file.read(raw.data(), static_cast<std::streamsize>(raw.size()));
            const std::streamsize read_count = file.gcount();
            if (read_count != static_cast<std::streamsize>(raw.size())) return std::nullopt;
            raw.resize(static_cast<std::size_t>(read_count));

            const std::span<const std::uint8_t> bytes(
                reinterpret_cast<const std::uint8_t *>(raw.data()), raw.size());
            BufferReader reader(bytes);

            std::string magic(8, '\0');
            if (!reader.read_bytes(8, magic) ||
                std::memcmp(magic.data(), k_pair_entry_magic.data(), k_pair_entry_magic.size()) !=
                    0)
                return std::nullopt;

            std::uint32_t schema = 0;
            if (!reader.read_u32(schema) || schema != schema_version) return std::nullopt;

            std::string stored_key_raw(32, '\0');
            if (!reader.read_bytes(32, stored_key_raw)) return std::nullopt;
            if (to_hex(std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t *>(stored_key_raw.data()), 32)) != hex)
                return std::nullopt;

            std::uint64_t payload_length = 0;
            if (!reader.read_u64(payload_length)) return std::nullopt;
            std::string checksum(32, '\0');
            if (!reader.read_bytes(32, checksum)) return std::nullopt;
            if (payload_length > max_entry_bytes) return std::nullopt;
            const std::span<const std::uint8_t> payload = bytes.subspan(reader.offset());
            if (payload.size() != payload_length) return std::nullopt;
            std::array<std::uint8_t, 32> stored_digest{};
            std::memcpy(stored_digest.data(), checksum.data(), stored_digest.size());
            if (stored_digest != gles2_sha256(std::as_bytes(payload))) return std::nullopt;

            Gles2PairSourceCacheEntry entry;
            BufferReader payload_reader(payload);
            if (!read_pair_stage(payload_reader, entry.vertex)) return std::nullopt;
            if (!read_pair_stage(payload_reader, entry.fragment)) return std::nullopt;
            if (!payload_reader.at_end()) return std::nullopt;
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
            if (serialized.size() > max_entry_bytes)
                return std::unexpected(
                    "cache entry exceeds the " + std::to_string(max_entry_bytes) + "-byte cap");
            const std::filesystem::path final_path = entry_path(hex);
            return write_entry_atomically(final_path.parent_path(), hex, final_path, serialized);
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
            if (error || size > static_cast<std::uintmax_t>(max_entry_bytes)) return std::nullopt;

            std::ifstream file(path, std::ios::binary);
            if (!file) return std::nullopt;
            std::string raw;
            raw.resize(static_cast<std::size_t>(size));
            file.read(raw.data(), static_cast<std::streamsize>(raw.size()));
            const std::streamsize read_count = file.gcount();
            if (read_count != static_cast<std::streamsize>(raw.size())) return std::nullopt;
            raw.resize(static_cast<std::size_t>(read_count));

            const std::span<const std::uint8_t> bytes(
                reinterpret_cast<const std::uint8_t *>(raw.data()), raw.size());
            BufferReader reader(bytes);

            std::string magic(8, '\0');
            if (!reader.read_bytes(8, magic) ||
                std::memcmp(magic.data(), k_mrt_entry_magic.data(), k_mrt_entry_magic.size()) != 0)
                return std::nullopt;

            std::uint32_t schema = 0;
            if (!reader.read_u32(schema) || schema != schema_version) return std::nullopt;

            std::string stored_key_raw(32, '\0');
            if (!reader.read_bytes(32, stored_key_raw)) return std::nullopt;
            if (to_hex(std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t *>(stored_key_raw.data()), 32)) != hex)
                return std::nullopt;

            std::uint64_t payload_length = 0;
            if (!reader.read_u64(payload_length)) return std::nullopt;
            std::string checksum(32, '\0');
            if (!reader.read_bytes(32, checksum)) return std::nullopt;
            if (payload_length > max_entry_bytes) return std::nullopt;
            const std::span<const std::uint8_t> payload = bytes.subspan(reader.offset());
            if (payload.size() != payload_length) return std::nullopt;
            std::array<std::uint8_t, 32> stored_digest{};
            std::memcpy(stored_digest.data(), checksum.data(), stored_digest.size());
            if (stored_digest != gles2_sha256(std::as_bytes(payload))) return std::nullopt;

            Gles2MrtSourceCacheEntry entry;
            BufferReader payload_reader(payload);
            if (!read_pair_stage(payload_reader, entry.vertex)) return std::nullopt;
            std::uint32_t variant_count = 0;
            if (!payload_reader.read_u32(variant_count) || variant_count == 0 ||
                variant_count > 16U)
                return std::nullopt;
            entry.variants.reserve(variant_count);
            for (std::uint32_t i = 0; i < variant_count; ++i) {
                Gles2MrtVariantEntry variant;
                if (!payload_reader.read_u32(variant.location)) return std::nullopt;
                if (!read_pair_stage(payload_reader, variant.fragment)) return std::nullopt;
                entry.variants.push_back(std::move(variant));
            }
            if (!payload_reader.at_end()) return std::nullopt;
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
            if (serialized.size() > max_entry_bytes)
                return std::unexpected(
                    "cache entry exceeds the " + std::to_string(max_entry_bytes) + "-byte cap");
            const std::filesystem::path final_path = entry_path(hex);
            return write_entry_atomically(final_path.parent_path(), hex, final_path, serialized);
        } catch (const std::exception &error) {
            return std::unexpected(std::string("cache store failed: ") + error.what());
        }
    }

}  // namespace hyprimate::shader
