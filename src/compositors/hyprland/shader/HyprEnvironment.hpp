#pragma once

#include <cstdint>

#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/Texture.hpp>

#include "shader/GlesRuntime.hpp"

namespace hyprimate::shader {
    // Borrowed only while the enclosing native draw is executing.
    struct WindowEnvironment {
        EnvironmentInputs inputs;
        SP<Render::ITexture> original;
    };
    // No namespace-global backend: window_environment()/emit_environment() are
    // object-owned ShaderWallpaper member functions (see ShaderWallpaper.hpp).
    // Callers must hold the owning ShaderWallpaper; see its lifetime notes.
}  // namespace hyprimate::shader
