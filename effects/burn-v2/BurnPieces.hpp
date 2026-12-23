#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

#include "BurnMaps.hpp"
#include "shared/Core.hpp"
#include "window/burn/BurnDynamics.hpp"

namespace hyprimate {

    // Layout read by piece.vert: loc0 (birth, x, y, radius), loc1 (life, z, k, kind),
    // loc2 (age, stock r, g, b). Age is -1 until the piece is born.
    // x, y are window pixels; radius is in demo pixels.
    struct PieceInstance {
        float birth = 0, x = 0, y = 0, radius = 0;
        float life = 0, z = 0, k = 0, kind = 0;
        // All-zero defaults keep the fixed arrays out of the module's data section.
        float age = 0, r = 0, g = 0, b = 0;
    };
    static_assert(sizeof(PieceInstance) == 48);
    static_assert(std::is_trivially_copyable_v<PieceInstance>);
    static_assert(std::is_standard_layout_v<PieceInstance>);

    // Neutral stock colour, shared with the trail. birth is set by the emitter.
    inline PieceInstance make_piece(double x,
        double y,
        double radius,
        double life,
        double z,
        double k,
        int kind,
        double age) noexcept {
        PieceInstance p;
        p.x = float(x);
        p.y = float(y);
        p.radius = float(radius);
        p.life = float(life);
        p.z = float(z);
        p.k = float(k);
        p.kind = float(kind);
        p.age = float(age);
        p.r = .52F;
        p.g = .46F;
        p.b = .38F;
        return p;
    }

    // Conservative box around a living piece, from piece.vert's largest velocities.
    struct PieceReach {
        float left, top, right, bottom;
    };
    inline PieceReach piece_reach(const PieceInstance &p) noexcept {
        const float side = (p.kind < .5F ? 334.F : 248.F) * p.age + 26.F;
        const float up = (p.kind < .5F ? 775.F : p.kind < 1.5F ? 369.F : 299.F) * p.age + 26.F;
        const float down = 187.F * p.age * p.age + 26.F;
        const float r = p.radius * 1.6F + 4.F;
        return {p.x - side - r, p.y - up - r, p.x + side + r, p.y + down + r};
    }

    namespace burn_piece_detail {
        // Map grid (art.py A,B). Counts scale with the window area relative to this grid.
        inline constexpr double MAP_W = 680.0, MAP_H = 384.0;

        // common.glsl hashed / lattice / noise / n / grain, bit for bit.
        inline std::uint32_t hashed(std::uint32_t n) noexcept {
            n ^= n >> 16;
            n *= 0x7feb352dU;
            n ^= n >> 15;
            n *= 0x846ca68bU;
            n ^= n >> 16;
            return n;
        }
        inline double lattice(std::int32_t i, std::int32_t j) noexcept {
            const std::uint32_t h =
                hashed(std::uint32_t(i) * 0x9e3779b1U + 0xebd1ea9dU * std::uint32_t(j));
            return double(h) * (2.0 / 4294967296.0) - 1.0;
        }
        inline double noise(double x, double y) noexcept {
            const double bx = std::floor(x), by = std::floor(y);
            double fx = x - bx, fy = y - by;
            fx = fx * fx * (3 - 2 * fx);
            fy = fy * fy * (3 - 2 * fy);
            const auto ix = std::int32_t(bx), iy = std::int32_t(by);
            const double a = lattice(ix, iy), b = lattice(ix + 1, iy);
            const double c = lattice(ix, iy + 1), d = lattice(ix + 1, iy + 1);
            const double top = a + (b - a) * fx, bottom = c + (d - c) * fx;
            return top + (bottom - top) * fy;
        }
        inline double n(double x, double y, double scale) noexcept {
            return noise(x / scale, y / scale);
        }
        // common.glsl grain(p, scale, salt): stand-in for the study's grain(A,B,s).
        inline double grain(double x, double y, double scale, double salt) noexcept {
            return 1.9 * n(x + 131.0 * salt, y - 71.0 * salt, scale);
        }
    }  // namespace burn_piece_detail

    class BurnPieces {
      public:
        static constexpr std::size_t CAPACITY = 4096;

        void reset(std::uint64_t seed) noexcept {
            count_ = 0;
            rng_ = seed;
        }

