#pragma once

#include "config_settings_generated.hpp"
#include "shader/EffectSetup.hpp"

namespace hyprimate::shader {
    // The effect configuration equivalent to the settings registered with Hyprland.
    // options holds the effect options the user set, named as in config/settings.json.
    EffectConfig registered_effects(const config::SConfig &config, const OptionValues &options);
}  // namespace hyprimate::shader
