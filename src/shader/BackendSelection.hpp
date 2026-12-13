#pragma once

// Configuration migration contract: per-effect, per-case backend selection
// between a native renderer and an effect package.

// The selected style and case have a configured default. Explicit effect
// paths remain independent of backend flags. Missing, unloadable, or
// faulted packages yield to native presentation without changing the
// backend preference of other cases or effects, except where
// allows_native_fallback() says a style has no native substitution.

#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "config_settings_generated.hpp"
#include "shader/Package.hpp"

namespace hyprimate::backend {
    enum class Backend : std::uint8_t { Native, Package };
    enum class Case : std::uint8_t { Open, Close, Move, Resize };

    [[nodiscard]] constexpr Backend parse_backend(std::string_view text) noexcept {
        // Unknown values read as Native: a mistyped flag must never silently
        // select a package, and the generated config validator rejects
        // anything else before this point in production.
        return text == "package" ? Backend::Package : Backend::Native;
    }

    [[nodiscard]] constexpr std::string_view backend_name(Backend backend) noexcept {
        return backend == Backend::Package ? "package" : "native";
    }

    [[nodiscard]] constexpr std::string_view case_name(Case which) noexcept {
        switch (which) {
            case Case::Open: return "open";
            case Case::Close: return "close";
            case Case::Move: return "move";
            case Case::Resize: return "resize";
        }
        return "open";
    }

    // A per-case flag overrides the shared per-effect flag; an unset per-case
    // flag inherits it. (The generated config reader already applies this
    // precedence; this helper is the contract's resolver for raw values.)
    [[nodiscard]] constexpr Backend resolve_backend(Backend shared,
        std::optional<Backend> per_case) noexcept {
        return per_case.value_or(shared);
    }

    struct Decision {
        Backend effective = Backend::Native;
        bool fell_back = false;
    };

    // A package is used only when it was requested, is available (present,
    // loadable, and declaring this case), and has not faulted this session.
    [[nodiscard]] constexpr Decision decide(Backend requested, bool package_available,
        bool package_faulted) noexcept {
        if (requested == Backend::Package && package_available && !package_faulted)
            return {Backend::Package, false};
        return {Backend::Native, requested == Backend::Package};
    }

    // Bundled package selected when `backend = "package"` and no explicit
    // effect path is given. A missing selector leaves ordinary presentation
    // for package-only styles or native presentation for compatibility paths.
    [[nodiscard]] constexpr std::optional<std::string_view> bundled_package_selector(
        config::Style style, Case which) noexcept {
        using namespace hyprimate::config;
        switch (style) {
            case Style::Liquid:
                return "bundled:wasm-liquid";
            case Style::Paper:
                switch (which) {
                    case Case::Open:
                    case Case::Close: return "bundled:wasm-paper-crumple";
                    case Case::Move: return "bundled:wasm-paper-worker";
                    case Case::Resize: return "bundled:wasm-paper-resize";
                }
                break;
            case Style::Cloth:
                switch (which) {
                    case Case::Open:
                    case Case::Close: return "bundled:wasm-cloth-transition";
                    case Case::Move: return "bundled:wasm-cloth";
                    case Case::Resize: return "bundled:wasm-cloth-resize";
                }
                break;
            case Style::Bubble:
                // The Bubble package declares no Resize event.
                return which == Case::Resize ? std::nullopt
                                              : std::optional{"bundled:wasm-bubble"};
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

    // Whether an automatic package request for a style may substitute the
    // built-in native renderer when the package is missing, denied, or
    // faulted. Package-only styles leave ordinary compositor presentation
    // when their bundled package cannot run.
    // Explicitly requesting `native` still selects the built-in renderer
    // directly for styles that retain one.
    [[nodiscard]] constexpr bool allows_native_fallback(config::Style style) noexcept {
        return style != config::Style::Liquid && style != config::Style::Construction &&
            style != config::Style::Paper && style != config::Style::Burn &&
            style != config::Style::Cloth && style != config::Style::Bubble &&
            style != config::Style::Smoke;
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
            case WorkspaceStyle::Rotation: return "bundled:rotation";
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
            case WorkspaceStyle::Cube: return "bundled:cube";
            case WorkspaceStyle::Lava:
                return settings.lava.windowBehavior == LavaWindowBehavior::BurnUp
                    ? "bundled:lava/burn-up"
                    : "bundled:lava/melt";
        }
        return std::nullopt;
    }

    // One warning per distinct fallback until the request changes (new path,
    // parameters, or a config reload). A recorded fault disables the package
    // backend for that key for the rest of the session segment; other keys
    // (other effects or cases) keep their decision.
    class FallbackLatch {
      public:
        [[nodiscard]] static std::string key(std::string_view effect, Case which,
            std::string_view request) {
            std::string result{effect};
            result += ':';
            result += case_name(which);
            result += ':';
            result += request;
            return result;
        }
        // Returns true only for the first failure recorded under `name`:
        // warn then, and treat the package backend as faulted from then on.
        bool record_failure(const std::string &name) {
            if (!m_faulted.insert(name).second) return false;
            m_warned.insert(name);
            return true;
        }
        [[nodiscard]] bool faulted(const std::string &name) const {
            return m_faulted.contains(name);
        }
        [[nodiscard]] bool warned(const std::string &name) const {
            return m_warned.contains(name);
        }
        void reset(const std::string &name) {
            m_faulted.erase(name);
            m_warned.erase(name);
        }
        void reset_all() {
            m_faulted.clear();
            m_warned.clear();
        }

      private:
        std::set<std::string> m_faulted;
        std::set<std::string> m_warned;
    };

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
    inline bool apply_named_parameter(const shader::Package &package, shader::Values &values,
        std::string_view name, shader::Value value) {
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
                    const auto lo = std::max(parameter.minimum,
                        static_cast<double>(std::numeric_limits<int>::min()));
                    const auto hi = std::min(parameter.maximum,
                        static_cast<double>(std::numeric_limits<int>::max()));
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
