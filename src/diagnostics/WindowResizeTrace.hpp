#pragma once

#ifdef HYPRIMATE_DIAGNOSTICS
#include <cstdlib>
#endif

namespace hyprimate::diagnostics {
#ifdef HYPRIMATE_DIAGNOSTICS
    inline bool window_resize_trace_enabled() noexcept {
        static const bool enabled = std::getenv("HYPRIMATE_WINDOW_RESIZE_TRACE") != nullptr;
        return enabled;
    }
#else
    constexpr bool window_resize_trace_enabled() noexcept {
        return false;
    }
#endif
}  // namespace hyprimate::diagnostics
