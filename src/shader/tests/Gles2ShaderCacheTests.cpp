#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "Check.hpp"
#include "shader/Gles2ShaderCache.hpp"

namespace {
    using hyprimate::shader::Gles2ShaderCache;
    using hyprimate::shader::Gles2ShaderCacheEntry;
    using hyprimate::shader::Gles2ShaderCacheKey;
    namespace fs = std::filesystem;

    struct TempDir {
        std::string path;
        explicit TempDir() {
            auto pattern = (fs::temp_directory_path() / "hyprimate-gles2-cache-XXXXXX").string();
            std::vector<char> buffer(pattern.begin(), pattern.end());
            buffer.push_back('\0');
            const char *made = ::mkdtemp(buffer.data());
            if (made == nullptr) throw std::runtime_error("mkdtemp failed");
            path = made;
        }
        ~TempDir() {
            std::error_code ignored;
            fs::remove_all(path, ignored);
        }
    };

    [[nodiscard]] std::string entry_path(const fs::path &base, const std::string &hex) {
        return (base / "hyprimate" / "gles2-v1" / hex.substr(0, 2) / (hex + ".bin")).string();
    }

    [[nodiscard]] std::string read_file(const std::string &path) {
        std::ifstream file(path, std::ios::binary);
        return std::string(
            (std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    }

    void write_file(const std::string &path, const std::string &contents) {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    }

    // One stable key plus the storage it points into.
    struct KeyFixture {
        std::vector<std::uint32_t> words{0x07230203U, 0x00010000U, 0x13579bdfU};
        Gles2ShaderCacheKey key{std::span<const std::uint32_t>(words),
            "abi-7",
            "glslang-15.3.0",
            "vulkan-sdk-1.4.370.0",
            "fragment",
            "main",
            {"--opt", "--es2"},
            "gles2-core"};
    };

    [[nodiscard]] Gles2ShaderCacheEntry base_entry(const std::string &source) {
        return Gles2ShaderCacheEntry{{"uniform vec4 u_color;"},
            {"GL_OES_standard_derivatives", "GL_EXT_draw_buffers"},
            source};
    }

    void sha256_known_answers() {
        const auto empty = hyprimate::shader::gles2_sha256({});
        static constexpr std::uint8_t K_EMPTY[32] = {0xe3,
            0xb0,
            0xc4,
            0x42,
            0x98,
            0xfc,
            0x1c,
            0x14,
            0x9a,
            0xfb,
            0xf4,
            0xc8,
            0x99,
            0x6f,
            0xb9,
            0x24,
            0x27,
            0xae,
            0x41,
            0xe4,
            0x64,
            0x9b,
            0x93,
            0x4c,
            0xa4,
            0x95,
            0x99,
            0x1b,
            0x78,
            0x52,
            0xb8,
            0x55};
        CHECK(std::memcmp(empty.data(), K_EMPTY, 32) == 0);

        const std::string abc{"abc"};
        const auto abcDigest =
            hyprimate::shader::gles2_sha256(std::as_bytes(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t *>(abc.data()), abc.size())));
        static constexpr std::uint8_t K_ABC[32] = {0xba,
            0x78,
            0x16,
            0xbf,
            0x8f,
            0x01,
            0xcf,
            0xea,
            0x41,
            0x41,
            0x40,
            0xde,
            0x5d,
            0xae,
            0x22,
            0x23,
            0xb0,
            0x03,
            0x61,
            0xa3,
            0x96,
            0x17,
            0x7a,
            0x9c,
            0xb4,
            0x10,
            0xff,
            0x61,
            0xf2,
            0x00,
            0x15,
            0xad};
        CHECK(std::memcmp(abcDigest.data(), K_ABC, 32) == 0);

        // FIPS 180-4 448-bit message.
        const std::string message{"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"};
        const auto digest =
            hyprimate::shader::gles2_sha256(std::as_bytes(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t *>(message.data()), message.size())));
        static constexpr std::uint8_t K_EXPECTED[32] = {0x24,
            0x8d,
            0x6a,
            0x61,
            0xd2,
            0x06,
            0x38,
            0xb8,
            0xe5,
            0xc0,
            0x26,
            0x93,
            0x0c,
            0x3e,
            0x60,
            0x39,
            0xa3,
            0x3c,
            0xe4,
            0x59,
            0x64,
            0xff,
            0x21,
            0x67,
            0xf6,
            0xec,
            0xed,
            0xd4,
            0x19,
            0xdb,
            0x06,
            0xc1};
        CHECK(std::memcmp(digest.data(), K_EXPECTED, 32) == 0);

        // Standard million-'a' vector, spanning multiple cache hash chunks.
        const std::string longMessage(1'000'000, 'a');
        const auto longDigest =
            hyprimate::shader::gles2_sha256(std::as_bytes(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t *>(longMessage.data()), longMessage.size())));
        static constexpr std::uint8_t K_LONG[32] = {0xcd,
            0xc7,
            0x6e,
            0x5c,
            0x99,
            0x14,
            0xfb,
            0x92,
            0x81,
            0xa1,
            0xc7,
            0xe2,
            0x84,
            0xd7,
            0x3e,
            0x67,
            0xf1,
            0x80,
            0x9a,
            0x48,
            0xa4,
            0x97,
            0x20,
            0x0e,
            0x04,
            0x6d,
            0x39,
            0xcc,
            0xc7,
            0x11,
            0x2c,
            0xd0};
        CHECK(std::memcmp(longDigest.data(), K_LONG, 32) == 0);
    }

    void round_trip_hit() {
        const TempDir dir;
        Gles2ShaderCache cache(dir.path);
        const KeyFixture fixture;
        const Gles2ShaderCacheEntry entry = base_entry("#version 100\nprecision mediump float;\n");
        CHECK(cache.store(fixture.key, entry).has_value());
        const auto hit = cache.lookup(fixture.key);
        CHECK(hit.has_value());
        if (hit) {
            CHECK(hit->reflection_records == entry.reflection_records);
            CHECK(hit->required_extensions == entry.required_extensions);
            CHECK(hit->translated_source == entry.translated_source);
        }
        // The documented layout: <base>/hyprimate/gles2-v1/<2 hex>/<key>.bin.
        const std::string hex = Gles2ShaderCache::key_hex(fixture.key);
        CHECK(hex.size() == 64);
        CHECK(fs::exists(entry_path(fs::path(dir.path), hex)));
    }

    void key_sensitivity() {
        const TempDir dir;
        Gles2ShaderCache cache(dir.path);
        KeyFixture fixture;
        const std::string baseline = Gles2ShaderCache::key_hex(fixture.key);
        CHECK(cache.store(fixture.key, base_entry("v1")).has_value());

        const auto mutates = [&](auto mutate) {
            KeyFixture mutated = fixture;
            // The copied key still spans the original word buffer; rebind it
            // to this fixture's own words so word mutations take effect.
            mutated.key.spirv_words = std::span<const std::uint32_t>(mutated.words);
            mutate(mutated);
            const std::string hex = Gles2ShaderCache::key_hex(mutated.key);
            CHECK(hex != baseline);
            CHECK(!cache.lookup(mutated.key).has_value());
        };
        mutates([](KeyFixture &f) { f.words[0] ^= 1U; });
        mutates([](KeyFixture &f) { f.key.translator_abi_version = "abi-8"; });
        mutates([](KeyFixture &f) { f.key.glslang_version = "glslang-15.4.0"; });
        mutates([](KeyFixture &f) { f.key.spirv_cross_commit = "vulkan-sdk-1.4.371.0"; });
        mutates([](KeyFixture &f) { f.key.stage = "vertex"; });
        mutates([](KeyFixture &f) { f.key.entry_point = "secondary"; });
        mutates([](KeyFixture &f) { f.key.compiler_options.push_back("--extra"); });
        mutates([](KeyFixture &f) { f.key.compiler_options[0] = "--opt2"; });
        mutates([](KeyFixture &f) { f.key.extension_profile = "gles2-full"; });
    }

    void corrupt_entries_rejected_and_regenerated() {
        const TempDir dir;
        Gles2ShaderCache cache(dir.path);
        const KeyFixture fixture;
        const std::string source = "#version 100\nvoid main() { gl_FragColor = vec4(1.0); }\n";
        CHECK(cache.store(fixture.key, base_entry(source)).has_value());
        const std::string hex = Gles2ShaderCache::key_hex(fixture.key);
        const std::string path = entry_path(fs::path(dir.path), hex);
        const std::string original = read_file(path);
        CHECK(!original.empty());

        // Truncated entry.
        write_file(path, original.substr(0, original.size() - 5));
        CHECK(!cache.lookup(fixture.key).has_value());

        // Corrupted payload byte (checksum catches it).
        write_file(path, original);
        std::string corrupted = original;
        corrupted[corrupted.size() - 3] = static_cast<char>(corrupted[corrupted.size() - 3] ^ 0x40);
        write_file(path, corrupted);
        CHECK(!cache.lookup(fixture.key).has_value());

        // Wrong magic.
        corrupted = original;
        corrupted[0] = 'X';
        write_file(path, corrupted);
        CHECK(!cache.lookup(fixture.key).has_value());

        // Wrong schema version.
        corrupted = original;
        corrupted[8] = static_cast<char>((corrupted[8] + 1) & 0xff);
        write_file(path, corrupted);
        CHECK(!cache.lookup(fixture.key).has_value());

        // Wrong key stored under this path.
        corrupted = original;
        corrupted[12] = static_cast<char>(corrupted[12] ^ 0xff);
        write_file(path, corrupted);
        CHECK(!cache.lookup(fixture.key).has_value());

        // Regeneration: a fresh store wins and hits again.
        write_file(path, original);
        CHECK(cache.store(fixture.key, base_entry(source + "// regenerated\n")).has_value());
        const auto hit = cache.lookup(fixture.key);
        CHECK(hit.has_value());
        if (hit) CHECK(hit->translated_source == source + "// regenerated\n");
    }

    void concurrent_writers_leave_one_complete_entry() {
        const TempDir dir;
        Gles2ShaderCache cache(dir.path);
        const KeyFixture fixture;
        const ::pid_t child = ::fork();
        CHECK(child >= 0);
        if (child == 0) {
            const auto result = cache.store(fixture.key, base_entry("writer-B"));
            ::_exit(result.has_value() ? 0 : 1);
        }
        const auto parentResult = cache.store(fixture.key, base_entry("writer-A"));
        int status = 0;
        CHECK(::waitpid(child, &status, 0) == child);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        CHECK(parentResult.has_value());

        const auto hit = cache.lookup(fixture.key);
        CHECK(hit.has_value());
        if (hit)
            CHECK(hit->translated_source == "writer-A" || hit->translated_source == "writer-B");
        // No temporary files left behind beside the entry.
        const std::string directory = (fs::path(dir.path) / "hyprimate" / "gles2-v1" /
                                       Gles2ShaderCache::key_hex(fixture.key).substr(0, 2))
                                          .string();
        int temporary_files = 0;
        for (const auto &entry : fs::directory_iterator(directory))
            if (entry.path().string().find(".tmp.") != std::string::npos) ++temporary_files;
        CHECK(temporary_files == 0);
    }

    void base_dir_environment_fallback() {
        const TempDir dir;
        const char *saved_xdg = std::getenv("XDG_CACHE_HOME");
        const char *saved_home = std::getenv("HOME");
        const std::string savedXdgValue = saved_xdg != nullptr ? saved_xdg : "";
        const std::string savedHomeValue = saved_home != nullptr ? saved_home : "";

        ::setenv("XDG_CACHE_HOME", dir.path.c_str(), 1);
        ::setenv("HOME", (dir.path + "/home").c_str(), 1);
        CHECK(Gles2ShaderCache::resolve_base_dir() == dir.path);

        ::unsetenv("XDG_CACHE_HOME");
        CHECK(Gles2ShaderCache::resolve_base_dir() == dir.path + "/home/.cache");

        ::unsetenv("HOME");
        CHECK(Gles2ShaderCache::resolve_base_dir().empty());

        if (saved_xdg != nullptr) ::setenv("XDG_CACHE_HOME", savedXdgValue.c_str(), 1);
        if (saved_home != nullptr) ::setenv("HOME", savedHomeValue.c_str(), 1);
    }

    void size_cap_refuses_oversized_entries() {
        const TempDir dir;
        Gles2ShaderCache cache(dir.path);
        const KeyFixture fixture;
        Gles2ShaderCacheEntry oversized =
            base_entry(std::string(Gles2ShaderCache::MAX_ENTRY_BYTES + 1, 'x'));
        CHECK(!cache.store(fixture.key, oversized).has_value());
        CHECK(!cache.lookup(fixture.key).has_value());
    }

    void unreadable_entry_is_a_miss() {
        if (::geteuid() == 0) return;  // chmod cannot block root reads.
        const TempDir dir;
        Gles2ShaderCache cache(dir.path);
        const KeyFixture fixture;
        CHECK(cache.store(fixture.key, base_entry("s")).has_value());
        const std::string path =
            entry_path(fs::path(dir.path), Gles2ShaderCache::key_hex(fixture.key));
        CHECK(::chmod(path.c_str(), 0) == 0);
        CHECK(!cache.lookup(fixture.key).has_value());
        CHECK(::chmod(path.c_str(), 0644) == 0);
    }
}  // namespace

int main() {
    sha256_known_answers();
    round_trip_hit();
    key_sensitivity();
    corrupt_entries_rejected_and_regenerated();
    concurrent_writers_leave_one_complete_entry();
    base_dir_environment_fallback();
    size_cap_refuses_oversized_entries();
    unreadable_entry_is_a_miss();
    return g_failures == 0 ? 0 : 1;
}
