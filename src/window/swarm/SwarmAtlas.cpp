#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

#include "window/swarm/SwarmAtlas.hpp"
#include "window/swarm/SwarmGeometry.hpp"
#include "window/swarm/SwarmSpriteLoader.hpp"

namespace hyprimate {
    namespace {
        using swarm_geometry::CELL_PX;
        using swarm_geometry::FRAME_PX;
        using swarm_geometry::GUTTER_PX;
        using swarm_geometry::SHAPE_CELLS;
        constexpr int COLUMNS = 4;
        constexpr int ROWS = 2;
        constexpr int FRAMES = COLUMNS * ROWS;
        constexpr int WIDTH = (FRAMES + SHAPE_CELLS) * CELL_PX;
        constexpr int CHANNELS = 4;
        constexpr int ALPHA = 3;

        struct Taps {
            unsigned first, last;
            double first_weight, last_weight;

            double weight(unsigned at) const {
                if (at == first) return first_weight;
                if (at == last) return last_weight;
                return 1.0;
            }
        };

        // Integrate source texel coverage when shrinking, interpolate texel centres when enlarging.
        // Source bounds stay fractional for sheets not evenly divisible into rows and columns.
        std::array<Taps, FRAME_PX> frame_taps(double start, double extent) {
            std::array<Taps, FRAME_PX> taps;
            const auto first = std::floor(start);
            const auto last = std::ceil(start + extent) - 1.0;
            for (int i = 0; i < FRAME_PX; ++i) {
                if (extent >= FRAME_PX) {
                    const double begin = start + (i * extent) / FRAME_PX;
                    const double end = start + ((i + 1) * extent) / FRAME_PX;
                    const auto lo = static_cast<unsigned>(std::floor(begin));
                    const auto hi = static_cast<unsigned>(std::ceil(end) - 1.0);
                    taps[i] = lo == hi ? Taps{lo, hi, end - begin, 0.0}
                                       : Taps{lo, hi, lo + 1.0 - begin, end - hi};
                } else {
                    const double centre =
                        std::clamp(start + ((i + 0.5) * extent) / FRAME_PX - 0.5, first, last);
                    const auto lo = static_cast<unsigned>(centre);
                    const double fraction = centre - lo;
                    taps[i] = {lo, lo + (fraction > 0.0 ? 1U : 0U), 1.0 - fraction, fraction};
                }
            }
            return taps;
        }

        std::size_t atlas_offset(int x, int y) {
            return (static_cast<std::size_t>(y) * WIDTH + x) * CHANNELS;
        }

        void resample(const SwarmSpriteImage &source,
            const Taps &xs,
            const Taps &ys,
            double sample_area,
            std::uint8_t *dest) {
            double alpha = 0.0;
            std::array<double, ALPHA> rgb{};
            for (unsigned y = ys.first; y <= ys.last; ++y) {
                const double row_weight = ys.weight(y);
                const auto *pixel =
                    source.pixels.data() +
                    (static_cast<std::size_t>(y) * source.width + xs.first) * CHANNELS;
                for (unsigned x = xs.first; x <= xs.last; ++x, pixel += CHANNELS) {
                    if (!pixel[ALPHA]) continue;
                    const double weighted_alpha = row_weight * xs.weight(x) * pixel[ALPHA];
                    alpha += weighted_alpha;
                    for (int c = 0; c < ALPHA; ++c) rgb[c] += weighted_alpha * pixel[c];
                }
            }
            // Alpha-weight before filtering so transparent source RGB cannot bleed. Keep the
            // result premultiplied for linear texture sampling and compositor blending.
            dest[ALPHA] = static_cast<std::uint8_t>(std::lround(alpha / sample_area));
            if (dest[ALPHA]) {
                for (int c = 0; c < ALPHA; ++c)
                    dest[c] = static_cast<std::uint8_t>(
                        std::min<long>(dest[ALPHA], std::lround(rgb[c] / (255.0 * sample_area))));
            }
        }

