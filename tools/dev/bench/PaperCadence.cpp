// Pace the shipped Paper worker without raster, driver or display timing.
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "shader/GlesWorkerAdvance.hpp"
#include "shader/PackageWasm.hpp"
#include "wasm/WindowWorker.hpp"

namespace {
    namespace s = hyprimate::shader;
    namespace w = hyprimate::wasm;
    using Clock = std::chrono::steady_clock;
    using Seconds = std::chrono::duration<double>;
    using Milliseconds = std::chrono::duration<double, std::milli>;
    using Backlog = s::gles_detail::WorkerAdvanceBacklog;
    using Offer = w::WindowWorkerPool::Offer;

    constexpr std::array RATES{60U, 120U, 144U};
    constexpr std::array COUNTS{1U, 4U};
    constexpr std::array EVENTS{HyprimateClose, HyprimateOpen};
    constexpr std::size_t PREPARE_BATCH = 24, ADVANCE_BATCH = 12;

    double p95(std::vector<double> &samples) {
        if (samples.empty()) return 0;
        std::ranges::sort(samples);
        return samples[(samples.size() - 1) * 95 / 100];
    }

    bool parse_choice(std::string_view arg, std::span<const unsigned> choices, unsigned &value) {
        const auto [end, error] = std::from_chars(arg.data(), arg.data() + arg.size(), value);
        return error == std::errc{} && end == arg.data() + arg.size() &&
               std::ranges::find(choices, value) != choices.end();
    }

    struct Sample {
        w::WindowWorkerPool::Lease lease;
        HyprimateWindowObservationV1 observation{};
        Backlog backlog;
        std::uint64_t submitted{}, seen{}, published{};
        unsigned poses{};
        bool preparing{};
        double first_ms{}, first_gap_ms{}, finish_ms{}, last_ms{};
        std::vector<double> gaps;

        void start(unsigned index, std::uint32_t event, double duration) {
            observation.tick = 1;
            observation.acquisition_seed = observation.event_seed = 441 + index;
            observation.event = event;
            observation.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
            observation.phase = HyprimateWindowProject;
            observation.flags = HyprimateWindowEventEntry;
            preparing = event == HyprimateOpen;
            observation.flags |= preparing ? HyprimateWindowOpenEnabled : HyprimateWindowDying;
            observation.scale = 1;
            observation.requested_duration_s = duration;
            constexpr std::array<double, 4> body{100, 100, 1280, 720};
            constexpr std::array<double, 4> capture{0, 0, 1280, 720};
            constexpr std::array<double, 4> screen{0, 0, 1920, 1080};
            std::ranges::copy(body, observation.body);
            std::ranges::copy(body, observation.goal_body);
            std::ranges::copy(capture, observation.capture);
            std::ranges::copy(capture, observation.rest_capture);
            std::ranges::copy(screen, observation.screen);
            std::ranges::copy(screen, observation.work_area);
            if (lease.offer({.op = HyprimateWindowWorkerBegin,
                    .reserved = 0,
                    .serial = 1,
                    .advance_s = 0,
                    .observation = observation}) != Offer::Accepted)
                throw std::runtime_error("worker rejected BEGIN");
            submitted = 1;
            observation.flags &= ~HyprimateWindowEventEntry;
        }

