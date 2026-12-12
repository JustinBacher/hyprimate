#pragma once

#include "HyprWindowAnimations.hpp"
#include "compositors/hyprland/window/shader/ShaderStyle.hpp"
#include "compositors/hyprland/window/smoke/SmokeStyle.hpp"
#include "compositors/hyprland/window/swarm/SwarmStyle.hpp"

namespace hyprimate::window {
    inline constexpr bool is_shader_backed_style(hyprimate::config::Style style) noexcept {
        return style == SShaderModule::KIND || style == SSwarmModule::KIND;
    }
}  // namespace hyprimate::window