        // press.py opening(): three kinds. Written flakes first (kinds 2,3 before 0,1), matching
        // take6.cu pass order. Rejection sampling on opening_when stands in for numpy's weighted
        // choice.
        void opening(const BurnMaps &maps, double w, double h, const BurnParams &params) noexcept {
            count_ = 0;
            const double area = (w * h) / (burn_piece_detail::MAP_W * burn_piece_detail::MAP_H);
            const double ember = params.ember_density / .65;
            const double fragment = params.fragment_density / .55;
            // kind, base count, density, birth offset, weight exponent,
            // size min, size span, size power, life span.
            const std::array<OpeningKind, 3> kinds{{
                {2, 66, fragment, -.021, .62, 2.2, 5.6, 1.7, .44},
                {0, 770, ember, -.03, 1.17, .35, 1.13, 3.0, .31},
                {1, 595, ember, .016, .62, .68, 1.9, 3.0, .44},
            }};
            std::array<double, 3> targets{};
            for (std::size_t i = 0; i < kinds.size(); ++i)
                targets[i] = std::round(kinds[i].base * area * kinds[i].density);
            const std::array<std::size_t, 3> wants = scaled_counts(targets);

            for (std::size_t i = 0; i < kinds.size(); ++i) {
                const OpeningKind &spec = kinds[i];
                const std::size_t want = wants[i];
                const double accept_max = std::pow(1.19, spec.weight_exponent);
                std::size_t placed = 0;
                for (std::size_t attempt = 0; placed < want && attempt < 64 * want + 64;
                    ++attempt) {
                    const int gx = std::min(int(unit_draw(rng_) * burn_piece_detail::MAP_W),
                        int(burn_piece_detail::MAP_W) - 1);
                    const int gy = std::min(int(unit_draw(rng_) * burn_piece_detail::MAP_H),
                        int(burn_piece_detail::MAP_H) - 1);
                    const double margin =
                        std::min(std::min(gx, int(burn_piece_detail::MAP_W) - 1 - gx),
                            std::min(gy, int(burn_piece_detail::MAP_H) - 1 - gy));
                    const double strength = approx_strength(gx, gy);
                    const double weight = std::clamp((margin - 7) / 51.0, 0.0, 1.0) *
                                          std::pow(.19 + strength, spec.weight_exponent);
                    if (unit_draw(rng_) * accept_max >= weight) continue;

                    // The sampled place is the piece's window position (window origin 0, z = 1).
                    const Vec2 at{(gx + .5) * w / burn_piece_detail::MAP_W,
                        (gy + .5) * h / burn_piece_detail::MAP_H};
                    const double birth =
                        maps.opening_when(at) + spec.offset + .043 * (unit_draw(rng_) - .5);
                    const double life = std::min(
                        .135 + std::pow(unit_draw(rng_), 1.25) * spec.life_span, -.12 - birth);
                    const double size =
                        spec.size_min + spec.size_span * std::pow(unit_draw(rng_), spec.size_power);
                    const double phase = 926 * unit_draw(rng_);
                    const double direction = std::clamp(
                        .6 * opening_gradient_x(maps, at, w, h) + .76 * (unit_draw(rng_) - .5),
                        -1.0,
                        1.0);

                    store(birth, at.x, at.y, size, life, phase, direction, spec.kind);
                    ++placed;
                }
            }
        }

        // consume.py closing(): four kinds, births from closing_when, weights from closing_hot.
        void closing(const BurnMaps &maps, double w, double h, const BurnParams &params) noexcept {
            count_ = 0;
            const double area = (w * h) / (burn_piece_detail::MAP_W * burn_piece_detail::MAP_H);
            const double ember = params.ember_density / .65;
            const double fragment = params.fragment_density / .55;
            const std::array<int, 4> bases{{1890, 1460, 202, 34}};
            const std::array<double, 4> densities{{ember, ember, fragment, fragment}};
            std::array<double, 4> targets{};
            for (std::size_t i = 0; i < 4; ++i)
                targets[i] = std::round(bases[i] * area * densities[i]);
            const std::array<std::size_t, 4> wants = scaled_counts(targets);

            for (int kind = 0; kind < 4; ++kind) {
                const std::size_t want = wants[kind];
                std::size_t placed = 0;
                for (std::size_t attempt = 0; placed < want && attempt < 64 * want + 64;
                    ++attempt) {
                    const int a = std::min(int(unit_draw(rng_) * burn_piece_detail::MAP_W),
                        int(burn_piece_detail::MAP_W) - 1);
                    const int b = std::min(int(unit_draw(rng_) * burn_piece_detail::MAP_H),
                        int(burn_piece_detail::MAP_H) - 1);
                    const Vec2 at{(a + .5) * w / burn_piece_detail::MAP_W,
                        (b + .5) * h / burn_piece_detail::MAP_H};
                    const double hot = maps.closing_hot(at);
                    if (unit_draw(rng_) * 1.13 >= .13 + hot) continue;

                    const double t = maps.closing_when(at);
                    const double r = unit_draw(rng_);
                    const double life_r = unit_draw(rng_);
                    // consume.py: kind 2 births at stop - .03. stop depends on noise terms the
                    // map does not carry, so the mean progress (.54) and cover (.47) stand in.
                    const double birth = kind == 0   ? t - .033 + .098 * r
                                         : kind == 1 ? t + .33 * r
                                         : kind == 2 ? t + .261 - .03
                                                     : t + .19 * r;
                    const double life = kind == 0   ? .169 + .66 * std::pow(life_r, 1.71)
                                        : kind == 1 ? .3 + .77 * life_r
                                        : kind == 2 ? .33 + .72 * life_r
                                                    : .54 + .73 * life_r;
                    const double u = unit_draw(rng_);
                    const double size = kind == 0   ? .43 + 1.37 * std::pow(u, 2.7)
                                        : kind == 1 ? .61 + 2.42 * std::pow(u, 2.8)
                                        : kind == 2 ? 3 + 8.4 * std::pow(u, 1.5)
                                                    : 12 + 18 * u;
                    const double phase = 939 * unit_draw(rng_);
                    const double direction = 2 * unit_draw(rng_) - 1;

                    store(birth, at.x, at.y, size, life, phase, direction, kind);
                    ++placed;
                }
            }
        }

