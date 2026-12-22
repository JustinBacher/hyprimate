#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

namespace hyprimate::wasm::detail {
    inline constexpr std::size_t MAX_CODE_BODIES = 4096;
    inline constexpr std::size_t MAX_FUNCTION_BODY_BYTES = 128 * 1024;
    inline constexpr std::size_t MAX_LOCALS_PER_FUNCTION = 4096;
    inline constexpr std::size_t MAX_LOCALS_PER_MODULE = 65536;

    inline bool read_u32(
        std::span<const std::byte> bytes, std::size_t &pos, std::uint32_t &value) noexcept {
        value = 0;
        for (unsigned i = 0; i < 5; ++i) {
            if (pos >= bytes.size()) return false;
            const auto byte = std::to_integer<std::uint8_t>(bytes[pos++]);
            if (i == 4 && (byte & 0xf0U) != 0) return false;
            value |= static_cast<std::uint32_t>(byte & 0x7fU) << (i * 7U);
            if ((byte & 0x80U) == 0) return true;
        }
        return false;
    }

    inline std::string_view scan_code_section(std::span<const std::byte> section,
        std::size_t &bodies_total,
        std::size_t &locals_total) noexcept {
        std::size_t pos{};
        std::uint32_t body_count{};
        if (!read_u32(section, pos, body_count)) return "Malformed WebAssembly code section";
        if (body_count > MAX_CODE_BODIES - bodies_total)
            return "WebAssembly code section exceeds 4096 function bodies";
        bodies_total += body_count;
        for (std::uint32_t body_index = 0; body_index < body_count; ++body_index) {
            std::uint32_t body_size{};
            if (!read_u32(section, pos, body_size) || body_size > section.size() - pos)
                return "Malformed WebAssembly function body framing";
            if (body_size > MAX_FUNCTION_BODY_BYTES)
                return "WebAssembly function body exceeds 128 KiB";
            const auto body = section.subspan(pos, body_size);
            pos += body_size;
            std::size_t body_pos{};
            std::uint32_t declaration_count{};
            if (!read_u32(body, body_pos, declaration_count))
                return "Malformed WebAssembly local declarations";
            std::size_t function_locals{};
            for (std::uint32_t declaration = 0; declaration < declaration_count; ++declaration) {
                std::uint32_t count{};
                if (!read_u32(body, body_pos, count) || body_pos >= body.size())
                    return "Malformed WebAssembly local declarations";
                const auto type = std::to_integer<std::uint8_t>(body[body_pos++]);
                if (type != 0x7f && type != 0x7e && type != 0x7d && type != 0x7c && type != 0x7b &&
                    type != 0x70 && type != 0x6f)
                    return "WebAssembly locals use an unsupported value type encoding";
                if (count > MAX_LOCALS_PER_FUNCTION - function_locals)
                    return "WebAssembly function exceeds 4096 expanded locals";
                if (count > MAX_LOCALS_PER_MODULE - locals_total)
                    return "WebAssembly module exceeds 65536 expanded locals";
                function_locals += count;
                locals_total += count;
            }
        }
        return pos == section.size() ? std::string_view{} : "Malformed WebAssembly code section";
    }

    inline std::string_view scan_module(std::span<const std::byte> bytes) noexcept {
        constexpr std::array<std::uint8_t, 8> header{
            0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
        if (bytes.size() < header.size()) return "Invalid WebAssembly header";
        for (std::size_t i = 0; i < header.size(); ++i)
            if (std::to_integer<std::uint8_t>(bytes[i]) != header[i])
                return "Invalid WebAssembly header";
        std::size_t pos = header.size();
        std::size_t bodies_total{};
        std::size_t locals_total{};
        while (pos < bytes.size()) {
            const auto id = std::to_integer<std::uint8_t>(bytes[pos++]);
            std::uint32_t size{};
            if (!read_u32(bytes, pos, size) || size > bytes.size() - pos)
                return "Malformed WebAssembly section framing";
            if (id == 8) return "WebAssembly start sections are not permitted";
            if (id == 10) {
                const auto error =
                    scan_code_section(bytes.subspan(pos, size), bodies_total, locals_total);
                if (!error.empty()) return error;
            }
            pos += size;
        }
        return {};
    }
}  // namespace hyprimate::wasm::detail
