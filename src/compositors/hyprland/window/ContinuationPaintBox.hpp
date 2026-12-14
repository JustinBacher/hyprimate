#pragma once

#include <hyprutils/math/Box.hpp>

#include "shader/ContinuationHost.hpp"

namespace hyprimate::hyprland {
    // Clip limits the damage, not the texture mapping. A clipped edge still
    // draws the full layer at its output-local origin.
    inline Hyprutils::Math::CBox continuation_paint_box(const shader::ContinuationLayer &layer) {
        const auto &destination = layer.geometry.destination;
        return {double(destination.x),
            double(destination.y),
            double(layer.width),
            double(layer.height)};
    }
}  // namespace hyprimate::hyprland
