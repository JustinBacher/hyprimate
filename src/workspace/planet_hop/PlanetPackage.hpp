#pragma once

#include <expected>
#include <string>

#include "shader/Package.hpp"

namespace hyprimate::config {
    struct SWorkspacePlanetHop;
}

namespace hyprimate::workspace::planet_hop {
    struct PreparedPackage {
        shader::Package package;
        shader::Values values;
    };

    // Applies the capture boundary and depth image to an already resolved package.
    std::expected<PreparedPackage, std::string> prepare_package(
        shader::Package package, shader::Values values, const config::SWorkspacePlanetHop &options);
}  // namespace hyprimate::workspace::planet_hop
