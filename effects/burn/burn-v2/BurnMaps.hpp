#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "shared/Core.hpp"

// CPU mirror of effects/burn/burn-v2/arrival.frag on an 85x48 grid (8 study texels per coarse cell).
//
// Scratch contract: plan_opening() and plan_closing() fill the shared scratch buffers from the
// seed; build_opening() / build_closing() read those buffers with the plan they are given. Call
// each plan_* immediately before its build_*, from the same event, on one thread.
//
// Draw order (identical to arrival.frag): u[k] = lattice_hash(base + k, 977) * .5 + .5 with
// base = int(seed4[0] * 65536.0). Opening uses u[0..91], closing uses u[0..52]:
//   opening  k0,k1 origin; pressure j at 2+5j (dx, dy, delay mult, sx, sy); fold j at 42+5j
//            (angle, perp mult, length, amplitude, depth).
//   closing  k0..k3 side order keys (plan only); k4..k6 cumulative delay increments (plan only);
//            k7..k10 edge starts (plan only); k11,k12 focus; k13..k16 side speeds L,R,T,B;
//            k17+3e extra ignition points e = 0..11 (L:0,1  R:2,3  T:4..7  B:8..11), three draws
//            each.
// Positions are fractions of the window; feature sizes are logical px scaled from the 680x384
// study.

namespace hyprimate {

    struct BurnMapPlan {
        std::array<float, 4>
            norm;  // opening: cost minimum, 99.98 percentile; closing: 0, time scale
        std::array<float, 4> edge_delay;  // L, R, T, B ignition delays
        std::array<float, 4> edge_start;  // L, R, T, B ignition points as edge fractions
    };

    namespace burn_maps_detail {

        inline constexpr int COLS = 85;
        inline constexpr int ROWS = 48;
        inline constexpr int CELLS = COLS * ROWS;
        inline constexpr float SENTINEL = 1000.F;  // unreached raw arrival (rgba16f safe)
        inline constexpr float UNREACHED_LOSS = 67.F;  // 7.0 + 60.0
        inline constexpr float LOSS_OFFSET = 7.055F;
        inline constexpr float PERCENTILE = 0.9998F;

        // GLSL hashed(uint).
        inline std::uint32_t hashed(std::uint32_t n) {
            n ^= n >> 16;
            n *= 0x7feb352dU;
            n ^= n >> 15;
            n *= 0x846ca68bU;
            n ^= n >> 16;
            return n;
        }

        // GLSL lattice_hash(int, int): uniform in [-1, 1).
        inline float lattice_hash(int i, int j) {
            return static_cast<float>(hashed(static_cast<std::uint32_t>(i) * 0x9e3779b1U +
                                             0xebd1ea9dU * static_cast<std::uint32_t>(j))) *
                       (2.0F / 4294967296.0F) -
                   1.0F;
        }

        // GLSL lattice(int, int): the hashed values repeat every 256 cells.
        inline float lattice(int i, int j) {
            return lattice_hash(i & 255, j & 255);
        }

        // GLSL sat(float).
        inline float sat(float v) {
            return std::clamp(v, 0.F, 1.F);
        }

        // GLSL sq(float).
        inline float sq(float v) {
            return v * v;
        }

        // GLSL ramp(a, b, v).
        inline float ramp(float a, float b, float v) {
            const float k = sat((v - a) / (b - a));
            return k * k * (3.F - 2.F * k);
        }

        // GLSL noise(float, float).
        inline float noise(float x, float y) {
            const float bx = std::floor(x);
            const float by = std::floor(y);
            float fx = x - bx;
            float fy = y - by;
            fx = fx * fx * (3.F - 2.F * fx);
            fy = fy * fy * (3.F - 2.F * fy);
            const int cx = static_cast<int>(bx);
            const int cy = static_cast<int>(by);
            const float l00 = lattice(cx, cy);
            const float l10 = lattice(cx + 1, cy);
            const float l01 = lattice(cx, cy + 1);
            const float l11 = lattice(cx + 1, cy + 1);
            const float top = l00 * (1.F - fx) + l10 * fx;
            const float bottom = l01 * (1.F - fx) + l11 * fx;
            return top * (1.F - fy) + bottom * fy;
        }

        // GLSL n(float x, float y, float scale).
        inline float n(float x, float y, float scale) {
            return noise(x / scale, y / scale);
        }

        // GLSL grain(vec2 p, float scale, float salt).
        inline float grain(float px, float py, float scale, float salt) {
            return 1.9F * n(px + 131.F * salt, py - 71.F * salt, scale);
        }

