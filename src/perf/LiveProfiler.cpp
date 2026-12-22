#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <utility>
#include <vector>

#include <time.h>
#include <unistd.h>

#include "LiveProfiler.hpp"
#include "shared/Trace.hpp"

namespace hyprimate::perf {
    namespace {
        constexpr std::size_t ROWS = 96;
        constexpr std::size_t MONITORS = 16;
        constexpr std::size_t SAMPLES = 512;
        constexpr std::size_t STYLE_CAPACITY = 40;
        constexpr std::size_t OPERATION_CAPACITY = 24;
        constexpr std::uint64_t MEMORY_INTERVAL = 250'000'000;
        constexpr std::array<std::string_view, 5> PHASES{
            "setup", "update", "draw", "worker", "capture"};

        std::uint64_t clock_ns(clockid_t clock) noexcept {
            timespec value{};
            if (clock_gettime(clock, &value) != 0) return 0;
            return static_cast<std::uint64_t>(value.tv_sec) * 1'000'000'000ULL + value.tv_nsec;
        }
        std::uint64_t now() noexcept {
            return clock_ns(CLOCK_MONOTONIC);
        }
        struct Memory {
            std::uint64_t rss = 0;
            std::uint64_t virtual_bytes = 0;
            bool valid = false;
        };
        Memory process_memory() noexcept {
            auto *file = std::fopen("/proc/self/statm", "re");
            if (!file) return {};
            unsigned long total = 0, resident = 0;
            const bool valid = std::fscanf(file, "%lu %lu", &total, &resident) == 2;
            std::fclose(file);
            const long page = sysconf(_SC_PAGESIZE);
            if (!valid || page <= 0) return {};
            return {resident * static_cast<std::uint64_t>(page),
                total * static_cast<std::uint64_t>(page),
                true};
        }
        struct Series {
            std::array<double, SAMPLES> values{};
            std::uint64_t count = 0;
            double total = 0;
            double maximum = 0;
            void add(double value) noexcept {
                if (!std::isfinite(value) || value < 0) return;
                values[count % SAMPLES] = value;
                ++count;
                total += value;
                maximum = std::max(maximum, value);
            }
        };
        struct Row {
            Domain domain{};
            std::array<char, STYLE_CAPACITY> style{};
            std::array<char, OPERATION_CAPACITY> operation{};
            std::array<Series, 5> cpu;
            std::array<Series, 5> wall;
            Series gpu, frame_submission_cpu, frame_gpu_query_sum;
            Series draw_intervals, presentation_intervals, presentation_callback_intervals;
            std::uint64_t frame_gpu_incomplete = 0;
            std::uint64_t draws = 0, presentations = 0, untimestamped_presentations = 0;
            std::uint64_t first_draw_monotonic_ns = 0, last_draw_monotonic_ns = 0;
            std::uint64_t late_draws = 0, late_presentations = 0;
            std::uint64_t estimated_missed_refreshes = 0;
            // Where late intervals fall: the row's presentation index and the interval.
            static constexpr std::size_t LATE_RECORDS = 16;
            std::array<std::pair<std::uint64_t, double>, LATE_RECORDS> late_records{};
            std::size_t late_record_count = 0;
            std::uint64_t rss_min = std::numeric_limits<std::uint64_t>::max(), rss_max = 0;
            std::uint64_t known_cpu_peak = 0, known_gpu_peak = 0, resource_samples = 0;
            double worker_dropped_seconds = 0;
            std::uint64_t worker_overload_events = 0, worker_stretch_timeouts = 0,
                          worker_clipped_poses = 0;
        };
        struct Monitor {
            std::uint64_t id = 0, frame = 0;
            double refresh = 0;
            std::bitset<ROWS> drawn, submitted, previous_present, previous_callback;
            std::array<std::uint64_t, ROWS> draw_frame{}, draw_time{};
            std::uint64_t present_time = 0, callback_time = 0;
            bool open = false, pending_presentation = false;
        };
        struct FrameAggregate {
            std::uint64_t token = 0, monitor = 0, frame = 0;
            std::size_t row = 0;
            std::uint64_t cpu_ns = 0, gpu_ns = 0;
            unsigned active = 0, gpu_pending = 0, gpu_queries = 0;
            bool closed = false, cpu_valid = true, gpu_valid = true, cpu_recorded = false;
        };
        struct OutputFrame {
            std::uint64_t end_monotonic_ns = 0, wall_ns = 0, thread_cpu_ns = 0,
                          terminal_finish_wall_ns = 0;
            std::uint64_t start_monotonic_ns = 0, total_wall_ns = 0, total_thread_cpu_ns = 0,
                          initial_finish_wall_ns = 0;
        };
        struct OutputTiming {
            std::uint64_t id = 0;
            Series wall, cpu, finish;
            std::array<OutputFrame, SAMPLES> frames{};
        };
        struct OutsideInterval {
            std::string operation;
            std::uint64_t monitor = 0, start = 0, end = 0, cpu = 0;
        };
        thread_local bool inside_output = false;
        thread_local std::uint64_t output_epoch = 0;
        thread_local unsigned outside_depth = 0;
        bool output_timing_enabled() noexcept {
            static const bool VALUE = [] {
                const auto *env = std::getenv("HYPRIMATE_OUTPUT_TIMING");
                return env && std::strcmp(env, "1") == 0;
            }();
            return VALUE;
        }
        struct State {
            std::array<std::unique_ptr<Row>, ROWS> rows{};
            std::array<std::unique_ptr<Monitor>, MONITORS> monitors{};
            // Bounded on demand: grows only to the concurrent high-water mark;
            // token-0 holes are reused before growing, capped at SAMPLES.
            std::vector<FrameAggregate> frame_aggregates;
            std::array<std::unique_ptr<OutputTiming>, MONITORS> output_timing{};
            std::array<std::uint64_t, 6> output_drops{};
            // Append-only retained intervals, lazily allocated and capped at SAMPLES.
            std::vector<OutsideInterval> outside_intervals;
            std::size_t outside_count = 0;
            std::uint64_t outside_dropped = 0;
            std::uint64_t next_frame_token = 0, dropped_frame_aggregates = 0;
            std::size_t row_count = 0;
            std::uint64_t session_token = 0;
            bool running = false;
            std::uint64_t started = now(), stopped = 0, memory_time = 0;
            std::uint64_t dropped_rows = 0, dropped_monitors = 0, dropped_gpu = 0;
            std::uint64_t disjoint_events = 0, rejected_presentations = 0;
            GpuStatus gpu_status = GpuStatus::NoContext;
            Memory baseline, current;
            std::uint64_t rss_peak = 0;
        };
        // Report-only view: every field state_json reads, and none of the
        // write-only frame scratch (frame aggregates, monitors, token cursor).
        struct ReportSnapshot {
            std::array<const Row *, ROWS> rows{};
            std::array<const OutputTiming *, MONITORS> output_timing{};
            std::vector<OutsideInterval> outside_intervals;
            std::size_t outside_count = 0, row_count = 0;
            std::array<std::uint64_t, 6> output_drops{};
            std::uint64_t session_token = 0, started = 0, stopped = 0;
            std::uint64_t dropped_rows = 0, dropped_monitors = 0, dropped_gpu = 0;
            std::uint64_t dropped_frame_aggregates = 0, disjoint_events = 0,
                          rejected_presentations = 0, outside_dropped = 0;
            GpuStatus gpu_status = GpuStatus::NoContext;
            Memory baseline, current;
            std::uint64_t rss_peak = 0, collector_storage = 0;
        };
        HYPRIMATE_TRACE_LOCKABLE(std::mutex, mutex, "LiveProfiler state");
        std::shared_ptr<State> state;
        std::shared_ptr<const State> retained_state;
        std::shared_ptr<const std::string> stopped_report;
        std::uint64_t stopped_generation = 0;
        // One atomic token publishes both the session identity and enabled bit.
        std::atomic<std::uint64_t> token{0};
        // Fast-path hint; State::memory_time is authoritative under mutex.
        std::atomic<std::uint64_t> last_memory_claim{0};

