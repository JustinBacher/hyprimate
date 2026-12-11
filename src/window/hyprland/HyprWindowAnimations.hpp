#pragma once

#include "shared/WindowStyleList.hpp"

class CHyprWindowPort;
struct SClothModule;
struct SBubbleModule;
struct SSwarmModule;
struct SSmokeModule;
struct SShaderModule;

namespace hyprimate::animation {
    template <class Port, class List>
    class CWindowAnimations;
}

using ProductionStyles = hyprimate::animation::StyleList<
    SClothModule,
    SBubbleModule,
    SSwarmModule,
    SSmokeModule,
    SShaderModule>;
using HyprWindowAnimations =
    hyprimate::animation::CWindowAnimations<CHyprWindowPort, ProductionStyles>;
