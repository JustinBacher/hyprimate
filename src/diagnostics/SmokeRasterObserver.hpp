#pragma once

// Opt-in Smoke raster evidence for the generic GLES render implementation:
// intrusive-finish timing and the per-pass / per-frame stderr records used
// by Smoke qualification. The format strings below are the evidence
// contract consumed by the Smoke tests; changing them changes the evidence.
//
// Everything is compiled in only under HYPRIMATE_SMOKE_DIAGNOSTICS (the
// Runtime.cmake option of the same name, defined PUBLIC on shader-gles and
// requiring BUILD_TESTING). Without that macro every entry point here is a
// no-op inline, so release builds contain no clock_gettime, getenv or
// fprintf calls from this header and the generic render path pays nothing
// for the instrumentation. Call sites use the HYPRIMATE_SMOKE_* macros so
// they can be written unconditionally.

#include <chrono>
#include <cstddef>
#include <cstdint>

#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string_view>

#include <GLES3/gl3.h>
#endif

namespace hyprimate::diagnostics::smoke_raster {

#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
    inline double thread_cpu_ms() noexcept {
        timespec value{};
        if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &value) != 0) return 0;
        return double(value.tv_sec) * 1000.0 + double(value.tv_nsec) / 1'000'000.0;
    }

    // HYPRIMATE_RASTER_PASS_PROFILE=1 enables the per-render-pass records.
    inline bool raster_pass_profile_enabled() noexcept {
        static const bool enabled = [] {
            const auto *value = std::getenv("HYPRIMATE_RASTER_PASS_PROFILE");
            return value && std::string_view{value} == "1";
        }();
        return enabled;
    }

    // Any presence of HYPRIMATE_RASTER_PASS_PROFILE excludes the diagnostic
    // solver sample path (the pass profile would perturb its timings).
    inline bool raster_pass_profile_requested() noexcept {
        return std::getenv("HYPRIMATE_RASTER_PASS_PROFILE") != nullptr;
    }

    inline std::chrono::steady_clock::time_point finish_now() {
        glFinish();
        return std::chrono::steady_clock::now();
    }

    inline double duration_ms(
        std::chrono::steady_clock::time_point start, std::chrono::steady_clock::time_point end) {
        return std::chrono::duration<double, std::milli>(end - start).count();
    }

    inline void live_target(std::uint32_t framebuffer,
        std::uint32_t texture,
        int origin_x,
        int origin_y,
        std::uint32_t width,
        std::uint32_t height,
        int viewport_x,
        int viewport_y,
        std::uint32_t viewport_width,
        std::uint32_t viewport_height,
        int scissor_x,
        int scissor_y,
        int scissor_width,
        int scissor_height,
        std::size_t direct_clips) {
        std::fprintf(stderr,
            "smoke-live-target framebuffer=%u texture=%u origin=%d,%d extent=%u,%u "
            "viewport=%d,%d,%u,%u scissor=%d,%d,%d,%d direct_clips=%zu\n",
            framebuffer,
            texture,
            origin_x,
            origin_y,
            width,
            height,
            viewport_x,
            viewport_y,
            viewport_width,
            viewport_height,
            scissor_x,
            scissor_y,
            scissor_width,
            scissor_height,
            direct_clips);
    }

    inline void live_direct_scissor(int x, int y, int width, int height) {
        std::fprintf(stderr, "smoke-live-direct-scissor %d,%d,%d,%d\n", x, y, width, height);
    }

    inline void live_composite_finish(
        std::chrono::steady_clock::time_point start, double cpu_start, unsigned long long draws) {
        glFinish();
        const auto wall =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                .count();
        std::fprintf(stderr,
            "smoke-live-composite intrusive_finish_wall_ms=%.9f thread_cpu_ms=%.9f "
            "draws=%llu\n",
            wall,
            thread_cpu_ms() - cpu_start,
            draws);
    }

    inline void raster_pass(
        const char *name, double wall_ms, double cpu_ms, unsigned long long draws) {
        std::fprintf(stderr,
            "shader-raster-pass name=%s wall_ms=%.9f cpu_ms=%.9f draws=%llu\n",
            name,
            wall_ms,
            cpu_ms,
            draws);
    }

    inline void live_frame(unsigned number,
        unsigned long long tick,
        double observe_wall,
        double observe_cpu,
        double project_wall,
        double project_cpu) {
        std::fprintf(stderr,
            "smoke-live-frame number=%u observation_tick=%llu observe_wall_ms=%.9f "
            "observe_thread_cpu_ms=%.9f project_wall_ms=%.9f project_thread_cpu_ms=%.9f "
            "intrusive=1 watchdog_inference=invalid\n",
            number,
            tick,
            observe_wall,
            observe_cpu,
            project_wall,
            project_cpu);
    }

    inline void live_first_owner(unsigned texture,
        std::uint32_t width,
        std::uint32_t height,
        std::uint32_t internal_format,
        bool ping_pong) {
        std::fprintf(stderr,
            "smoke-live-first-owner texture=%u extent=%u,%u internal_format=0x%x "
            "ping_pong=%u\n",
            texture,
            width,
            height,
            internal_format,
            ping_pong ? 1U : 0U);
    }

    inline void live_frame_result(bool success) {
        std::fprintf(stderr, "smoke-live-frame-result success=%u\n", success ? 1U : 0U);
    }

    inline void live_update_finish(bool primed,
        std::chrono::steady_clock::time_point start,
        double cpu_start,
        unsigned long long draws,
        bool success) {
        glFinish();
        const auto wall =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                .count();
        std::fprintf(stderr,
            "smoke-live-update ran=1 primed=%u intrusive_finish_wall_ms=%.9f "
            "thread_cpu_ms=%.9f draws=%llu success=%u\n",
            primed ? 1U : 0U,
            wall,
            thread_cpu_ms() - cpu_start,
            draws,
            success ? 1U : 0U);
    }

    inline void live_update_skipped(bool primed) {
        std::fprintf(stderr,
            "smoke-live-update ran=0 primed=%u draws=0 reason=no_update\n",
            primed ? 1U : 0U);
    }
