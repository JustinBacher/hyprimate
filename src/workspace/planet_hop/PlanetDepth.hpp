#pragma once

#include <expected>
#include <string>
#include <vector>

namespace hyprimate::workspace::planet_hop {
    struct DepthImage {
        std::vector<unsigned char> pixels;
        unsigned width = 0, height = 0;
    };

    // Reads a regular, bounded PNG from the compositor's own configuration.
    std::expected<DepthImage, std::string> read_depth_image(const std::string &path);
}  // namespace hyprimate::workspace::planet_hop
