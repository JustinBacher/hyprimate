#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Check.hpp"
#include "window/swarm/SwarmAtlas.hpp"
#include "window/swarm/SwarmEmbeddedSprites.hpp"
#include "window/swarm/SwarmGeometry.hpp"
#include "window/swarm/SwarmSprite.hpp"
#include "window/swarm/SwarmSpriteLoader.hpp"

namespace {
    bool same_image(const std::optional<hyprimate::SwarmSpriteImage> &left,
        const std::optional<hyprimate::SwarmSpriteImage> &right) {
        return left && right && left->width == right->width && left->height == right->height &&
               left->pixels == right->pixels;
    }

    void test_atlas_alpha_and_clipping(const std::filesystem::path &directory) {
        // One RGBA texel per frame in a 4-by-2 sheet. Frame 3 is transparent white:
        // hidden RGB must not leak into the atlas, including when its neighbours are opaque.
        constexpr std::array<std::uint8_t, 90> png{
            0x89,
            0x50,
            0x4e,
            0x47,
            0x0d,
            0x0a,
            0x1a,
            0x0a,
            0x00,
            0x00,
            0x00,
            0x0d,
            0x49,
            0x48,
            0x44,
            0x52,
            0x00,
            0x00,
            0x00,
            0x04,
            0x00,
            0x00,
            0x00,
            0x02,
            0x08,
            0x06,
            0x00,
            0x00,
            0x00,
            0x7f,
            0xa8,
            0x7d,
            0x63,
            0x00,
            0x00,
            0x00,
            0x21,
            0x49,
            0x44,
            0x41,
            0x54,
            0x78,
            0x9c,
            0x15,
            0xc8,
            0x31,
            0x11,
            0x00,
            0x30,
            0x08,
            0x00,
            0xb1,
            0x48,
            0x43,
            0x4a,
            0xa5,
            0xe0,
            0xfc,
            0x7b,
            0x64,
            0x8c,
            0xc6,
            0x4a,
            0x74,
            0xf0,
            0x9a,
            0xc9,
            0x66,
            0xba,
            0xfb,
            0x14,
            0x25,
            0x11,
            0x52,
            0x98,
            0x09,
            0x73,
            0x66,
            0x00,
            0x00,
            0x00,
            0x00,
            0x49,
            0x45,
            0x4e,
            0x44,
            0xae,
            0x42,
            0x60,
            0x82,
        };
        {
            std::ofstream output(directory / "alpha-clip.png", std::ios::binary);
            output.write(reinterpret_cast<const char *>(png.data()), png.size());
            output.close();
            CHECK(output.good());
            if (!output) return;
        }

        using Pixel = std::array<std::uint8_t, 4>;
        constexpr std::array<Pixel, 8> expected{{
            {128, 32, 0, 128},
            {0, 255, 0, 255},
            {0, 0, 255, 255},
            {},
            {0, 24, 64, 64},
            {32, 128, 0, 128},
            {255, 0, 64, 255},
            {0, 255, 255, 255},
        }};
        constexpr Pixel clear{};
        using namespace hyprimate::swarm_geometry;
        constexpr auto stride = (expected.size() + SHAPE_CELLS) * CELL_PX * clear.size();
        hyprimate::SwarmSpriteSheet sheet;
        std::vector<std::uint8_t> atlas;
        const bool baked =
            hyprimate::bake_swarm_atlas("alpha-clip", directory.string(), false, sheet, atlas);
        CHECK(baked);
        CHECK(atlas.size() == stride * CELL_PX);
        if (!baked || atlas.size() != stride * CELL_PX) return;
        for (std::size_t frame = 0; frame < expected.size(); ++frame) {
            bool matches = true;
            for (int y = 0; y < CELL_PX; ++y) {
                for (int x = 0; x < CELL_PX; ++x) {
                    const bool inside = x >= GUTTER_PX && x < GUTTER_PX + FRAME_PX &&
                                        y >= GUTTER_PX && y < GUTTER_PX + FRAME_PX;
                    const auto offset = y * stride + (frame * CELL_PX + x) * clear.size();
                    if (!std::ranges::equal(inside ? expected[frame] : clear,
                            std::span(atlas).subspan(offset, clear.size())))
                        matches = false;
                }
            }
            CHECK(matches);
        }
    }

