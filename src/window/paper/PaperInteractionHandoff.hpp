#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <utility>

#include "window/paper/PaperInteraction.hpp"
#include "window/paper/PaperSurface.hpp"

namespace hyprimate::paper_interaction_handoff {
    inline constexpr std::size_t GRID_SIDE = 25, GRID_CELLS = GRID_SIDE - 1,
                                 GRID_POINTS = GRID_SIDE * GRID_SIDE;
    // Logical dimensions are independent of mesh capacity and device scale. Bound
    // them to a 16K canvas; the interaction grid and handoff remain fixed-size.
    inline constexpr double MAX_LOGICAL_EXTENT = 16384;
    inline constexpr std::size_t HANDOFF_BYTES = 80 + GRID_POINTS * 3 * sizeof(double);
    inline constexpr std::size_t SNAPSHOT_BYTES = 4 + 4 + (8 * 2 + 18) * sizeof(double);
    inline constexpr std::size_t V3_BYTES = HANDOFF_BYTES + SNAPSHOT_BYTES;
    static_assert(HANDOFF_BYTES == 15080 && V3_BYTES == 15360);
    inline constexpr std::uint32_t MAGIC_VALUE = 0x31484950;
    using Buffer = std::array<std::byte, HANDOFF_BYTES>;
    using V3Buffer = std::array<std::byte, V3_BYTES>;
    static_assert(std::endian::native == std::endian::little);

    namespace detail {
        inline constexpr std::size_t HEADER_BYTES = 3 * sizeof(std::uint32_t);
        inline constexpr std::size_t GEOMETRY_BYTES = HANDOFF_BYTES - sizeof(std::uint64_t);

        template <class T>
        void put(std::span<std::byte> out, std::size_t &at, T value) noexcept {
            std::memcpy(out.data() + at, &value, sizeof value);
            at += sizeof value;
        }
        template <class T>
        T get(std::span<const std::byte> in, std::size_t &at) noexcept {
            T value{};
            std::memcpy(&value, in.data() + at, sizeof value);
            at += sizeof value;
            return value;
        }
        inline std::uint64_t checksum(std::span<const std::byte> bytes) noexcept {
            std::uint64_t value = 14695981039346656037ULL;
            for (const auto b : bytes)
                value = (value ^ std::to_integer<unsigned char>(b)) * 1099511628211ULL;
            return value;
        }
        inline bool position(double value) noexcept {
            return std::isfinite(value) && std::abs(value) <= 100;
        }
        inline bool unit(double value) noexcept {
            return std::isfinite(value) && value >= 0 && value <= 1;
        }
        inline bool size(double value) noexcept {
            return std::isfinite(value) && value >= 1 && value <= MAX_LOGICAL_EXTENT;
        }

        inline bool verify_wire(std::span<const std::byte> bytes,
            std::size_t length,
            std::uint32_t version,
            std::uint64_t expected_serial) noexcept {
            if (!expected_serial || bytes.size() != length) return false;
            std::size_t at = 0;
            if (get<std::uint32_t>(bytes, at) != MAGIC_VALUE ||
                get<std::uint32_t>(bytes, at) != version || get<std::uint32_t>(bytes, at) != length)
                return false;
            at += sizeof(float);  // crease
            if (get<std::uint64_t>(bytes, at) != expected_serial) return false;
            at = length - sizeof(std::uint64_t);
            const auto payload = bytes.first(at);
            return get<std::uint64_t>(bytes, at) == checksum(payload);
        }

