#include <algorithm>
#include <array>
#include <new>
#include <string>
#include <utility>

#include "shader/WorkspaceBackendParameters.hpp"
#include "workspace/planet_hop/PlanetDepth.hpp"
#include "workspace/planet_hop/PlanetPackage.hpp"

namespace hyprimate::workspace::planet_hop {
    namespace {
        std::expected<void, std::string> replace_depth(
            shader::Texture &texture, const std::string &path) {
            try {
                auto image = read_depth_image(path);
                if (!image) return std::unexpected(std::move(image.error()));
                texture.image = std::move(image->pixels);
                texture.image_width = image->width;
                texture.image_height = image->height;
                texture.image_depth = 0;
                texture.format = shader::Format::R8;
                return {};
            } catch (const std::bad_alloc &error) {
                return std::unexpected(
                    std::string("cannot allocate depthSource image data: ") + error.what());
            }
        }
    }  // namespace

    std::expected<PreparedPackage, std::string> prepare_package(shader::Package package,
        shader::Values values,
        const config::SWorkspacePlanetHop &options) {
        if (package.workspace_capture.profile != shader::WorkspaceCaptureProfile::SceneStack)
            return std::unexpected("bundled Planet Hop requires scene-stack capture");

        // The program is latched per endpoint pair, including this capture boundary.
        package.workspace_capture.live_boundary = options.liveBoundary;
        if (!options.depthSource.empty()) {
            const auto asset = std::ranges::find_if(package.textures,
                [](const shader::Texture &texture) { return texture.name == "depth_image"; });
            if (asset == package.textures.end() || asset->image.empty() || asset->image_depth ||
                (asset->format != shader::Format::RGBA8 && asset->format != shader::Format::R8) ||
                !backend::apply_named_parameter(
                    package, values, "depth_png", backend::bool_value(false)))
                return std::unexpected("bundled Planet Hop lacks a depth image input");
            if (auto replaced = replace_depth(*asset, options.depthSource); !replaced)
                return std::unexpected(std::move(replaced.error()));
            if (!backend::apply_named_parameter(
                    package, values, "depth_png", backend::bool_value(true)))
                return std::unexpected("bundled Planet Hop lacks a depth image input");
        } else if (package.version == 2) {
            // Default bundled depth: both bundled geometry shaders sample
            // only depth_image.r, and an R8 texture samples .r identically,
            // so compact the decoded RGBA pixels to their red byte in place.
            // The gate mirrors the R8 asset validation rules; any texture
            // failing it keeps its decoded RGBA storage untouched.
            const auto asset = std::ranges::find_if(package.textures,
                [](const shader::Texture &texture) { return texture.name == "depth_image"; });
            if (asset != package.textures.end()) {
                const std::size_t count =
                    static_cast<std::size_t>(asset->image_width) * asset->image_height;
                if (asset->format == shader::Format::RGBA8 && !asset->image_depth &&
                    asset->image_width >= 1 && asset->image_width <= 4096 &&
                    asset->image_height >= 1 && asset->image_height <= 4096 &&
                    asset->image.size() == count * 4 &&
                    asset->lifetime == shader::Lifetime::Persistent && !asset->ping_pong &&
                    !asset->size.width && !asset->size.height &&
                    asset->size.scale == std::array<float, 2>{1.F, 1.F} &&
                    asset->size.padding == std::array<unsigned, 2>{0, 0}) {
                    for (std::size_t i = 0; i < count; ++i) {
                        asset->image[i] = asset->image[i * 4];
                    }
                    asset->image.resize(count);
                    asset->image.shrink_to_fit();
                    asset->format = shader::Format::R8;
                }
            }
        }
        return PreparedPackage{std::move(package), std::move(values)};
    }

    std::expected<PreparedPackage, std::string> prepare_bundled_package(shader::Package package,
        const config::SWorkspaceSettings &settings,
        std::string_view parameters) {
        auto values = backend::mapped_parameter_values(
            package, backend::workspace_parameters(settings), parameters);
        if (!values) return std::unexpected(std::move(values.error()));
        return prepare_package(std::move(package), std::move(*values), settings.planetHop);
    }
}  // namespace hyprimate::workspace::planet_hop
