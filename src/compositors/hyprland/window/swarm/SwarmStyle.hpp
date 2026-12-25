#pragma once

#include "compositors/hyprland/window/shared/PackageWindowStyle.hpp"

// Bakes the named or given sprite sheet into a package's "atlas" texture.
hyprimate::shader::WindowAssetHook sprite_asset_hook() noexcept;
