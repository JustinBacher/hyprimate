#include <algorithm>
#include <new>
#include <utility>

#include "shader/WorkspaceBackendParameters.hpp"
#include "workspace/planet_hop/PlanetDepth.hpp"
#include "workspace/planet_hop/PlanetPackage.hpp"

namespace hyprimate::workspace::planet_hop {
    namespace {
        bool replace_depth(shader::Texture &texture, const std::string &path) {
            try {
                auto image = read_depth_image(path);
                if (!image) return false;
                std::vector<std::uint8_t> rgba(image->pixels.size() * 4, 255);
                for (std::size_t i = 0; i < image->pixels.size(); ++i) {
                    rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = image->pixels[i];
                }
                texture.image = std::move(rgba);
                texture.image_width = image->width;
                texture.image_height = image->height;
                return true;
            } catch (const std::bad_alloc &) {
                return false;
            }
        }
    }  // namespace

    std::expected<PreparedPackage, std::string> prepare_bundled_package(shader::Package package,
        const config::SWorkspaceSettings &settings,
        std::string_view parameters) {
        if (package.workspace_capture.profile != shader::WorkspaceCaptureProfile::SceneStack)
            return std::unexpected("bundled Planet Hop requires scene-stack capture");
        auto values = backend::mapped_parameter_values(
            package, backend::workspace_parameters(settings), parameters);
        if (!values) return std::unexpected(std::move(values.error()));

        // The program is latched per endpoint pair, including this capture boundary.
        package.workspace_capture.live_boundary = settings.planetHop.liveBoundary;
        if (!settings.planetHop.depthSource.empty()) {
            const auto asset = std::ranges::find_if(package.textures,
                [](const shader::Texture &texture) { return texture.name == "depth_image"; });
            if (asset == package.textures.end() || asset->image.empty() || asset->image_depth ||
                asset->format != shader::Format::RGBA8 ||
                !backend::apply_named_parameter(
                    package, *values, "depth_png", backend::bool_value(false)))
                return std::unexpected("bundled Planet Hop lacks a depth image input");
            if (replace_depth(*asset, settings.planetHop.depthSource))
                backend::apply_named_parameter(
                    package, *values, "depth_png", backend::bool_value(true));
        }
        return PreparedPackage{std::move(package), std::move(*values)};
    }
}  // namespace hyprimate::workspace::planet_hop
