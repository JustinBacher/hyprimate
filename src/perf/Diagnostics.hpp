#pragma once

#ifdef HYPRIMATE_DIAGNOSTICS
#include "perf/LiveProfiler.hpp"

#define HYPRIMATE_DIAGNOSTICS_JOIN_IMPL(a, b) a##b
#define HYPRIMATE_DIAGNOSTICS_JOIN(a, b) HYPRIMATE_DIAGNOSTICS_JOIN_IMPL(a, b)
#define HYPRIMATE_CPU_SCOPE(key)                                                                   \
    const ::hyprimate::perf::CpuScope HYPRIMATE_DIAGNOSTICS_JOIN(hyprimate_cpu_scope_, __LINE__) { \
        key, ::hyprimate::perf::Phase::Draw                                                        \
    }
#else
#define HYPRIMATE_CPU_SCOPE(key)
#endif
