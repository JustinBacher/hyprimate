#pragma once

#include <expected>
#include <string>
#include <string_view>

#include "shader/Package.hpp"

namespace hyprimate::config {
    struct SWorkspaceSettings;
}

namespace hyprimate::workspace::planet_hop {
    struct PreparedPackage {
        shader::Package package;
        shader::Values values;
    };

    // Only the host's automatic Planet selector may supply these configured assets.
    std::expected<PreparedPackage, std::string> prepare_bundled_package(shader::Package package,
        const config::SWorkspaceSettings &settings,
        std::string_view parameters);

    // Applies the capture boundary and depth image to an already resolved package.
    std::expected<PreparedPackage, std::string> prepare_package(
        shader::Package package, shader::Values values, const config::SWorkspacePlanetHop &options);
}  // namespace hyprimate::workspace::planet_hop
