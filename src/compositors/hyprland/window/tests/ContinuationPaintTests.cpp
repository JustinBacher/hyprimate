#include "Check.hpp"
#include "compositors/hyprland/window/ContinuationPaintBox.hpp"

int main() {
    using hyprimate::hyprland::continuation_paint_box;
    using hyprimate::shader::ContinuationLayer;

    // The layer extends past the output edge. Drawing only the clip would
    // rescale the texture; drawing at zero would paint the wrong output tile.
    const ContinuationLayer clipped{.width = 128,
        .height = 64,
        .revision = {},
        .geometry = {.destination = {1260, 696, 128, 64}, .clip = {1260, 696, 20, 24}}};
    const auto box = continuation_paint_box(clipped);
    CHECK(box.x == 1260 && box.y == 696 && box.w == 128 && box.h == 64);

    const ContinuationLayer whole{.width = 800,
        .height = 600,
        .revision = {},
        .geometry = {.destination = {0, 0, 800, 600}, .clip = {0, 0, 800, 600}}};
    const auto full = continuation_paint_box(whole);
    CHECK(full.x == 0 && full.y == 0 && full.w == 800 && full.h == 600);
    return g_failures == 0 ? 0 : 1;
}
