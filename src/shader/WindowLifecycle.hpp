#pragma once

#include "../../examples/shaders/hyprimate_window_v1.h"

namespace hyprimate::shader {
    enum class WindowProjectStatus { Staged, Awaiting, Committed, Complete, Error };
    enum class WindowPoseSelection { Staged, Committed };
    enum class WindowDrawMode { Owner, Replay };
}  // namespace hyprimate::shader
