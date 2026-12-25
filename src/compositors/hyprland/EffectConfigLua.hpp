#pragma once

#include <expected>
#include <string>

#include "shader/EffectSetup.hpp"

struct lua_State;

namespace hyprimate::config {
    // Copies the table passed to hl.plugin.hyprimate.configure() from the bottom of
    // the stack. Keeps no reference to Lua and never raises a Lua error.
    std::expected<shader::EffectConfig, std::string> read_effect_config(lua_State *state);
}  // namespace hyprimate::config