        // Both versions share the geometry layout; only the envelope and trailer differ.
        inline bool encode_geometry(const PaperSurface &surface,
            std::uint64_t serial,
            std::uint32_t version,
            std::span<std::byte> out,
            std::size_t &at) noexcept {
            if (!serial || !surface.interaction_mesh || surface.points.size() != GRID_POINTS ||
                surface.faces.size() != GRID_CELLS * GRID_CELLS * 2 || !size(surface.size.x) ||
                !size(surface.size.y) || !std::isfinite(surface.thickness) ||
                surface.thickness <= 0 || surface.thickness > 1 || !unit(surface.opacity) ||
                !unit(surface.shading) || !unit(surface.shadow_strength))
                return false;
            const float crease = surface.faces.front().crease[0];
            if (!unit(crease)) return false;
            for (std::size_t y = 0; y < GRID_SIDE; ++y)
                for (std::size_t x = 0; x < GRID_SIDE; ++x) {
                    const auto &p = surface.points[y * GRID_SIDE + x];
                    if (p.uv.x != static_cast<double>(x) / GRID_CELLS ||
                        p.uv.y != static_cast<double>(y) / GRID_CELLS || !position(p.position.x) ||
                        !position(p.position.y) || !position(p.position.z))
                        return false;
                }
            for (std::size_t y = 0; y < GRID_CELLS; ++y)
                for (std::size_t x = 0; x < GRID_CELLS; ++x) {
                    const auto a = static_cast<std::uint32_t>(y * GRID_SIDE + x);
                    const std::uint32_t b = a + 1, c = a + static_cast<std::uint32_t>(GRID_SIDE),
                                        d = c + 1;
                    const auto face = (y * GRID_CELLS + x) * 2;
                    if (surface.faces[face].vertex != std::array<std::uint32_t, 3>{a, b, d} ||
                        surface.faces[face + 1].vertex != std::array<std::uint32_t, 3>{a, d, c} ||
                        surface.faces[face].crease !=
                            std::array<float, 3>{crease, crease, crease} ||
                        surface.faces[face + 1].crease !=
                            std::array<float, 3>{crease, crease, crease})
                        return false;
                }
            put(out, at, MAGIC_VALUE);
            put(out, at, version);
            put(out, at, static_cast<std::uint32_t>(out.size()));
            put(out, at, crease);
            put(out, at, serial);
            for (const double value : {surface.size.x,
                     surface.size.y,
                     static_cast<double>(surface.thickness),
                     static_cast<double>(surface.opacity),
                     static_cast<double>(surface.shading),
                     surface.shadow_strength})
                put(out, at, value);
            for (const auto &p : surface.points) {
                put(out, at, p.position.x);
                put(out, at, p.position.y);
                put(out, at, p.position.z);
            }
            return true;
        }

        inline bool decode_geometry(
            std::span<const std::byte, GEOMETRY_BYTES> bytes, PaperSurface &out) {
            std::size_t at = HEADER_BYTES;
            const float crease = get<float>(bytes, at);
            if (!unit(crease)) return false;
            at += sizeof(std::uint64_t);  // serial already verified
            const double width = get<double>(bytes, at), height = get<double>(bytes, at);
            const double thickness = get<double>(bytes, at), opacity = get<double>(bytes, at);
            const double shading = get<double>(bytes, at), shadow = get<double>(bytes, at);
            if (!size(width) || !size(height) || !std::isfinite(thickness) || thickness <= 0 ||
                thickness > 1 || !unit(opacity) || !unit(shading) || !unit(shadow) ||
                static_cast<double>(static_cast<float>(thickness)) != thickness ||
                static_cast<double>(static_cast<float>(opacity)) != opacity ||
                static_cast<double>(static_cast<float>(shading)) != shading)
                return false;
            const auto positionOffset = at;
            for (std::size_t i = 0; i < GRID_POINTS * 3; ++i)
                if (!position(get<double>(bytes, at))) return false;
            PaperSurface surface;
            surface.size = {width, height};
            surface.thickness = static_cast<float>(thickness);
            surface.opacity = static_cast<float>(opacity);
            surface.shading = static_cast<float>(shading);
            surface.shadow_strength = shadow;
            surface.interaction_mesh = true;
            surface.points.resize(GRID_POINTS);
            surface.faces.resize(GRID_CELLS * GRID_CELLS * 2);
            at = positionOffset;
            for (std::size_t y = 0; y < GRID_SIDE; ++y)
                for (std::size_t x = 0; x < GRID_SIDE; ++x) {
                    auto &p = surface.points[y * GRID_SIDE + x];
                    p.position = {
                        get<double>(bytes, at), get<double>(bytes, at), get<double>(bytes, at)};
                    p.uv = {
                        static_cast<double>(x) / GRID_CELLS, static_cast<double>(y) / GRID_CELLS};
                }
            for (std::size_t y = 0; y < GRID_CELLS; ++y)
                for (std::size_t x = 0; x < GRID_CELLS; ++x) {
                    const auto a = static_cast<std::uint32_t>(y * GRID_SIDE + x);
                    const std::uint32_t b = a + 1, c = a + static_cast<std::uint32_t>(GRID_SIDE),
                                        d = c + 1;
                    const auto face = (y * GRID_CELLS + x) * 2;
                    surface.faces[face] = {{a, b, d}, {crease, crease, crease}};
                    surface.faces[face + 1] = {{a, d, c}, {crease, crease, crease}};
                }
            out = std::move(surface);
            return true;
        }
    }  // namespace detail