        // GLSL draw(k) = lattice_hash(base + k, 977) * .5 + .5.
        inline float draw(int base, int k) {
            return lattice_hash(base + k, 977) * 0.5F + 0.5F;
        }

        inline int base_of(const std::array<float, 4> &seed4) {
            return static_cast<int>(seed4[0] * 65536.F);
        }

        inline float border_distance(float px, float py, float w, float h) {
            return std::min(std::min(px, w - px), std::min(py, h - py));
        }

        // Opening cost before the minimum is removed; mirrors arrival.frag opening_texel().
        inline float opening_cost(
            float px, float py, float w, float h, const std::array<float, 92> &u) {
            const float x0 = w * (173.F + 334.F * u[0]) / 680.F;
            const float y0 = h * (112.F + 160.F * u[1]) / 384.F;
            const float x = px - x0;
            const float y = py - y0;
            const float ax = x + 13.F * grain(px, py, 86.F, 1.F) + 5.F * grain(px, py, 35.F, 2.F) +
                             2.2F * grain(px, py, 14.F, 3.F);
            const float ay = y + 11.F * grain(px, py, 76.F, 4.F) + 5.F * grain(px, py, 31.F, 5.F) +
                             2.5F * grain(px, py, 12.F, 6.F);
            const float rx = ax * 0.84F;
            const float ry = ay * 1.24F;
            const float radial = std::sqrt(rx * rx + ry * ry);
            float cost = radial;
            for (int j = 0; j < 8; ++j) {
                const int k = 2 + 5 * j;
                const float dx = w * (45.F + 590.F * u[k]) / 680.F - x0;
                const float dy = h * (36.F + 312.F * u[k + 1]) / 384.F - y0;
                const float ex = 0.84F * dx;
                const float ey = 1.24F * dy;
                const float delay = std::sqrt(ex * ex + ey * ey) * (0.69F + 0.39F * u[k + 2]);
                const float sx = 0.79F + 0.31F * u[k + 3];
                const float sy = 1.F + 0.4F * u[k + 4];
                const float cx = (ax - dx) * sx;
                const float cy = (ay - dy) * sy;
                cost = std::min(cost, std::sqrt(cx * cx + cy * cy) + delay);
            }
            const float sway = 4.F * grain(px, py, 66.F, 7.F);
            for (int j = 0; j < 10; ++j) {
                const int k = 42 + 5 * j;
                const float angle = 6.2831853F * u[k];
                const float s = std::sin(angle);
                const float c = std::cos(angle);
                const float pm = 0.7F + 0.57F * u[k + 1];
                const float len = 225.F + 241.F * u[k + 2];
                const float amp =
                    0.66F + 0.64F * u[k + 3];  // folds sum is shader-only (fold channel).
                (void)amp;
                const float depth = 18.F + 33.F * u[k + 4];
                const float perp = (ax * s - ay * c + sway) * pm;
                const float along = ax * c + ay * s;
                const float breadth = 3.F + std::max(along, 0.F) * 0.066F;
                const float d = perp / breadth;
                const float crease =
                    d * std::exp(-0.6F * d * d) * sat(along / 45.F) * sat((len - along) / 92.F);
                cost -= std::abs(crease) * depth;
            }
            cost += sat(radial / 70.F + 0.32F) *
                    (grain(px, py, 44.F, 8.F) * 9.F + grain(px, py, 16.F, 9.F) * 5.F +
                        grain(px, py, 7.F, 10.F) * 2.82F + grain(px, py, 3.F, 11.F) * 1.47F +
                        grain(px, py, 1.F, 12.F) * 0.49F);
            return cost;
        }

        // Closing travel cost; mirrors closing_cost() in arrival.frag.
        inline float closing_cost(float px, float py, float w, float h, float fx, float fy) {
            const float thick =
                0.65F * grain(px, py, 104.F, 1.F) + 0.42F * grain(px, py, 49.F, 2.F) +
                0.343F * grain(px, py, 24.F, 3.F) + 0.285F * grain(px, py, 12.F, 4.F) +
                0.22F * grain(px, py, 5.F, 5.F) + 0.145F * grain(px, py, 2.F, 6.F);
            const float dx = (px - fx) / 190.F;
            const float dy = (py - fy) / 128.F;
            const float slow = std::exp(-(dx * dx + dy * dy));
            return std::exp(std::clamp(0.63F * thick, -1.19F, 1.18F)) * (0.62F + 0.84F * slow) *
                   (0.91F + 0.14F * sat(border_distance(px, py, w, h) / 48.F));
        }

