#pragma once

#include <cstdint>

#include "perf/LiveProfiler.hpp"

namespace hyprimate::perf {
    // Compositor-thread only. Wrap actual GL execution, never deferred pass submission.
    // Nested scopes and caller-owned elapsed queries are skipped rather than disturbed.
    class GpuScope {
      public:
        explicit GpuScope(
            Key key, std::uint64_t frame_token = 0, std::uint64_t frame_session = 0) noexcept;
        ~GpuScope();
        GpuScope(const GpuScope &) = delete;
        GpuScope &operator=(const GpuScope &) = delete;
        GpuScope(GpuScope &&) = delete;
        GpuScope &operator=(GpuScope &&) = delete;

      private:
        std::uint64_t m_token = 0, m_frame_token = 0, m_session = 0;
        unsigned m_context = 0;
        unsigned m_slot = 0;
    };

    // Nonblocking: consume only results explicitly reported available by the driver.
    void poll_gpu() noexcept;
    // Call before compositor context destruction, including backend replacement. Restores
    // the caller binding and retires only objects whose owning context can be verified.
    // Temporarily unavailable contexts retain their bounded slots for a later retry;
    // EGL_BAD_CONTEXT proves the owner destroyed, so its slot is reclaimed without GL
    // calls (query names may have died with the context).
    void release_gpu() noexcept;
}  // namespace hyprimate::perf