    void test_file_fallback() {
        namespace fs = std::filesystem;
        const auto name = (fs::temp_directory_path() / "hyprimate-swarm-XXXXXX").string();
        std::vector<char> buffer(name.begin(), name.end());
        buffer.push_back('\0');
        const char *created = ::mkdtemp(buffer.data());
        CHECK(created != nullptr);
        if (!created) return;
        struct Cleanup {
            fs::path path;
            ~Cleanup() {
                std::error_code error;
                fs::remove_all(path, error);
            }
        };
        const Cleanup cleanup{created};
        const fs::path directory{created};
        const auto bird_path = fs::path(SWARM_TEST_SPRITE_DIR) / "bird.png";
        const auto cat = hyprimate::load_swarm_sprite_png("cat", SWARM_TEST_SPRITE_DIR, false);
        const auto bird = hyprimate::load_swarm_sprite_png("bird", SWARM_TEST_SPRITE_DIR, false);
        const auto directory_name = directory.string();
        const auto load = [&](std::string_view sprite, bool allow_embedded) {
            return hyprimate::load_swarm_sprite_png(sprite, directory_name, allow_embedded);
        };

        CHECK(same_image(load("cat", true), cat));
        CHECK(same_image(load("cat.png", true), cat));
        CHECK(!load("cat", false));
        CHECK(!load("custom", true));
        CHECK(!load((directory / "cat.png").string(), true));

        fs::copy_file(bird_path, directory / "cat.png");
        fs::copy_file(bird_path, directory / "custom.png");
        CHECK(same_image(load("cat", true), bird));
        CHECK(same_image(load("cat", false), bird));
        CHECK(same_image(load("custom", false), bird));
        CHECK(same_image(
            hyprimate::load_swarm_sprite_png((directory / "cat.png").string(), "/unused", true),
            bird));

        // The runtime package must use the selected sheet, not the embedded
        // default, for both atlas pixels and the guest's measured geometry.
        hyprimate::SwarmSpriteSheet selected_sheet, bird_sheet;
        std::vector<std::uint8_t> selected_atlas, bird_atlas;
        CHECK(hyprimate::bake_swarm_atlas(
            "cat", directory_name, true, selected_sheet, selected_atlas));
        CHECK(hyprimate::bake_swarm_atlas(
            bird_path.string(), directory_name, false, bird_sheet, bird_atlas));
        CHECK(selected_atlas == bird_atlas);
        CHECK(selected_sheet.frames.size() == 8 && bird_sheet.frames.size() == 8);
        CHECK(selected_sheet.core_share == bird_sheet.core_share);
        if (selected_sheet.frames.size() == 8 && bird_sheet.frames.size() == 8) {
            for (std::size_t i = 0; i < 8; ++i) {
                CHECK(selected_sheet.frames[i].centre.x == bird_sheet.frames[i].centre.x);
                CHECK(selected_sheet.frames[i].centre.y == bird_sheet.frames[i].centre.y);
                CHECK(selected_sheet.frames[i].core == bird_sheet.frames[i].core);
                CHECK(selected_sheet.frames[i].reach == bird_sheet.frames[i].reach);
            }
        }

        std::ofstream{directory / "cat.png", std::ios::binary | std::ios::trunc} << "not a PNG";
        CHECK(!load("cat", true));
        CHECK(!hyprimate::bake_swarm_atlas(
            "cat", directory_name, true, selected_sheet, selected_atlas));
        test_atlas_alpha_and_clipping(directory);
    }
}  // namespace

int main() {
    for (const std::string_view name : {"bird", "cat", "spider"}) {
        const auto bytes = hyprimate::embedded_swarm_sprite(name, true);
        const auto with_extension =
            hyprimate::embedded_swarm_sprite(std::string(name) + ".png", true);
        CHECK(!bytes.empty());
        CHECK(bytes.data() == with_extension.data());
        CHECK(bytes.size() == with_extension.size());
        CHECK(hyprimate::embedded_swarm_sprite(name, false).empty());

        const auto path = hyprimate::sprite_path(
            hyprimate::SpriteName{name}, hyprimate::SpriteDirectory{SWARM_TEST_SPRITE_DIR});
        std::ifstream input(path, std::ios::binary);
        CHECK(input.is_open());
        const std::vector<unsigned char> file_bytes{
            std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
        CHECK(std::ranges::equal(bytes, file_bytes));
    }
    CHECK(hyprimate::embedded_swarm_sprite("custom", true).empty());
    CHECK(hyprimate::embedded_swarm_sprite("./cat.png", true).empty());
    CHECK(hyprimate::embedded_swarm_sprite("/tmp/cat.png", true).empty());
    CHECK(hyprimate::sprite_path(
              hyprimate::SpriteName{"custom"}, hyprimate::SpriteDirectory{SWARM_TEST_SPRITE_DIR}) ==
          std::string(SWARM_TEST_SPRITE_DIR) + "/custom.png");
    CHECK(hyprimate::sprite_path(hyprimate::SpriteName{"/tmp/cat.png"},
              hyprimate::SpriteDirectory{"/override"}) == "/tmp/cat.png");
    CHECK(hyprimate::sprite_path(hyprimate::SpriteName{"cat"},
              hyprimate::SpriteDirectory{"/override"}) == "/override/cat.png");
    test_file_fallback();
    return g_failures == 0 ? 0 : 1;
}
