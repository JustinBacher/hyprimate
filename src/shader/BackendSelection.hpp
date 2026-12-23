#pragma once

// Bundled package selectors and named parameter helpers.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

#include "config_settings_generated.hpp"
#include "shader/BackendParameterValues.hpp"
#include "shader/Package.hpp"

namespace hyprimate::backend {
    enum class Case : std::uint8_t { Open, Close, Move, Resize };

    // Bundled window package for the style and case when no explicit effect path is given.
    [[nodiscard]] constexpr std::optional<std::string_view> bundled_package_selector(
        config::Style style, Case which, int burn_version = 1) noexcept {
        using namespace hyprimate::config;
        switch (style) {
            case Style::Liquid:
                return "bundled:liquid";
            case Style::Paper:
                switch (which) {
                    case Case::Open:
                    case Case::Close:
                        return "bundled:paper-crumple";
                    case Case::Move:
                        return "bundled:paper-worker";
                    case Case::Resize:
                        return "bundled:paper-resize";
                }
                break;
            case Style::Cloth:
                switch (which) {
                    case Case::Open:
                    case Case::Close:
                        return "bundled:cloth-transition";
                    case Case::Move:
                        return "bundled:cloth-gpu";
                    case Case::Resize:
                        return "bundled:cloth-resize";
                }
                break;
            case Style::Bubble:
                // The Bubble package declares no Resize event.
                return which == Case::Resize ? std::nullopt : std::optional{"bundled:bubble"};
            case Style::Burn:
                return burn_version == 2 ? "bundled:burn-v2" : "bundled:burn";
            case Style::Construction:
                // One unified guest serves all four cases so Open -> Move/Resize
                // -> Close continue through the same instance and the retained
                // Close handoff keeps working.
                return "bundled:construction/effect-unified";
            case Style::Smoke:
                return "bundled:smoke";
            case Style::Swarm:
            case Style::Shader:
                // Swarm is package-backed already and Shader is the package route itself.
                return std::nullopt;
        }
        return std::nullopt;
    }

    // Bundled workspace manifest selected from the style and its options.
    [[nodiscard]] inline std::optional<std::string> bundled_workspace_selector(
        const config::SWorkspaceSettings &settings) {
        using namespace hyprimate::config;
        switch (settings.style) {
            case WorkspaceStyle::Rotation:
                return "bundled:rotation";
            case WorkspaceStyle::PlanetHop: {
                const auto &planet = settings.planetHop;
                const bool focused = planet.planetLayout == PlanetHopPlanetLayout::Focused;
                const bool hud = planet.overlayMode == PlanetHopOverlayMode::Hud;
                if (focused) {
                    if (planet.windowMode == PlanetHopWindowMode::Floating) return std::nullopt;
                    return hud ? "bundled:planet-hop/effect-live-layers" : "bundled:planet-hop";
                }
                return hud ? "bundled:planet-hop/effect-wide-live-layers"
                           : "bundled:planet-hop/effect-wide";
            }
            case WorkspaceStyle::Cube:
                return "bundled:cube";
            case WorkspaceStyle::Lava:
                return settings.lava.windowBehavior == LavaWindowBehavior::BurnUp
                           ? "bundled:lava/burn-up"
                           : "bundled:lava/melt";
        }
        return std::nullopt;
    }
    // real/int/bool/vec/color/enum helpers, apply_named_parameter,
    // NamedValue(s) and mapped_parameter_values(span) live in
    // shader/BackendParameterValues.hpp (no config dependency).
}  // namespace hyprimate::backend
