#pragma once

#include "shared/WindowStyleList.hpp"

class CHyprWindowPort;
struct SSwarmModule;
struct SShaderModule;

namespace hyprimate::animation {
    template <class Port, class List>
    class CWindowAnimations;
}

using ProductionStyles = hyprimate::animation::StyleList<
    SSwarmModule,
    SShaderModule>;
using HyprWindowAnimations =
    hyprimate::animation::CWindowAnimations<CHyprWindowPort, ProductionStyles>;
