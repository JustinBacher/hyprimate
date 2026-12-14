#pragma once

#include <cstdint>
#include <string>

namespace hyprimate::perf {
    // GPU duration of a code region from a pair of GL_TIMESTAMP queries. Unlike GpuScope (one
    // GL_TIME_ELAPSED query, which the host's enclosing style scope already holds), timestamp
    // queries nest inside it, so an inner region of an already-timed draw can be measured.
    // glQueryCounterEXT does not use the elapsed-query target, so the two mechanisms coexist
    // without disturbing each other. Compositor-thread only, active only while the live
    // profiler is running. Results are read without blocking, a few frames later. Labels are
    // copied by value into bounded interned storage (up to 63 chars; longer labels are not
    // timed), so a label need only be a valid C string at construction. Sample buffers are
    // allocated lazily per label on first use with nothrow allocation, so idle diagnostics
    // reserve no multi-megabyte sample storage; construction, destruction and polling remain
    // noexcept because allocation failure (like a full slot/label/sample table) is counted as
    // dropped samples instead of terminating.
    // GpuTimer owns the GL_GPU_DISJOINT_EXT read; samples spanning a disjoint event (its
    // gpu_disjoint_epoch() advancing) are discarded and counted as dropped.
    class GpuStopwatch {
      public:
        explicit GpuStopwatch(const char *label) noexcept;
        ~GpuStopwatch();
        GpuStopwatch(const GpuStopwatch &) = delete;
        GpuStopwatch &operator=(const GpuStopwatch &) = delete;
        GpuStopwatch(GpuStopwatch &&) = delete;
        GpuStopwatch &operator=(GpuStopwatch &&) = delete;

      private:
        std::uint64_t m_token = 0;
        int m_context = -1;
        int m_slot = -1;
    };

    // Number of disjoint events GpuTimer has certified so far (defined in GpuTimer.cpp,
    // which diagnostics builds link alongside this file). Advances only when GpuTimer's
    // own disjoint read fires or a foreign elapsed query makes certification impossible.
    [[nodiscard]] std::uint64_t gpu_disjoint_epoch() noexcept;

    // One line per label: count, mean/p50/p95/max in microseconds, and samples dropped (no free
    // slot, table overflow, or a disjoint event spanning the sample). Consumes any results the
    // driver reports ready first.
    [[nodiscard]] std::string gpu_stopwatch_report();
    // Deletes the query objects whose owning context can be verified current (compositor
    // context must be current) and clears samples. Contexts whose bind fails temporarily
    // (for example, owned by another thread) retain their bounded state for a later retry;
    // contexts proven destroyed (EGL_BAD_CONTEXT) are reclaimed without GL calls.
    void gpu_stopwatch_release() noexcept;
}  // namespace hyprimate::perf
