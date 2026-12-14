#pragma once

#ifdef HYPRIMATE_WORKER_TIMING_TRACE
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#endif

namespace hyprimate::wasm {
#ifdef HYPRIMATE_WORKER_TIMING_TRACE
    // Evidence-only per-poll timing. Compiled in only under
    // HYPRIMATE_WORKER_TIMING_TRACE (see Wasm.cmake); ordinary builds pay
    // nothing for it in the scheduler hot path.
    class WorkerPollTiming {
      public:
        explicit WorkerPollTiming(bool resumed) : resumed_(resumed) {
            if (enabled()) {
                start_ = Clock::now();
                clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu_start_);
            }
        }

        void finish(std::uint64_t serial, bool pending) noexcept {
            if (!enabled()) return;
            const auto poll_end = Clock::now();
            timespec cpu_end{};
            clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu_end);
            const auto cpu_ns = (cpu_end.tv_sec - cpu_start_.tv_sec) * 1'000'000'000LL +
                                cpu_end.tv_nsec - cpu_start_.tv_nsec;
            std::fprintf(stderr,
                "[hyprimate] worker-poll serial=%llu resume=%d "
                "start_ns=%lld elapsed_ns=%lld cpu_ns=%lld pending=%d\n",
                static_cast<unsigned long long>(serial),
                int(resumed_),
                static_cast<long long>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(start_.time_since_epoch())
                        .count()),
                static_cast<long long>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(poll_end - start_)
                        .count()),
                static_cast<long long>(cpu_ns),
                int(pending));
        }

      private:
        using Clock = std::chrono::steady_clock;

        static bool enabled() {
            static const bool trace_timing =
                std::getenv("HYPRIMATE_WORKER_TIMING_TRACE") != nullptr;
            return trace_timing;
        }

        bool resumed_{};
        Clock::time_point start_{};
        timespec cpu_start_{};
    };
#else
    class WorkerPollTiming {
      public:
        explicit WorkerPollTiming(bool) noexcept {
        }
        void finish(std::uint64_t, bool) noexcept {
        }
    };
#endif
}  // namespace hyprimate::wasm
