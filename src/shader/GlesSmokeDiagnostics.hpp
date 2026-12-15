#pragma once

// Smoke-only diagnostic timing session for the GLES runtime: replay
// alternative selection, owner-draw bookkeeping, composite clear/draw
// timing and per-pass solver/pressure accumulation. The state and its
// transition logic live here, behind HYPRIMATE_SMOKE_DIAGNOSTICS, so the
// typed ordinary, lifecycle and continuation execution paths carry no
// diagnostic fields or save/restore sequencing of their own; they only
// bracket the work. The evidence formats remain those of
// diagnostics/SmokeRasterObserver.hpp, and production builds (macro off)
// see none of this.

#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>

#include "GlesRuntime.hpp"
#include "diagnostics/SmokeRasterObserver.hpp"

namespace hyprimate::shader::gles_detail {
    struct CompiledPass;

    struct SmokeDiagnosticSession {
        DiagnosticTiming result{};
        DiagnosticTiming replay_result{};
        double phase_cpu_ms = 0;
        const CompiledPass *alternative = nullptr;
        bool enabled = false;
        bool active = false;

        // The replay guard installs the alternative generation's compiled
        // composite pass; every other pass keeps the instance's own.
        const CompiledPass *select_pass(const CompiledPass *fallback,
            bool render_pass) const noexcept {
            return alternative && render_pass ? alternative : fallback;
        }

        // One diagnostic replay: fresh timing accumulators and the
        // alternative pass for the duration of the draw, then the prior
        // session restored and the replay's result published. The
        // restore order (alternative, active, publish, restore) is the
        // witness order the Smoke tests observe.
        struct ReplayGuard {
            SmokeDiagnosticSession &session;
            DiagnosticTiming saved_result;
            double saved_phase_cpu_ms;

            ReplayGuard(SmokeDiagnosticSession &session_in,
                const CompiledPass *alternative_in,
                bool measure_timings)
                : session(session_in),
                  saved_result(session_in.result),
                  saved_phase_cpu_ms(session_in.phase_cpu_ms) {
                session.result = {};
                session.phase_cpu_ms = 0;
                session.active = measure_timings;
                session.alternative = alternative_in;
            }
            ~ReplayGuard() {
                session.alternative = nullptr;
                session.active = false;
                session.replay_result = session.result;
                session.result = saved_result;
                session.phase_cpu_ms = saved_phase_cpu_ms;
            }
            ReplayGuard(const ReplayGuard &) = delete;
            ReplayGuard &operator=(const ReplayGuard &) = delete;
        };

        // One measured owner window draw: bookkeeping CPU time is whatever
        // the draw spent outside the diagnostic phases it accumulated.
        struct OwnerGuard {
            SmokeDiagnosticSession &session;
            double cpu_start = 0;

            explicit OwnerGuard(SmokeDiagnosticSession &session_in) : session(session_in) {
                session.result = {};
                session.phase_cpu_ms = 0;
                session.active = true;
                cpu_start = ::hyprimate::diagnostics::smoke_raster::thread_cpu_ms();
            }
            ~OwnerGuard() {
                session.result.bookkeeping_cpu_ms =
                    std::max(0.0,
                        ::hyprimate::diagnostics::smoke_raster::thread_cpu_ms() - cpu_start -
                            session.phase_cpu_ms);
                session.active = false;
            }
            OwnerGuard(const OwnerGuard &) = delete;
            OwnerGuard &operator=(const OwnerGuard &) = delete;
        };

        // Timed composite of one final render pass: clear time is measured
        // up to the draw submission, composite time from there to the
        // intrusive finish after submission.
        struct CompositeTimer {
            SmokeDiagnosticSession &session;
            bool timed;
            std::chrono::steady_clock::time_point clear_start{};
            std::chrono::steady_clock::time_point draw_start{};

            CompositeTimer(SmokeDiagnosticSession &session_in, bool timed_in)
                : session(session_in), timed(timed_in) {}
            void begin_clear() {
                if (timed)
                    clear_start = ::hyprimate::diagnostics::smoke_raster::finish_now();
            }
            void begin_draw(bool cleared) {
                if (!timed) return;
                draw_start = ::hyprimate::diagnostics::smoke_raster::finish_now();
                if (cleared)
                    session.result.clear_wall_ms +=
                        ::hyprimate::diagnostics::smoke_raster::duration_ms(clear_start,
                            draw_start);
            }
            void finish() {
                if (timed)
                    session.result.composite_wall_ms +=
                        ::hyprimate::diagnostics::smoke_raster::duration_ms(draw_start,
                            ::hyprimate::diagnostics::smoke_raster::finish_now());
            }
        };

        struct PassTimer {
            bool timed = false;
            std::chrono::steady_clock::time_point start{};
            double cpu_start = 0;
            std::uint64_t draws_before = 0;
        };

        PassTimer begin_pass(bool timed, std::uint64_t draws_now) const {
            PassTimer timer;
            timer.timed = timed;
            timer.draws_before = draws_now;
            if (timed) {
                timer.start = ::hyprimate::diagnostics::smoke_raster::finish_now();
                timer.cpu_start = ::hyprimate::diagnostics::smoke_raster::thread_cpu_ms();
            }
            return timer;
        }

        // Records one timed pass. The raster profile takes precedence;
        // otherwise the Smoke "pressure" pass is accumulated apart from
        // every other solver pass. CPU time is read before the intrusive
        // finish, as before.
        void finish_pass(const PassTimer &timer,
            bool raster_profiled,
            const std::string &name,
            std::uint64_t draws_now) {
            if (!timer.timed) return;
            const double cpu =
                ::hyprimate::diagnostics::smoke_raster::thread_cpu_ms() - timer.cpu_start;
            const double wall = ::hyprimate::diagnostics::smoke_raster::duration_ms(timer.start,
                ::hyprimate::diagnostics::smoke_raster::finish_now());
            const auto draws = draws_now - timer.draws_before;
            if (raster_profiled) {
                ::hyprimate::diagnostics::smoke_raster::raster_pass(name.c_str(),
                    wall,
                    cpu,
                    static_cast<unsigned long long>(draws));
            } else if (name == "pressure") {
                result.pressure_cpu_ms += cpu;
                result.pressure_wall_ms += wall;
                result.pressure_draws += draws;
            } else {
                result.other_solver_cpu_ms += cpu;
                result.other_solver_wall_ms += wall;
                result.other_solver_draws += draws;
            }
        }
    };
}  // namespace hyprimate::shader::gles_detail
#endif
