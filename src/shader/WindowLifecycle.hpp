#pragma once

#include <array>
#include <cstdint>

#include "../../examples/shaders/hyprimate_window_v1.h"

namespace hyprimate::shader {
    enum class WindowProjectStatus { Staged, Awaiting, Committed, Complete, Error };
    enum class WindowPoseSelection { Staged, Committed };
    enum class WindowDrawMode { Owner, Replay };
    // A moving edge may change either side, but each axis must retain one edge.
    inline bool motion_pose_current(std::uint64_t now, std::uint64_t tick,
        const std::array<double, 4> &capture, const double (&current)[4], bool resize) noexcept {
        if (tick > now || now - tick > 3) return false;
        if (!resize) return true;
        return (capture[0] == current[0] || capture[0] + capture[2] == current[0] + current[2]) &&
            (capture[1] == current[1] || capture[1] + capture[3] == current[1] + current[3]);
    }
}  // namespace hyprimate::shader
