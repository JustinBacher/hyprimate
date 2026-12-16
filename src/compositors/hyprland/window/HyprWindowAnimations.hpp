#pragma once

#include "shared/WindowStyleList.hpp"

class CHyprWindowPort;
struct SShaderModule;

class HyprWindowAnimations;

using ProductionStyles = hyprimate::animation::StyleList<SShaderModule>;
// The module that executes every resolved package request, bundled or explicit.
// The runtime reaches it only through this name, never by style.
using PackageRouteModule = SShaderModule;
