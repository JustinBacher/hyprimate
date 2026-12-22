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

            [[nodiscard]] double weight(unsigned at_index) const {
                if (at_index == first) {
                    return first_weight;
                }
                if (at_index == last) {
                    return last_weight;
                }
                return 1.0;
            }
        };

        // Integrate source texel coverage when shrinking, interpolate texel centres when enlarging.
        // Source bounds stay fractional for sheets not evenly divisible into rows and columns.
        std::array<Taps, FRAME_PX> frame_taps(double start, double extent) {
            std::array<Taps, FRAME_PX> taps{};
            const auto firstValue = std::floor(start);
            const auto lastValue = std::ceil(start + extent) - 1.0;
            for (int i = 0; i < FRAME_PX; ++i) {
                if (extent >= FRAME_PX) {
                    const double begin = start + ((i * extent) / FRAME_PX);
                    const double end = start + (((i + 1) * extent) / FRAME_PX);
                    const auto LO_VAL = static_cast<unsigned>(std::floor(begin));
                    const auto hiVal = static_cast<unsigned>(std::ceil(end) - 1.0);
                    taps[i] = LO_VAL == hiVal ? Taps{.first = LO_VAL,
                                                    .last = hiVal,
                                                    .first_weight = end - begin,
                                                    .last_weight = 0.0}
                                              : Taps{.first = LO_VAL,
                                                    .last = hiVal,
                                                    .first_weight = LO_VAL + 1.0 - begin,
                                                    .last_weight = end - hiVal};
                } else {
                    const double centre = std::clamp(
                        start + (((i + 0.5) * extent) / FRAME_PX) - 0.5, firstValue, lastValue);
                    const auto LO_VAL = static_cast<unsigned>(centre);
                    const double fraction = centre - LO_VAL;
                    taps[i] = Taps{.first = LO_VAL,
                        .last = LO_VAL + (fraction > 0.0 ? 1U : 0U),
                        .first_weight = 1.0 - fraction,
                        .last_weight = fraction};
                }
            }
            return taps;
        }

        std::size_t atlas_offset(int x_index, int y_index) {
            return ((static_cast<std::size_t>(y_index) * WIDTH) + x_index) * CHANNELS;
        }

        void resample(const SwarmSpriteImage &source,
            const Taps &x_taps,
            const Taps &y_taps,
            double sample_area,
            std::uint8_t *dest) {
            double alpha = 0.0;
            std::array<double, ALPHA> rgb{};
            for (unsigned yy = y_taps.first; yy <= y_taps.last; ++yy) {
                const double rowWeight = y_taps.weight(yy);
                const auto *pixel =
                    source.pixels.data() +
                    (((static_cast<std::size_t>(yy) * source.width) + x_taps.first) * CHANNELS);
                for (unsigned xx = x_taps.first; xx <= x_taps.last; ++xx, pixel += CHANNELS) {
                    if (pixel[ALPHA] != 0) {
                        const double weightedAlpha = rowWeight * x_taps.weight(xx) * pixel[ALPHA];
                        alpha += weightedAlpha;
                        for (int chan = 0; chan < ALPHA; ++chan) {
                            rgb[chan] += weightedAlpha * pixel[chan];
                        }
                    }
                }
            }
            // Alpha-weight before filtering so transparent source RGB cannot bleed. Keep the
            // result premultiplied for linear texture sampling and compositor blending.
            dest[ALPHA] = static_cast<std::uint8_t>(std::lround(alpha / sample_area));
            if (dest[ALPHA] != 0) {
                for (int chan = 0; chan < ALPHA; ++chan) {
                    dest[chan] = static_cast<std::uint8_t>(std::min<long>(
                        dest[ALPHA], std::lround(rgb[chan] / (255.0 * sample_area))));
                }
            }
        }

        std::uint8_t circle_coverage(int x_index, int y_index) {
            constexpr int radius = FRAME_PX / 2;
            const int dxVal = std::max(x_index, -x_index - 1);
            const int dyVal = std::max(y_index, -y_index - 1);
            if (((dxVal * dxVal) + (dyVal * dyVal)) >= (radius * radius)) {
                return 0;
            }
            if ((((dxVal + 1) * (dxVal + 1)) + ((dyVal + 1) * (dyVal + 1))) <= (radius * radius)) {
                return 255;
            }

            // Supersample only pixels crossed by the circle. Work in subpixel units so reflected
            // edge pixels get the same coverage without rounding the coordinates.
            constexpr int samples = 8;
            constexpr int grid = samples * 2;
            constexpr int radiusSquared = (radius * grid) * (radius * grid);
            int covered = 0;
            for (int sy = 1; sy < grid; sy += 2) {
                const int pyVal = (dyVal * grid) + sy;
                for (int sx = 1; sx < grid; sx += 2) {
                    const int pxVal = (dxVal * grid) + sx;
                    if (((pxVal * pxVal) + (pyVal * pyVal)) < radiusSquared) {
                        ++covered;
                    }
                }
            }
            constexpr int area = samples * samples;
            return static_cast<std::uint8_t>(((255 * covered) + (area / 2)) / area);
        }
    }  // namespace

    bool bake_swarm_atlas(std::string_view creature,
        std::string_view directory,
        bool allow_embedded,
        SwarmSpriteSheet &sheet,
        std::vector<std::uint8_t> &pixels) {
        const auto source = load_swarm_sprite_png(creature, directory, allow_embedded);
        if (!source) {
            return false;
        }

        const double frameW = static_cast<double>(source->width) / COLUMNS;
        const double frameH = static_cast<double>(source->height) / ROWS;
        const double sampleArea =
            std::max(1.0, frameW / FRAME_PX) * std::max(1.0, frameH / FRAME_PX);
        pixels.assign(static_cast<std::size_t>(WIDTH) * CELL_PX * CHANNELS, 0);
        sheet.frames.resize(FRAMES);
        sheet.core_share = 1.0;
        std::array<std::uint8_t, static_cast<std::size_t>(FRAME_PX * FRAME_PX)> alpha{};
        // The sheet has more columns than rows; cache each horizontal filter across both rows.
        std::array<std::array<Taps, FRAME_PX>, COLUMNS> columns{};
        for (int column = 0; column < COLUMNS; ++column) {
            columns[column] = frame_taps(column * frameW, frameW);
        }
        for (int row = 0; row < ROWS; ++row) {
            const auto yTaps = frame_taps(row * frameH, frameH);
            for (int column = 0; column < COLUMNS; ++column) {
                const int kIndex = (row * COLUMNS) + column;
                const auto &x_taps = columns[column];
                for (int yy = 0; yy < FRAME_PX; ++yy) {
                    auto *dest = pixels.data() +
                                 atlas_offset((kIndex * CELL_PX) + GUTTER_PX, yy + GUTTER_PX);
                    for (int xx = 0; xx < FRAME_PX; ++xx, dest += CHANNELS) {
                        resample(*source, x_taps[xx], yTaps[yy], sampleArea, dest);
                        alpha[(yy * FRAME_PX) + xx] = dest[ALPHA];
                    }
                }
                const auto &frame = sheet.frames[kIndex] = measure_sprite(alpha, FRAME_PX);
                sheet.core_share =
                    std::min(sheet.core_share, frame.reach > 0.0 ? frame.core / frame.reach : 0.0);
            }
        }

        // RGB is already black. The square fills its entire cell; the circle has frame diameter.
        for (int yy = 0; yy < CELL_PX; ++yy) {
            auto *square = pixels.data() + atlas_offset(FRAMES * CELL_PX, yy);
            auto *circle = square + static_cast<std::ptrdiff_t>(CELL_PX * CHANNELS);
            for (int xx = 0; xx < CELL_PX; ++xx, square += CHANNELS, circle += CHANNELS) {
                square[ALPHA] = 255;
                circle[ALPHA] = circle_coverage(xx - (CELL_PX / 2), yy - (CELL_PX / 2));
            }
        }
        sheet.forward = -0.5 * std::numbers::pi;
        sheet.stride = 1.0;
        return true;
    }
}  // namespace hyprimate