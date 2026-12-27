#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "BurnPieces.hpp"

namespace hyprimate {

    // Desktop logical pixels, y down.
    struct BurnTrailBox {
        float x = 0, y = 0, w = 0, h = 0;
        bool empty() const {
            return !(w > 0 && h > 0);
        }
        float right() const {
            return x + w;
        }
        float bottom() const {
            return y + h;
        }
    };

    inline BurnTrailBox trail_union(BurnTrailBox a, BurnTrailBox b) {
        if (a.empty()) return b;
        if (b.empty()) return a;
        const float x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
        const float x1 = std::max(a.right(), b.right()), y1 = std::max(a.bottom(), b.bottom());
        return {x0, y0, x1 - x0, y1 - y0};
    }

    inline bool trail_contains(const BurnTrailBox &b, float x, float y) {
        return !b.empty() && x >= b.x && x < b.right() && y >= b.y && y < b.bottom();
    }

    struct BurnTrailSweep {
        BurnTrailBox from, to;
    };

    struct BurnTrailDensity {
        float ember = 0, fragment = 0;
    };

    // Trail instances carry only birth, place, radius, life, z, k, kind. The vertex
    // shader derives all motion from age, which write() fills in.
    inline PieceInstance trail_piece(
        float birth, float x, float y, float radius, float life, float z, float k, int kind) {
        PieceInstance p = make_piece(x, y, radius, life, z, k, kind, -1);
        p.birth = birth;
        return p;
    }

    // Visual trail for Move and Resize sweeps. Births follow the contacts.py recipe,
    // but per 16 px cell as the window uncovers it, not from a precomputed sheet.
    class BurnTrail {
      public:
        static constexpr std::size_t MAX_PIECES = 8192;
        static constexpr std::size_t MAX_SWEEPS = 4;
        static constexpr std::size_t HISTORY = 64;
        static constexpr float MAX_STRETCH = 4.F;
        static constexpr float CELL = 16.F;
        static constexpr float CELL_AREA = CELL * CELL;
        static constexpr float MAX_STEP = .25F;
        static constexpr float BASE_AREA = 680.F * 384.F;
        // contacts.py: per 680x384 swept area, kinds ember, ember, fragment, spark.
        static constexpr std::array<float, 4> BASE_COUNT{1710.F, 1580.F, 286.F, 65.F};
        // contacts.py: birth offset from stop per kind.
        static constexpr std::array<float, 4> STOP_OFFSET{-.18F, .022F, -.061F, -.12F};

        // Seconds until a sheet and its smoke are gone; deposit.frag forgets it as late.
        static float life(float stretch, float char_lifetime) {
            return 1.5F * std::max(1.F, stretch) + std::max(1.5F, char_lifetime);
        }

        void reset() {
            clock_ = 0;
            dt_ = 0;
            history_count_ = 0;
            piece_count_ = 0;
            density_ = {};
            rng_ = 0;
            evict_ = 0;
        }

        // Call once per tick with this tick's sweeps (at most MAX_SWEEPS).
        // stretch[i] is how many times slower than the study sweep i burns.
        void step(const BurnTrailSweep *sweeps,
            std::size_t count,
            float dt,
            std::uint64_t seed,
            BurnTrailDensity density,
            const std::array<float, MAX_SWEEPS> &stretch,
            float char_lifetime) {
            if (!live()) restart();
            dt_ = std::clamp(dt, 0.F, MAX_STEP);
            clock_ += dt_;
            rng_ ^= seed;
            density_.ember = std::max(0.F, density.ember);
            density_.fragment = std::max(0.F, density.fragment);
            cull();
            const std::size_t n = std::min(count, MAX_SWEEPS);
            for (std::size_t i = 0; i < n; ++i) {
                push_history(sweeps[i], stretch[i], char_lifetime);
                emit_uncovered(sweeps[i].from, sweeps[i].to, stretch[i]);
            }
        }

        // Swept boxes still burning with flame margins, room times the study's, plus every living
        // piece.
        bool footprint(BurnTrailBox &out, float room) const {
            BurnTrailBox u{};
            if (history_count_ > 0) {
                for (std::size_t i = 0; i < history_count_; ++i)
                    u = trail_union(u, history_[i].area);
                if (!u.empty())
                    u = {u.x - 60.F * room,
                        u.y - 200.F * room,
                        u.w + 120.F * room,
                        u.h + 200.F * room + 60.F};
            }
            for (std::size_t i = 0; i < piece_count_; ++i) {
                const float age = clock_ - pieces_[i].birth;
                if (age < 0 || age >= pieces_[i].life) continue;
                PieceInstance q = pieces_[i];
                q.age = age;
                const PieceReach r = piece_reach(q);
                u = trail_union(u, {r.left, r.top, r.right - r.left, r.bottom - r.top});
            }
            if (u.empty()) return false;
            out = u;
            return true;
        }

