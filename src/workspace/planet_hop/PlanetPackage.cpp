#include <string>
#include <utility>

#include "config_settings_generated.hpp"
#include "workspace/planet_hop/PlanetPackage.hpp"

namespace hyprimate::workspace::planet_hop {

    std::expected<PreparedPackage, std::string> prepare_package(shader::Package package,
        shader::Values values,
        const config::SWorkspacePlanetHop &options) {
        if (package.workspace_capture.profile != shader::WorkspaceCaptureProfile::SceneStack)
            return std::unexpected("bundled Planet Hop requires scene-stack capture");

        // The program is latched per endpoint pair, including this capture boundary.
        package.workspace_capture.live_boundary = options.liveBoundary;
        return PreparedPackage{std::move(package), std::move(values)};
    }
}  // namespace hyprimate::workspace::planet_hop