        // Ignition time at a border point; mirrors closing_seed() in arrival.frag.
        // side: 0 L, 1 R, 2 T, 3 B. z is the coordinate along that edge in logical px.
        inline float closing_seed(int side,
            float px,
            float py,
            float w,
            float h,
            const std::array<float, 4> &delay,
            const std::array<float, 4> &start,
            const std::array<float, 53> &u) {
            const float length_px = side < 2 ? h : w;
            const float z = side < 2 ? py : px;
            const float d = delay[static_cast<std::size_t>(side)];
            const float s0 = start[static_cast<std::size_t>(side)] * length_px;
            const float speed = 270.F + 220.F * u[static_cast<std::size_t>(13 + side)];
            float c = d + std::abs(z - s0) / speed;
            const int count = side < 2 ? 2 : 4;
            const int first = side == 0 ? 0 : side == 1 ? 2 : side == 2 ? 4 : 8;
            for (int j = 0; j < count; ++j) {
                const std::size_t k = static_cast<std::size_t>(17 + 3 * (first + j));
                const float offset = 0.079F + 0.301F * u[k];
                const float pos = (0.041F + 0.918F * u[k + 1]) * length_px;
                const float spd = 188.F + 237.F * u[k + 2];
                c = std::min(c, d + offset + std::abs(z - pos) / spd);
            }
            return c;
        }

        struct HeapItem {
            float key;
            int node;
        };

        inline constexpr std::size_t HEAP_CAP = 8 * CELLS + 4 * (COLS + ROWS) + 16;

        // Shared scratch for plan_* -> build_*. Static storage; no allocation.
        struct Scratch {
            std::array<float, CELLS> open_cost{};
            std::array<float, CELLS> closing_raw{};
            std::array<float, CELLS> dist{};
            std::array<HeapItem, HEAP_CAP> heap{};
            std::size_t heap_size = 0;
        };

        inline Scratch scratch;

        inline void heap_push(HeapItem item) {
            std::size_t pos = scratch.heap_size++;
            scratch.heap[pos] = item;
            while (pos > 0) {
                const std::size_t parent = (pos - 1) / 2;
                if (scratch.heap[parent].key <= item.key) break;
                scratch.heap[pos] = scratch.heap[parent];
                pos = parent;
            }
            scratch.heap[pos] = item;
        }

        inline HeapItem heap_pop() {
            const HeapItem top = scratch.heap[0];
            const HeapItem last = scratch.heap[--scratch.heap_size];
            std::size_t pos = 0;
            for (;;) {
                std::size_t child = 2 * pos + 1;
                if (child >= scratch.heap_size) break;
                if (child + 1 < scratch.heap_size &&
                    scratch.heap[child + 1].key < scratch.heap[child].key)
                    ++child;
                if (scratch.heap[child].key >= last.key) break;
                scratch.heap[pos] = scratch.heap[child];
                pos = child;
            }
            if (scratch.heap_size > 0) scratch.heap[pos] = last;
            return top;
        }

    }  // namespace burn_maps_detail

    // Opening plan: fills scratch cost grid; norm = {minimum, 99.98 percentile above that minimum}.
    inline BurnMapPlan plan_opening(double w_d, double h_d, std::array<float, 4> seed4) {
        using namespace burn_maps_detail;
        const float w = static_cast<float>(w_d);
        const float h = static_cast<float>(h_d);
        const int base = base_of(seed4);
        std::array<float, 92> u{};
        for (int k = 0; k < 92; ++k) u[static_cast<std::size_t>(k)] = draw(base, k);

        float lo = 0.F;
        for (int j = 0; j < ROWS; ++j) {
            for (int i = 0; i < COLS; ++i) {
                const float px = (static_cast<float>(i) + 0.5F) * w / COLS;
                const float py = (static_cast<float>(j) + 0.5F) * h / ROWS;
                const float c = opening_cost(px, py, w, h, u);
                scratch.open_cost[static_cast<std::size_t>(j * COLS + i)] = c;
                if (i == 0 && j == 0) lo = c;
                lo = std::min(lo, c);
            }
        }
        std::array<float, CELLS> sorted = scratch.open_cost;
        const auto rank = static_cast<std::size_t>(PERCENTILE * static_cast<float>(CELLS - 1));
        std::nth_element(
            sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(rank), sorted.end());
        BurnMapPlan plan{};
        plan.norm = {lo, std::max(sorted[rank] - lo, 1e-6F), 0.F, 0.F};
        return plan;
    }

