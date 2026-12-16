#pragma once

#include <cstdint>

#include "HyprWindowAnimations.hpp"
#include "HyprWindowPort.hpp"
#include "compositors/hyprland/window/shader/ShaderStyle.hpp"
#include "window/WindowAnimationBinding.hpp"

class HyprWindowAnimations
    : public hyprimate::animation::WindowAnimationBinding<CHyprWindowPort, ProductionStyles> {
  public:
    using Base = hyprimate::animation::WindowAnimationBinding<CHyprWindowPort, ProductionStyles>;
    using Canvas = Base::Canvas;
    using Resources = Base::Resources;

    HyprWindowAnimations(CHyprWindowPort &port,
        hyprimate::animation::StyleResources<ProductionStyles> &resources,
        std::uint64_t initial_seed = 0);
    ~HyprWindowAnimations() = default;

    HyprWindowAnimations(const HyprWindowAnimations &) = delete;
    HyprWindowAnimations &operator=(const HyprWindowAnimations &) = delete;
    HyprWindowAnimations(HyprWindowAnimations &&) = delete;
    HyprWindowAnimations &operator=(HyprWindowAnimations &&) = delete;
};