    [[nodiscard]] inline bool encode(
        const PaperSurface &surface, std::uint64_t serial, Buffer &out) noexcept {
        std::size_t at = 0;
        if (!detail::encode_geometry(surface, serial, 2, out, at)) return false;
        detail::put(std::span(out), at, detail::checksum(std::span(out).first(at)));
        return at == HANDOFF_BYTES;
    }
    [[nodiscard]] inline bool encode(const PaperSurface &surface,
        std::uint64_t serial,
        const PaperInteraction::Snapshot &state,
        V3Buffer &out) noexcept {
        if (!PaperInteraction::valid_snapshot(state)) return false;
        std::size_t at = 0;
        if (!detail::encode_geometry(surface, serial, 3, out, at)) return false;
        detail::put(std::span(out), at, std::uint32_t{1});
        const auto responses = [&](const auto &values) {
            for (const auto &value : values) {
                detail::put(std::span(out), at, value.drive);
                detail::put(std::span(out), at, value.value);
            }
        };
        responses(state.grow);
        responses(state.shrink);
        for (const double value : {state.velocity.x,
                 state.velocity.y,
                 state.acceleration.x,
                 state.acceleration.y,
                 state.theta,
                 state.omega,
                 state.curl_world.x,
                 state.curl_world.y,
                 state.curl_world_vel.x,
                 state.curl_world_vel.y,
                 state.brake_kick,
                 state.brake_kick_vel,
                 state.hold_blend,
                 state.pivot.x,
                 state.pivot.y,
                 state.grab_local.x,
                 state.grab_local.y,
                 state.phase})
            detail::put(std::span(out), at, value);
        const std::uint32_t flags =
            (state.initialized ? 1U : 0U) | (state.has_grab ? 2U : 0U) | (state.was_held ? 4U : 0U);
        detail::put(std::span(out), at, flags);
        detail::put(std::span(out), at, detail::checksum(std::span(out).first(at)));
        return at == V3_BYTES;
    }

    [[nodiscard]] inline bool decode_v2(
        std::span<const std::byte> bytes, std::uint64_t expected_serial, PaperSurface &out) {
        return detail::verify_wire(bytes, HANDOFF_BYTES, 2, expected_serial) &&
               detail::decode_geometry(bytes.first<detail::GEOMETRY_BYTES>(), out);
    }
    [[nodiscard]] inline bool decode(std::span<const std::byte> bytes,
        std::uint64_t expected_serial,
        PaperSurface &out,
        std::optional<PaperInteraction::Snapshot> &state) {
        if (bytes.size() == HANDOFF_BYTES) {
            if (!decode_v2(bytes, expected_serial, out)) return false;
            state.reset();
            return true;
        }
        if (!detail::verify_wire(bytes, V3_BYTES, 3, expected_serial)) return false;
        std::size_t at = detail::GEOMETRY_BYTES;
        PaperInteraction::Snapshot snapshot;
        snapshot.version = detail::get<std::uint32_t>(bytes, at);
        const auto responses = [&](auto &values) {
            for (auto &value : values) {
                value.drive = detail::get<double>(bytes, at);
                value.value = detail::get<double>(bytes, at);
            }
        };
        responses(snapshot.grow);
        responses(snapshot.shrink);
        snapshot.velocity = {detail::get<double>(bytes, at), detail::get<double>(bytes, at)};
        snapshot.acceleration = {detail::get<double>(bytes, at), detail::get<double>(bytes, at)};
        snapshot.theta = detail::get<double>(bytes, at);
        snapshot.omega = detail::get<double>(bytes, at);
        snapshot.curl_world = {detail::get<double>(bytes, at), detail::get<double>(bytes, at)};
        snapshot.curl_world_vel = {detail::get<double>(bytes, at), detail::get<double>(bytes, at)};
        snapshot.brake_kick = detail::get<double>(bytes, at);
        snapshot.brake_kick_vel = detail::get<double>(bytes, at);
        snapshot.hold_blend = detail::get<double>(bytes, at);
        snapshot.pivot = {detail::get<double>(bytes, at), detail::get<double>(bytes, at)};
        snapshot.grab_local = {detail::get<double>(bytes, at), detail::get<double>(bytes, at)};
        snapshot.phase = detail::get<double>(bytes, at);
        const auto flags = detail::get<std::uint32_t>(bytes, at);
        if (flags > 7U) return false;
        snapshot.initialized = (flags & 1U) != 0;
        snapshot.has_grab = (flags & 2U) != 0;
        snapshot.was_held = (flags & 4U) != 0;
        if (at != V3_BYTES - sizeof(std::uint64_t) || !PaperInteraction::valid_snapshot(snapshot) ||
            !detail::decode_geometry(bytes.first<detail::GEOMETRY_BYTES>(), out))
            return false;
        state = snapshot;
        return true;
    }
    [[nodiscard]] inline bool decode(
        std::span<const std::byte> bytes, std::uint64_t expected_serial, PaperSurface &out) {
        if (bytes.size() == V3_BYTES) {
            std::optional<PaperInteraction::Snapshot> state;
            return decode(bytes, expected_serial, out, state);
        }
        return decode_v2(bytes, expected_serial, out);
    }
}  // namespace hyprimate::paper_interaction_handoff