    // Closing plan: random side order, cumulative delays, edge starts; coarse Dijkstra on the
    // scratch grid; norm[1] = seconds / largest raw arrival.
    inline BurnMapPlan plan_closing(
        double w_d, double h_d, std::array<float, 4> seed4, double seconds) {
        using namespace burn_maps_detail;
        const float w = static_cast<float>(w_d);
        const float h = static_cast<float>(h_d);
        const int base = base_of(seed4);
        std::array<float, 53> u{};
        for (int k = 0; k < 53; ++k) u[static_cast<std::size_t>(k)] = draw(base, k);

        // Random side order from keys k0..k3, then cumulative delays 0, a, a+b, a+b+c.
        std::array<int, 4> order{0, 1, 2, 3};
        for (int i = 1; i < 4; ++i) {
            for (int j = i;
                j > 0 && u[static_cast<std::size_t>(order[static_cast<std::size_t>(j - 1)])] >
                             u[static_cast<std::size_t>(order[static_cast<std::size_t>(j)])];
                --j)
                std::swap(
                    order[static_cast<std::size_t>(j - 1)], order[static_cast<std::size_t>(j)]);
        }
        const float inc1 = 0.115F + 0.071F * u[4];
        const float inc2 = 0.13F + 0.061F * u[5];
        const float inc3 = 0.13F + 0.07F * u[6];
        const std::array<float, 4> cumulative{0.F, inc1, inc1 + inc2, inc1 + inc2 + inc3};

        BurnMapPlan plan{};
        for (std::size_t i = 0; i < 4; ++i)
            plan.edge_delay[static_cast<std::size_t>(order[i])] = cumulative[i];
        for (std::size_t s = 0; s < 4; ++s) plan.edge_start[s] = 0.19F + 0.62F * u[7 + s];

        const float fx = (0.20F + 0.60F * u[11]) * w;
        const float fy = (0.32F + 0.36F * u[12]) * h;
        const float cw = w / COLS;
        const float ch = h / ROWS;

        // Shared 8-neighbour step lengths in logical px.
        constexpr std::array<int, 8> dxs{-1, 0, 1, -1, 1, -1, 0, 1};
        constexpr std::array<int, 8> dys{-1, -1, -1, 0, 0, 1, 1, 1};

        const float inf = std::numeric_limits<float>::infinity();
        scratch.heap_size = 0;
        for (std::size_t c = 0; c < CELLS; ++c) scratch.dist[c] = inf;

        for (int j = 0; j < ROWS; ++j) {
            for (int i = 0; i < COLS; ++i) {
                const bool border = i == 0 || i == COLS - 1 || j == 0 || j == ROWS - 1;
                if (!border) continue;
                const float px = (static_cast<float>(i) + 0.5F) * cw;
                const float py = (static_cast<float>(j) + 0.5F) * ch;
                float seed = inf;
                if (i == 0)
                    seed = std::min(
                        seed, closing_seed(0, px, py, w, h, plan.edge_delay, plan.edge_start, u));
                if (i == COLS - 1)
                    seed = std::min(
                        seed, closing_seed(1, px, py, w, h, plan.edge_delay, plan.edge_start, u));
                if (j == 0)
                    seed = std::min(
                        seed, closing_seed(2, px, py, w, h, plan.edge_delay, plan.edge_start, u));
                if (j == ROWS - 1)
                    seed = std::min(
                        seed, closing_seed(3, px, py, w, h, plan.edge_delay, plan.edge_start, u));
                const auto idx = static_cast<std::size_t>(j * COLS + i);
                scratch.dist[idx] = seed;
                heap_push({seed, static_cast<int>(idx)});
            }
        }

        while (scratch.heap_size > 0) {
            const HeapItem item = heap_pop();
            const auto node = static_cast<std::size_t>(item.node);
            if (item.key > scratch.dist[node]) continue;
            const int i = static_cast<int>(node) % COLS;
            const int j = static_cast<int>(node) / COLS;
            for (std::size_t e = 0; e < 8; ++e) {
                const int ni = i + dxs[e];
                const int nj = j + dys[e];
                if (ni < 0 || nj < 0 || ni >= COLS || nj >= ROWS) continue;
                const auto v = static_cast<std::size_t>(nj * COLS + ni);
                const float len = std::sqrt(static_cast<float>(dxs[e] * dxs[e]) * cw * cw +
                                            static_cast<float>(dys[e] * dys[e]) * ch * ch);
                const float px = (static_cast<float>(ni) + 0.5F) * cw;
                const float py = (static_cast<float>(nj) + 0.5F) * ch;
                // Own-cost rule: the receiving cell's travel cost, once per relaxation.
                const float own = closing_cost(px, py, w, h, fx, fy);
                const float cand = item.key + 2.F * own * len / 360.F;
                if (cand < scratch.dist[v]) {
                    scratch.dist[v] = cand;
                    heap_push({cand, static_cast<int>(v)});
                }
            }
        }

        float raw_max = 0.F;
        for (std::size_t c = 0; c < CELLS; ++c) {
            const float d = scratch.dist[c];
            scratch.closing_raw[c] = std::isfinite(d) ? d : SENTINEL;
            if (std::isfinite(d)) raw_max = std::max(raw_max, d);
        }
        plan.norm = {0.F, static_cast<float>(seconds) / std::max(raw_max, 1e-6F), 0.F, 0.F};
        return plan;
    }

