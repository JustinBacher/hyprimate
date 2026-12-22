#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "perf/LiveProfiler.hpp"

using namespace hyprimate::perf;
namespace {
    constexpr Key PAPER{Domain::Window, "paper", "close"};
    constexpr Key SMOKE{Domain::Window, "smoke", "shared"};
    constexpr Key CUBE{Domain::Workspace, "cube", "transition"};
    void emit(const char *name) {
        std::cout << "{\"case\":\"" << name << "\",\"report\":" << report() << "}\n";
    }
    void frame(std::uint64_t monitor, Key key, std::uint64_t stamp) {
        frame_begin(monitor, 100);
        touch(key, monitor);
        touch(key, monitor);  // Multiple windows/passes of one style are one pacing sample.
        frame_end(monitor);
        present(monitor, stamp, true, 100);
    }
    void emit_report(const char *name, const std::string &text) {
        std::cout << "{\"case\":\"" << name << "\",\"report\":" << text << "}\n";
    }
    // Test-only state for the --wrap intercepts below: while synthetic_clock
    // is set, CLOCK_MONOTONIC is frozen at synthetic_ns and every
    // fopen("/proc/self/statm") is counted.
    std::atomic<std::uint64_t> synthetic_ns{1'000'000'000ULL};
    std::atomic<bool> synthetic_clock{false};
    std::atomic<int> statm_reads{0};
}  // namespace
extern "C" FILE *__real_fopen(const char *, const char *);
extern "C" int __real_clock_gettime(clockid_t, struct timespec *);
extern "C" FILE *__wrap_fopen(const char *path, const char *mode) {
    if (synthetic_clock.load(std::memory_order_relaxed) && path &&
        std::strcmp(path, "/proc/self/statm") == 0)
        statm_reads.fetch_add(1, std::memory_order_relaxed);
    return __real_fopen(path, mode);
}
extern "C" int __wrap_clock_gettime(clockid_t clock, struct timespec *value) {
    if (synthetic_clock.load(std::memory_order_relaxed) && clock == CLOCK_MONOTONIC) {
        const auto ns = synthetic_ns.load(std::memory_order_relaxed);
        value->tv_sec = static_cast<std::time_t>(ns / 1'000'000'000ULL);
        value->tv_nsec = static_cast<long>(ns % 1'000'000'000ULL);
        return 0;
    }
    return __real_clock_gettime(clock, value);
}
int main() {
    reset();
    emit("idle_storage");
    {
        const CpuScope disabled(PAPER, Phase::Update);
    }
    gpu_sample(PAPER, generation(), 1000);
    emit("disabled");
    start();
    const auto first = generation();
    emit("idle_running");
    {
        const CpuScope update(PAPER, Phase::Update);
        for (unsigned i = 0; i < 10000; ++i) std::atomic_signal_fence(std::memory_order_seq_cst);
    }
    std::thread worker([] {
        const CpuScope simulation(PAPER, Phase::Worker);
        for (unsigned i = 0; i < 10000; ++i) std::atomic_signal_fence(std::memory_order_seq_cst);
    });
    worker.join();
    gpu_status(first, GpuStatus::Available);
    gpu_sample(PAPER, first, 2'000'000);
    gpu_sample(SMOKE, first, 4'000'000);
    gpu_sample(CUBE, first, 6'000'000);
    resource_sample(PAPER, 1000, 2000);
    resource_sample(PAPER, 900, 3000);
    worker_overload(PAPER, 0.125, 2, 1, 2);
    worker_overload(PAPER, 0.025, 1, 0, 1);
    frame(11, PAPER, 1'000'000'000);
    emit("first_draw");
    frame(11, PAPER, 1'010'000'000);
    frame(11, PAPER, 1'040'000'000);
    // Another monitor's clock/cadence must never join monitor 11's interval sequence.
    frame(12, PAPER, 5'000'000'000);
    frame_begin(11, 100);
    frame_end(11);
    present(11, 1'050'000'000, true, 100);
    frame(11, PAPER, 2'000'000'000);  // First frame after idle is not a 950 ms style hitch.
    sample_memory(11);
    emit("measured");
    stop();
    gpu_sample(PAPER, first, 99'000'000);
    frame(11, PAPER, 2'030'000'000);
    {
        const CpuScope disabled(PAPER, Phase::Draw);
    }
    emit("stopped");
    stop();
    emit("stopped_again");
    start();
    gpu_sample(PAPER, first, 99'000'000);
    emit("new_session");
    {
        const CpuScope stale(PAPER, Phase::Setup);
        reset();
        resource_sample(PAPER, 123, 456, stale.session());
    }
    emit("stale_scope");
    const auto session = generation();
    for (unsigned i = 0; i < 600; ++i) gpu_sample(PAPER, session, i * 1'000'000ULL);
    gpu_dropped(session);
    gpu_status(session, GpuStatus::Disjoint);
    emit("bounded");
    reset();
    frame(11, PAPER, 1'000'000'000);
    present(11, 1'010'000'000, false, 100);
    frame(11, PAPER, 1'040'000'000);
    emit("rejected");
    stop();
    reset();
    emit("reset_stopped");
    start();
    frame(11, PAPER, 0);
    frame(11, PAPER, 0);
    frame(11, PAPER, 0);
    emit("untimestamped");
    reset();
    frame(11, PAPER, 1'000'000'000);
    present(11, 1'010'000'000, true, 100);
    present(11, 1'020'000'000, true, 100);
    frame(11, PAPER, 1'030'000'000);
    emit("unassociated");
    reset();
    frame_begin(11, 100);
    std::uint64_t first_frame = 0, second_frame = 0;
    {
        const FrameScope a(SMOKE, 11);
        first_frame = a.token();
        frame_gpu_begin(first_frame, a.session());
    }
    {
        const FrameScope b(SMOKE, 11);
        frame_gpu_begin(b.token(), b.session());
        frame_gpu_finish(b.token(), b.session(), true, 2'000'000);
    }
    frame_end(11);
    frame_begin(12, 100);
    {
        const FrameScope a(SMOKE, 12);
        second_frame = a.token();
        frame_gpu_begin(second_frame, a.session());
    }
    frame_end(12);
    frame_gpu_finish(second_frame, generation(), true, 7'000'000);
    emit("frame_pending");
    frame_gpu_finish(first_frame, generation(), true, 3'000'000);
    frame_begin(11, 100);
    {
        const FrameScope a(SMOKE, 11);
        frame_gpu_begin(a.token(), a.session());
        frame_gpu_finish(a.token(), a.session(), false, 0);
    }
    frame_end(11);
    emit("frame_complete");
    reset();
    frame_gpu_finish(first_frame, generation() - 2, true, 99'000'000);
    emit("frame_stale");
    reset();
    start();
    for (unsigned i = 0; i < 600; ++i) {
        frame_begin(11, 100);
        const FrameScope scope(SMOKE, 11);
        if (scope.token()) frame_gpu_begin(scope.token(), scope.session());
        frame_end(11);
    }
    emit("frame_aggregate_bound");

    // Outside-output intervals; harness sets HYPRIMATE_OUTPUT_TIMING=1. No sleeps.
    reset();
    start();
    {
        const OutsideOutputScope outer(11, "outer");
        {
            const OutsideOutputScope inner(11, "inner");
        }  // Nested collapses into outermost.
    }
    emit("outside_nested");
    reset();
    start();
    output_interval(true);  // Inside an output callback.
    {
        const OutsideOutputScope inside(11, "inside_output");
    }  // Skipped, not counted/dropped.
    output_interval(false);
    emit("outside_inside_output");
    reset();
    start();
    {
        const OutsideOutputScope crossing(11, "epoch_crossing");
        output_interval(true);
        output_interval(false);  // Epoch advances while the scope is open.
    }
    emit("outside_epoch_crossing");
    reset();
    start();
    {
        const OutsideOutputScope stale(11, "stale");
        reset();  // Stale generation: destructor discards without recording.
    }
    emit("outside_stale_scope");
    reset();
    start();
    {
        const auto sess = generation();
        // Legacy wall (300M) excludes initial finish (200M); total (500M) includes it once.
        output_sample(sess,
            11,
            300'000'000,
            60'000'000,
            1'450'000'000,
            1'000'000'000,
            500'000'000,
            100'000'000,
            200'000'000);
    }
    emit("outside_raw_fields");
    reset();
    start();
    {
        const auto staleSess = generation();
        reset();
        start();
        output_sample(staleSess,
            11,
            300'000'000,
            60'000'000,
            1'450'000'000,
            1'000'000'000,
            500'000'000,
            100'000'000,
            200'000'000);
    }
    emit("outside_stale_sample");
    reset();
    start();
    {
        std::string operation = "dynamic-before-record";
        {
            const OutsideOutputScope dynamicOp(11, operation);
        }
        operation.assign("mutated-after-record");
        {
            const OutsideOutputScope temporaryOp(11, std::string{"temporary-operation"});
        }
    }
    emit("outside_dynamic_operation");
    reset();
    start();
    {
        std::string operation(80, 'x');
        operation.replace(0, 4, "long");
        {
            const OutsideOutputScope longOperation(11, operation);
        }
        operation.assign(80, 'y');
    }
    emit("outside_long_operation");
    reset();
    start();
    for (unsigned i = 0; i < 600; ++i) {
        const OutsideOutputScope scope(11, "bounded-outside");
    }
    emit("outside_bounded");
    reset();
    start();
    worker_overload(PAPER, 0.125, 2, 1, 2);
    worker_overload(PAPER, std::numeric_limits<double>::quiet_NaN(), 5, 5, 5);
    worker_overload(PAPER, std::numeric_limits<double>::infinity(), 7, 7, 7);
    emit("overload_nonfinite");
    // Snapshot one generation while recording appends rows, output histories,
    // long interval names and pending frame aggregates.
    {
        reset();
        start();
        const auto session = generation();
        gpu_sample(PAPER, session, 1'000'000);
        std::vector<std::string> growth_styles;
        for (unsigned i = 0; i < 32; ++i)
            growth_styles.emplace_back("growth-style-" + std::to_string(i));
        std::atomic<bool> ready{false};
        std::thread grower([&] {
            while (!ready.load(std::memory_order_acquire)) std::this_thread::yield();
            for (unsigned i = 0; i < 400; ++i) {
                gpu_sample(PAPER, session, 1'000);
                const Key fresh{Domain::Workspace, growth_styles[i % growth_styles.size()], "grow"};
                gpu_sample(fresh, session, 2'000);
                frame_begin(11, 100);
                {
                    const FrameScope scope(fresh, 11);
                    if (scope.token()) frame_gpu_begin(scope.token(), scope.session());
                }
                frame_end(11);
                output_sample(session,
                    20 + (i % 8),
                    1'000'000,
                    500'000,
                    1'450'000'000ULL + i,
                    1'000'000'000ULL,
                    500'000'000ULL,
                    100'000'000ULL,
                    200'000'000ULL);
                const OutsideOutputScope outside(11, "growth-outside-operation-with-a-long-name");
            }
        });
        ready.store(true, std::memory_order_release);
        for (unsigned i = 0; i < 24; ++i) {
            const auto name = "concurrent_growth_" + std::to_string(i);
            emit_report(name.c_str(), report());
        }
        grower.join();
        emit("concurrent_growth_24");
    }
    // Bounded concurrency regression: report() racing start/stop/reset and
    // recording must complete (no recursive-lock deadlock on a generation race)
    // and every report must be a well-formed, generation-coherent snapshot.
    {
        std::atomic<unsigned> failures{0};
        const auto coherent = [](const std::string &text) {
            constexpr std::string_view generationPrefix = "\"generation\":";
            constexpr std::string_view enabledPrefix = "\"enabled\":";
            if (text.size() < 2 || text.front() != '{' || text.back() != '}' ||
                text.find("\"styles\":[") == std::string::npos)
                return false;
            const auto enabledAt = text.find(enabledPrefix);
            if (enabledAt == std::string::npos) return false;
            const bool isEnabled = text.compare(enabledAt + enabledPrefix.size(), 4, "true") == 0;
            const auto generationAt = text.find(generationPrefix);
            if (generationAt == std::string::npos) {
                return text == "{\"schema_version\":1,\"enabled\":true,\"styles\":[]}" ||
                       text == "{\"schema_version\":1,\"enabled\":false,\"styles\":[]}";
            }
            try {
                const auto generation =
                    std::stoull(text.substr(generationAt + generationPrefix.size()));
                return ((generation & 1U) != 0) == isEnabled;
            } catch (...) {
                return false;
            }
        };
        std::thread lifecycle([] {
            for (unsigned i = 0; i < 250; ++i) {
                start();
                stop();
                reset();
            }
        });
        std::thread recorder([] {
            for (unsigned i = 0; i < 250; ++i) gpu_sample(PAPER, generation(), 1'000);
        });
        std::thread reporter([&] {
            for (unsigned i = 0; i < 150; ++i)
                if (!coherent(report())) ++failures;
        });
        recorder.join();
        lifecycle.join();
        reporter.join();
        if (failures) return 1;
        // Quiesce into a deterministic stopped generation for the Python case.
        reset();
        start();
        gpu_sample(PAPER, generation(), 2'000'000);
        stop();
        const auto stopped = report();
        if (!coherent(stopped) || report() != stopped) return 1;
        emit("concurrent_lifecycle");
    }
    // Memory sampling is rate-limited to one /proc/self/statm read per 250ms.
    // With the synthetic clock frozen, verify disabled, first, repeated,
    // next-interval and reset-generation samples deterministically.
    // start()/reset() read statm themselves, so baseline the counter after them.
    {
        synthetic_ns.store(1'000'000'000ULL, std::memory_order_relaxed);
        synthetic_clock.store(true, std::memory_order_relaxed);
        const auto reads = [] { return statm_reads.load(std::memory_order_relaxed); };
        const int disabledBase = reads();
        sample_memory(11);  // Disabled (stopped above): must skip I/O entirely.
        if (reads() != disabledBase) return 1;
        start();
        const int firstBase = reads();
        sample_memory(11);
        if (reads() != firstBase + 1) return 1;
        for (int i = 0; i < 10; ++i) sample_memory(11);  // Same frozen time: no re-read.
        if (reads() != firstBase + 1) return 1;
        synthetic_ns.fetch_add(249'000'000ULL, std::memory_order_relaxed);
        sample_memory(11);  // Still inside the 250ms interval.
        if (reads() != firstBase + 1) return 1;
        synthetic_ns.fetch_add(1'000'000ULL, std::memory_order_relaxed);
        sample_memory(11);  // At the 250ms boundary: exactly one new read.
        if (reads() != firstBase + 2) return 1;
        for (int i = 0; i < 10; ++i) sample_memory(11);
        if (reads() != firstBase + 2) return 1;
        reset();
        const int resetBase = reads();
        sample_memory(11);  // New generation at the same time: immediate sample.
        if (reads() != resetBase + 1) return 1;
        synthetic_clock.store(false, std::memory_order_relaxed);
    }
    stop();
}