#else
    inline double thread_cpu_ms() noexcept {
        return 0;
    }
    inline bool raster_pass_profile_enabled() noexcept {
        return false;
    }
    inline bool raster_pass_profile_requested() noexcept {
        return false;
    }
    inline std::chrono::steady_clock::time_point finish_now() {
        return {};
    }
    inline double duration_ms(
        std::chrono::steady_clock::time_point, std::chrono::steady_clock::time_point) {
        return 0;
    }
    inline void live_target(std::uint32_t,
        std::uint32_t,
        int,
        int,
        std::uint32_t,
        std::uint32_t,
        int,
        int,
        std::uint32_t,
        std::uint32_t,
        int,
        int,
        int,
        int,
        std::size_t) {
    }
    inline void live_direct_scissor(int, int, int, int) {
    }
    inline void live_composite_finish(
        std::chrono::steady_clock::time_point, double, unsigned long long) {
    }
    inline void raster_pass(const char *, double, double, unsigned long long) {
    }
    inline void live_frame(unsigned, unsigned long long, double, double, double, double) {
    }
    inline void live_first_owner(unsigned, std::uint32_t, std::uint32_t, std::uint32_t, bool) {
    }
    inline void live_frame_result(bool) {
    }
    inline void live_update_finish(
        bool, std::chrono::steady_clock::time_point, double, unsigned long long, bool) {
    }
    inline void live_update_skipped(bool) {
    }
#endif

}  // namespace hyprimate::diagnostics::smoke_raster

#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
#define HYPRIMATE_SMOKE_THREAD_CPU_MS() (::hyprimate::diagnostics::smoke_raster::thread_cpu_ms())
#define HYPRIMATE_SMOKE_LIVE_TARGET(...) \
    (::hyprimate::diagnostics::smoke_raster::live_target(__VA_ARGS__))
#define HYPRIMATE_SMOKE_LIVE_DIRECT_SCISSOR(...) \
    (::hyprimate::diagnostics::smoke_raster::live_direct_scissor(__VA_ARGS__))
#define HYPRIMATE_SMOKE_LIVE_COMPOSITE_FINISH(...) \
    (::hyprimate::diagnostics::smoke_raster::live_composite_finish(__VA_ARGS__))
#define HYPRIMATE_SMOKE_RASTER_PASS(...) \
    (::hyprimate::diagnostics::smoke_raster::raster_pass(__VA_ARGS__))
#define HYPRIMATE_SMOKE_LIVE_FRAME(...) \
    (::hyprimate::diagnostics::smoke_raster::live_frame(__VA_ARGS__))
#define HYPRIMATE_SMOKE_LIVE_FIRST_OWNER(...) \
    (::hyprimate::diagnostics::smoke_raster::live_first_owner(__VA_ARGS__))
#define HYPRIMATE_SMOKE_LIVE_FRAME_RESULT(...) \
    (::hyprimate::diagnostics::smoke_raster::live_frame_result(__VA_ARGS__))
#define HYPRIMATE_SMOKE_LIVE_UPDATE_FINISH(...) \
    (::hyprimate::diagnostics::smoke_raster::live_update_finish(__VA_ARGS__))
#define HYPRIMATE_SMOKE_LIVE_UPDATE_SKIPPED(...) \
    (::hyprimate::diagnostics::smoke_raster::live_update_skipped(__VA_ARGS__))
#else
#define HYPRIMATE_SMOKE_THREAD_CPU_MS() (0)
#define HYPRIMATE_SMOKE_LIVE_TARGET(...) ((void)0)
#define HYPRIMATE_SMOKE_LIVE_DIRECT_SCISSOR(...) ((void)0)
#define HYPRIMATE_SMOKE_LIVE_COMPOSITE_FINISH(...) ((void)0)
#define HYPRIMATE_SMOKE_RASTER_PASS(...) ((void)0)
#define HYPRIMATE_SMOKE_LIVE_FRAME(...) ((void)0)
#define HYPRIMATE_SMOKE_LIVE_FIRST_OWNER(...) ((void)0)
#define HYPRIMATE_SMOKE_LIVE_FRAME_RESULT(...) ((void)0)
#define HYPRIMATE_SMOKE_LIVE_UPDATE_FINISH(...) ((void)0)
#define HYPRIMATE_SMOKE_LIVE_UPDATE_SKIPPED(...) ((void)0)
#endif
