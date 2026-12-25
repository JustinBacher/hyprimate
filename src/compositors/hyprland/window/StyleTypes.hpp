#pragma once

#include "HyprWindowAnimationBinding.hpp"
#include "HyprWindowPort.hpp"
#include "compositors/hyprland/window/shader/ShaderStyle.hpp"
#include "compositors/hyprland/window/swarm/SwarmStyle.hpp"

namespace hyprimate::window {
    inline constexpr bool is_shader_backed_style(hyprimate::config::Style style) noexcept {
        return style == PackageRouteModule::KIND;
    }
}  // namespace hyprimate::window