        template <std::size_t N>
        void copy_name(std::array<char, N> &destination, std::string_view source) noexcept {
            const auto size = std::min(source.size(), N - 1);
            std::copy_n(source.data(), size, destination.data());
            destination[size] = '\0';
        }
        std::size_t row_for(State &data, Key key) noexcept {
            // Refuse ambiguous truncation rather than merging differently named styles.
            if (key.style.size() >= STYLE_CAPACITY || key.operation.size() >= OPERATION_CAPACITY) {
                ++data.dropped_rows;
                return ROWS;
            }
            for (std::size_t i = 0; i < data.row_count; ++i) {
                const auto &row = *data.rows[i];
                if (row.domain == key.domain && key.style == row.style.data() &&
                    key.operation == row.operation.data())
                    return i;
            }
            if (data.row_count == ROWS) {
                ++data.dropped_rows;
                return ROWS;
            }
            // Rows are allocated lazily: an idle session retains none. Allocation happens
            // inside noexcept recording paths, so a failure drops the sample instead of
            // terminating.
            std::unique_ptr<Row> fresh;
            try {
                fresh = std::make_unique<Row>();
            } catch (...) {
                ++data.dropped_rows;
                return ROWS;
            }
            fresh->domain = key.domain;
            copy_name(fresh->style, key.style);
            copy_name(fresh->operation, key.operation);
            const auto index = data.row_count;
            data.rows[index] = std::move(fresh);
            ++data.row_count;
            return index;
        }
        Monitor *monitor_for(State &data, std::uint64_t id) noexcept {
            if (!id) return nullptr;
            for (auto &monitor : data.monitors)
                if (monitor && monitor->id == id) return monitor.get();
            for (auto &monitor : data.monitors) {
                if (monitor) continue;
                std::unique_ptr<Monitor> fresh;
                try {
                    fresh = std::make_unique<Monitor>();
                } catch (...) {
                    ++data.dropped_monitors;
                    return nullptr;
                }
                fresh->id = id;
                monitor = std::move(fresh);
                return monitor.get();
            }
            ++data.dropped_monitors;
            return nullptr;
        }
        FrameAggregate *aggregate_for(State &data, std::uint64_t id) noexcept {
            if (!id) return nullptr;
            for (auto &aggregate : data.frame_aggregates)
                if (aggregate.token == id) return &aggregate;
            return nullptr;
        }
        void finish_aggregate(State &data, FrameAggregate &aggregate) noexcept {
            if (!aggregate.closed || aggregate.active) return;
            auto &row = *data.rows[aggregate.row];
            if (!aggregate.cpu_recorded && aggregate.cpu_valid)
                row.frame_submission_cpu.add(static_cast<double>(aggregate.cpu_ns) / 1e6);
            aggregate.cpu_recorded = true;
            if (aggregate.gpu_pending) return;
            if (aggregate.gpu_queries && aggregate.gpu_valid)
                row.frame_gpu_query_sum.add(static_cast<double>(aggregate.gpu_ns) / 1e6);
            else if (aggregate.gpu_queries)
                ++row.frame_gpu_incomplete;
            aggregate = {};
        }
        void close_aggregates(State &data, std::uint64_t monitor, bool valid) noexcept {
            for (auto &aggregate : data.frame_aggregates) {
                if (!aggregate.token || aggregate.closed || aggregate.monitor != monitor) continue;
                aggregate.closed = true;
                aggregate.cpu_valid &= valid;
                aggregate.gpu_valid &= valid;
                finish_aggregate(data, aggregate);
            }
        }
        bool current(std::uint64_t session) noexcept {
            return (session & 1U) != 0 && session == token.load(std::memory_order_acquire) && state;
        }
        void replace_state_locked(bool running, const Memory &memory) {
            auto next = std::make_shared<State>();
            next->baseline = next->current = memory;
            next->rss_peak = next->current.rss;
            next->memory_time = 0;
            if (!running) next->stopped = next->started;
            const auto nextToken = (token.load(std::memory_order_relaxed) & ~std::uint64_t{1}) + 2;
            next->session_token = nextToken | static_cast<std::uint64_t>(running);
            next->running = running;
            // A fresh generation discards any stopped report. Running generations are
            // the only mutable state; an inactive generation is retained immutably
            // (like a stopped one) so report() never aliases a mutable `state`.
            retained_state.reset();
            stopped_report.reset();
            stopped_generation = 0;
            last_memory_claim.store(0, std::memory_order_relaxed);
            if (running) {
                state = std::move(next);
            } else {
                retained_state = next;
                state.reset();
            }
            token.store(nextToken | static_cast<std::uint64_t>(running), std::memory_order_release);
        }
        std::uint64_t collector_storage_bytes(const State &data) noexcept {
            std::uint64_t bytes = sizeof(State);
            bytes += data.frame_aggregates.capacity() * sizeof(FrameAggregate);
            bytes += data.outside_intervals.capacity() * sizeof(OutsideInterval);
            for (std::size_t i = 0; i < data.row_count; ++i) bytes += sizeof(Row);
            for (const auto &monitor : data.monitors)
                if (monitor) bytes += sizeof(Monitor);
            for (const auto &timing : data.output_timing)
                if (timing) bytes += sizeof(OutputTiming);
            for (std::size_t i = 0; i < data.outside_count; ++i)
                bytes += data.outside_intervals[i].operation.capacity();
            return bytes;
        }
        std::uint64_t report_storage_bytes(const State &data) noexcept {
            return collector_storage_bytes(data);
        }
        std::uint64_t report_storage_bytes(const ReportSnapshot &data) noexcept {
            return data.collector_storage;
        }
        // One report owns this snapshot. It grows outside the recording lock
        // to the sizes observed under the lock on the previous attempt. Once
        // those sizes fit, copying takes no allocation and omits frame scratch.
        struct ReportScratch {
            ReportSnapshot snapshot;
            std::vector<Row> row_storage;
            std::vector<OutputTiming> output_storage;
            std::size_t observed_rows = 0, observed_outputs = 0, observed_outside = 0;
            std::array<std::size_t, SAMPLES> observed_outside_lengths{};

