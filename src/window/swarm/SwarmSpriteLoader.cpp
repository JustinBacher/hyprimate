#include <cerrno>
#include <cstdio>
#include <limits>
#include <memory>

#include <png.h>

#include "window/swarm/SwarmEmbeddedSprites.hpp"
#include "window/swarm/SwarmSprite.hpp"
#include "window/swarm/SwarmSpriteLoader.hpp"

namespace hyprimate {
    std::optional<SwarmSpriteImage> load_swarm_sprite_png(
        std::string_view name, std::string_view directory, bool allow_embedded) {
        const auto path = sprite_path(SpriteName{name}, SpriteDirectory{directory});
        const auto close_file = [](FILE *file) { std::fclose(file); };
        const std::unique_ptr<FILE, decltype(close_file)> file{
            std::fopen(path.c_str(), "rb"), close_file};
        if (!file && errno != ENOENT) return std::nullopt;

        png_image png{};
        png.version = PNG_IMAGE_VERSION;
        struct Cleanup {
            png_image &image;
            ~Cleanup() {
                png_image_free(&image);
            }
        } cleanup{png};
        if (file) {
            if (!png_image_begin_read_from_stdio(&png, file.get())) return std::nullopt;
        } else {
            const auto embedded = embedded_swarm_sprite(name, allow_embedded);
            if (embedded.empty() ||
                !png_image_begin_read_from_memory(&png, embedded.data(), embedded.size()))
                return std::nullopt;
        }

        // The simplified API needs a representable signed row stride and 32-bit buffer size.
        if (png.width > std::numeric_limits<png_int_32>::max() / 4 ||
            png.height > std::numeric_limits<png_uint_32>::max() / (4 * png.width))
            return std::nullopt;
        png.format = PNG_FORMAT_RGBA;
        SwarmSpriteImage image{.width = png.width, .height = png.height, .pixels = {}};
        image.pixels.resize(PNG_IMAGE_SIZE(png));
        if (!png_image_finish_read(&png, nullptr, image.pixels.data(), 0, nullptr))
            return std::nullopt;
        return image;
    }
}  // namespace hyprimate
