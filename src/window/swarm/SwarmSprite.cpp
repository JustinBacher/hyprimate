#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "window/swarm/SwarmSprite.hpp"

namespace hyprimate {
    std::string sprite_path(SpriteName value, SpriteDirectory directory) {
        if (value.value.empty() || value.value.contains('/')) {
            return std::string(value.value);
        }
        std::string result(directory.value);
        result += '/';
        result += value.value;
        if (!value.value.ends_with(".png")) {
            result += ".png";
        }
        return result;
    }

    namespace {

        constexpr std::uint8_t SOLID = 128;
        constexpr double FAR = 1e18;

        // One pass of the exact squared Euclidean distance transform (lower envelope of parabolas)
        // over n samples with the given stride. `sites` and `boundaries` are scratch of n and n + 1
        // entries, `out` of n.
        void distance_pass(std::span<double> field,
            std::size_t offset,
            std::size_t stride,
            int n,
            std::vector<int> &sites,
            std::vector<double> &boundaries,
            std::vector<double> &out) {
            const auto sample = [&](int index) {
                return field[offset + (static_cast<std::size_t>(index) * stride)];
            };
            int envelope_index = 0;
            sites[0] = 0;
            boundaries[0] = -FAR;
            boundaries[1] = FAR;
            for (int candidate_index = 1; candidate_index < n; ++candidate_index) {
                double intersection = 0.0;
                while (true) {
                    const int previousSite = sites[envelope_index];
                    intersection = ((sample(candidate_index) +
                                        (static_cast<double>(candidate_index) * candidate_index)) -
                                       (sample(previousSite) +
                                           (static_cast<double>(previousSite) * previousSite))) /
                                   (2.0 * (candidate_index - previousSite));
                    if (intersection > boundaries[envelope_index] || envelope_index == 0) {
                        break;
                    }
                    --envelope_index;
                }
                if (intersection > boundaries[envelope_index]) {
                    ++envelope_index;
                }
                sites[envelope_index] = candidate_index;
                boundaries[envelope_index] = intersection;
                boundaries[envelope_index + 1] = FAR;
            }
            envelope_index = 0;
            for (int query_index = 0; query_index < n; ++query_index) {
                while (boundaries[envelope_index + 1] < query_index) {
                    ++envelope_index;
                }
                const int siteIndex = sites[envelope_index];
                out[query_index] =
                    (static_cast<double>(query_index - siteIndex) * (query_index - siteIndex)) +
                    sample(siteIndex);
            }
            for (int sample_index = 0; sample_index < n; ++sample_index) {
                field[offset + (static_cast<std::size_t>(sample_index) * stride)] =
                    out[sample_index];
            }
        }

    }  // namespace

    SpriteFrame measure_sprite(std::span<const std::uint8_t> alpha, int side) {
        SpriteFrame frame;
        if (side <= 0 || side > std::numeric_limits<int>::max() - 2 ||
            static_cast<std::size_t>(side) > alpha.size() / static_cast<std::size_t>(side)) {
            return frame;
        }

        // Squared distance from every texel to the nearest empty one. A ring of empty texels stands
        // in for everything outside the frame.
        const int paddedSide = side + 2;
        const auto extent = static_cast<std::size_t>(paddedSide);
        std::vector<double> field;
        if (extent > field.max_size() / extent) {
            return frame;
        }
        field.resize(extent * extent);
        bool any = false;
        for (int alpha_row = 0; alpha_row < side; ++alpha_row) {
            for (int alpha_col = 0; alpha_col < side; ++alpha_col) {
                if (alpha[(static_cast<std::size_t>(alpha_row) * side) + alpha_col] >= SOLID) {
                    field[(static_cast<std::size_t>(alpha_row + 1) * paddedSide) + alpha_col + 1] =
                        FAR;
                    any = true;
                }
            }
        }
        if (!any) {
            return frame;
        }

        std::vector<int> sites(paddedSide);
        std::vector<double> boundaries(extent + 1);
        std::vector<double> out(paddedSide);
        for (int field_row = 0; field_row < paddedSide; ++field_row) {
            distance_pass(field,
                static_cast<std::size_t>(field_row) * paddedSide,
                1,
                paddedSide,
                sites,
                boundaries,
                out);
        }
        for (int field_col = 0; field_col < paddedSide; ++field_col) {
            distance_pass(field,
                static_cast<std::size_t>(field_col),
                static_cast<std::size_t>(paddedSide),
                paddedSide,
                sites,
                boundaries,
                out);
        }

        double deepest = 0.0;
        int core_x = 0;
        int core_y = 0;
        for (int core_row = 0; core_row < side; ++core_row) {
            for (int core_col = 0; core_col < side; ++core_col) {
                const double distanceSquared =
                    field[(static_cast<std::size_t>(core_row + 1) * paddedSide) + core_col + 1];
                if (distanceSquared > deepest) {
                    deepest = distanceSquared;
                    core_x = core_col;
                    core_y = core_row;
                }
            }
        }
        double farthest = 0.0;
        for (int row = 0; row < side; ++row) {
            for (int col = 0; col < side; ++col) {
                if (alpha[(static_cast<std::size_t>(row) * side) + col] >= SOLID) {
                    farthest = std::max(farthest, std::hypot(col - core_x, row - core_y));
                }
            }
        }

        // Texel centres; the solid disc stops half a texel short of the nearest empty centre, and
        // the silhouette runs half a texel past its farthest solid centre.
        frame.centre = {.x = (core_x + 0.5) / side, .y = (core_y + 0.5) / side};
        frame.core = std::max(0.0, std::sqrt(deepest) - 0.5) / side;
        frame.reach = (farthest + 0.5) / side;
        return frame;
    }
}  // namespace hyprimate
