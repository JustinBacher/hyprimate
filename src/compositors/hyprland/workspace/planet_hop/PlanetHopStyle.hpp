#pragma once

#include <string>
#include <string_view>
#include <utility>

#include "compositors/hyprland/workspace/WorkspaceFrame.hpp"
#include "compositors/hyprland/workspace/planet_hop/PlanetCurves.hpp"
#include "compositors/hyprland/workspace/planet_hop/PlanetPackageScene.hpp"
#include "config_settings_generated.hpp"
#include "shared/StyleSettingsCache.hpp"
#include "workspace/WorkspaceTransition.hpp"
#include "workspace/planet_hop/PlanetPackage.hpp"
#include "workspace/planet_hop/PlanetScene.hpp"

namespace hyprimate::workspace {
    struct PlanetHopStyle {
        static constexpr config::WorkspaceStyle KIND = config::WorkspaceStyle::PlanetHop;
        static constexpr std::string_view NAME = "planet_hop";
        static constexpr bool USES_WALLPAPER = true;
        static constexpr bool LAYERED = true;
        struct Prepared {
            double duration = 0.8;
            std::string curve = "linear";
            double live_boundary = 0.22;
            config::PlanetHopWindowMode window_mode{};
            config::PlanetHopOverlayMode overlay_mode{};
            float fade = 0;
            float solar_background_scale = 0;
            float depth_strength = 0;
            bool depth_enabled = false;
            planet_hop::SceneOptions scene;
        };
        struct Resources {
            planet_hop::PlanetCurves curves;
            SStyleSettingsCache<config::SWorkspacePlanetHop, Prepared> settings;
        };
        // The automatic bundle derives its configured assets from these options.
        static auto prepare_bundled_package(shader::Package package,
            const config::SWorkspaceSettings &settings,
            std::string_view parameters) {
            return planet_hop::prepare_bundled_package(std::move(package), settings, parameters);
        }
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
                result.fade = static_cast<float>(value.fade);
                result.solar_background_scale = static_cast<float>(value.solarBackgroundScale);
                result.depth_strength = static_cast<float>(value.depthStrength);
                result.depth_enabled = value.depthEnabled;
                auto &scene = result.scene;
                using Layout = planet_hop::Layout;
                using ConfigLayout = config::PlanetHopPlanetLayout;
                switch (value.planetLayout) {
                    case ConfigLayout::Focused:
                        scene.planet_layout = Layout::Focused;
                        break;
                    case ConfigLayout::Monitor:
                        scene.planet_layout = Layout::Monitor;
                        break;
                    case ConfigLayout::All:
                        scene.planet_layout = Layout::All;
                        break;
                    case ConfigLayout::SolarSystem:
                        scene.planet_layout = Layout::SolarSystem;
                        break;
                }
                scene.planet_size = value.planetSize;
                scene.solar_vertical_spread = value.solarVerticalSpread;
                scene.planet_separation = value.planetSeparation;
                scene.planet_coverage = value.planetCoverage;
                scene.elevation = value.elevation;
                scene.rotation_enabled = value.rotationEnabled;
                scene.rotation_limit = value.rotationLimit;
                return result;
            });
        }
        static double duration(const Resources &resources,
            const JourneyEndpoint & /*from*/,
            const JourneyEndpoint & /*destination*/) {
            return resources.settings.prepared.duration;
        }
        static WorkspaceTravel travel(const Resources &resources) {
            if (resources.settings.prepared.scene.planet_layout ==
                planet_hop::Layout::SolarSystem) {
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
            return resources.settings.prepared.scene.planet_layout != planet_hop::Layout::Focused;
        }
        static bool includes_workspace(const Resources &resources,
            const JourneyEndpoint &candidate,
            const JourneyEndpoint &source,
            const JourneyEndpoint &destination) {
            return planet_hop::scene_member(
                candidate, source, destination, resources.settings.prepared.scene.planet_layout);
        }
        static bool needs_individual_windows(const Resources &resources) {
            return resources.settings.prepared.window_mode == config::PlanetHopWindowMode::Floating;
        }
        static bool supports_package_scene(
            const Resources &resources, shader::WorkspaceScene scene, bool live_layers) {
            return scene == shader::WorkspaceScene::ItemCards &&
                   uses_native_hud(resources) == live_layers;
        }
        static bool prepare_package_scene(const Resources &resources,
            WorkspacePackageScene &storage,
            const WorkspaceFrame &frame,
            double progress,
            GLuint live_output,
            GLuint live_current) {
            return PlanetPackageScene::prepare(
                storage, frame, resources.settings.prepared, progress, live_output, live_current);
        }
    };
}  // namespace hyprimate::workspace
