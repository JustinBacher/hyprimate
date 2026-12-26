// Standalone staging tool: bake the same atlas and metadata as the live compositor.
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <png.h>

#include "window/swarm/SwarmAtlas.hpp"
#include "window/swarm/SwarmGeometry.hpp"

int main(int argc, char **argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s input.png atlas.png frame-metadata.json\n", argv[0]);
        return 2;
    }
    std::string source_path = argv[1];
    if (!source_path.contains('/')) source_path.insert(0, "./");
    hyprimate::SwarmSpriteSheet sheet;
    std::vector<std::uint8_t> pixels;
    if (!hyprimate::bake_swarm_atlas(source_path, {}, sheet, pixels)) {
        std::fprintf(stderr, "cannot read %s as PNG\n", argv[1]);
        return 1;
    }
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width =
        (static_cast<unsigned>(sheet.frames.size()) + hyprimate::swarm_geometry::SHAPE_CELLS) *
        hyprimate::swarm_geometry::CELL_PX;
    image.height = hyprimate::swarm_geometry::CELL_PX;
    image.format = PNG_FORMAT_RGBA;
    if (!png_image_write_to_file(&image, argv[2], 0, pixels.data(), 0, nullptr)) {
        std::fprintf(stderr, "cannot write %s: %s\n", argv[2], image.message);
        return 1;
    }

    FILE *metadata = std::fopen(argv[3], "w");
    if (!metadata) {
        std::fprintf(stderr, "cannot write %s\n", argv[3]);
        return 1;
    }
    bool ok = std::fprintf(metadata, "{\"core_share\":%.17g,\"frames\":[", sheet.core_share) >= 0;
    for (std::size_t i = 0; i < sheet.frames.size(); ++i) {
        const auto &f = sheet.frames[i];
        ok = (std::fprintf(metadata,
                  "%s{\"centre\":[%.17g,%.17g],\"core\":%.17g,\"reach\":%.17g}",
                  i ? "," : "",
                  f.centre.x,
                  f.centre.y,
                  f.core,
                  f.reach) >= 0) &&
             ok;
    }
    ok = (std::fprintf(metadata, "]}\n") >= 0) && ok;
    ok = (std::fclose(metadata) == 0) && ok;
    if (!ok) std::fprintf(stderr, "cannot write %s\n", argv[3]);
    return ok ? 0 : 1;
}