            void observe_locked(const State &source) noexcept {
                observed_rows = source.row_count;
                observed_outputs = 0;
                for (const auto &entry : source.output_timing)
                    if (entry) ++observed_outputs;
                observed_outside = source.outside_count;
                for (std::size_t i = 0; i < observed_outside; ++i)
                    observed_outside_lengths[i] = source.outside_intervals[i].operation.size();
            }
            bool fits_observed() const noexcept {
                if (row_storage.size() < observed_rows ||
                    output_storage.size() < observed_outputs ||
                    snapshot.outside_intervals.size() < observed_outside)
                    return false;
                for (std::size_t i = 0; i < observed_outside; ++i)
                    if (snapshot.outside_intervals[i].operation.capacity() <
                        observed_outside_lengths[i])
                        return false;
                return true;
            }
            void ensure_observed() {
                if (row_storage.size() < observed_rows) row_storage.resize(observed_rows);
                if (output_storage.size() < observed_outputs)
                    output_storage.resize(observed_outputs);
                if (snapshot.outside_intervals.size() < observed_outside)
                    snapshot.outside_intervals.resize(observed_outside);
                for (std::size_t i = 0; i < observed_outside; ++i) {
                    auto &operation = snapshot.outside_intervals[i].operation;
                    if (operation.capacity() < observed_outside_lengths[i])
                        operation.reserve(observed_outside_lengths[i]);
                }
            }
        };
        // Precondition: scratch.fits_observed() held under this same lock
        // acquisition, so every destination is pre-sized (and outside string
        // capacities pre-reserved) and these copies allocate nothing.
        void fill_snapshot_locked(ReportScratch &scratch, State &source) noexcept {
            auto &snapshot = scratch.snapshot;
            snapshot.row_count = source.row_count;
            for (std::size_t i = 0; i < source.row_count; ++i) {
                scratch.row_storage[i] = *source.rows[i];
                snapshot.rows[i] = &scratch.row_storage[i];
            }
            for (std::size_t i = source.row_count; i < ROWS; ++i) snapshot.rows[i] = nullptr;
            std::size_t output = 0;
            for (std::size_t i = 0; i < MONITORS; ++i) {
                snapshot.output_timing[i] = nullptr;
                if (!source.output_timing[i]) continue;
                scratch.output_storage[output] = *source.output_timing[i];
                snapshot.output_timing[i] = &scratch.output_storage[output++];
            }
            for (std::size_t i = 0; i < source.outside_count; ++i)
                snapshot.outside_intervals[i] = source.outside_intervals[i];
            snapshot.outside_count = source.outside_count;
            snapshot.output_drops = source.output_drops;
            snapshot.session_token = source.session_token;
            snapshot.started = source.started;
            snapshot.stopped = source.stopped;
            snapshot.dropped_rows = source.dropped_rows;
            snapshot.dropped_monitors = source.dropped_monitors;
            snapshot.dropped_gpu = source.dropped_gpu;
            snapshot.dropped_frame_aggregates = source.dropped_frame_aggregates;
            snapshot.disjoint_events = source.disjoint_events;
            snapshot.rejected_presentations = source.rejected_presentations;
            snapshot.outside_dropped = source.outside_dropped;
            snapshot.gpu_status = source.gpu_status;
            snapshot.baseline = source.baseline;
            snapshot.current = source.current;
            snapshot.rss_peak = source.rss_peak;
            snapshot.collector_storage = collector_storage_bytes(source);
        }
        void observe_memory(Row &row, const Memory &memory) noexcept {
            if (!memory.valid) return;
            row.rss_min = std::min(row.rss_min, memory.rss);
            row.rss_max = std::max(row.rss_max, memory.rss);
        }
        std::string quoted(std::string_view value) {
            std::string out = "\"";
            for (const unsigned char ch : value) {
                if (ch == '\\' || ch == '"') out += '\\';
                if (ch >= 0x20) out += static_cast<char>(ch);
            }
            out += '"';
            return out;
        }
        void series_json(std::ostream &out, const Series &series) {
            const auto count =
                static_cast<std::size_t>(std::min<std::uint64_t>(series.count, SAMPLES));
            out << "{\"samples\":" << series.count << ",\"retained_samples\":" << count;
            if (count) {
                auto values = series.values;
                std::sort(values.begin(), values.begin() + count);
                const auto percentile = [&](unsigned p) { return values[((count - 1) * p) / 100]; };
                out << ",\"mean_ms\":" << series.total / static_cast<double>(series.count)
                    << ",\"p50_ms\":" << percentile(50) << ",\"p95_ms\":" << percentile(95)
                    << ",\"p99_ms\":" << percentile(99) << ",\"max_ms\":" << series.maximum;
            }
            out << '}';
        }
        template <typename Data>
        std::string state_json_impl(const Data &data) {
            constexpr std::array<std::string_view, 4> gpuStatuses{
                "no_context", "unsupported", "available", "disjoint"};
            std::ostringstream out;
            out.precision(9);
            out << "{\"schema_version\":1,\"enabled\":"
                << (data.session_token & 1U ? "true" : "false")
                << ",\"generation\":" << data.session_token << ",\"elapsed_ms\":"
                << static_cast<double>((data.stopped ? data.stopped : now()) - data.started) / 1e6
                << ",\"retained_samples_per_series\":" << SAMPLES << ",\"gpu_status\":"
                << quoted(gpuStatuses[static_cast<std::size_t>(data.gpu_status)])
                << ",\"gpu_dropped_samples\":" << data.dropped_gpu
                << ",\"dropped_frame_aggregates\":" << data.dropped_frame_aggregates
                << ",\"gpu_disjoint_events\":" << data.disjoint_events
                << ",\"dropped_style_samples\":" << data.dropped_rows
                << ",\"dropped_monitor_samples\":" << data.dropped_monitors
                << ",\"rejected_presentation_events\":" << data.rejected_presentations
                << ",\"output_timing\":{\"enabled\":"
                << (output_timing_enabled() ? "true" : "false")
                << ",\"normal_render_begin_required\":true,\"drops\":{\"preempted\":"
                << data.output_drops[0] << ",\"unmatched\":" << data.output_drops[1]
                << ",\"non_normal\":" << data.output_drops[2]
                << ",\"context\":" << data.output_drops[3] << ",\"clock\":" << data.output_drops[4]
                << ",\"removed\":" << data.output_drops[5] << "},\"monitors\":[";
            bool first_output = true;
            for (const auto &entry : data.output_timing) {
                if (!entry || !entry->id) continue;
                if (!first_output) out << ',';
                first_output = false;
                out << "{\"id\":" << entry->id << ",\"wall\":";
                series_json(out, entry->wall);
                out << ",\"thread_cpu\":";
                series_json(out, entry->cpu);
                out << ",\"terminal_finish_wall\":";
                series_json(out, entry->finish);
                const auto count =
                    static_cast<std::size_t>(std::min<std::uint64_t>(entry->wall.count, SAMPLES));
                auto frames = entry->frames;
                std::sort(frames.begin(), frames.begin() + count, [](const auto &a, const auto &b) {
                    return a.end_monotonic_ns < b.end_monotonic_ns;
                });
                out << ",\"dropped_frames\":" << entry->wall.count - count << ",\"frames\":[";
                for (std::size_t i = 0; i < count; ++i) {
                    if (i) out << ',';
                    const auto &frame = frames[i];
                    out << "{\"end_monotonic_ns\":" << frame.end_monotonic_ns
                        << ",\"wall_ns\":" << frame.wall_ns
                        << ",\"thread_cpu_ns\":" << frame.thread_cpu_ns
                        << ",\"terminal_finish_wall_ns\":" << frame.terminal_finish_wall_ns
                        << ",\"start_monotonic_ns\":" << frame.start_monotonic_ns
                        << ",\"total_wall_ns\":" << frame.total_wall_ns
                        << ",\"total_thread_cpu_ns\":" << frame.total_thread_cpu_ns
                        << ",\"initial_finish_wall_ns\":" << frame.initial_finish_wall_ns << '}';
                }
                out << "]}";
            }
            out << "],\"outside_dropped\":" << data.outside_dropped << ",\"outside_intervals\":[";
            for (std::size_t i = 0; i < data.outside_count; ++i) {
                if (i) out << ',';
                const auto &sample = data.outside_intervals[i];
                out << "{\"monitor\":" << sample.monitor
                    << ",\"operation\":" << quoted(sample.operation)
                    << ",\"start_monotonic_ns\":" << sample.start
                    << ",\"end_monotonic_ns\":" << sample.end
                    << ",\"wall_ns\":" << sample.end - sample.start
                    << ",\"thread_cpu_ns\":" << sample.cpu << '}';
            }
            out << "]}"
                << ",\"notes\":[\"CPU is calling-thread CPU time; wall time includes waits. Scope "
                   "samples are not whole-frame times.\","
                   "\"Frame submission CPU sums explicitly attributed live window draw scopes per "
                   "output frame; it excludes update, worker, capture and other compositor work.\","
                   "\"Output wall_ns retains the legacy post-initial-drain span; total_wall_ns "
                   "additionally includes context acquisition, initial glFinish and context "
                   "restoration. Outside-output event/retirement intervals are reported "
                   "separately, "
                   "never added to percentiles.\","
                   "\"Output timing excludes earlier renderMonitor work including direct scanout, "
                   "and "
                   "later output commit, compositor frame scheduling and presentation. It includes "
                   "other compositor work and is neither full-frame nor GPU-only or "
                   "style-isolated; "
                   "both finishes perturb execution.\","
                   "\"Frame GPU query sums combine non-overlapping attributed query durations, not "
                   "elapsed frame GPU duration; incomplete frames are omitted.\","
                   "\"Percentiles cover the most recent retained samples; means, maxima and counts "
                   "cover the session.\","
                   "\"First draw timestamps are CLOCK_MONOTONIC observations at the style's live "
                   "draw "
                   "receipt boundary, not GPU completion or presentation.\","
                   "\"Presentation cadence is output-wide while a style is drawn, not exact "
                   "per-image "
                   "scanout attribution. Concurrent styles share output observations.\","
                   "\"Untimestamped backend presentations have callback-arrival intervals only; "
                   "those "
                   "are not hardware presentation timestamps.\","
                   "\"GPU capture scopes are inclusive: nested window work inside workspace "
                   "captures "
                   "is charged to the outer workspace scope, with nested samples skipped.\","
                   "\"Late intervals exceed 1.5 refresh periods; missed refreshes are estimates, "
                   "especially with VRR or nested backends.\","
                   "\"RSS and virtual memory belong to the entire compositor. RSS during a style "
                   "is "
                   "correlation, not style-owned heap usage.\","
                   "\"Known resource peaks are lower-bound samples of one animation, not total "
                   "style "
                   "heap, simultaneous instances, or physical VRAM residency.\","
                   "\"GPU results are asynchronous and may be pending at stop; zero samples means "
                   "unmeasured, never zero cost.\"]"
                << ",\"memory\":{\"available\":" << (data.current.valid ? "true" : "false")
                << ",\"baseline_rss_bytes\":" << data.baseline.rss
                << ",\"current_rss_bytes\":" << data.current.rss
                << ",\"peak_sampled_rss_bytes\":" << data.rss_peak << ",\"rss_delta_bytes\":"
                << static_cast<std::int64_t>(data.current.rss) -
                       static_cast<std::int64_t>(data.baseline.rss)
                << ",\"virtual_bytes\":" << data.current.virtual_bytes
                << ",\"collector_storage_bytes\":" << report_storage_bytes(data)
                << ",\"sampling_interval_ms\":250},\"styles\":[";
            for (std::size_t i = 0; i < data.row_count; ++i) {
                if (i) out << ',';
                const auto &row = *data.rows[i];
                const auto domain = row.domain == Domain::Window      ? "window"
                                    : row.domain == Domain::Workspace ? "workspace"
                                                                      : "wallpaper";
                out << "{\"domain\":" << quoted(domain) << ",\"style\":" << quoted(row.style.data())
                    << ",\"operation\":" << quoted(row.operation.data()) << ",\"cpu\":{";
                for (std::size_t p = 0; p < PHASES.size(); ++p) {
                    if (p) out << ',';
                    out << quoted(PHASES[p]) << ":{\"thread_cpu\":";
                    series_json(out, row.cpu[p]);
                    out << ",\"wall\":";
                    series_json(out, row.wall[p]);
                    out << '}';
                }
                out << "},\"gpu\":";
                series_json(out, row.gpu);
                out << ",\"frame_submission_cpu\":";
                series_json(out, row.frame_submission_cpu);
                out << ",\"frame_gpu_query_sum\":";
                series_json(out, row.frame_gpu_query_sum);
                out << ",\"frame_gpu_incomplete\":" << row.frame_gpu_incomplete;
                out << ",\"draw_intervals\":";
                series_json(out, row.draw_intervals);
                out << ",\"presentation_intervals\":";
                series_json(out, row.presentation_intervals);
                out << ",\"presentation_callback_intervals\":";
                series_json(out, row.presentation_callback_intervals);
                out << ",\"drawn_frames\":" << row.draws << ",\"first_draw_monotonic_ns\":";
                if (row.first_draw_monotonic_ns)
                    out << row.first_draw_monotonic_ns;
                else
                    out << "null";
                out << ",\"last_draw_monotonic_ns\":";
                if (row.last_draw_monotonic_ns)
                    out << row.last_draw_monotonic_ns;
                else
                    out << "null";
                out << ",\"presentation_events\":" << row.presentations
                    << ",\"untimestamped_presentation_events\":" << row.untimestamped_presentations
                    << ",\"late_draw_intervals\":" << row.late_draws
                    << ",\"late_presentation_intervals\":" << row.late_presentations
                    << ",\"estimated_missed_refreshes\":" << row.estimated_missed_refreshes
                    << ",\"late_presentations\":[";
                for (std::size_t late = 0; late < row.late_record_count; ++late)
                    out << (late ? "," : "") << "{\"presentation\":" << row.late_records[late].first
                        << ",\"interval_ms\":" << row.late_records[late].second << '}';
                out << ']' << ",\"worker_dropped_seconds\":" << row.worker_dropped_seconds
                    << ",\"worker_overload_events\":" << row.worker_overload_events
                    << ",\"worker_stretch_timeouts\":" << row.worker_stretch_timeouts
                    << ",\"worker_clipped_poses\":" << row.worker_clipped_poses
                    << ",\"memory\":{\"process_rss_observed_min_bytes\":";
                if (row.rss_min == std::numeric_limits<std::uint64_t>::max())
                    out << "null";
                else
                    out << row.rss_min;
                out << ",\"process_rss_observed_max_bytes\":";
                if (row.rss_min == std::numeric_limits<std::uint64_t>::max())
                    out << "null";
                else
                    out << row.rss_max;
                out << ",\"resource_samples\":" << row.resource_samples
                    << ",\"known_cpu_resource_peak_bytes\":" << row.known_cpu_peak
                    << ",\"known_gpu_resource_peak_bytes\":" << row.known_gpu_peak << "}}";
            }
            out << "]}";
            return out.str();
        }
        std::string state_json(const State &data) {
            return state_json_impl(data);
        }
    }  // namespace

