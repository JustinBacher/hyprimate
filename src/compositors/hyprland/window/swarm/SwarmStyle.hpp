#pragma once

#include <array>

#include "compositors/hyprland/window/shared/PackageWindowStyle.hpp"
#include "config_settings_generated.hpp"

void apply_swarm_package_defaults(const hyprimate::config::SSwarmSettings &settings,
    std::array<SPackageWindowRequest, 4> &requests);
