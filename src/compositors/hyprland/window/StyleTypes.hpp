#pragma once

#include "HyprWindowAnimations.hpp"
#include "HyprWindowPort.hpp"
#include "compositors/hyprland/window/shader/ShaderStyle.hpp"
#include "compositors/hyprland/window/swarm/SwarmStyle.hpp"
#include "window/WindowAnimations.hpp"

namespace hyprimate::window {
    inline void apply_configured_window_package_defaults(const config::SConfig &config,
        std::array<PackageRouteModule::Request, PackageRouteModule::EVENT_COUNT> &requests) {
        if (config.style == config::Style::Swarm)
            apply_swarm_package_defaults(config.swarm, requests);
    }

    inline constexpr config::Style window_runtime_style(config::Style style) noexcept {
        return style == config::Style::Swarm ? PackageRouteModule::KIND : style;
    }

    inline constexpr bool is_shader_backed_style(hyprimate::config::Style style) noexcept {
        return window_runtime_style(style) == PackageRouteModule::KIND;
    }
}  // namespace hyprimate::window

// Production uses the explicit instantiation in HyprWindowAnimations.cpp.
// Member templates used in production are defined inline; generic ports include
// WindowAnimationsImplementation.hpp.
extern template class hyprimate::animation::CWindowAnimations<CHyprWindowPort, ProductionStyles>;