        std::uint8_t circle_coverage(int x, int y) {
            constexpr int RADIUS = FRAME_PX / 2;
            const int dx = std::max(x, -x - 1);
            const int dy = std::max(y, -y - 1);
            if (dx * dx + dy * dy >= RADIUS * RADIUS) return 0;
            if ((dx + 1) * (dx + 1) + (dy + 1) * (dy + 1) <= RADIUS * RADIUS) return 255;

            // Supersample only pixels crossed by the circle. Work in subpixel units so reflected
            // edge pixels get the same coverage without rounding the coordinates.
            constexpr int SAMPLES = 8;
            constexpr int GRID = SAMPLES * 2;
            constexpr int RADIUS_SQUARED = (RADIUS * GRID) * (RADIUS * GRID);
            int covered = 0;
            for (int sy = 1; sy < GRID; sy += 2) {
                const int py = dy * GRID + sy;
                for (int sx = 1; sx < GRID; sx += 2) {
                    const int px = dx * GRID + sx;
                    if (px * px + py * py < RADIUS_SQUARED) ++covered;
                }
            }
            constexpr int AREA = SAMPLES * SAMPLES;
            return static_cast<std::uint8_t>((255 * covered + AREA / 2) / AREA);
        }
    }  // namespace

    bool bake_swarm_atlas(std::string_view creature,
        std::string_view directory,
        bool allow_embedded,
        SwarmSpriteSheet &sheet,
        std::vector<std::uint8_t> &pixels) {
        const auto source = load_swarm_sprite_png(creature, directory, allow_embedded);
        if (!source) return false;

        const double frame_w = static_cast<double>(source->width) / COLUMNS;
        const double frame_h = static_cast<double>(source->height) / ROWS;
        const double sample_area =
            std::max(1.0, frame_w / FRAME_PX) * std::max(1.0, frame_h / FRAME_PX);
        pixels.assign(static_cast<std::size_t>(WIDTH) * CELL_PX * CHANNELS, 0);
        sheet.frames.resize(FRAMES);
        sheet.core_share = 1.0;
        std::array<std::uint8_t, FRAME_PX * FRAME_PX> alpha;
        // The sheet has more columns than rows; cache each horizontal filter across both rows.
        std::array<std::array<Taps, FRAME_PX>, COLUMNS> columns;
        for (int column = 0; column < COLUMNS; ++column)
            columns[column] = frame_taps(column * frame_w, frame_w);
        for (int row = 0; row < ROWS; ++row) {
            const auto ys = frame_taps(row * frame_h, frame_h);
            for (int column = 0; column < COLUMNS; ++column) {
                const int k = row * COLUMNS + column;
                const auto &xs = columns[column];
                for (int y = 0; y < FRAME_PX; ++y) {
                    auto *dest =
                        pixels.data() + atlas_offset(k * CELL_PX + GUTTER_PX, y + GUTTER_PX);
                    for (int x = 0; x < FRAME_PX; ++x, dest += CHANNELS) {
                        resample(*source, xs[x], ys[y], sample_area, dest);
                        alpha[y * FRAME_PX + x] = dest[ALPHA];
                    }
                }
                const auto &frame = sheet.frames[k] = measure_sprite(alpha, FRAME_PX);
                sheet.core_share =
                    std::min(sheet.core_share, frame.reach > 0.0 ? frame.core / frame.reach : 0.0);
            }
        }

        // RGB is already black. The square fills its entire cell; the circle has frame diameter.
        for (int y = 0; y < CELL_PX; ++y) {
            auto *square = pixels.data() + atlas_offset(FRAMES * CELL_PX, y);
            auto *circle = square + CELL_PX * CHANNELS;
            for (int x = 0; x < CELL_PX; ++x, square += CHANNELS, circle += CHANNELS) {
                square[ALPHA] = 255;
                circle[ALPHA] = circle_coverage(x - CELL_PX / 2, y - CELL_PX / 2);
            }
        }
        sheet.forward = -0.5 * std::numbers::pi;
        sheet.stride = 1.0;
        return true;
    }
}  // namespace hyprimate
