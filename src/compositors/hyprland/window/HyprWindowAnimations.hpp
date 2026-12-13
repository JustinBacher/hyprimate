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
// The module that executes every resolved package request, bundled or explicit.
// The runtime reaches it only through this name, never by style.
using PackageRouteModule = SShaderModule;
using HyprWindowAnimations =
    hyprimate::animation::CWindowAnimations<CHyprWindowPort, ProductionStyles>;
