#pragma once

// Printed scraps for the burn effect, header only.
// sweep() is shard.py `build` run online for one window move; closing() is the 151-chip shed of
// consume.py. Layout and shader meaning follow the contract (chip.vert reads loc0.x as birth).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "BurnMaps.hpp"
#include "shared/Core.hpp"
#include "window/burn/BurnDynamics.hpp"  // BurnParams type only.

namespace hyprimate {

    // One instanced scrap, 64 bytes: four vec4 attributes in the order chip.vert reads them.
    struct ChipInstance {
        float born;  // loc0.x: age since release (the shader reads it as born)
        float x;  // loc0.y: desktop px at release, written relative to the window origin
        float y;  // loc0.z
        float kind;  // loc0.w: movement side 0..3 (L, R, T, B), 4 closing
        float u;  // loc1.x: window px offset along the normal
        float v;  // loc1.y: window px offset along the edge
        float rx;  // loc1.z: length
        float ry;  // loc1.w: half
        float vx;  // loc2.x: window velocity px/s at release
        float vy;  // loc2.y
        float life;  // loc2.z
        float r;  // loc2.w: per-chip z seed
        float a;  // loc3.x
        float b;  // loc3.y
        float d;  // loc3.z
        float anchor;  // loc3.w: q (0 for closing chips)
    };
    static_assert(sizeof(ChipInstance) == 64, "ChipInstance must be 64 bytes");
    static_assert(alignof(ChipInstance) == 4, "ChipInstance alignment");

    class BurnChips {
      public:
        static constexpr std::size_t CAPACITY = 512;
        static constexpr std::size_t BITE_PAIRS = 32;
        static constexpr double BITE_AGE = .193;
        static constexpr double EDGE_PULL_HOLD = .05;

        // Restart the PRNG and clear all scraps. Budgets are re-seeded from the PRNG.
        void reset(std::uint64_t seed) {
            state_ = seed;
            count_ = 0;
            for (auto &b : budget_) b = unit() * .43;
            for (auto &l : last_) l = {-400., -400.};
            now_ = map_ = 0;
            sinceSweep_ = 1e9;
            pull_ = {};
            origin_ = {};
        }

