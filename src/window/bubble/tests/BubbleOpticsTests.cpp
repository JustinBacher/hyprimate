#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

#include "Check.hpp"
#include "window/bubble/BubbleOptics.hpp"

int main() {
    const auto table = hyprimate::bubble_thin_film_table(301, 33, 1500);
    CHECK(table.rgb.size() == static_cast<std::size_t>(301) * 33 * 3);
    const auto sample = [&](int thickness, int cosine, int channel) {
        return table.rgb[(3 * ((cosine * 301) + (thickness / 5))) + channel];
    };
    for (const float value : table.rgb) {
        CHECK(std::isfinite(value) && value >= 0 && value <= 1.05);
    }
    for (int cosine_sample = 0; cosine_sample < 33; ++cosine_sample) {
        for (int k = 0; k < 3; ++k) {
            CHECK(sample(0, cosine_sample, k) == 0);
        }
    }
    for (int k = 0; k < 3; ++k) {
        CHECK(sample(200, 0, k) > 0.98);
    }
    float maximum = 0;
    for (int thickness_index = 50; thickness_index <= 200; thickness_index += 5) {
        maximum = std::max(maximum,
            (0.2126F * sample(thickness_index, 32, 0)) +
                (0.7152F * sample(thickness_index, 32, 1)) +
                (0.0722F * sample(thickness_index, 32, 2)));
    }
    CHECK(maximum > 0.06 && maximum < 0.09);
    const auto spread = [&](int thickness) {
        const auto [minimum, maximumValue] = std::minmax(
            {sample(thickness, 32, 0), sample(thickness, 32, 1), sample(thickness, 32, 2)});
        return maximumValue - minimum;
    };
    CHECK(std::max(spread(450), spread(500)) > spread(200));
    CHECK(hyprimate::bubble_thin_film_table(1, 2, 100).rgb.empty());
    // No table can contain this many RGB samples, even on a 64-bit host.
    constexpr int maxValue = std::numeric_limits<int>::max();
    CHECK(hyprimate::bubble_thin_film_table(maxValue, maxValue, 100).rgb.empty());
    if constexpr (sizeof(std::size_t) == 4) {
        // The unguarded texel product wraps to zero before the RGB allocation.
        CHECK(hyprimate::bubble_thin_film_table(65536, 65536, 100).rgb.empty());
    }
    return g_failures == 0 ? 0 : 1;
}
