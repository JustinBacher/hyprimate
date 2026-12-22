#pragma once

#include <algorithm>

namespace hyprimate::shader::gles_detail {
    // Bound unsent integration separately from the worker queue. Excess wall
    // time stretches the effect and is reported by the owner, never hidden.
    struct WorkerAdvanceBacklog {
        static constexpr double SLICE = 1.0 / 240.0;
        static constexpr double MAX_UNSENT = 0.05;
        static constexpr double PREPARATION_SLICE = 0.05;
        static constexpr double MAX_STRETCH = 4.0;

        double seconds{};

        [[nodiscard]] double observe(double delta) noexcept {
            const double total = seconds + delta;
            seconds = std::min(total, MAX_UNSENT);
            return total - seconds;
        }
        void accepted(double advance) noexcept {
            seconds = std::max(0.0, seconds - advance);
        }
        [[nodiscard]] static bool timed_out(double elapsed, double duration) noexcept {
            return duration > 0 && elapsed > MAX_STRETCH * duration;
        }
    };
}  // namespace hyprimate::shader::gles_detail