        // Movement scraps for one window move from `from` to `to` over `seconds`.
        void sweep(Box from, Box to, double seconds, double fragment_density) {
            if (!(seconds > 0) || !std::isfinite(seconds)) return;
            const double vx = (to.x - from.x) / seconds;
            const double vy = (to.y - from.y) / seconds;
            // Outward speed per edge: left and top follow the origin; right and bottom follow the
            // far edge (its change, negated), so a pure translation gives (vx, -vx, vy, -vy).
            const std::array<double, 4> out{
                (to.x - from.x) / seconds,
                -((to.x + to.w) - (from.x + from.w)) / seconds,
                (to.y - from.y) / seconds,
                -((to.y + to.h) - (from.y + from.h)) / seconds,
            };
            for (std::size_t s = 0; s < 4; ++s) pull_[s] = static_cast<float>(out[s]);
            sinceSweep_ = 0;

            const double speed = std::hypot(vx, vy);
            const double density = fragment_density / .55;
            const int substeps = std::clamp(static_cast<int>(std::ceil(seconds * 600.)), 1, 60);
            const double dt = seconds / substeps;

            for (int i = 0; i < substeps; ++i) {
                const double f = (i + 1.) / substeps;
                const Box at{from.x + (to.x - from.x) * f,
                    from.y + (to.y - from.y) * f,
                    from.w + (to.w - from.w) * f,
                    from.h + (to.h - from.h) * f};
                origin_ = {at.x, at.y};
                const double t = now_ - seconds + (i + 1) * dt;

                for (std::size_t side = 0; side < 4; ++side) {
                    const double o = out[side];
                    if (o < 34) continue;
                    const bool vertical = side < 2;
                    const double span = vertical ? at.h : at.w;
                    const double rate = .068 * std::pow(span / 384., .65) *
                                        (.29 + .79 * std::min(1., speed / 730.)) * o * density;
                    budget_[side] += rate * dt;
                    if (budget_[side] < 1) continue;
                    budget_[side] -= uniform(.69, 1.31);

                    const double q = std::min(1., (.66 * o + .34 * speed) / 718.);
                    const bool big = unit() < .14;
                    const double length = (5.6 + q * 24.7) * uniform(.47, 1.21) * (big ? 1.17 : 1.);
                    const double half = length * uniform(.36, .73);

                    double place = 0;
                    for (int tries = 0; tries < 12; ++tries) {
                        place = uniform(16 + half, span - 16 - half);
                        if (std::all_of(last_[side].begin(), last_[side].end(), [&](double z) {
                                return std::abs(place - z) > half + 18;
                            }))
                            break;
                    }
                    last_[side] = {last_[side][1], place};

                    const double sign = side % 2 == 0 ? 1. : -1.;
                    const double cross = vertical ? at.w : at.h;
                    const double normal = sign > 0 ? .90 * length : cross - 1 - .90 * length;
                    const double xx = vertical ? normal : place;
                    const double yy = vertical ? place : normal;

                    const double life = uniform(.39, .68) + .19 * q;
                    const double seed = uniform(1, 901);
                    const double da = uniform(-1, 1), db = uniform(-1, 1), dd = uniform(-1, 1);
                    push(ChipInstance{
                        .born = static_cast<float>(t),
                        .x = static_cast<float>(at.x + xx),
                        .y = static_cast<float>(at.y + yy),
                        .kind = static_cast<float>(side),
                        .u = static_cast<float>(xx),
                        .v = static_cast<float>(yy),
                        .rx = static_cast<float>(length),
                        .ry = static_cast<float>(half),
                        .vx = static_cast<float>(vx),
                        .vy = static_cast<float>(vy),
                        .life = static_cast<float>(life),
                        .r = static_cast<float>(seed),
                        .a = static_cast<float>(da),
                        .b = static_cast<float>(db),
                        .d = static_cast<float>(dd),
                        .anchor = static_cast<float>(q),
                    });
                }
            }
        }

        // Closing shed: 151 chips scaled by window area and fragment density, born where the
        // closing front reaches them and standing at their place.
        void closing(const BurnMaps &maps, double w, double h, const BurnParams &params) {
            if (!(w > 0) || !(h > 0) || !std::isfinite(w) || !std::isfinite(h)) return;
            const double density = params.fragment_density / .55;
            const long count = std::lround(151. * (w * h / (680. * 384.)) * density);
            for (long k = 0; k < count; ++k) {
                const double a = uniform(11, w - 11);
                const double b = uniform(9, h - 9);
                const double r = 5 + std::pow(unit(), 1.7) * 27;
                const double rh = uniform(.41, .89) * r;
                const double born = maps.closing_when(Vec2{.x = a, .y = b});
                const double life = uniform(.47, 1.08);
                const double seed = uniform(1, 943);
                const double da = uniform(-1, 1), db = uniform(-1, 1), dd = uniform(-1, 1);
                push(ChipInstance{
                    .born = static_cast<float>(born),
                    .x = static_cast<float>(a),
                    .y = static_cast<float>(b),
                    .kind = 4.F,
                    .u = static_cast<float>(a),
                    .v = static_cast<float>(b),
                    .rx = static_cast<float>(r),
                    .ry = static_cast<float>(rh),
                    .vx = 0.F,
                    .vy = 0.F,
                    .life = static_cast<float>(life),
                    .r = static_cast<float>(seed),
                    .a = static_cast<float>(da),
                    .b = static_cast<float>(db),
                    .d = static_cast<float>(dd),
                    .anchor = 0.F,
                });
            }
        }

        // Time moves on; scraps past their life are dropped. Unborn scraps are kept.
        void advance(double map_time, double seconds) {
            map_ = map_time;
            now_ += seconds;
            sinceSweep_ += seconds;
            std::size_t keep = 0;
            for (std::size_t i = 0; i < count_; ++i) {
                const ChipInstance c = chips_[i];
                if (age_of(c) < life_all(c)) chips_[keep++] = c;
            }
            count_ = keep;
        }