        // Each piece is born when map time reaches its birth; ages then advance in physical
        // seconds. A birth crossed mid-step starts at age 0 with no overshoot carried.
        void advance(double map_time, double seconds) noexcept {
            for (std::size_t i = 0; i < count_; ++i) {
                PieceInstance &p = pieces_[i];
                if (p.age < 0) {
                    if (map_time >= p.birth) p.age = 0;
                } else {
                    p.age += float(seconds);
                }
            }
        }

        // Writes living pieces only, in storage order. Returns the number written.
        std::size_t write(std::span<PieceInstance> out) const noexcept {
            std::size_t n = 0;
            for (std::size_t i = 0; i < count_ && n < out.size(); ++i) {
                const PieceInstance &p = pieces_[i];
                if (p.age >= 0 && p.age < p.life) out[n++] = p;
            }
            return n;
        }

        bool empty() const noexcept {
            // Unborn pieces count as pending.
            for (std::size_t i = 0; i < count_; ++i)
                if (pieces_[i].age < pieces_[i].life) return false;
            return true;
        }

      private:
        struct OpeningKind {
            int kind;
            double base, density, offset, weight_exponent;
            double size_min, size_span, size_power, life_span;
        };

        // Scales all targets together when their sum exceeds the capacity, so no kind is starved.
        template <std::size_t N>
        std::array<std::size_t, N> scaled_counts(
            const std::array<double, N> &targets) const noexcept {
            double sum = 0;
            for (double t : targets) sum += std::max(0.0, t);
            const double factor = sum > double(CAPACITY) ? double(CAPACITY) / sum : 1.0;
            std::array<std::size_t, N> out{};
            for (std::size_t i = 0; i < N; ++i)
                out[i] = std::size_t(std::max(0.0, std::floor(targets[i] * factor)));
            return out;
        }

        // Strength from noise. The radial term of press.py is omitted.
        double approx_strength(int gx, int gy) const noexcept {
            const double x = gx, y = gy;
            const double v = .288 + burn_piece_detail::grain(x, y, 51, 51) * .31 +
                             burn_piece_detail::grain(x, y, 23, 23) * .25 +
                             burn_piece_detail::grain(x, y, 8, 8) * .094;
            return std::clamp(v, 0.0, 1.0);
        }
        // Normalised x component of the gradient of opening_when at at (press.py gx/m).
        static double opening_gradient_x(
            const BurnMaps &maps, Vec2 at, double w, double h) noexcept {
            const double ex = w / burn_piece_detail::MAP_W, ey = h / burn_piece_detail::MAP_H;
            const double gx =
                (maps.opening_when({at.x + ex, at.y}) - maps.opening_when({at.x - ex, at.y})) / 2;
            const double gy =
                (maps.opening_when({at.x, at.y + ey}) - maps.opening_when({at.x, at.y - ey})) / 2;
            return gx / (std::hypot(gx, gy) + 1e-5);
        }
        void store(double birth,
            double x,
            double y,
            double size,
            double life,
            double phase,
            double direction,
            int kind) noexcept {
            if (count_ >= CAPACITY) return;
            PieceInstance p = make_piece(x, y, size, life, phase, direction, kind, -1);
            p.birth = float(birth);
            pieces_[count_++] = p;
        }

        std::array<PieceInstance, CAPACITY> pieces_{};
        std::size_t count_ = 0;
        std::uint64_t rng_ = 0;
    };

}  // namespace hyprimate
