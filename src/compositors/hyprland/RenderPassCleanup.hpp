#pragma once

#include <string>

#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/Renderer.hpp>

namespace hyprimate::hyprland {
    // A pass element's destructor and vtable belong to the plugin, even
    // though the render queues are owned by Hyprland.
    inline void remove_queued_pass(const std::string &type) {
        if (!g_pHyprRenderer) return;
        auto &context = g_pHyprRenderer->context();
        auto &current = Render::IHyprRenderer::currentPass(context);
        current.removeAllOfType(type);
        if (&current != &context.m_pass) context.m_pass.removeAllOfType(type);
    }
}  // namespace hyprimate::hyprland