        bool live() const {
            return history_count_ > 0 || piece_count_ > 0;
        }
        float clock() const {
            return clock_;
        }
        float dt() const {
            return dt_;
        }

        // Writes pieces with 0 <= age < life: kinds 2,3 first, then 0,1.
        std::size_t write(std::span<PieceInstance> out) const {
            std::size_t n = 0;
            for (int pass = 0; pass < 2; ++pass)
                for (std::size_t i = 0; i < piece_count_; ++i) {
                    const PieceInstance &p = pieces_[i];
                    const bool front = p.kind >= 2.F;
                    if (front != (pass == 0)) continue;
                    const float age = clock_ - p.birth;
                    if (age < 0 || age >= p.life) continue;
                    if (n >= out.size()) return n;
                    out[n] = p;
                    out[n].age = age;
                    ++n;
                }
            return n;
        }

      private:
        struct HistoryEntry {
            BurnTrailBox area, end;  // Everything swept, and where the window is now.
            float opened, expires;
        };

        void restart() {
            clock_ = 0;
            history_count_ = 0;
            piece_count_ = 0;
            evict_ = 0;
        }

        void push_history(const BurnTrailSweep &sweep, float stretch, float char_lifetime) {
            const BurnTrailBox area = trail_union(sweep.from, sweep.to);
            const float expires = clock_ + life(stretch, char_lifetime);
            // A window's consecutive sweeps share an entry for a moment, so that any refresh
            // rate fits the store.
            for (std::size_t i = history_count_; i-- > 0;) {
                HistoryEntry &h = history_[i];
                if (clock_ - h.opened > 4.F * life(MAX_STRETCH, char_lifetime) / float(HISTORY - 8))
                    break;
                if (h.end.x != sweep.from.x || h.end.y != sweep.from.y || h.end.w != sweep.from.w ||
                    h.end.h != sweep.from.h)
                    continue;
                if (clock_ - h.opened > life(stretch, char_lifetime) / float(HISTORY / 2)) break;
                h.area = trail_union(h.area, area);
                h.end = sweep.to;
                h.expires = std::max(h.expires, expires);
                return;
            }
            if (history_count_ == HISTORY) {
                history_[0].area = trail_union(history_[0].area, history_[1].area);
                history_[0].expires = std::max(history_[0].expires, history_[1].expires);
                std::move(
                    history_.begin() + 2, history_.begin() + history_count_, history_.begin() + 1);
                --history_count_;
            }
            history_[history_count_++] = {area, sweep.to, clock_, expires};
        }

        void cull() {
            std::size_t kept = 0;
            for (std::size_t i = 0; i < history_count_; ++i)
                if (clock_ < history_[i].expires) history_[kept++] = history_[i];
            history_count_ = kept;
            std::size_t w = 0;
            for (std::size_t r = 0; r < piece_count_; ++r)
                if (clock_ - pieces_[r].birth < pieces_[r].life) pieces_[w++] = pieces_[r];
            piece_count_ = w;
            if (piece_count_ < MAX_PIECES) evict_ = 0;
        }

        // Whether the point was well below a window lately. A window springing past its goal
        // bares a sliver that never was; deposit.frag leaves the same sliver unburnt.
        bool was_deep(float x, float y) const {
            constexpr float INSET = 17.F;
            const auto deep = [&](const BurnTrailBox &b) {
                return x >= b.x + INSET && x < b.right() - INSET && y >= b.y + INSET &&
                       y < b.bottom() - INSET;
            };
            for (std::size_t i = 0; i < history_count_; ++i)
                if (deep(history_[i].area)) return true;
            return false;
        }

