#pragma once

// Opt-in burn tail / raster-detail witness instrumentation for the generic
// continuation consumer: per-stage monotonic+CPU cost records and the
// detailed lease/wrapper/callback/render breakdown of one raster. The
// format strings below are the evidence contract consumed by burn-tail
// cost investigations; changing them changes the evidence.
//
// Compiled in only under HYPRIMATE_BURN_TAIL_DIAGNOSTICS. The runtime env
// gates HYPRIMATE_BURN_TAIL_COST (master switch) and
// HYPRIMATE_BURN_RASTER_DETAIL (adds RasterDetail, requires the master
// switch) still apply on top of the macro. Without the macro TailCost and
// RasterDetail are no-op types with the same API, so release builds pay no
// clock_gettime, getenv or fprintf cost in the consumer at all.

#include <ctime>

#ifdef HYPRIMATE_BURN_TAIL_DIAGNOSTICS
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

    struct RasterDetail {
        struct Stamp {
            timespec wall{}, cpu{};
        };
        const animation::SubmissionWitness &witness;
        Stamp start{}, leased{}, wrapper_start{}, callback_start{}, render_start{}, render_end{},
            callback_end{}, wrapper_end{};
        unsigned width = 0, height = 0, framebuffer = 0;
        bool valid = true, wrapped = false, invoked = false, rendered = false;

        static bool enabled() noexcept {
            static const bool detail = [] {
                const char *tail = std::getenv("HYPRIMATE_BURN_TAIL_COST");
                const char *value = std::getenv("HYPRIMATE_BURN_RASTER_DETAIL");
                return tail && std::strcmp(tail, "1") == 0 && value && std::strcmp(value, "1") == 0;
            }();
            return detail;
        }
        explicit RasterDetail(const animation::SubmissionWitness &w) noexcept : witness(w) {
            mark(start);
        }
        void mark(Stamp &stamp) noexcept {
            if (clock_gettime(CLOCK_MONOTONIC, &stamp.wall) != 0 ||
                clock_gettime(CLOCK_THREAD_CPUTIME_ID, &stamp.cpu) != 0)
                valid = false;
        }
        ~RasterDetail() {
            if (!valid) return;
            const auto ns = [](const timespec &t) {
                return static_cast<unsigned long long>(t.tv_sec) * 1000000000ULL +
                       static_cast<unsigned long long>(t.tv_nsec);
            };
            const auto delta = [&](const Stamp &a, const Stamp &b, bool cpu) {
                return ns(cpu ? b.cpu : b.wall) - ns(cpu ? a.cpu : a.wall);
            };
            std::fprintf(stderr,
                "continuation raster_detail submission=%llu output=%llu incarnation=%llu "
                "width=%u height=%u framebuffer=%u invoked=%u rendered=%u lease_wall_ns=%llu "
                "lease_cpu_ns=%llu setup_wall_ns=%llu setup_cpu_ns=%llu "
                "wrapper_pre_wall_ns=%llu wrapper_pre_cpu_ns=%llu render_wall_ns=%llu "
                "render_cpu_ns=%llu wrapper_post_wall_ns=%llu wrapper_post_cpu_ns=%llu "
                "callback_overhead_wall_ns=%llu callback_overhead_cpu_ns=%llu\n",
                static_cast<unsigned long long>(witness.serial),
                static_cast<unsigned long long>(witness.output.monitor),
                static_cast<unsigned long long>(witness.output.incarnation),
                width,
                height,
                framebuffer,
                unsigned(invoked),
                unsigned(rendered),
                delta(start, leased, false),
                delta(start, leased, true),
                wrapped ? delta(leased, wrapper_start, false) : 0ULL,
                wrapped ? delta(leased, wrapper_start, true) : 0ULL,
                wrapped ? delta(wrapper_start, invoked ? callback_start : wrapper_end, false)
                        : 0ULL,
                wrapped ? delta(wrapper_start, invoked ? callback_start : wrapper_end, true) : 0ULL,
                rendered ? delta(render_start, render_end, false) : 0ULL,
                rendered ? delta(render_start, render_end, true) : 0ULL,
                invoked ? delta(callback_end, wrapper_end, false) : 0ULL,
                invoked ? delta(callback_end, wrapper_end, true) : 0ULL,
                rendered ? delta(callback_start, render_start, false) +
                               delta(render_end, callback_end, false)
                         : 0ULL,
                rendered ? delta(callback_start, render_start, true) +
                               delta(render_end, callback_end, true)
                         : 0ULL);
        }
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

    struct RasterDetail {
        struct Stamp {
            timespec wall{}, cpu{};
        };
        const animation::SubmissionWitness &witness;
        Stamp start{}, leased{}, wrapper_start{}, callback_start{}, render_start{}, render_end{},
            callback_end{}, wrapper_end{};
        unsigned width = 0, height = 0, framebuffer = 0;
        bool valid = true, wrapped = false, invoked = false, rendered = false;

        static bool enabled() noexcept {
            return false;
        }
        explicit RasterDetail(const animation::SubmissionWitness &w) noexcept : witness(w) {
        }
        void mark(Stamp &) noexcept {
        }
        ~RasterDetail() = default;
    };
#endif

}  // namespace hyprimate::diagnostics::burn_tail

#ifdef HYPRIMATE_BURN_TAIL_DIAGNOSTICS
#define HYPRIMATE_BURN_TAIL_COST(name, stage, witness) \
    ::hyprimate::diagnostics::burn_tail::TailCost name(stage, witness)
#else
#define HYPRIMATE_BURN_TAIL_COST(name, stage, witness) ((void)0)
#endif
