#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>

#include "window/paper/PaperSurface.hpp"

namespace hyprimate::paper_interaction_handoff {
    // This is a geometry-only record: it never contains a client image. UVs and
    // faces are the fixed 24-cell PaperInteraction grid, not arbitrary topology.
    // Version 2 carries the uniform interaction-face crease in the header;
    // PaperInteraction assigns the same finite crease to every face edge.
    inline constexpr std::size_t Side = 25, Cells = Side - 1, Points = Side * Side;
    inline constexpr std::size_t Bytes = 80 + Points * 3 * sizeof(double);
    static_assert(Bytes == 15080);
    inline constexpr std::uint32_t Magic = 0x31484950; // "PIH1", little endian
    using Buffer = std::array<std::byte, Bytes>;
    static_assert(std::endian::native == std::endian::little);

    namespace detail {
        template<class T> void put(std::span<std::byte> out, std::size_t &at, T value) noexcept {
            std::memcpy(out.data() + at, &value, sizeof value);
            at += sizeof value;
        }
        template<class T> T get(std::span<const std::byte> in, std::size_t &at) noexcept {
            T value{};
            std::memcpy(&value, in.data() + at, sizeof value);
            at += sizeof value;
            return value;
        }
        inline std::uint64_t checksum(std::span<const std::byte> bytes) noexcept {
            std::uint64_t value = 14695981039346656037ULL;
            for (auto b : bytes) value = (value ^ std::to_integer<unsigned char>(b)) * 1099511628211ULL;
            return value;
        }
        inline bool position(double value) noexcept {
            return std::isfinite(value) && std::abs(value) <= 100;
        }
        inline bool unit(double value) noexcept {
            return std::isfinite(value) && value >= 0 && value <= 1;
        }
        inline bool size(double value) noexcept {
            return std::isfinite(value) && value >= 1 && value <= 960 && std::floor(value) == value;
        }
    }

    [[nodiscard]] inline bool encode(const PaperSurface &surface, std::uint64_t serial, Buffer &out) noexcept {
        if (!serial || !surface.interaction_mesh || surface.points.size() != Points ||
            surface.faces.size() != Cells * Cells * 2 || !detail::size(surface.size.x) ||
            !detail::size(surface.size.y) || !std::isfinite(surface.thickness) ||
            surface.thickness <= 0 || surface.thickness > 1 || !detail::unit(surface.opacity) ||
            !detail::unit(surface.shading) || !detail::unit(surface.shadow_strength)) return false;
        const float crease = surface.faces.front().crease[0];
        if (!detail::unit(crease)) return false;
        for (std::size_t y = 0; y < Side; ++y) for (std::size_t x = 0; x < Side; ++x) {
            const auto &p = surface.points[y * Side + x];
            if (p.uv.x != static_cast<double>(x) / Cells || p.uv.y != static_cast<double>(y) / Cells ||
                !detail::position(p.position.x) || !detail::position(p.position.y) ||
                !detail::position(p.position.z)) return false;
        }
        for (std::size_t y = 0; y < Cells; ++y) for (std::size_t x = 0; x < Cells; ++x) {
            const auto a = static_cast<std::uint32_t>(y * Side + x);
            const std::uint32_t b = a + 1, c = a + static_cast<std::uint32_t>(Side), d = c + 1;
            const auto face = (y * Cells + x) * 2;
            if (surface.faces[face].vertex != std::array<std::uint32_t, 3>{a, b, d} ||
                surface.faces[face + 1].vertex != std::array<std::uint32_t, 3>{a, d, c} ||
                surface.faces[face].crease != std::array<float, 3>{crease, crease, crease} ||
                surface.faces[face + 1].crease != std::array<float, 3>{crease, crease, crease}) return false;
        }
        std::size_t at = 0;
        detail::put(std::span(out), at, Magic);
        detail::put(std::span(out), at, std::uint32_t{2});
        detail::put(std::span(out), at, std::uint32_t{Bytes});
        detail::put(std::span(out), at, crease);
        detail::put(std::span(out), at, serial);
        for (double value : {surface.size.x, surface.size.y, static_cast<double>(surface.thickness),
                static_cast<double>(surface.opacity), static_cast<double>(surface.shading), surface.shadow_strength})
            detail::put(std::span(out), at, value);
        for (const auto &p : surface.points) {
            detail::put(std::span(out), at, p.position.x);
            detail::put(std::span(out), at, p.position.y);
            detail::put(std::span(out), at, p.position.z);
        }
        detail::put(std::span(out), at, detail::checksum(std::span(out).first(at)));
        return at == Bytes;
    }

    [[nodiscard]] inline bool decode(std::span<const std::byte> bytes, std::uint64_t expected_serial,
        PaperSurface &out) {
        if (bytes.size() != Bytes || !expected_serial) return false;
        std::size_t at = 0;
        if (detail::get<std::uint32_t>(bytes, at) != Magic || detail::get<std::uint32_t>(bytes, at) != 2 ||
            detail::get<std::uint32_t>(bytes, at) != Bytes) return false;
        const float crease = detail::get<float>(bytes, at);
        if (!detail::unit(crease) || detail::get<std::uint64_t>(bytes, at) != expected_serial) return false;
        const double width = detail::get<double>(bytes, at), height = detail::get<double>(bytes, at);
        const double thickness = detail::get<double>(bytes, at), opacity = detail::get<double>(bytes, at);
        const double shading = detail::get<double>(bytes, at), shadow = detail::get<double>(bytes, at);
        if (!detail::size(width) || !detail::size(height) || !std::isfinite(thickness) ||
            thickness <= 0 || thickness > 1 || !detail::unit(opacity) || !detail::unit(shading) ||
            !detail::unit(shadow) || static_cast<double>(static_cast<float>(thickness)) != thickness ||
            static_cast<double>(static_cast<float>(opacity)) != opacity ||
            static_cast<double>(static_cast<float>(shading)) != shading) return false;
        const auto position_offset = at;
        for (std::size_t i = 0; i < Points * 3; ++i)
            if (!detail::position(detail::get<double>(bytes, at))) return false;
        if (detail::get<std::uint64_t>(bytes, at) != detail::checksum(bytes.first(Bytes - 8)) || at != Bytes)
            return false;
        PaperSurface surface;
        surface.size = {width, height}; surface.thickness = static_cast<float>(thickness);
        surface.opacity = static_cast<float>(opacity); surface.shading = static_cast<float>(shading);
        surface.shadow_strength = shadow; surface.interaction_mesh = true;
        surface.points.resize(Points); surface.faces.resize(Cells * Cells * 2);
        at = position_offset;
        for (std::size_t y = 0; y < Side; ++y) for (std::size_t x = 0; x < Side; ++x) {
            auto &p = surface.points[y * Side + x];
            p.position = {detail::get<double>(bytes, at), detail::get<double>(bytes, at), detail::get<double>(bytes, at)};
            p.uv = {static_cast<double>(x) / Cells, static_cast<double>(y) / Cells};
        }
        for (std::size_t y = 0; y < Cells; ++y) for (std::size_t x = 0; x < Cells; ++x) {
            const auto a = static_cast<std::uint32_t>(y * Side + x);
            const std::uint32_t b = a + 1, c = a + static_cast<std::uint32_t>(Side), d = c + 1;
            const auto face = (y * Cells + x) * 2;
            surface.faces[face] = {{a, b, d}, {crease, crease, crease}};
            surface.faces[face + 1] = {{a, d, c}, {crease, crease, crease}};
        }
        out = std::move(surface);
        return true;
    }
} // namespace hyprimate::paper_interaction_handoff
