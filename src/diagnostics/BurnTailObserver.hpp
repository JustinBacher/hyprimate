#pragma once

// Opt-in per-stage continuation cost records used by the window benchmark.
// Requires HYPRIMATE_BURN_TAIL_DIAGNOSTICS and HYPRIMATE_BURN_TAIL_COST=1.

#ifdef HYPRIMATE_BURN_TAIL_DIAGNOSTICS
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#endif

#include "window/ContinuationBroker.hpp"

namespace hyprimate::diagnostics::burn_tail {

#ifdef HYPRIMATE_BURN_TAIL_DIAGNOSTICS
    class TailCost {
      public:
        TailCost(const char *stage, const animation::SubmissionWitness &w) noexcept
            : m_stage(stage),
              m_output(w.output.monitor),
              m_incarnation(w.output.incarnation),
              m_submission(w.serial) {
            static const bool enabled = [] {
                const char *value = std::getenv("HYPRIMATE_BURN_TAIL_COST");
                return value && std::strcmp(value, "1") == 0;
            }();
            m_enabled = enabled && clock_gettime(CLOCK_MONOTONIC, &m_wall) == 0 &&
                        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &m_cpu) == 0;
        }
        ~TailCost() {
            if (!m_enabled) return;
            timespec cpu{}, wall{};
            if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu) != 0 ||
                clock_gettime(CLOCK_MONOTONIC, &wall) != 0)
                return;
            const auto ns = [](const timespec &t) {
                return static_cast<unsigned long long>(t.tv_sec) * 1000000000ULL +
                       static_cast<unsigned long long>(t.tv_nsec);
            };
            const auto end = ns(wall);
            std::fprintf(stderr,
                "continuation cost stage=%s submission=%llu output=%llu incarnation=%llu "
                "monotonic_ns=%llu cpu_ns=%llu wall_ns=%llu duration_ns=%llu\n",
                m_stage,
                m_submission,
                m_output,
                m_incarnation,
                end,
                ns(cpu) - ns(m_cpu),
                end - ns(m_wall),
                end - ns(m_wall));
        }

      private:
        const char *m_stage;
        unsigned long long m_output, m_incarnation, m_submission;
        timespec m_wall{}, m_cpu{};
        bool m_enabled = false;
    };

#else
    class TailCost {
      public:
        TailCost(const char *, const animation::SubmissionWitness &) noexcept {
        }
        ~TailCost() = default;
        TailCost(const TailCost &) = delete;
        TailCost &operator=(const TailCost &) = delete;
    };

#endif

}  // namespace hyprimate::diagnostics::burn_tail

#ifdef HYPRIMATE_BURN_TAIL_DIAGNOSTICS
#define HYPRIMATE_BURN_TAIL_COST(name, stage, witness) \
    ::hyprimate::diagnostics::burn_tail::TailCost name(stage, witness)
#else
#define HYPRIMATE_BURN_TAIL_COST(name, stage, witness) ((void)0)
#endif
