#pragma once

#include <string>

#include "compositors/hyprland/shader/HyprShaderProgram.hpp"
#include "shader/Package.hpp"

namespace hyprimate::shader::test {
    bool verify_swarm_host_selection_cache(
        const Package &package, const Values &values, std::string &error);
}
