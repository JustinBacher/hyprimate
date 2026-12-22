#pragma once

#include <chrono>
#include <string>

namespace hyprimate::shader {
    // Whole microseconds from `start` to `end`, for the renderers' timing traces.
    inline auto micros(std::chrono::steady_clock::time_point start,
        std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now()) {
        return std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
    }

    // Records why an operation failed and returns false, so callers can `return fail(...)`.
    inline bool fail(std::string &error, const char *message) {
        error = message;
        return false;
    }
}  // namespace hyprimate::shader
