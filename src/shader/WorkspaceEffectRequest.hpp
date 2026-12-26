#pragma once

// Resolves a workspace effect's package host options against the configured
// defaults; native capture and timing are left to the backend.

#include <memory>
#include <string>
#include <utility>
#include <variant>

#include "config_parse_generated.hpp"
#include "shader/EffectSetup.hpp"

namespace hyprimate::workspace {
    struct WorkspaceEffectRequest {
        config::SWorkspaceSettings settings;
        std::string path;
        std::shared_ptr<const shader::Package> package;
        shader::Values values;
    };

    [[nodiscard]] inline WorkspaceEffectRequest prepare_workspace_request(
        config::SWorkspaceSettings settings, const shader::PreparedEffect &effect) {
        settings.enabled = effect.enabled && effect.package;
        settings.effect = effect.workspace_host.empty() ? effect.path : "";
        settings.effectParameters = "{}";
        settings.effectDuration = effect.duration_ms;
        if (effect.workspace_host.empty()) {
            // Effects without a host style run through Rotation's plain capture.
            if (settings.style == config::WorkspaceStyle::None)
                settings.style = config::WorkspaceStyle::Rotation;
        } else {
            settings.style = config::detail::parse_workspace_style(effect.workspace_host);
            auto &planet = settings.planetHop;
            settings.rotation.duration = settings.cube.duration = planet.duration =
                effect.duration_ms;
            for (const auto &[name, value] : effect.host) {
                const auto number = [&](double &target) { target = std::get<double>(value); };
                const auto toggle = [&](bool &target) { target = std::get<bool>(value); };
                const auto text = [&]() -> const std::string & {
                    return std::get<std::string>(value);
                };
                if (name == "curve")
                    settings.rotation.curve = settings.cube.curve = planet.curve = text();
                else if (name == "keep_overlays_static")
                    toggle(settings.rotation.keepOverlaysStatic);
                else if (name == "live_boundary")
                    number(planet.liveBoundary);
                else if (name == "depth_image")
                    planet.depthSource = text();
                else if (name == "depth_enabled")
                    toggle(planet.depthEnabled);
                else if (name == "depth_strength")
                    number(planet.depthStrength);
                else if (name == "window_mode")
                    planet.windowMode = config::detail::parse_planet_hop_window_mode(text());
                else if (name == "overlay_mode")
                    planet.overlayMode = config::detail::parse_planet_hop_overlay_mode(text());
                else if (name == "fade")
                    number(planet.fade);
                else if (name == "planet_layout")
                    planet.planetLayout = config::detail::parse_planet_hop_planet_layout(text());
                else if (name == "planet_size")
                    number(planet.planetSize);
                else if (name == "planet_separation")
                    number(planet.planetSeparation);
                else if (name == "planet_coverage")
                    number(planet.planetCoverage);
                else if (name == "solar_vertical_spread")
                    number(planet.solarVerticalSpread);
                else if (name == "solar_background_scale")
                    number(planet.solarBackgroundScale);
                else if (name == "elevation")
                    number(planet.elevation);
                else if (name == "rotation_enabled")
                    toggle(planet.rotationEnabled);
                else if (name == "rotation_limit")
                    number(planet.rotationLimit);
            }
        }
        return {std::move(settings), effect.path, effect.package, effect.values};
    }
}  // namespace hyprimate::workspace
