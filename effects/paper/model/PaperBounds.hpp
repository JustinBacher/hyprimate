#pragma once

#include <algorithm>
#include <cmath>
#include <limits>

#include "paper/model/PaperSurface.hpp"

namespace hyprimate {
    // Capture-local conservative bounds for the reconstructed sheet and desktop shadow.
    Box paper_bounds(const PaperSurface &surface, Box capture);
}  // namespace hyprimate
