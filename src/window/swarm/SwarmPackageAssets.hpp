#pragma once

#include <string>
#include <string_view>

#include "shader/Package.hpp"

namespace hyprimate {
    bool prepare_swarm_asset(std::string_view sprite,
        shader::Package &package,
        shader::Values &values,
        std::string &error);
}  // namespace hyprimate
