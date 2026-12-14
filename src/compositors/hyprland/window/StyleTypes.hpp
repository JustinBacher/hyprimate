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

// Production type composition is complete above (CHyprWindowPort and the
// package module). Non-template members of this specialization are
// instantiated only in HyprWindowAnimations.cpp; the extern template keeps
// other production translation units from implicitly instantiating them.
// Public member templates (update_settings, display_tail,
// for_each_dying_view) and in-class inline members are not covered by class
// explicit instantiation and remain instantiated where used.
extern template class hyprimate::animation::CWindowAnimations<CHyprWindowPort, ProductionStyles>;