#pragma once

#ifdef HYPRIMATE_DIAGNOSTICS
#include <cstdlib>
#endif

namespace hyprimate::diagnostics {
#ifdef HYPRIMATE_DIAGNOSTICS
    inline bool cloth_resize_trace_enabled() noexcept {
        static const bool enabled = std::getenv("HYPRIMATE_CLOTH_RESIZE_TRACE") != nullptr;
        return enabled;
    }
#else
    constexpr bool cloth_resize_trace_enabled() noexcept {
        return false;
    }
#endif
}  // namespace hyprimate::diagnostics
