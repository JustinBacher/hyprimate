#pragma once

#include <string>
#include <string_view>
#include <utility>

#include "config_settings_generated.hpp"
#include "shared/StyleSettingsCache.hpp"
#include "workspace/WorkspaceInventoryPackage.hpp"
#include "workspace/WorkspaceJourney.hpp"
#include "workspace/WorkspaceTransition.hpp"
#include "workspace/planet_hop/PlanetHopPolicy.hpp"
#include "workspace/planet_hop/PlanetPackage.hpp"

namespace hyprimate::workspace {
    template <class NamedCurves>
    struct PlanetHopStyle {
        static constexpr config::WorkspaceStyle KIND = config::WorkspaceStyle::PlanetHop;
        static constexpr std::string_view NAME = "planet_hop";
        static constexpr const char *CURVE_NAMESPACE = "planet_hop";
        static constexpr bool USES_WALLPAPER = true;
        static constexpr bool LAYERED = true;
        struct Prepared {
            double duration = 0.8;
            std::string curve = "linear";
            double live_boundary = 0.22;
            config::PlanetHopWindowMode window_mode{};
            config::PlanetHopOverlayMode overlay_mode{};
            planet_hop::Layout layout = planet_hop::Layout::Focused;
        };
        struct Resources {
            NamedCurves curves;
            SStyleSettingsCache<config::SWorkspacePlanetHop, Prepared> settings;
        };
        static auto prepare_package(shader::Package package,
            shader::Values values,
            const config::SWorkspaceSettings &settings) {
            return planet_hop::prepare_package(
                std::move(package), std::move(values), settings.planetHop);
        }
        static const auto &options(const config::SWorkspaceSettings &settings) {
            return settings.planetHop;
        }
        static void prepare(Resources &resources, const config::SWorkspaceSettings &settings) {
            resources.settings.update(options(settings), [](const auto &value) {
                Prepared result;
                result.duration = value.duration / 1000.0;
                result.curve = value.curve;
                result.live_boundary = value.liveBoundary;
                result.window_mode = value.windowMode;
                result.overlay_mode = value.overlayMode;
                using Layout = planet_hop::Layout;
                using ConfigLayout = config::PlanetHopPlanetLayout;
                switch (value.planet.layout) {
                    case ConfigLayout::Focused:
                        result.layout = Layout::Focused;
                        break;
                    case ConfigLayout::Monitor:
                        result.layout = Layout::Monitor;
                        break;
                    case ConfigLayout::All:
                        result.layout = Layout::All;
                        break;
                    case ConfigLayout::SolarSystem:
                        result.layout = Layout::SolarSystem;
                        break;
                }
                return result;
            });
        }
        static double duration(const Resources &resources,
            const JourneyEndpoint & /*from*/,
            const JourneyEndpoint & /*destination*/) {
            return resources.settings.prepared.duration;
        }
        static WorkspaceTravel travel(const Resources &resources) {
            if (resources.settings.prepared.layout == planet_hop::Layout::SolarSystem) {
                return +[](double position, bool destination) {
                    return planet_hop::remaining_travel(position, destination, true);
                };
            }
            return +[](double position, bool destination) {
                return planet_hop::remaining_travel(position, destination, false);
            };
        }
        // A missed refresh can still sample the same wall-clock Planet journey.
        static double max_frame_gap(const Resources &resources) {
            return resources.settings.prepared.duration;
        }
        static double live_boundary(const Resources &resources) {
            return resources.settings.prepared.live_boundary;
        }
        static bool uses_native_hud(const Resources &resources) {
            return resources.settings.prepared.overlay_mode == config::PlanetHopOverlayMode::Hud;
        }
        static bool uses_workspace_previews(const Resources &resources) {
            return resources.settings.prepared.layout != planet_hop::Layout::Focused;
        }
        static bool includes_workspace(const Resources &resources,
            const JourneyEndpoint &candidate,
            const JourneyEndpoint &source,
            const JourneyEndpoint &destination) {
            return planet_hop::scene_member(
                candidate, source, destination, resources.settings.prepared.layout);
        }
        static bool needs_individual_windows(const Resources &resources) {
            return resources.settings.prepared.window_mode == config::PlanetHopWindowMode::Floating;
        }
        static bool supports_package_scene(
            const Resources &resources, shader::WorkspaceScene scene, bool live_layers) {
            return scene == shader::WorkspaceScene::ItemCards &&
                   uses_native_hud(resources) == live_layers;
        }
        template <class Frame, class TextureResolver>
        static bool prepare_package_scene(const Resources &resources,
            WorkspacePackageScene &storage,
            const Frame &frame,
            const TextureResolver &texture) {
            const auto &from = frame.source.endpoint;
            const auto &to = frame.destination.endpoint;
            const auto included = [&](const JourneyEndpoint &endpoint) {
                return endpoint.identity != from.identity && endpoint.identity != to.identity &&
                       includes_workspace(resources, endpoint, from, to);
            };
            return prepare_workspace_scene(
                storage, frame, included, needs_individual_windows(resources), texture);
        }
    };
}  // namespace hyprimate::workspace