        void tick(double elapsed,
            double delta,
            std::size_t index_output,
            bool pipelined,
            bool open_previews) {
            if (lease.failed())
                throw std::runtime_error(
                    "worker execution failed for " +
                    std::string(observation.event == HyprimateOpen ? "Open" : "Close") +
                    " event_seed=" + std::to_string(observation.event_seed));
            const auto time = Milliseconds(Seconds(elapsed)).count();
            ++observation.tick;
            observation.sample_s = delta;
            observation.event_elapsed_s = elapsed;
            if (auto pin = lease.select(lease.sample_ready()); pin && pin.serial() > seen) {
                seen = pin.serial();
                if (pin.status() == w::WorkerStatus::Complete) {
                    finish_ms = time;
                    lease.cancel();
                    return;
                }
                if (pin.packet().pose.progress == 1) preparing = false;
                if (!pin.output(index_output).empty()) {
                    // Consume the packet at the worker boundary: no owner raster or scene receipt.
                    lease.acknowledge(seen);
                    if (poses++ == 0)
                        first_ms = time;
                    else {
                        if (poses == 2) first_gap_ms = time - last_ms;
                        gaps.push_back(time - last_ms);
                    }
                    last_ms = time;
                }
            }
            (void)backlog.observe(delta);
            // Keep BEGIN and zero-time Open preparation serialized in both modes. The
            // pipelined comparison lets the pool's normal credit limits gate active batches.
            if (seen < submitted && (!pipelined || preparing || seen == 0)) return;
            std::array<HyprimateWindowWorkerJobV1, PREPARE_BATCH> jobs;
            std::size_t count = 0;
            auto remaining = backlog.seconds;
            while (preparing ? count < PREPARE_BATCH
                             : count < ADVANCE_BATCH && remaining >= Backlog::SLICE) {
                const double advance = preparing ? 0 : Backlog::SLICE;
                jobs[count] = {.op = HyprimateWindowWorkerAdvance,
                    .reserved = 0,
                    .serial = submitted + count + 1,
                    .advance_s = advance,
                    .observation = observation};
                ++count;
                remaining -= advance;
            }
            if (!count) return;
            // Match the host: while a published Open batch is outstanding, later batches
            // only integrate.
            const bool publish = observation.event != HyprimateOpen || seen >= published;
            const auto offered = lease.offer_batch({jobs.data(), count},
                {},
                publish,
                open_previews && observation.event == HyprimateOpen && !preparing);
            // A terminal packet may have published after our cutoff.
            if (offered.result == Offer::Retired) return;
            if (offered.result != Offer::Accepted && offered.result != Offer::Full &&
                offered.result != Offer::AdvanceLimit)
                throw std::runtime_error("worker rejected ADVANCE");
            submitted += offered.accepted;
            if (publish && offered.accepted) published = submitted;
            if (!preparing) backlog.accepted(offered.accepted * Backlog::SLICE);
        }
    };

    void measure(w::WindowWorkerPool &pool,
        const s::Package &package,
        const s::PreparedPackageWasm &prepared,
        std::span<const w::WorkerOutputSpec> specs,
        std::size_t index_output,
        unsigned hz,
        unsigned count,
        std::uint32_t event,
        bool pipelined,
        bool open_previews) {
        const auto event_name = event == HyprimateOpen ? "open" : "close";
        const auto duration_ms = event == HyprimateOpen ? 600 : 500;
        const auto values = s::parameter_values(package,
            "{\"fold_density\":1,\"simulation_quality\":1,\"duration_ms\":" +
                std::to_string(duration_ms) + "}");
        if (!values) throw std::runtime_error(values.error());
        std::array<HyprimateParameterV1, w::WINDOW_WORKER_MAX_PARAMETERS> parameters;
        std::ranges::transform(*values, parameters.begin(), s::encode_window_parameter);
        const auto &profile = *package.window_lifecycle;
        const auto handoff_bytes = profile.handoff_bytes.value_or(0);
        const auto fuel = profile.worker_fuel_per_quantum.value_or(
            profile.fuel_per_quantum.value_or(w::FUEL_PER_TICK));

        std::vector<Sample> windows(count);
        std::vector<double> submission;
        for (auto &window : windows) window.gaps.reserve(10 * hz);
        submission.reserve(10 * hz);
        const auto started = Clock::now();
        for (unsigned index = 0; index < count; ++index) {
            auto lease = pool.admit(prepared.module,
                {parameters.data(), values->size()},
                specs,
                fuel,
                handoff_bytes,
                {},
                profile.continue_open_to_close,
                0,
                profile.presentation_checkpoints && handoff_bytes);
            if (!lease) throw std::runtime_error(std::string(lease.error()));
            if (profile.presentation_checkpoints) lease->set_presentation_serials(0, 0, 0);
            windows[index].lease = std::move(*lease);
            windows[index].start(index, event, duration_ms / 1000.0);
        }

        const auto period = std::chrono::duration_cast<Clock::duration>(Seconds(1.0 / hz));
        auto last = started;
        auto next = started + period;
        unsigned active = count;
        while (active > 0) {
            std::this_thread::sleep_until(next);
            const auto now = Clock::now();
            const auto elapsed = Seconds(now - started);
            const auto delta = Seconds(now - last);
            last = now;
            active = 0;
            for (auto &window : windows) {
                if (!window.lease) continue;
                window.tick(elapsed.count(), delta.count(), index_output, pipelined, open_previews);
                active += bool(window.lease);
            }
            submission.push_back(Milliseconds(Clock::now() - now).count());
            if (elapsed.count() >= 10) break;
            // Skip missed samples instead of polling several times after a scheduler hitch.
            next += period;
            if (next <= now) next = now + period;
        }

        const auto submission_p95 = p95(submission);
        bool passed = true;
        for (unsigned index = 0; index < count; ++index) {
            auto &window = windows[index];
            const auto gap_p95 = p95(window.gaps);
            std::printf("%s,%u,%u,%u,%u,%.2f,%.2f,%.2f,%.2f,%.3f,%.2f\n",
                event_name,
                hz,
                count,
                index,
                window.poses,
                window.first_ms,
                window.finish_ms,
                gap_p95,
                window.gaps.empty() ? 0 : window.gaps.back(),
                submission_p95,
                window.first_gap_ms);
            passed &= window.poses > 1 && window.finish_ms > 0;
        }
        std::fflush(stdout);
        if (!passed)
            throw std::runtime_error(std::string(event_name) + " at " + std::to_string(hz) +
                                     " Hz with " + std::to_string(count) +
                                     " window(s) did not publish multiple poses and complete");
    }
}  // namespace

