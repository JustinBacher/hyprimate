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
#include "shader/Package.hpp"

namespace hyprimate::backend {
    enum class Case : std::uint8_t { Open, Close, Move, Resize };

    // Bundled window package for the style and case when no explicit effect path is given.
    [[nodiscard]] constexpr std::optional<std::string_view> bundled_package_selector(
        config::Style style, Case which) noexcept {
        using namespace hyprimate::config;
        switch (style) {
            case Style::Liquid:
                return "bundled:wasm-liquid";
            case Style::Paper:
                switch (which) {
                    case Case::Open:
                    case Case::Close:
                        return "bundled:wasm-paper-crumple";
                    case Case::Move:
                        return "bundled:wasm-paper-worker";
                    case Case::Resize:
                        return "bundled:wasm-paper-resize";
                }
                break;
            case Style::Cloth:
                switch (which) {
                    case Case::Open:
                    case Case::Close:
                        return "bundled:wasm-cloth-transition";
                    case Case::Move:
                        return "bundled:wasm-cloth";
                    case Case::Resize:
                        return "bundled:wasm-cloth-resize";
                }
                break;
            case Style::Bubble:
                // The Bubble package declares no Resize event.
                return which == Case::Resize ? std::nullopt : std::optional{"bundled:wasm-bubble"};
            case Style::Burn:
                return "bundled:wasm-burn";
            case Style::Construction:
                // One unified guest serves all four cases so Open -> Move/Resize
                // -> Close continue through the same instance and the retained
                // Close handoff keeps working.
                return "bundled:wasm-construction/effect-unified";
            case Style::Smoke:
                return "bundled:wasm-smoke";
            case Style::Swarm:
            case Style::Shader:
                // Swarm is package-backed already and Shader is the package route itself.
                return std::nullopt;
        }
        return std::nullopt;
    }

    // Liquid cannot authorize recentered retained pixels on stock, so its Close
    // stays at the fixed window placement for any package.
    [[nodiscard]] constexpr bool requires_fixed_close(config::Style style) noexcept {
        return style == config::Style::Liquid;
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

    [[nodiscard]] inline shader::Value real_value(double value) {
        shader::Value result;
        result.type = shader::ValueType::Float;
        result.numbers[0] = static_cast<float>(value);
        return result;
    }
    [[nodiscard]] inline shader::Value int_value(int value) {
        shader::Value result;
        result.type = shader::ValueType::Int;
        result.integer = value;
        return result;
    }
    [[nodiscard]] inline shader::Value bool_value(bool value) {
        shader::Value result;
        result.type = shader::ValueType::Bool;
        result.integer = value ? 1 : 0;
        return result;
    }

    // Parameter mapping: writes one existing-config value into the declared
    // package parameter of the same name. Undeclared names and type
    // mismatches are ignored (the package default stands); integer/float
    // values coerce between those two declared types. Returns whether the
    // parameter was applied.
    inline bool apply_named_parameter(const shader::Package &package,
        shader::Values &values,
        std::string_view name,
        shader::Value value) {
        for (std::size_t i = 0; i < package.parameters.size(); ++i) {
            if (package.parameters[i].name != name) continue;
            if (i >= values.size()) return false;
            const auto declared = package.parameters[i].initial.type;
            const auto clamp = [&](shader::Value candidate) {
                const auto &parameter = package.parameters[i];
                if (candidate.type == shader::ValueType::Float) {
                    auto &number = candidate.numbers[0];
                    if (number < parameter.minimum) number = static_cast<float>(parameter.minimum);
                    if (number > parameter.maximum) number = static_cast<float>(parameter.maximum);
                } else if (candidate.type == shader::ValueType::Int) {
                    const auto lo = std::max(
                        parameter.minimum, static_cast<double>(std::numeric_limits<int>::min()));
                    const auto hi = std::min(
                        parameter.maximum, static_cast<double>(std::numeric_limits<int>::max()));
                    if (candidate.integer < lo) candidate.integer = static_cast<int>(lo);
                    if (candidate.integer > hi) candidate.integer = static_cast<int>(hi);
                }
                return candidate;
            };
            if (declared == value.type) {
                values[i] = clamp(value);
                return true;
            }
            if (declared == shader::ValueType::Float && value.type == shader::ValueType::Int) {
                values[i] = clamp(real_value(static_cast<double>(value.integer)));
                return true;
            }
            if (declared == shader::ValueType::Int && value.type == shader::ValueType::Float) {
                const auto number = static_cast<double>(value.numbers[0]);
                if (!std::isfinite(number) || std::trunc(number) != number ||
                    number < static_cast<double>(std::numeric_limits<int>::min()) ||
                    number > static_cast<double>(std::numeric_limits<int>::max()))
                    return false;
                values[i] = clamp(int_value(static_cast<int>(number)));
                return true;
            }
            return false;
        }
        return false;
    }
}  // namespace hyprimate::backend
