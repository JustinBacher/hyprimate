#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

#include "window/burn/BurnDynamics.hpp"

namespace hyprimate {
    namespace geometry_detail {
        inline Vec3 rotate(Vec3 point, Vec3 sine, Vec3 cosine) noexcept {
            const Vec3 x{point.x,
                point.y * cosine.x - point.z * sine.x,
                point.y * sine.x + point.z * cosine.x};
            const Vec3 y{x.x * cosine.y + x.z * sine.y, x.y, -x.x * sine.y + x.z * cosine.y};
            return {y.x * cosine.z - y.y * sine.z, y.x * sine.z + y.y * cosine.z, y.z};
        }
    }  // namespace geometry_detail

    // Appends the same ordered, camera-facing quads used by the native material.
    // Vertex is the material's 14-float interleaved format.
    template <typename Vertex>
    std::size_t burn_particle_vertices(std::span<Vertex> output,
        std::span<const BurnParticle> particles,
        Box capture,
        Box source,
        Vec2 origin) noexcept {
        constexpr std::array<std::array<float, 2>, 6> corners{
            {{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}}};
        const double sx = source.w / capture.w, sy = source.h / capture.h;
        std::size_t count = 0;
        for (const auto &particle : particles) {
            for (const auto &corner : corners) {
                output[count++] = {
                    static_cast<float>(
                        source.x - origin.x +
                        (particle.position.x - capture.x + (corner[0] - .5) * particle.size) * sx),
                    static_cast<float>(
                        source.y - origin.y +
                        (particle.position.y - capture.y + (corner[1] - .5) * particle.size) * sy),
                    0,
                    0,
                    0,
                    corner[0],
                    corner[1],
                    0,
                    0,
                    1,
                    particle.ember ? 3.F : 2.F,
                    static_cast<float>(particle.heat),
                    static_cast<float>(particle.opacity),
                    static_cast<float>(std::clamp((particle.size - 2.0) * .25, 0.0, 1.0))};
            }
        }
        return count;
    }

    // Appends the same ordered flake quads used by the native material and the
    // guest: each fragment is tessellated as a 2x2 grid of the corner triangles
    // (24 vertices), bent by the local normalized position and rotated. The
    // capture/source/origin triple carries the caller's projection as in
    // burn_particle_vertices, so a scale-1 source at the pose origin (guest)
    // keeps the local placement while a device-pixel source (native) scales
    // x/y by source/capture and z by sqrt(sx * sy). Writes nothing and returns
    // 0 when the span cannot hold every fragment.
    template <typename Vertex>
    std::size_t burn_fragment_vertices(std::span<Vertex> output,
        std::span<const BurnFragment> fragments,
        Box capture,
        Box source,
        Vec2 origin,
        double curl) noexcept {
        if (fragments.size() > output.size() / 24) return 0;
        constexpr std::array<std::array<float, 2>, 6> corners{
            {{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}}};
        const double sx = source.w / capture.w, sy = source.h / capture.h;
        const double sz = std::sqrt(sx * sy);
        std::size_t count = 0;
        for (const auto &flake : fragments) {
            const double bend = std::min(flake.size.x, flake.size.y) *
                                (.18 + curl * (.6 + .8 * flake.age / flake.lifetime));
            const Vec3 sine{
                std::sin(flake.rotation.x), std::sin(flake.rotation.y), std::sin(flake.rotation.z)};
            const Vec3 cosine{
                std::cos(flake.rotation.x), std::cos(flake.rotation.y), std::cos(flake.rotation.z)};
            for (unsigned row = 0; row < 2; ++row) {
                for (unsigned column = 0; column < 2; ++column) {
                    for (const auto &corner : corners) {
                        const double localU = (column + corner[0]) * .5;
                        const double localV = (row + corner[1]) * .5;
                        const double localX = localU - .5;
                        const double localY = localV - .5;
                        const Vec3 point =
                            geometry_detail::rotate({localX * flake.size.x,
                                                        localY * flake.size.y,
                                                        (localX * localX + localY * localY) * bend},
                                sine,
                                cosine);
                        const Vec3 normal =
                            geometry_detail::rotate({-2 * localX * bend / flake.size.x,
                                                        -2 * localY * bend / flake.size.y,
                                                        1},
                                sine,
                                cosine);
                        output[count++] = {
                            static_cast<float>(source.x - origin.x +
                                               (flake.position.x - capture.x + point.x) * sx),
                            static_cast<float>(source.y - origin.y +
                                               (flake.position.y - capture.y + point.y) * sy),
                            static_cast<float>((point.z + flake.depth) * sz),
                            static_cast<float>(flake.uv.x + localU * flake.uv.w),
                            static_cast<float>(flake.uv.y + localV * flake.uv.h),
                            static_cast<float>(localU),
                            static_cast<float>(localV),
                            static_cast<float>(normal.x),
                            static_cast<float>(normal.y),
                            static_cast<float>(normal.z),
                            1,
                            static_cast<float>(flake.heat),
                            static_cast<float>(flake.opacity),
                            static_cast<float>(std::clamp(flake.age / flake.lifetime, 0.0, 1.0))};
                    }
                }
            }
        }
        return count;
    }
}  // namespace hyprimate