    class BurnMaps {
      public:
        // Reads the scratch cost grid written by plan_opening(); plan must be that plan.
        void build_opening(double w, double h, const BurnMapPlan &plan) {
            using namespace burn_maps_detail;
            w_ = w;
            h_ = h;
            const float lo = plan.norm[0];
            const float rmax = std::max(plan.norm[1], 1e-6F);
            for (std::size_t c = 0; c < CELLS; ++c) {
                const float cost = std::max(scratch.open_cost[c] - lo, 0.F);
                when_[c] = -2.30F + 0.134F * (1.F - std::exp(-cost / 37.F)) +
                           1.672F * std::pow(std::min(1.F, cost / rmax), 0.95F);
            }
        }

        // Reads the scratch arrival grid written by plan_closing(); plan must be that plan.
        void build_closing(double w, double h, const BurnMapPlan &plan) {
            using namespace burn_maps_detail;
            w_ = w;
            h_ = h;
            for (std::size_t c = 0; c < CELLS; ++c) {
                const float raw = scratch.closing_raw[c];
                loss_[c] =
                    raw >= 0.5F * SENTINEL ? UNREACHED_LOSS : LOSS_OFFSET + raw * plan.norm[1];
            }
        }

        // Map time at which the opening front reaches p (bilinear on the coarse grid).
        double opening_when(Vec2 p) const {
            return lookup(when_, p);
        }
        // Map time at which the closing front reaches p (bilinear on the coarse grid).
        double closing_when(Vec2 p) const {
            return lookup(loss_, p);
        }
        // Fraction of the time the closing front has not reached p, modulated by fine grain and
        // border.
        double closing_hot(Vec2 p) const {
            using namespace burn_maps_detail;
            const float arrival = static_cast<float>(lookup(loss_, p)) - 7.055F;
            float hot = sat(
                0.33F + 0.26F * grain(p.x, p.y, 63.F, 10.F) + 0.26F * grain(p.x, p.y, 29.F, 11.F) +
                0.157F * grain(p.x, p.y, 12.F, 12.F) + 0.06F * grain(p.x, p.y, 4.F, 13.F));
            hot = std::max(hot,
                sat(1.0F - border_distance(p.x, p.y, w_, h_) / 35.F) * sat(1.0F - arrival / 1.3F) *
                    0.5F);
            return static_cast<double>(std::clamp(hot, 0.0F, 1.0F));
        }

      private:
        double lookup(const std::array<float, burn_maps_detail::CELLS> &grid, Vec2 p) const {
            using namespace burn_maps_detail;
            if (!(w_ > 0) || !(h_ > 0)) return 0.0;
            const double fx = std::clamp(p.x / w_ * COLS - 0.5, 0.0, COLS - 1.0);
            const double fy = std::clamp(p.y / h_ * ROWS - 0.5, 0.0, ROWS - 1.0);
            const int i0 = static_cast<int>(fx);
            const int j0 = static_cast<int>(fy);
            const int i1 = std::min(i0 + 1, COLS - 1);
            const int j1 = std::min(j0 + 1, ROWS - 1);
            const double tx = fx - i0;
            const double ty = fy - j0;
            const double a = grid[static_cast<std::size_t>(j0 * COLS + i0)];
            const double b = grid[static_cast<std::size_t>(j0 * COLS + i1)];
            const double c = grid[static_cast<std::size_t>(j1 * COLS + i0)];
            const double d = grid[static_cast<std::size_t>(j1 * COLS + i1)];
            const double top = a + (b - a) * tx;
            const double bottom = c + (d - c) * tx;
            return top + (bottom - top) * ty;
        }

        std::array<float, burn_maps_detail::CELLS> when_{};
        std::array<float, burn_maps_detail::CELLS> loss_{};
        double w_ = 1.0;
        double h_ = 1.0;
    };

}  // namespace hyprimate
