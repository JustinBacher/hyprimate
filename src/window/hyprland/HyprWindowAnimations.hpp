#pragma once

#include "shared/WindowStyleList.hpp"

class CHyprWindowPort;
struct SLiquidModule;
struct SClothModule;
struct SBubbleModule;
struct SSwarmModule;
struct SSmokeModule;
struct SBurnModule;
struct SShaderModule;

namespace hyprimate::animation {
    template <class Port, class List>
    class CWindowAnimations;
}

using ProductionStyles = hyprimate::animation::StyleList<SLiquidModule,
    SClothModule,
    SBubbleModule,
    SSwarmModule,
    SSmokeModule,
    SBurnModule,
    SShaderModule>;
using HyprWindowAnimations =
    hyprimate::animation::CWindowAnimations<CHyprWindowPort, ProductionStyles>;