    bool enabled() noexcept {
        return (token.load(std::memory_order_acquire) & 1U) != 0;
    }
    std::uint64_t generation() noexcept {
        return token.load(std::memory_order_acquire);
    }

    void start() {
        const auto memory = process_memory();
        const std::lock_guard lock(mutex);
        replace_state_locked(true, memory);
    }
    void stop() noexcept {
        const auto memory = process_memory();
        const auto stamp = now();
        const std::lock_guard lock(mutex);
        if (!enabled() || !state) return;
        const auto stoppedToken = token.load(std::memory_order_relaxed) & ~std::uint64_t{1};
        state->stopped = stamp;
        state->current = memory;
        if (state->current.valid) state->rss_peak = std::max(state->rss_peak, state->current.rss);
        state->session_token = stoppedToken;
        state->running = false;
        // Frame aggregates and monitors are dead once stopped (report reads only
        // rows, output timings, outside intervals and counters; pending GPU
        // completions are generation-gated). Releasing them here is bounded
        // O(SAMPLES + MONITORS), with no sorting or I/O under the lock.
        std::vector<FrameAggregate>{}.swap(state->frame_aggregates);
        for (auto &monitor : state->monitors) monitor.reset();
        try {
            if (state->outside_intervals.capacity() > state->outside_intervals.size())
                state->outside_intervals.shrink_to_fit();
        } catch (...) {
        }
        stopped_report.reset();
        stopped_generation = 0;
        // O(1) ownership transfer, no allocation or copy under the lock: the same
        // State becomes the immutable retained generation. Recording paths are
        // gated on an odd token/`state`, so they cannot mutate it after transfer.
        // Tradeoff: stop stays near-O(1) and never serializes; the retained generation holds
        // exactly the rows/output/outside data the first snapshot must emit and is released
        // when the first report() publishes its cached string (or at the next start()/reset()).
        // Eager serialization here would move percentile sorting and string building onto stop
        // callers, including ones that never poll report().
        retained_state = state;
        state.reset();
        token.store(stoppedToken, std::memory_order_release);
    }
    void reset() {
        const auto memory = process_memory();
        const std::lock_guard lock(mutex);
        // Select running-ness under the lock together with the replacement, not
        // from a stale pre-lock read a concurrent start/stop may have superseded.
        const bool running = (token.load(std::memory_order_relaxed) & 1U) != 0;
        replace_state_locked(running, memory);
    }
    void output_sample(std::uint64_t session,
        std::uint64_t id,
        std::uint64_t wall,
        std::uint64_t cpu,
        std::uint64_t finish,
        std::uint64_t start,
        std::uint64_t total_wall,
        std::uint64_t total_cpu,
        std::uint64_t initial_finish) noexcept {
        const auto stamp = start + total_wall;
        const std::lock_guard lock(mutex);
        if (!current(session) || !id) return;
        OutputTiming *slot = nullptr;
        for (auto &entry : state->output_timing) {
            if (entry && entry->id == id) {
                slot = entry.get();
                break;
            }
            if (!entry && !slot) {
                std::unique_ptr<OutputTiming> fresh;
                try {
                    fresh = std::make_unique<OutputTiming>();
                } catch (...) {
                    ++state->dropped_monitors;
                    return;
                }
                entry = std::move(fresh);
                slot = entry.get();
            }
        }
        if (!slot) {
            ++state->dropped_monitors;
            return;
        }
        slot->id = id;
        slot->frames[slot->wall.count % SAMPLES] = {
            stamp, wall, cpu, finish, start, total_wall, total_cpu, initial_finish};
        slot->wall.add(static_cast<double>(wall) / 1e6);
        slot->cpu.add(static_cast<double>(cpu) / 1e6);
        slot->finish.add(static_cast<double>(finish) / 1e6);
    }
    void output_drop(std::uint64_t session, OutputDrop reason) noexcept {
        const std::lock_guard lock(mutex);
        if (current(session)) ++state->output_drops[static_cast<std::size_t>(reason)];
    }
    void output_interval(bool active) noexcept {
        if (inside_output != active) ++output_epoch;
        inside_output = active;
    }
    OutsideOutputScope::OutsideOutputScope(
        std::uint64_t monitor, std::string_view operation) noexcept
        : m_monitor(monitor) {
        if (!monitor || !enabled() || !output_timing_enabled() || inside_output) return;
        m_counted = true;
        if (outside_depth++ != 0) return;  // Nested: depth tracked, nothing recorded or copied.
        m_session = generation();
        m_epoch = output_epoch;
        m_wall = now();
        m_cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
        // Own the name only for the outermost eligible scope, the sole scope that
        // records: callers may hand over a temporary or a string they mutate later.
        // A plain std::string keeps short names in SSO storage in this scope
        // object: no heap allocation at all (make_shared allocated even for
        // SSO-length names).
        try {
            if (!operation.empty()) m_operation.assign(operation.data(), operation.size());
        } catch (...) {
            m_operation.clear();
            m_session = 0;
        }
    }
    OutsideOutputScope::~OutsideOutputScope() {
        if (!m_counted) return;
        --outside_depth;
        if (!m_session) return;
        const auto wall = now();
        const auto cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
        const std::lock_guard lock(mutex);
        if (!current(m_session)) return;
        if (m_epoch != output_epoch || inside_output || !m_wall || !m_cpu || wall < m_wall ||
            cpu < m_cpu || state->outside_count == SAMPLES) {
            ++state->outside_dropped;
            return;
        }
        try {
            if (state->outside_intervals.size() == state->outside_count)
                state->outside_intervals.emplace_back();
            state->outside_intervals[state->outside_count] = {
                std::move(m_operation), m_monitor, m_wall, wall, cpu - m_cpu};
            ++state->outside_count;
        } catch (...) {
            ++state->outside_dropped;
            return;
        }
    }
    CpuScope::CpuScope(Key key, Phase phase) noexcept : m_key(key), m_phase(phase) {
        m_generation = token.load(std::memory_order_acquire);
        if ((m_generation & 1U) == 0) {
            m_generation = 0;
            return;
        }
        m_wall = now();
        m_cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
    }
    CpuScope::~CpuScope() {
        if (!m_generation || !enabled()) return;
        const auto cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
        const auto wall = now();
        const std::lock_guard lock(mutex);
        if (!current(m_generation)) return;
        const auto index = row_for(*state, m_key);
        if (index == ROWS) return;
        auto &row = *state->rows[index];
        const auto phase = static_cast<std::size_t>(m_phase);
        if (m_cpu && cpu >= m_cpu) row.cpu[phase].add(static_cast<double>(cpu - m_cpu) / 1e6);
        if (m_wall && wall >= m_wall) row.wall[phase].add(static_cast<double>(wall - m_wall) / 1e6);
    }
    FrameScope::FrameScope(Key key, std::uint64_t id) noexcept {
        m_session = generation();
        if (!(m_session & 1U) || !id) return;
        const std::lock_guard lock(mutex);
        if (!current(m_session)) return;
        const auto *monitor = monitor_for(*state, id);
        if (!monitor || !monitor->open) return;
        const auto row = row_for(*state, key);
        if (row == ROWS) return;
        std::size_t empty_index = state->frame_aggregates.size();
        FrameAggregate *found = nullptr;
        for (std::size_t i = 0; i < state->frame_aggregates.size(); ++i) {
            auto &aggregate = state->frame_aggregates[i];
            if (!aggregate.token) {
                if (empty_index == state->frame_aggregates.size()) empty_index = i;
                continue;
            }
            if (!aggregate.closed && aggregate.monitor == id && aggregate.frame == monitor->frame &&
                aggregate.row == row) {
                found = &aggregate;
                break;
            }
        }
        if (!found) {
            FrameAggregate *slot = nullptr;
            if (empty_index < state->frame_aggregates.size()) {
                slot = &state->frame_aggregates[empty_index];
            } else if (state->frame_aggregates.size() < SAMPLES) {
                try {
                    state->frame_aggregates.emplace_back();
                } catch (...) {
                    ++state->dropped_frame_aggregates;
                    return;
                }
                slot = &state->frame_aggregates.back();
            } else {
                ++state->dropped_frame_aggregates;
                return;
            }
            slot->token = ++state->next_frame_token;
            if (!slot->token) slot->token = ++state->next_frame_token;
            slot->monitor = id;
            slot->frame = monitor->frame;
            slot->row = row;
            found = slot;
        }
        ++found->active;
        m_token = found->token;
        m_cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
    }
    FrameScope::~FrameScope() {
        if (!m_token) return;
        const auto cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
        const std::lock_guard lock(mutex);
        if (!current(m_session)) return;
        auto *aggregate = aggregate_for(*state, m_token);
        if (!aggregate) return;
        if (m_cpu && cpu >= m_cpu)
            aggregate->cpu_ns += cpu - m_cpu;
        else
            aggregate->cpu_valid = false;
        --aggregate->active;
        finish_aggregate(*state, *aggregate);
    }
    void frame_gpu_begin(std::uint64_t id, std::uint64_t session) noexcept {
        if (!id) return;
        const std::lock_guard lock(mutex);
        if (!current(session)) return;
        if (auto *aggregate = aggregate_for(*state, id)) {
            ++aggregate->gpu_queries;
            ++aggregate->gpu_pending;
        }
    }
    void frame_gpu_finish(
        std::uint64_t id, std::uint64_t session, bool valid, std::uint64_t elapsed_ns) noexcept {
        if (!id) return;
        const std::lock_guard lock(mutex);
        if (!current(session)) return;
        auto *aggregate = aggregate_for(*state, id);
        if (!aggregate || !aggregate->gpu_pending) return;
        aggregate->gpu_valid &= valid;
        if (valid) aggregate->gpu_ns += elapsed_ns;
        --aggregate->gpu_pending;
        finish_aggregate(*state, *aggregate);
    }
    void frame_begin(std::uint64_t id, double refresh_hz) noexcept {
        if (!enabled()) return;
        const std::lock_guard lock(mutex);
        if (!enabled() || !state) return;
        auto *monitor = monitor_for(*state, id);
        if (!monitor) return;
        if (monitor->open) close_aggregates(*state, id, false);
        ++monitor->frame;
        monitor->drawn.reset();
        monitor->open = true;
        monitor->refresh = std::isfinite(refresh_hz) && refresh_hz > 0 ? refresh_hz : 0;
    }
    void frame_end(std::uint64_t id) noexcept {
        if (!enabled()) return;
        const std::lock_guard lock(mutex);
        if (!enabled() || !state) return;
        auto *monitor = monitor_for(*state, id);
        if (!monitor) return;
        close_aggregates(*state, id, true);
        monitor->submitted = monitor->drawn;
        monitor->pending_presentation = true;
        monitor->open = false;
    }
    void touch(Key key, std::uint64_t id) noexcept {
        const auto session = generation();
        if (!(session & 1U)) return;
        const auto stamp = now();
        const std::lock_guard lock(mutex);
        if (!current(session)) return;
        const auto index = row_for(*state, key);
        auto *monitor = monitor_for(*state, id);
        if (index == ROWS || !monitor || !monitor->open || monitor->drawn[index]) return;
        auto &row = *state->rows[index];
        ++row.draws;
        if (row.draws == 1)
            row.first_draw_monotonic_ns = stamp;
        else if (stamp && row.first_draw_monotonic_ns)
            row.first_draw_monotonic_ns = std::min(row.first_draw_monotonic_ns, stamp);
        row.last_draw_monotonic_ns = std::max(row.last_draw_monotonic_ns, stamp);
        if (monitor->draw_frame[index] && monitor->draw_frame[index] + 1 == monitor->frame &&
            stamp > monitor->draw_time[index]) {
            const double interval = static_cast<double>(stamp - monitor->draw_time[index]) / 1e6;
            row.draw_intervals.add(interval);
            if (monitor->refresh > 0 && interval > 1500.0 / monitor->refresh) ++row.late_draws;
        }
        monitor->draw_time[index] = stamp;
        monitor->draw_frame[index] = monitor->frame;
        monitor->drawn.set(index);
    }
    void present(
        std::uint64_t id, std::uint64_t stamp, bool presented, double refresh_hz) noexcept {
        if (!enabled()) return;
        const auto arrival = now();
        const std::lock_guard lock(mutex);
        if (!enabled() || !state) return;
        auto *monitor = monitor_for(*state, id);
        if (!monitor) return;
        // Consume the execution-time frame association once. Direct-scanout or other
        // later output events must not keep inheriting the last animation's styles.
        const auto mask = monitor->pending_presentation ? monitor->submitted : std::bitset<ROWS>{};
        monitor->pending_presentation = false;
        if (!presented) {
            ++state->rejected_presentations;
            monitor->previous_present.reset();
            monitor->previous_callback.reset();
            monitor->present_time = monitor->callback_time = 0;
            return;
        }
        const double interval = monitor->present_time && stamp > monitor->present_time
                                    ? static_cast<double>(stamp - monitor->present_time) / 1e6
                                    : 0;
        const double callbackInterval =
            monitor->callback_time && arrival > monitor->callback_time
                ? static_cast<double>(arrival - monitor->callback_time) / 1e6
                : 0;
        const double hz =
            std::isfinite(refresh_hz) && refresh_hz > 0 ? refresh_hz : monitor->refresh;
        for (std::size_t i = 0; i < state->row_count; ++i) {
            if (!mask[i]) continue;
            auto &row = *state->rows[i];
            ++row.presentations;
            if (!stamp) ++row.untimestamped_presentations;
            if (callbackInterval > 0 && monitor->previous_callback[i])
                row.presentation_callback_intervals.add(callbackInterval);
            if (interval <= 0 || !monitor->previous_present[i]) continue;
            row.presentation_intervals.add(interval);
            if (hz > 0 && interval > 1500.0 / hz) {
                ++row.late_presentations;
                if (row.late_record_count < Row::LATE_RECORDS)
                    row.late_records[row.late_record_count++] = {row.presentations, interval};
                row.estimated_missed_refreshes += static_cast<std::uint64_t>(
                    std::max(0.0, std::round(interval * hz / 1000.0) - 1.0));
            }
        }
        monitor->present_time = stamp;
        monitor->callback_time = arrival;
        monitor->previous_present = stamp ? mask : std::bitset<ROWS>{};
        monitor->previous_callback = mask;
    }
    void remove_monitor(std::uint64_t id) noexcept {
        const std::lock_guard lock(mutex);
        if (!enabled()) return;
        if (!state) return;
        close_aggregates(*state, id, false);
        for (auto &monitor : state->monitors)
            if (monitor && monitor->id == id) monitor.reset();
    }
    void sample_memory(std::uint64_t id) noexcept {
        const auto session = generation();
        if (!(session & 1U)) return;
        const auto stamp = now();
        if (!stamp) return;
        const auto recent = [stamp](std::uint64_t prior) {
            return prior && (stamp < prior || stamp - prior < MEMORY_INTERVAL);
        };
        if (recent(last_memory_claim.load(std::memory_order_relaxed))) return;
        {
            const std::lock_guard lock(mutex);
            if (!current(session) || recent(state->memory_time)) return;
            state->memory_time = stamp;
            last_memory_claim.store(stamp, std::memory_order_relaxed);
        }

        const auto sampled = process_memory();
        const std::lock_guard lock(mutex);
        if (!current(session) || state->memory_time != stamp) return;
        state->current = sampled;
        if (!state->current.valid) return;
        state->rss_peak = std::max(state->rss_peak, state->current.rss);
        // Only the output that triggered this observation contributes attribution.
        // Other outputs' retained masks may describe effects that ended long ago.
        for (const auto &monitor : state->monitors) {
            if (!monitor || monitor->id != id || !id) continue;
            for (std::size_t i = 0; i < state->row_count; ++i)
                if (monitor->drawn[i]) observe_memory(*state->rows[i], state->current);
        }
    }
    void resource_sample(Key key, std::uint64_t cpu_bytes, std::uint64_t gpu_bytes) noexcept {
        resource_sample(key, cpu_bytes, gpu_bytes, token.load(std::memory_order_acquire));
    }
    void resource_sample(
        Key key, std::uint64_t cpu_bytes, std::uint64_t gpu_bytes, std::uint64_t session) noexcept {
        if ((session & 1U) == 0) return;
        const std::lock_guard lock(mutex);
        if (!current(session)) return;
        const auto index = row_for(*state, key);
        if (index == ROWS) return;
        auto &row = *state->rows[index];
        row.known_cpu_peak = std::max(row.known_cpu_peak, cpu_bytes);
        row.known_gpu_peak = std::max(row.known_gpu_peak, gpu_bytes);
        ++row.resource_samples;
    }
    void worker_overload(Key key,
        double dropped_seconds,
        std::uint64_t overload_events,
        std::uint64_t stretch_timeouts,
        std::uint64_t clipped_poses) noexcept {
        if (!std::isfinite(dropped_seconds) || dropped_seconds < 0) return;
        if (!enabled() || (!overload_events && !stretch_timeouts && !clipped_poses)) return;
        const std::lock_guard lock(mutex);
        if (!enabled() || !state) return;
        const auto index = row_for(*state, key);
        if (index == ROWS) return;
        auto &row = *state->rows[index];
        row.worker_dropped_seconds += dropped_seconds;
        row.worker_overload_events += overload_events;
        row.worker_stretch_timeouts += stretch_timeouts;
        row.worker_clipped_poses += clipped_poses;
    }
    void gpu_sample(Key key, std::uint64_t session, std::uint64_t elapsed_ns) noexcept {
        if (!enabled()) return;
        const std::lock_guard lock(mutex);
        if (!current(session)) return;
        const auto index = row_for(*state, key);
        if (index != ROWS) state->rows[index]->gpu.add(static_cast<double>(elapsed_ns) / 1e6);
    }
    void gpu_dropped(std::uint64_t session) noexcept {
        if (!enabled()) return;
        const std::lock_guard lock(mutex);
        if (current(session)) ++state->dropped_gpu;
    }
    void gpu_status(std::uint64_t session, GpuStatus status) noexcept {
        if (!enabled()) return;
        const std::lock_guard lock(mutex);
        if (!current(session)) return;
        state->gpu_status = status;
        if (status == GpuStatus::Disjoint) ++state->disjoint_events;
    }
    std::string report() {
        const Memory memory = enabled() ? process_memory() : Memory{};
        std::shared_ptr<const State> stopped_source;
        std::shared_ptr<const std::string> cached;
        std::uint64_t selected_generation = 0;
        bool captured = false;
        ReportScratch scratch;
        // Select and copy one coherent generation under the recording lock.
        // When the scratch is too small, observe what is needed, grow out of
        // lock and reselect. Bound retries if recording or restarts keep
        // outrunning snapshot preparation.
        // Within a generation, a failed fit requires at least one append
        // to a bounded collector, so ordinary concurrent growth cannot
        // exhaust this bound. Repeated generation changes can.
        constexpr std::size_t attempts = ROWS + MONITORS + SAMPLES + 1;
        for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
            {
                const std::lock_guard lock(mutex);
                selected_generation = token.load(std::memory_order_relaxed);
                if (!(selected_generation & 1U)) {
                    if (stopped_generation == selected_generation && stopped_report)
                        cached = stopped_report;
                    else if (retained_state && retained_state->session_token == selected_generation)
                        stopped_source = retained_state;
                    break;
                }
                if (memory.valid) {
                    state->current = memory;
                    state->rss_peak = std::max(state->rss_peak, memory.rss);
                }
                scratch.observe_locked(*state);
                if (scratch.fits_observed()) {
                    fill_snapshot_locked(scratch, *state);
                    captured = true;
                    break;
                }
            }
            if (attempt + 1 == attempts) break;
            try {
                scratch.ensure_observed();
            } catch (...) {
                break;
            }
        }
        // Both the active snapshot and the stopped collector are immutable to
        // recording here. Copying a cached report also needs no recording lock.
        try {
            if (cached) return *cached;
            if (captured) return state_json_impl(scratch.snapshot);
            if (stopped_source) {
                const auto computed =
                    std::make_shared<const std::string>(state_json(*stopped_source));
                {
                    const std::lock_guard lock(mutex);
                    if (token.load(std::memory_order_relaxed) == selected_generation &&
                        retained_state == stopped_source) {
                        stopped_report = computed;
                        stopped_generation = selected_generation;
                        retained_state.reset();
                    }
                }
                return *computed;
            }
        } catch (...) {
        }
        return (selected_generation & 1U)
                   ? "{\"schema_version\":1,\"enabled\":true,\"styles\":[]}"
                   : "{\"schema_version\":1,\"enabled\":false,\"styles\":[]}";
    }
}  // namespace hyprimate::perf