        // Cells whose centre was inside `from` and is outside `to` are being uncovered.
        void emit_uncovered(const BurnTrailBox &from, const BurnTrailBox &to, float stretch) {
            if (from.empty()) return;
            // Never spawn more than the store holds: a large jump thins its debris instead.
            const float shared =
                to.empty()
                    ? 0.F
                    : std::max(0.F, std::min(from.right(), to.right()) - std::max(from.x, to.x)) *
                          std::max(
                              0.F, std::min(from.bottom(), to.bottom()) - std::max(from.y, to.y));
            const float per_area =
                (BASE_COUNT[0] + BASE_COUNT[1]) / BASE_AREA * density_.ember / .65F +
                (BASE_COUNT[2] + BASE_COUNT[3]) / BASE_AREA * density_.fragment / .55F;
            const float expected = (from.w * from.h - shared) * per_area;
            const float thin = expected > float(MAX_PIECES) ? float(MAX_PIECES) / expected : 1.F;
            const int c0 = int(std::floor(from.x / CELL)),
                      c1 = int(std::floor(from.right() / CELL));
            const int r0 = int(std::floor(from.y / CELL)),
                      r1 = int(std::floor(from.bottom() / CELL));
            for (int r = r0; r <= r1; ++r)
                for (int c = c0; c <= c1; ++c) {
                    const float cx = (float(c) + .5F) * CELL, cy = (float(r) + .5F) * CELL;
                    if (!trail_contains(from, cx, cy) || trail_contains(to, cx, cy)) continue;
                    if (!was_deep(cx, cy)) continue;
                    spawn_cell(float(c) * CELL, float(r) * CELL, thin, stretch);
                }
        }

        float uniform() {
            rng_ += 0x9E3779B97F4A7C15ULL;
            std::uint64_t z = rng_;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
            z ^= z >> 31;
            return float(z >> 40) * (1.F / 16777216.F);
        }

        // Patchy factor (.08+i)^e normalised to mean 1 over i uniform in [0,1).
        static float patch_weight(float intensity, float e) {
            const float mean = (std::pow(1.08F, e + 1) - std::pow(.08F, e + 1)) / (e + 1);
            return std::pow(.08F + intensity, e) / mean;
        }

        void spawn_cell(float x0, float y0, float thin, float stretch) {
            const float intensity = uniform();
            for (std::size_t kind = 0; kind < 4; ++kind) {
                const float e = kind == 0 ? 1.35F : .6F;
                const float scale =
                    thin * (kind < 2 ? density_.ember / .65F : density_.fragment / .55F);
                const float expected =
                    BASE_COUNT[kind] * CELL_AREA / BASE_AREA * patch_weight(intensity, e) * scale;
                if (!(expected > 0)) continue;
                const float whole = std::floor(expected);
                auto n = std::size_t(whole);
                if (uniform() < expected - whole) ++n;
                for (std::size_t k = 0; k < n; ++k)
                    spawn(int(kind), x0 + uniform() * CELL, y0 + uniform() * CELL, stretch);
            }
        }

        void spawn(int kind, float x, float y, float stretch) {
            const float start = clock_ - .005F;
            const float fuel = .135F + .75F * uniform();
            const float stop = start + fuel;
            const float natural = std::max(
                start + .054F, stop + STOP_OFFSET[std::size_t(kind)] + (uniform() - .5F) * .16F);
            const float birth = start + (natural - start) * stretch;
            const float us = uniform(), ul = uniform();
            float size = 0, lasting = 0;
            switch (kind) {
                case 0:
                    size = .42F + 1.43F * std::pow(us, 3.F);
                    lasting = .12F + .79F * std::pow(ul, 1.9F);
                    break;
                case 1:
                    size = .65F + 2.7F * std::pow(us, 3.F);
                    lasting = .32F + ul * 1.24F;
                    break;
                case 2:
                    size = 3.F + 11.F * std::pow(us, 1.65F);
                    lasting = .42F + ul * .92F;
                    break;
                default:
                    size = 15.F + 29.F * std::pow(us, 1.55F);
                    lasting = .64F + ul * .79F;
                    break;
            }
            lasting *= std::min(1.F, stretch);  // Short fires throw short-lived debris.
            const float z = uniform() * 923.F;
            const float k = uniform() * 2.F - 1.F;
            // A full store overwrites its oldest pieces in turn; shifting them all per
            // spawn would exhaust the guest's fuel on a large sweep.
            std::size_t slot = piece_count_;
            if (piece_count_ < MAX_PIECES) {
                ++piece_count_;
            } else {
                slot = evict_;
                evict_ = (evict_ + 1) % MAX_PIECES;
            }
            pieces_[slot] = trail_piece(birth, x, y, size, lasting, z, k, kind);
        }

        float clock_ = 0, dt_ = 0;
        BurnTrailDensity density_{};
        std::uint64_t rng_ = 0;
        std::array<HistoryEntry, HISTORY> history_{};
        std::size_t history_count_ = 0;
        std::array<PieceInstance, MAX_PIECES> pieces_{};
        std::size_t piece_count_ = 0;
        std::size_t evict_ = 0;  // Next slot to overwrite while the store is full.
    };

}  // namespace hyprimate
