#include <cstdint>

#include "HyprWindowAnimationBinding.hpp"

HyprWindowAnimations::HyprWindowAnimations(CHyprWindowPort &port,
    hyprimate::animation::StyleResources<ProductionStyles> &resources,
    std::uint64_t initial_seed)
    : hyprimate::animation::WindowAnimationBinding<CHyprWindowPort, ProductionStyles>(
          port, resources, initial_seed) {
}