int main(int argc, char **argv) try {
    bool pipelined = false, open_previews = false;
    while (argc > 1) {
        const std::string_view flag = argv[argc - 1];
        if (flag == "--pipelined" && !pipelined)
            pipelined = true;
        else if (flag == "--open-previews" && !open_previews)
            open_previews = true;
        else
            break;
        --argc;
    }
    unsigned hz_filter = 0, count_filter = 0;
    if ((argc != 2 && argc != 4) ||
        (argc == 4 && (!parse_choice(argv[2], RATES, hz_filter) ||
                          !parse_choice(argv[3], COUNTS, count_filter)))) {
        std::fprintf(stderr,
            "usage: %s effect.json [60|120|144 1|4] [--pipelined] [--open-previews]\n",
            argv[0]);
        return 2;
    }
    const auto package = s::load_package(argv[1]);
    if (!package) throw std::runtime_error(package.error());
    if (!package->window_lifecycle || package->window_lifecycle->worker_version != 3 ||
        !package->supports(s::Event::Open) || !package->supports(s::Event::Close))
        throw std::runtime_error("expected the Paper Crumple Open/Close worker package");
    const auto prepared = s::prepare_package_wasm(*package);
    if (!prepared) throw std::runtime_error(prepared.error());
    if (!prepared->module) throw std::runtime_error("Paper package has no worker module");

    std::array<w::WorkerOutputSpec, w::WORKER_MAX_OUTPUTS> outputs;
    const std::span<const w::WorkerOutputSpec> specs(
        outputs.data(), s::window_worker_output_specs(*package, outputs));
    const auto indexed = std::ranges::find_if(
        specs, [](const auto &output) { return output.format != w::WorkerOutputFormat::F32; });
    if (indexed == specs.end()) throw std::runtime_error("Paper worker has no index stream");

    w::WindowWorkerPool pool;
    std::puts(
        "event,hz,windows,index,poses,first_ms,finish_ms,p95_pose_gap_ms,max_pose_gap_ms,"
        "submit_collect_p95_ms,first_pose_gap_ms");
    for (const auto hz : RATES) {
        if (hz_filter && hz != hz_filter) continue;
        for (const auto count : COUNTS) {
            if (count_filter && count != count_filter) continue;
            for (const auto event : EVENTS)
                measure(pool,
                    *package,
                    *prepared,
                    specs,
                    indexed - specs.begin(),
                    hz,
                    count,
                    event,
                    pipelined,
                    open_previews);
        }
    }
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "Paper cadence: %s\n", error.what());
    return 1;
}