        // Scraps in release order, skipping ones not alive (0 <= age < life_all). Slot 0 is age
        // since release; movement scraps are translated to the last window origin, closing scraps
        // are already window-relative and stay as stored.
        std::size_t write(std::span<ChipInstance> out) const {
            std::size_t n = 0;
            for (std::size_t i = 0; i < count_ && n < out.size(); ++i) {
                const ChipInstance &c = chips_[i];
                const double age = age_of(c);
                if (!(age >= 0) || !(age < life_all(c))) continue;
                ChipInstance o = c;
                o.born = static_cast<float>(age);
                if (o.kind < 4.0F) {
                    o.x = static_cast<float>(c.x - origin_.x);
                    o.y = static_cast<float>(c.y - origin_.y);
                }
                out[n++] = o;
            }
            return n;
        }

        // Newest 32 moving scraps with 0 <= age < .193 s: (side, place, half, length), (age, r, d,
        // reach). Unused pairs have side -1 and zeros elsewhere. Slot 7 of pairs 0-3 holds the
        // deepest tear in px on side L, R, T, B, zero when that side has none.
        std::array<float, BITE_PAIRS * 8> bites() const {
            std::array<float, BITE_PAIRS * 8> out{};
            for (std::size_t k = 0; k < BITE_PAIRS; ++k) out[k * 8] = -1.F;
            std::size_t k = 0;
            for (std::size_t i = count_; i-- > 0 && k < BITE_PAIRS;) {
                const ChipInstance &c = chips_[i];
                const double age = age_of(c);
                if (c.kind > 3.5F || age < 0 || age >= BITE_AGE) continue;
                const bool vertical = c.kind < 1.5F;
                const float place = vertical ? c.v : c.u;
                float *p = out.data() + k * 8;
                p[0] = c.kind;
                p[1] = place;
                p[2] = c.ry;
                p[3] = c.rx;
                p[4] = static_cast<float>(age);
                p[5] = c.r;
                p[6] = c.d;
                float &reach = out[std::size_t(c.kind + .5F) * 8 + 7];
                reach = std::max(reach, 2.4F * c.rx);
                ++k;
            }
            return out;
        }

        // L, R, T, B outward speeds (px/s) of the latest sweep; zero once EDGE_PULL_HOLD passes.
        std::array<float, 4> edge_pull() const {
            if (sinceSweep_ > EDGE_PULL_HOLD) return {};
            return pull_;
        }

        bool empty() const {
            return count_ == 0;
        }

      private:
        // splitmix64.
        std::uint64_t next() {
            state_ += 0x9E3779B97F4A7C15ULL;
            std::uint64_t z = state_;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
            return z ^ (z >> 31);
        }
        double unit() {
            return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0);
        }
        double uniform(double lo, double hi) {
            return lo + (hi - lo) * unit();
        }

        double age_of(const ChipInstance &c) const {
            return (c.kind > 3.5F ? map_ : now_) - c.born;
        }

        // Movement scraps die on chip.vert's moveLife; closing shed uses its raw life.
        static double life_all(const ChipInstance &c) {
            if (c.kind > 3.5F) return c.life;
            const double sat = std::clamp((c.life - .39 - .19 * c.anchor) / .29, 0., 1.);
            return .93 + .46 * sat + .115 * c.anchor;
        }

        void push(const ChipInstance &c) {
            if (count_ == CAPACITY) {
                std::copy(chips_.begin() + 1,
                    chips_.begin() + static_cast<std::ptrdiff_t>(count_),
                    chips_.begin());
                --count_;
            }
            chips_[count_++] = c;
        }

        std::array<ChipInstance, CAPACITY> chips_{};
        std::size_t count_ = 0;
        std::array<double, 4> budget_{};
        std::array<std::array<double, 2>, 4> last_{};
        std::array<float, 4> pull_{};
        Vec2 origin_{};
        double now_ = 0,
               map_ = 0;  // Physical seconds for movement scraps, map time for closing ones.
        double sinceSweep_ = 1e9;
        std::uint64_t state_ = 0;
    };

}  // namespace hyprimate
