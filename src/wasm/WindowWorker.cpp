#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <new>
#include <thread>
#include <utility>
#include <vector>

#include "diagnostics/WorkerReceiptMarker.hpp"
#include "shared/ScopeExit.hpp"
#include "shared/Trace.hpp"
#include "wasm/WindowWorker.hpp"
#include "wasm/WindowWorkerTiming.hpp"
#include "window/PublicationReceipt.hpp"

#ifdef HYPRIMATE_WORKER_WITNESS_HOLD
#include <string>
#endif

namespace hyprimate::wasm {
    namespace {
        constexpr std::size_t INPUT_COUNT = 32, OUTPUT_COUNT = 4, MAX_RUNS = 16;
        constexpr double MAX_QUEUED_SECONDS = 0.05;
        constexpr double TIME_UNITS_PER_SECOND = 0x1p64;
        constexpr auto MAX_QUEUED_TIME =
            static_cast<std::uint64_t>(MAX_QUEUED_SECONDS * TIME_UNITS_PER_SECOND);
        constexpr auto START_SPACING = std::chrono::nanoseconds{2'083'334};
        std::atomic<unsigned> staging_reservations{};

#ifdef HYPRIMATE_WORKER_WITNESS_HOLD
        // Private integration witness: never compiled into ordinary builds.
        std::atomic_flag witnessHeld = ATOMIC_FLAG_INIT;

        bool hold_witness_at(const char *prefix,
            std::uint64_t token,
            std::uint64_t serial,
            std::uint64_t correlation,
            const std::atomic<bool> &revoked,
            const std::atomic<bool> &stopping) {
            if (!prefix || !*prefix || witnessHeld.test_and_set(std::memory_order_relaxed))
                return true;
            const std::string held = std::string(prefix) + ".held";
            const std::string temporary = held + ".tmp";
            const std::string release = std::string(prefix) + ".release";
            auto *file = std::fopen(temporary.c_str(), "w");
            if (!file) {
                std::fprintf(stderr,
                    "[hyprimate] worker-witness hold-file-error source_token=%llu serial=%llu "
                    "correlation=%llu\n",
                    static_cast<unsigned long long>(token),
                    static_cast<unsigned long long>(serial),
                    static_cast<unsigned long long>(correlation));
                return true;
            }
            const int written = std::fprintf(file,
                "source_token=%llu serial=%llu correlation=%llu\n",
                static_cast<unsigned long long>(token),
                static_cast<unsigned long long>(serial),
                static_cast<unsigned long long>(correlation));
            const int closed = std::fclose(file);
            if (written < 0 || closed != 0 || std::rename(temporary.c_str(), held.c_str()) != 0) {
                std::remove(temporary.c_str());
                std::fprintf(stderr,
                    "[hyprimate] worker-witness hold-file-error source_token=%llu serial=%llu "
                    "correlation=%llu\n",
                    static_cast<unsigned long long>(token),
                    static_cast<unsigned long long>(serial),
                    static_cast<unsigned long long>(correlation));
                return true;
            }
            std::fprintf(stderr,
                "[hyprimate] worker-witness held source_token=%llu serial=%llu correlation=%llu\n",
                static_cast<unsigned long long>(token),
                static_cast<unsigned long long>(serial),
                static_cast<unsigned long long>(correlation));
            bool cancelled = false;
            for (;;) {
                if (revoked.load(std::memory_order_acquire) ||
                    stopping.load(std::memory_order_acquire)) {
                    cancelled = true;
                    break;
                }
                if (auto *signal = std::fopen(release.c_str(), "r")) {
                    std::fclose(signal);
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            std::fprintf(stderr,
                "[hyprimate] worker-witness %s source_token=%llu serial=%llu correlation=%llu\n",
                cancelled ? "cancelled" : "released",
                static_cast<unsigned long long>(token),
                static_cast<unsigned long long>(serial),
                static_cast<unsigned long long>(correlation));
            return !cancelled;
        }

        bool hold_witness(std::uint64_t token,
            std::uint64_t serial,
            std::uint64_t correlation,
            const std::atomic<bool> &revoked,
            const std::atomic<bool> &stopping) {
            if (!token || !correlation) return true;
            return hold_witness_at(std::getenv("HYPRIMATE_WORKER_WITNESS_HOLD"),
                token,
                serial,
                correlation,
                revoked,
                stopping);
        }

        // A fresh Close packet can legitimately carry source_token=correlation=0;
        // the shared one-shot flag still admits only the first hold of either kind.
        bool hold_close_witness(std::uint64_t token,
            std::uint64_t serial,
            std::uint64_t correlation,
            const std::atomic<bool> &revoked,
            const std::atomic<bool> &stopping) {
            return hold_witness_at(std::getenv("HYPRIMATE_CLOSE_WORKER_WITNESS_HOLD"),
                token,
                serial,
                correlation,
                revoked,
                stopping);
        }
#endif

        bool reserve_staging() noexcept {
            auto count = staging_reservations.load(std::memory_order_relaxed);
            while (count < MAX_RUNS) {
                if (staging_reservations.compare_exchange_weak(
                        count, count + 1, std::memory_order_relaxed, std::memory_order_relaxed))
                    return true;
            }
            return false;
        }

        using Payload = std::array<std::byte, WORKER_MAX_PAYLOAD_BYTES>;
        struct OutputStorage {
            // Only the ranges sealed in a Ready packet are initialized and visible.
            std::array<Payload, OUTPUT_COUNT> payloads;
        };
        struct Sidebands {
            std::array<std::array<std::vector<std::byte>, WORKER_MAX_CONTINUATIONS>, OUTPUT_COUNT>
                buffers;
        };

        struct StagingLimit {};
        template <class T>
        struct StagingAllocator {
            using value_type = T;
            StagingAllocator() = default;
            template <class U>
            StagingAllocator(const StagingAllocator<U> &) noexcept {
            }
            template <class U>
            bool operator==(const StagingAllocator<U> &) const noexcept {
                return true;
            }

            T *allocate(std::size_t n) {
                // allocate_shared rebinds T to its combined Run and control block.
                // Leave room for the shared wake and allocation overhead as well.
                constexpr auto metadataBudget =
                    WINDOW_WORKER_STAGING_BYTES - sizeof(OutputStorage) -
                    WINDOW_WORKER_FIBER_STACK_BYTES - WINDOW_WORKER_ADAPTER_BYTES - 1024;
                static_assert(sizeof(T) <= metadataBudget,
                    "worker mailbox exceeds its reserved staging envelope");
                if (n > metadataBudget / sizeof(T)) throw std::bad_alloc{};
                if (!reserve_staging()) throw StagingLimit{};
                try {
                    return std::allocator<T>{}.allocate(n);
                } catch (...) {
                    staging_reservations.fetch_sub(1, std::memory_order_relaxed);
                    throw;
                }
            }
            void deallocate(T *ptr, std::size_t n) noexcept {
                std::allocator<T>{}.deallocate(ptr, n);
                staging_reservations.fetch_sub(1, std::memory_order_relaxed);
            }
        };

        struct Wake {
            std::atomic<std::uint64_t> generation{};
            HYPRIMATE_TRACE_LOCKABLE(std::mutex, mutex, "Wasmtime worker wake");
            HYPRIMATE_TRACE_CONDITION_VARIABLE(changed);

            void notify() noexcept {
                {
                    // Order the update against entering the wait, even when
                    // a notification arrives between the scan and the wait.
                    const std::lock_guard lock(mutex);
                    generation.fetch_add(1, std::memory_order_release);
                }
                changed.notify_one();
            }

            void wait(
                std::uint64_t observed, std::chrono::steady_clock::time_point deadline) noexcept {
                std::unique_lock lock(mutex);
                const auto notified = [&] {
                    return generation.load(std::memory_order_acquire) != observed;
                };
                if (deadline == std::chrono::steady_clock::time_point{})
                    changed.wait(lock, notified);
                else
                    changed.wait_until(lock, deadline, notified);
            }
        };

        std::uint64_t charge(double seconds) noexcept {
            // Binary horizons wrap at one second, so subtraction stays exact
            // indefinitely. Round only sub-2^-64 fractions up; even 32 roundings
            // add less than two attoseconds and three nominal 60 Hz jobs fit.
            const double scaled = seconds * TIME_UNITS_PER_SECOND;
            const auto units = static_cast<std::uint64_t>(scaled);
            return units + (static_cast<double>(units) < scaled);
        }
    }  // namespace

    struct WindowWorkerPool::Run {
        enum class SlotState : unsigned char { Free, Writing, Ready };
        enum class Status : unsigned char { Active, Paused, Complete, Fault };
        struct Input {
            HyprimateWindowWorkerJobV1 job{};
            std::uint64_t advance_total{};
            WorkerSourceReservation source{};
            bool publish = true;
            // Upgraded to publish by the lane if no owner draw is pending when it starts.
            bool preview{};
#ifdef HYPRIMATE_WORKER_TIMING_TRACE
            std::chrono::steady_clock::time_point queued_at{};
#endif
        };
        struct Slot {
            std::atomic<SlotState> state{SlotState::Free};
            WorkerPacket packet{};
            std::uint64_t sequence{}, serial{};
            WorkerStatus status{WorkerStatus::Pose};
            unsigned pins{};  // Consumer thread only.
        };
        static_assert(sizeof(Slot) + sizeof(Payload) <= WORKER_MAX_PACKET_BYTES);

        explicit Run(
            std::shared_ptr<const Module> m, StoreReservation &&credit, std::shared_ptr<Wake> w)
            : module(std::move(m)), reservation(std::move(credit)), wake(std::move(w)) {
        }
        std::shared_ptr<const Module> module;
        StoreReservation reservation;
        std::shared_ptr<Wake> wake;
        std::unique_ptr<Instance> instance;  // Constructed and destroyed only on the lane.
        std::unique_ptr<OutputStorage> storage;  // Allocated once on the lane; retained by pins.
        std::array<HyprimateParameterV1, WINDOW_WORKER_MAX_PARAMETERS> parameters{};
        std::array<WorkerOutputSpec, WORKER_MAX_OUTPUTS> specs{};
        std::unique_ptr<Sidebands> sidebands;
        std::array<WorkerContinuationSpec, WORKER_MAX_CONTINUATIONS> continuation_specs{};
        std::size_t continuation_count{};
        std::array<std::shared_ptr<animation::PublicationReceipt>, WORKER_MAX_CONTINUATIONS>
            publication_receipts{};
        void discard(Slot &slot, animation::PublicationResult result) noexcept {
            for (std::size_t i = 0; i < continuation_count; ++i)
                if (const auto id = slot.packet.continuations[i].correlation)
                    (void)publication_receipts[i]->finish(id, result);
        }
        void revoke_publications() noexcept {
            for (std::size_t i = 0; i < continuation_count; ++i)
                publication_receipts[i]->revoke_pending();
        }
        std::size_t parameter_count{}, output_count{};
        std::vector<std::byte> handoff;
        std::uint32_t handoff_bytes{};
        bool continuation{};
        Input close_input{};
        std::array<HyprimateParameterV1, WINDOW_WORKER_MAX_PARAMETERS> close_parameters{};
        std::size_t close_parameter_count{};
        HyprimateWindowWorkerObstaclesV3 obstacles{}, close_obstacles{};
        std::atomic<bool> close_pending{};
        std::atomic<bool> suspended{};
        std::atomic<std::uint64_t> drawn_serial{};
        std::atomic<std::uint64_t> scene_serial{};
        std::atomic<std::uint64_t> confirmed_serial{}, rollback_serial{}, retain_from_serial{};
        std::atomic<bool> presentation_checkpoints{};
        std::atomic<std::uint64_t> fence_ack{};
        std::uint64_t fence_serial{};  // Lane only.
        bool fence_close{};  // Lane only.
        std::uint64_t close_serial{};  // Consumer only.
        std::array<Input, INPUT_COUNT> inputs{};
        std::array<Slot, OUTPUT_COUNT> slots;
        std::atomic<std::uint64_t> input_write{}, input_read{};
        std::uint64_t offered_advance{}, last_serial{};
        bool began{};
        std::atomic<bool> revoked{};
        std::atomic<Status> status{Status::Active};
        std::atomic<std::uint64_t> frontier{};
        std::uint64_t next_sequence{};  // Lane only.
        bool open_ready{};  // Lane only; includes poses coalesced out of publication.
        std::uint64_t fuel_per_quantum = FUEL_PER_TICK;
        std::size_t selected{OUTPUT_COUNT};  // Consumer only.
        std::size_t active_slot{OUTPUT_COUNT};  // Lane only while a future is suspended.
        bool pending{};  // Lane only.
        bool pending_close{};  // The suspended invocation belongs to the Close transition.
        WorkerExchange exchange{};  // Stable through every poll of the invocation.
        std::array<std::span<std::byte>, WORKER_MAX_CONTINUATIONS> continuation_buffers{};
        unsigned pin_count{};  // Consumer only.
    };

    struct WindowWorkerPool::State {
        // Only the compositor fills an empty registration; only its lane
        // clears it. The pointer handoff orders access to the owning reference.
        // Scanning for free slots never locks or takes a shared reference.
        struct Registration {
            std::shared_ptr<Run> owner;
            std::atomic<Run *> ready{};
        };
        struct Lane {
            std::shared_ptr<Wake> wake{std::make_shared<Wake>()};
            std::array<Registration, MAX_RUNS> runs{};
            std::atomic<bool> stopping{};
            std::thread thread;
            std::size_t cursor{};
            std::chrono::steady_clock::time_point last_start{};

            using Clock = std::chrono::steady_clock;

            // One candidate picked for this scan: the run, the input it will
            // consume on this poll, and the output slot reserved for it.
            struct Candidate {
                Run *item{};
                std::size_t index{};
                bool closing{};
                std::uint64_t read{};
                const Run::Input *input{};
                Run::Slot *output{};
            };
            enum class PickAction { None, Execute, AbortScan };
            struct Pick {
                PickAction action{PickAction::None};
                Candidate candidate{};
                bool did_work{};
            };
            struct Step {
                bool ran{};
                bool yielded{};
                bool publish{};
            };

            // Revoked (or stopping) runs lose their instance and reservation
            // on the lane that owns them, and leave the registration empty.
            void retire(Registration &registration, Run *item, bool stop) noexcept {
                if (stop) item->revoked.store(true, std::memory_order_release);
                item->instance.reset();
                item->revoke_publications();
                item->reservation = {};
                registration.owner.reset();
                registration.ready.store(nullptr, std::memory_order_release);
            }

            // Loads the run status, promotes a paused run when Close has
            // arrived, and reports whether the run may execute this scan.
            // Returns false when the run must be skipped for this scan.
            bool load_status(Candidate &candidate, const TestHooks &hooks) noexcept {
                auto *item = candidate.item;
                auto status = item->status.load(std::memory_order_acquire);
                if (hooks.after_status_load) hooks.after_status_load(hooks.context);
                candidate.closing = item->close_pending.load(std::memory_order_acquire);
                // Acquiring close_pending also observes the preceding suspension.
                if (candidate.closing) status = item->status.load(std::memory_order_acquire);
                if (status == Run::Status::Paused && candidate.closing) {
                    item->status.store(Run::Status::Active, std::memory_order_release);
                    return true;
                }
                if (status != Run::Status::Active) {
                    // Keep paused and speculative Open COMPLETE stores
                    // until the compositor chooses Close or revokes.
                    if (!(item->continuation &&
                            (status == Run::Status::Paused || status == Run::Status::Complete))) {
                        item->instance.reset();
                        item->reservation = {};
                    }
                    return false;
                }
                return true;
            }

            // Close preempts a suspended ordinary invocation still occupying
            // its output slot. Returns false when cancellation failed and
            // the run has been faulted instead.
            bool interrupt_pending_for_close(Candidate &candidate) noexcept {
                auto *item = candidate.item;
                if (!candidate.closing || !item->pending || item->pending_close) return true;
                const auto active = item->active_slot;
                if (!item->instance->cancel_worker()) {
                    item->status.store(Run::Status::Fault, std::memory_order_release);
                    return false;
                }
                item->pending = false;
                item->active_slot = OUTPUT_COUNT;
                if (active < OUTPUT_COUNT)
                    item->slots[active].state.store(
                        Run::SlotState::Free, std::memory_order_release);
                return true;
            }

            // Scans from the cursor for the next runnable run: retires
            // revoked runs, applies the status/suspension/fence/empty and
            // spacing gates, interrupts a pending invocation for Close,
            // and reserves the output slot. AbortScan means a revocation
            // landed after the slot was reserved; the scan stops there.
            Pick pick_candidate(bool stop,
                Clock::time_point deadline,
                const TestHooks &hooks,
                bool &paced_work) noexcept {
                Pick pick{};
                for (std::size_t n = 0; n < MAX_RUNS; ++n) {
                    const auto index = (cursor + n) % MAX_RUNS;
                    auto &registration = runs[index];
                    auto *item = registration.ready.load(std::memory_order_acquire);
                    if (!item) continue;
                    if (stop || item->revoked.load(std::memory_order_acquire)) {
                        retire(registration, item, stop);
                        pick.did_work = true;
                        continue;
                    }
                    Candidate candidate{.item = item, .index = index};
                    if (!load_status(candidate, hooks)) continue;
                    if (!candidate.closing && item->suspended.load(std::memory_order_acquire))
                        continue;
                    candidate.read = item->input_read.load(std::memory_order_relaxed);
                    if (!candidate.closing &&
                        candidate.read == item->input_write.load(std::memory_order_acquire))
                        continue;
                    // A preview never waits on the owner: it publishes only if no draw is pending
                    // when its invocation starts, and otherwise just integrates.
                    const bool owner_pending =
                        item->fence_serial &&
                        item->fence_ack.load(std::memory_order_acquire) < item->fence_serial;
                    auto *queued =
                        candidate.closing ? nullptr : &item->inputs[candidate.read % INPUT_COUNT];
                    const bool upgrade =
                        queued && queued->preview && !item->pending && !owner_pending;
                    const bool next_publish = queued && (queued->publish || upgrade);
                    if (!candidate.closing && owner_pending && (item->fence_close || next_publish))
                        continue;
                    // Only new published ordinary invocations are paced. Scan on for
                    // Close handoffs, unpublished batch sub-slices, and resumptions
                    // without moving the cursor.
                    if (!candidate.closing && !item->pending && next_publish &&
                        last_start != Clock::time_point{} && Clock::now() < deadline) {
                        if (!paced_work) {
                            paced_work = std::ranges::any_of(item->slots, [](const auto &slot) {
                                return slot.state.load(std::memory_order_acquire) ==
                                       Run::SlotState::Free;
                            });
                        }
                        continue;
                    }
                    if (!interrupt_pending_for_close(candidate)) continue;
                    Run::Slot *output = nullptr;
                    if (item->pending && item->active_slot < OUTPUT_COUNT) {
                        output = &item->slots[item->active_slot];
                    } else {
                        for (auto &slot : item->slots) {
                            auto free = Run::SlotState::Free;
                            if (slot.state.compare_exchange_strong(free,
                                    Run::SlotState::Writing,
                                    std::memory_order_acquire,
                                    std::memory_order_relaxed)) {
                                output = &slot;
                                break;
                            }
                        }
                    }
                    if (!output) continue;
                    candidate.output = output;
                    candidate.input = candidate.closing
                                          ? &item->close_input
                                          : &item->inputs[candidate.read % INPUT_COUNT];
                    cursor = (index + 1) % MAX_RUNS;
                    if (stopping.load(std::memory_order_acquire) ||
                        item->revoked.load(std::memory_order_acquire)) {
                        output->state.store(Run::SlotState::Free, std::memory_order_release);
                        pick.action = PickAction::AbortScan;
                        pick.candidate = candidate;
                        pick.did_work = true;
                        return pick;
                    }
                    if (upgrade) queued->publish = true;
                    pick.action = PickAction::Execute;
                    pick.candidate = candidate;
                    return pick;
                }
                return pick;
            }

            void ensure_instance(Run *item) {
                if (item->instance) return;
                item->instance = std::make_unique<Instance>();
                const auto init =
                    item->instance->initialize_worker(*item->module, std::move(item->reservation));
                if (init)
                    item->storage = std::make_unique_for_overwrite<OutputStorage>();
                else
                    item->status.store(Run::Status::Fault, std::memory_order_release);
            }

            void apply_close_inputs(Run *item, bool closing) noexcept {
                if (!closing) return;
                std::copy_n(item->close_parameters.begin(),
                    item->close_parameter_count,
                    item->parameters.begin());
                item->parameter_count = item->close_parameter_count;
                item->obstacles = item->close_obstacles;
            }

            // The exchange is built once per invocation and stays stable
            // through every poll of a suspended (Pending) invocation.
            void build_exchange(
                Run *item, const Run::Input &input, Run::Slot *output, bool closing) noexcept {
                if (item->pending) return;
                for (std::size_t i = 0; i < item->continuation_count; ++i)
                    item->continuation_buffers[i] =
                        item->sidebands->buffers[output - item->slots.data()][i];
                item->exchange = {.handoff = item->handoff,
                    .handoff_bytes = item->handoff_bytes,
                    .last_drawn_serial = item->drawn_serial.load(std::memory_order_acquire),
                    .scene_serial = item->scene_serial.load(std::memory_order_acquire),
                    .confirmed_serial = item->confirmed_serial.load(std::memory_order_acquire),
                    .rollback_serial =
                        closing ? item->rollback_serial.exchange(0, std::memory_order_acq_rel) : 0,
                    .retain_from_serial = item->retain_from_serial.load(std::memory_order_acquire),
                    .presentation_checkpoints =
                        item->presentation_checkpoints.load(std::memory_order_acquire),
                    .source = input.publish ? input.source : WorkerSourceReservation{},
                    .publish_eligible = input.publish,
                    .open_to_close = closing,
                    .obstacles = &item->obstacles,
                    .continuation_specs = {item->continuation_specs.data(),
                        item->continuation_count},
                    .continuation_buffers = {item->continuation_buffers.data(),
                        item->continuation_count},
                    .publication_receipts = {
                        item->publication_receipts.data(), item->continuation_count}};
            }

            // Validates a finished poll and, when it may publish, seals the
            // output slot's serial/sequence/status and the fence/witness
            // side effects. Returns whether the slot may go Ready.
            bool prepare_publication(Run *item,
                const Run::Input &input,
                bool closing,
                const std::expected<WorkerStatus, std::string> &result,
                Run::Slot *output) {
                const auto &job = input.job;
                const bool openPose = result && *result == WorkerStatus::Pose &&
                                      job.observation.event == HyprimateOpen;
                const float progress = output->packet.pose.progress;
                if (!result || (openPose && ((progress != 0 && progress != 1) ||
                                                (item->open_ready && progress != 1)))) {
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
                    if (!result && diagnostics::worker_receipt::enabled()) {
                        const auto &o = job.observation;
                        std::fprintf(stderr,
                            "[hyprimate] window worker fault event=%s seed=%llu "
                            "serial=%llu "
                            "source=%.0fx%.0f duration_s=%.9g prior=%llu "
                            "reason=%s\n",
                            diagnostics::worker_receipt::event_name(o.event),
                            static_cast<unsigned long long>(o.event_seed),
                            static_cast<unsigned long long>(job.serial),
                            o.capture[2],
                            o.capture[3],
                            o.requested_duration_s,
                            static_cast<unsigned long long>(item->exchange.last_drawn_serial),
                            result.error().c_str());
                    }
#endif
                    item->status.store(Run::Status::Fault, std::memory_order_release);
                    return false;
                }
                if (item->revoked.load(std::memory_order_acquire) ||
                    stopping.load(std::memory_order_acquire) ||
                    !(closing || (!item->close_pending.load(std::memory_order_acquire) &&
                                     !item->suspended.load(std::memory_order_acquire))))
                    return false;
                if (openPose) item->open_ready = progress == 1;
                if (!input.publish && *result != WorkerStatus::Complete) return false;
                output->serial = job.serial;
                output->sequence = ++item->next_sequence;
                output->status = *result;
                // NOLINTNEXTLINE(misc-const-correctness): set by witness hold
                bool publish = true;
#ifdef HYPRIMATE_WORKER_WITNESS_HOLD
                bool witness_held = false;
                std::uint64_t first_correlation = 0;
                for (std::size_t i = 0; i < item->continuation_count; ++i) {
                    const auto correlation = output->packet.continuations[i].correlation;
                    if (!first_correlation) first_correlation = correlation;
                    if (output->packet.source_token && correlation) {
                        publish = hold_witness(output->packet.source_token,
                            job.serial,
                            correlation,
                            item->revoked,
                            stopping);
                        const char *witness = std::getenv("HYPRIMATE_WORKER_WITNESS_HOLD");
                        witness_held = witness && *witness;
                        break;
                    }
                }
                if (!witness_held && *result == WorkerStatus::Pose &&
                    job.observation.event == HyprimateClose &&
                    !hold_close_witness(output->packet.source_token,
                        job.serial,
                        first_correlation,
                        item->revoked,
                        stopping))
                    publish = false;
#endif
                if (item->continuation && openPose && progress == 1) {
                    bool indexed = false, nonempty = false;
                    for (std::size_t i = 0; i < item->output_count; ++i) {
                        if (item->specs[i].format != WorkerOutputFormat::F32) {
                            indexed = true;
                            const auto start = i ? output->packet.outputs[i - 1].end : 0;
                            nonempty |= output->packet.outputs[i].end > start;
                        }
                    }
                    if (!indexed || nonempty) {
                        item->fence_serial = job.serial;
                        item->fence_close = false;
                    }
                }
                if (*result == WorkerStatus::Pose && job.observation.event == HyprimateClose &&
                    (closing || job.op == HyprimateWindowWorkerBegin)) {
                    item->fence_serial = job.serial;
                    item->fence_close = true;
                }
                return publish;
            }

            // Runs one poll of the picked candidate. A Pending result keeps
            // the invocation (and its slot) suspended; the caller must not
            // finalize the step in that case.
            Step execute_poll(Candidate &candidate, const TestHooks &hooks) noexcept {
                Step step{};
                auto *item = candidate.item;
                auto *output = candidate.output;
                const auto &input = *candidate.input;
                try {
                    ensure_instance(item);
                    if (item->status.load(std::memory_order_relaxed) != Run::Status::Active ||
                        item->revoked.load(std::memory_order_acquire) ||
                        stopping.load(std::memory_order_acquire))
                        return step;
                    apply_close_inputs(item, candidate.closing);
                    build_exchange(item, input, output, candidate.closing);
                    step.ran = true;
                    // Initialization cannot bank credits, and resuming
                    // an invocation does not consume another start slot.
                    if (!item->pending) {
                        if (hooks.before_invocation) hooks.before_invocation(hooks.context);
                        last_start = Clock::now();
                    }
#ifdef HYPRIMATE_WORKER_TIMING_TRACE
                    WorkerPollTiming timing{item->pending};
#endif
                    const auto result = item->instance->run_worker(input.job,
                        std::span(item->parameters.data(), item->parameter_count),
                        std::span(item->specs.data(), item->output_count),
                        output->packet,
                        item->storage->payloads[output - item->slots.data()],
                        nullptr,
                        item->fuel_per_quantum,
                        &item->exchange);
#ifdef HYPRIMATE_WORKER_TIMING_TRACE
                    timing.finish(input.job,
                        input.publish,
                        input.queued_at,
                        bool(result && *result == WorkerStatus::Pending));
#endif
                    if (result && *result == WorkerStatus::Pending) {
                        item->pending_close = candidate.closing;
                        item->pending = true;
                        item->active_slot = static_cast<std::size_t>(output - item->slots.data());
                        step.yielded = true;
                        return step;
                    }
                    item->pending = false;
                    item->pending_close = false;
                    item->active_slot = OUTPUT_COUNT;
                    step.publish =
                        prepare_publication(item, input, candidate.closing, result, output);
                } catch (...) {
                    item->status.store(Run::Status::Fault, std::memory_order_release);
                }
                return step;
            }

            // Retires the consumed input and publishes or discards the
            // output slot. Ready/frontier must expose the reclaimed queue
            // slot and integration credit via the one SPSC retirement index.
            // Must not be called for a yielded (still pending) step.
            void finalize_step(Candidate &candidate, Step step) noexcept {
                auto *item = candidate.item;
                auto *output = candidate.output;
                bool publish = step.publish;
                if (candidate.closing && step.ran) {
                    item->input_read.store(item->input_write.load(std::memory_order_acquire),
                        std::memory_order_release);
                    item->close_pending.store(false, std::memory_order_release);
                } else if (!candidate.closing)
                    item->input_read.store(candidate.read + 1, std::memory_order_release);
                if (publish && output->status == WorkerStatus::Complete) {
                    auto active = Run::Status::Active;
                    publish = item->status.compare_exchange_strong(active,
                        Run::Status::Complete,
                        std::memory_order_acq_rel,
                        std::memory_order_acquire);
                }
                if (publish) {
                    output->state.store(Run::SlotState::Ready, std::memory_order_release);
                    item->frontier.store(output->sequence, std::memory_order_release);
                } else {
                    item->discard(*output,
                        (item->revoked.load(std::memory_order_acquire) ||
                            item->close_pending.load(std::memory_order_acquire) ||
                            item->suspended.load(std::memory_order_acquire))
                            ? animation::PublicationResult::Revoked
                            : animation::PublicationResult::Rejected);
                    output->state.store(Run::SlotState::Free, std::memory_order_release);
                }
            }

            void run(const TestHooks &hooks) noexcept {
                hyprimate::trace::set_thread_name("Hyprimate Wasmtime worker lane");
                const auto spacing = std::chrono::duration_cast<Clock::duration>(
                    hooks.start_spacing.count() ? hooks.start_spacing : START_SPACING);
                for (;;) {
                    const auto observed = wake->generation.load(std::memory_order_acquire);
                    const bool stop = stopping.load(std::memory_order_acquire);
                    const auto deadline = last_start + spacing;
                    bool paced_work = false;
                    auto pick = pick_candidate(stop, deadline, hooks, paced_work);
                    if (pick.action == PickAction::Execute) {
                        const auto step = execute_poll(pick.candidate, hooks);
                        if (!step.yielded) finalize_step(pick.candidate, step);
                        pick.did_work = true;
                    }
                    if (stop) return;
                    if (!pick.did_work) {
                        if (paced_work && hooks.before_spacing_wait)
                            hooks.before_spacing_wait(hooks.context, deadline);
                        wake->wait(observed, paced_work ? deadline : Clock::time_point{});
                    }
                }
            }
        };
        std::array<Lane, 4> lanes;
        TestHooks test_hooks;
        unsigned count{};
        bool stopped{};
    };

    unsigned WindowWorkerPool::default_lane_count() noexcept {
        return std::clamp(std::thread::hardware_concurrency() / 3, 1U, 4U);
    }

    WindowWorkerPool::WindowWorkerPool(unsigned lanes) : WindowWorkerPool(lanes, {}) {
    }

    WindowWorkerPool::WindowWorkerPool(unsigned lanes, TestHooks hooks)
        : m_state_value2(std::make_unique<State>()) {
        m_state_value2->count = std::clamp(lanes, 1U, 4U);
        m_state_value2->test_hooks = hooks;
        try {
            for (unsigned i = 0; i < m_state_value2->count; ++i) {
                auto *lane = &m_state_value2->lanes[i];
                lane->thread =
                    std::thread([lane, hooks = &m_state_value2->test_hooks] { lane->run(*hooks); });
            }
        } catch (...) {
            stop();
            throw;
        }
    }
    WindowWorkerPool::~WindowWorkerPool() {
        stop();
    }

    void WindowWorkerPool::stop() noexcept {
        if (!m_state_value2 || m_state_value2->stopped) return;
        m_state_value2->stopped = true;
        for (unsigned i = 0; i < m_state_value2->count; ++i) {
            auto &lane = m_state_value2->lanes[i];
            lane.stopping.store(true, std::memory_order_release);
            lane.wake->notify();
        }
        for (unsigned i = 0; i < m_state_value2->count; ++i)
            if (m_state_value2->lanes[i].thread.joinable()) m_state_value2->lanes[i].thread.join();
    }

    std::expected<WindowWorkerPool::Lease, std::string_view> WindowWorkerPool::admit(
        std::shared_ptr<const Module> module,
        std::span<const HyprimateParameterV1> parameters,
        std::span<const WorkerOutputSpec> output_specs,
        std::uint64_t fuel_per_quantum,
        std::uint32_t handoff_bytes,
        std::span<const std::byte> handoff,
        bool continuation,
        std::uint64_t handoff_serial,
        bool produces_handoff,
        const HyprimateWindowWorkerObstaclesV3 *obstacles,
        std::span<const WorkerContinuationSpec> continuations) {
        if (!m_state_value2 || m_state_value2->stopped || !module ||
            parameters.size() > WINDOW_WORKER_MAX_PARAMETERS ||
            !valid_worker_output_specs(output_specs) || fuel_per_quantum == 0 ||
            fuel_per_quantum > MAX_WORKER_FUEL_PER_QUANTUM ||
            handoff_bytes > WORKER_MAX_HANDOFF_BYTES ||
            (!handoff.empty() && handoff.size() != handoff_bytes) ||
            (handoff.empty() != (handoff_serial == 0)) ||
            (obstacles && !valid_worker_obstacles(*obstacles)))
            return std::unexpected("invalid worker admission");
        if (continuations.size() > WORKER_MAX_CONTINUATIONS)
            return std::unexpected("too many continuation declarations");
        for (const auto &spec : continuations)
            if (!spec.stride || spec.stride % 4 || spec.stride > 256 || !spec.records ||
                spec.records > 256 || !spec.bytes || spec.bytes > 65536 ||
                std::uint64_t{spec.stride} * spec.records > spec.bytes)
                return std::unexpected("invalid continuation reservation");
        if (produces_handoff) {
            std::size_t available = WORKER_MAX_PAYLOAD_BYTES - handoff_bytes;
            for (const auto &spec : output_specs) {
                if (spec.bytes > available)
                    return std::unexpected("worker output and handoff capacity exceeded");
                available -= spec.bytes;
            }
        }
        auto reservation = StoreReservation::try_acquire();
        if (!reservation) return std::unexpected("worker store limit reached");
        unsigned best = 0;
        std::size_t best_count = MAX_RUNS + 1, empty = MAX_RUNS;
        for (unsigned i = 0; i < m_state_value2->count; ++i) {
            std::size_t count = 0, available = MAX_RUNS;
            for (std::size_t j = 0; j < MAX_RUNS; ++j) {
                if (m_state_value2->lanes[i].runs[j].ready.load(std::memory_order_acquire))
                    ++count;
                else if (available == MAX_RUNS)
                    available = j;
            }
            if (available != MAX_RUNS && count < best_count) {
                best = i;
                best_count = count;
                empty = available;
            }
        }
        if (empty == MAX_RUNS) return std::unexpected("worker lane registration full");
        try {
            auto &lane = m_state_value2->lanes[best];
            auto run = std::allocate_shared<Run>(
                StagingAllocator<Run>{}, std::move(module), std::move(reservation), lane.wake);
            std::copy(parameters.begin(), parameters.end(), run->parameters.begin());
            std::copy(output_specs.begin(), output_specs.end(), run->specs.begin());
            run->parameter_count = parameters.size();
            run->output_count = output_specs.size();
            std::copy(continuations.begin(), continuations.end(), run->continuation_specs.begin());
            run->continuation_count = continuations.size();
            if (!continuations.empty()) {
                run->sidebands = std::make_unique<Sidebands>();
                for (std::size_t i = 0; i < continuations.size(); ++i)
                    run->publication_receipts[i] =
                        std::make_shared<animation::PublicationReceipt>();
                for (auto &slot : run->sidebands->buffers)
                    for (std::size_t i = 0; i < continuations.size(); ++i) {
                        slot[i].resize(continuations[i].bytes);
                        if (slot[i].capacity() != continuations[i].bytes)
                            return std::unexpected(
                                "worker continuation allocation has unexpected capacity");
                    }
            }
            run->fuel_per_quantum = fuel_per_quantum;
            run->handoff_bytes = handoff_bytes;
            run->handoff.assign(handoff.begin(), handoff.end());
            run->continuation = continuation;
            run->drawn_serial.store(handoff_serial, std::memory_order_relaxed);
            run->scene_serial.store(handoff_serial, std::memory_order_relaxed);
            if (obstacles) run->obstacles = *obstacles;
            auto &registration = lane.runs[empty];
            registration.owner = run;
            registration.ready.store(run.get(), std::memory_order_release);
            lane.wake->notify();
            return Lease(std::move(run));
        } catch (const StagingLimit &) {
            return std::unexpected("worker staging limit reached");
        } catch (const std::bad_alloc &) {
            return std::unexpected("worker staging allocation failed");
        }
    }

    WindowWorkerPool::Lease::Lease(std::shared_ptr<Run> run) noexcept : m_run(std::move(run)) {
    }
    WindowWorkerPool::Lease::~Lease() {
        cancel();
    }
    WindowWorkerPool::Lease::Lease(Lease &&other) noexcept : m_run(std::move(other.m_run)) {
    }
    WindowWorkerPool::Lease &WindowWorkerPool::Lease::operator=(Lease &&other) noexcept {
        if (this != &other) {
            cancel();
            m_run = std::move(other.m_run);
        }
        return *this;
    }
    void WindowWorkerPool::Lease::cancel() noexcept {
        if (!m_run) return;
        m_run->revoked.store(true, std::memory_order_release);
        m_run->revoke_publications();
        m_run->wake->notify();
        m_run.reset();
    }
    bool WindowWorkerPool::Lease::live() const noexcept {
        return m_run && !m_run->revoked.load(std::memory_order_acquire);
    }

    bool WindowWorkerPool::Lease::failed() const noexcept {
        return m_run && m_run->status.load(std::memory_order_acquire) == Run::Status::Fault;
    }
    std::shared_ptr<animation::PublicationReceipt> WindowWorkerPool::Lease::publication_receipt(
        std::size_t declaration) const noexcept {
        return m_run && declaration < m_run->continuation_count
                   ? m_run->publication_receipts[declaration]
                   : nullptr;
    }
    bool WindowWorkerPool::Lease::exchange_continuation(
        Pin &pin, std::size_t declaration, Adopt adopt, void *context) noexcept {
        if (!m_run || pin.m_run != m_run || !adopt || !live() || failed() ||
            pin.m_slot_value2 != m_run->selected || declaration >= m_run->continuation_count)
            return false;
        const auto retained = m_run;
        auto &slot = retained->slots[pin.m_slot_value2];
        auto &record = slot.packet.continuations[declaration];
        auto &storage = retained->sidebands->buffers[pin.m_slot_value2][declaration];
        const auto &spec = retained->continuation_specs[declaration];
        if (slot.state.load(std::memory_order_acquire) != Run::SlotState::Ready || !record.bytes ||
            !record.records || storage.size() != spec.bytes || record.bytes > storage.size())
            return false;
        const auto index = pin.m_slot_value2;
        ++slot.pins;
        ++retained->pin_count;
        const hyprimate::ScopeExit held{[&] noexcept {
            auto &slot = retained->slots[index];
            --slot.pins;
            --retained->pin_count;
            if (!slot.pins && (retained->selected != index ||
                                  retained->revoked.load(std::memory_order_acquire))) {
                slot.state.store(Run::SlotState::Free, std::memory_order_release);
                retained->wake->notify();
            }
        }};
        animation::ReservedBlock input(std::move(storage), record.bytes), recycled;
        const bool accepted = adopt(context, record.records, std::move(input), recycled);
        if (!recycled || recycled.storage_size() != spec.bytes ||
            recycled.capacity() != spec.bytes) {
            if (record.correlation)
                (void)retained->publication_receipts[declaration]->finish(
                    record.correlation, animation::PublicationResult::Rejected);
            retained->revoked.store(true, std::memory_order_release);
            retained->wake->notify();
            return false;
        }
        storage = std::move(recycled).release();
        if (!accepted || retained->revoked.load(std::memory_order_acquire)) {
            if (record.correlation)
                (void)retained->publication_receipts[declaration]->finish(record.correlation,
                    retained->revoked.load(std::memory_order_acquire)
                        ? animation::PublicationResult::Revoked
                        : animation::PublicationResult::Rejected);
            retained->revoked.store(true, std::memory_order_release);
            retained->wake->notify();
            return false;
        }
        record = {};
        return true;
    }
    void WindowWorkerPool::Lease::acknowledge(std::uint64_t serial) noexcept {
        if (!m_run || !live() || failed() || !serial || m_run->selected >= OUTPUT_COUNT ||
            serial < m_run->fence_ack.load(std::memory_order_acquire) ||
            m_run->slots[m_run->selected].state.load(std::memory_order_acquire) !=
                Run::SlotState::Ready ||
            m_run->slots[m_run->selected].serial != serial)
            return;
        m_run->drawn_serial.store(serial, std::memory_order_release);
        m_run->fence_ack.store(serial, std::memory_order_release);
        m_run->wake->notify();
    }
    void WindowWorkerPool::Lease::acknowledge_scene(std::uint64_t serial) noexcept {
        if (!m_run || !live() || failed() || !serial ||
            serial > m_run->drawn_serial.load(std::memory_order_acquire) ||
            serial <= m_run->scene_serial.load(std::memory_order_acquire))
            return;
        m_run->scene_serial.store(serial, std::memory_order_release);
        m_run->wake->notify();
    }
    void WindowWorkerPool::Lease::set_presentation_serials(std::uint64_t confirmed_serial,
        std::uint64_t rollback_serial,
        std::uint64_t retain_from_serial) noexcept {
        if (!m_run) return;
        m_run->confirmed_serial.store(confirmed_serial, std::memory_order_release);
        m_run->rollback_serial.store(rollback_serial, std::memory_order_release);
        m_run->retain_from_serial.store(retain_from_serial, std::memory_order_release);
        m_run->presentation_checkpoints.store(true, std::memory_order_release);
    }
    void WindowWorkerPool::Lease::suspend_for_close() noexcept {
        if (!m_run || !m_run->continuation) return;
        m_run->suspended.store(true, std::memory_order_release);
        auto status = m_run->status.load(std::memory_order_acquire);
        while ((status == Run::Status::Active || status == Run::Status::Complete) &&
               !m_run->status.compare_exchange_weak(status,
                   Run::Status::Paused,
                   std::memory_order_acq_rel,
                   std::memory_order_acquire)) {
        }
        m_run->wake->notify();
    }
    bool WindowWorkerPool::Lease::continue_close(const HyprimateWindowWorkerJobV1 &job,
        std::span<const HyprimateParameterV1> parameters,
        std::uint64_t scene_serial,
        const HyprimateWindowWorkerObstaclesV3 *obstacles) noexcept {
        if (!m_run || !m_run->continuation || !live() || failed() || !scene_serial ||
            (m_run->presentation_checkpoints.load(std::memory_order_acquire)
                    ? scene_serial != m_run->rollback_serial.load(std::memory_order_acquire)
                    : scene_serial != m_run->scene_serial.load(std::memory_order_acquire)) ||
            m_run->close_serial || job.serial <= m_run->last_serial || job.reserved ||
            job.op != HyprimateWindowWorkerAdvance || job.advance_s != 0 ||
            job.observation.event != HyprimateClose ||
            parameters.size() > WINDOW_WORKER_MAX_PARAMETERS ||
            (obstacles && !valid_worker_obstacles(*obstacles)))
            return false;
        m_run->close_input = {job, m_run->offered_advance, {}, true};
        std::copy(parameters.begin(), parameters.end(), m_run->close_parameters.begin());
        m_run->close_parameter_count = parameters.size();
        m_run->close_obstacles = obstacles ? *obstacles : HyprimateWindowWorkerObstaclesV3{};
        m_run->close_serial = m_run->last_serial = job.serial;
        m_run->revoke_publications();
        m_run->selected = OUTPUT_COUNT;
        for (auto &slot : m_run->slots) {
            if (slot.state.load(std::memory_order_acquire) != Run::SlotState::Ready) continue;
            m_run->discard(slot, animation::PublicationResult::Revoked);
            if (!slot.pins) slot.state.store(Run::SlotState::Free, std::memory_order_release);
        }
        m_run->close_pending.store(true, std::memory_order_release);
        m_run->suspended.store(false, std::memory_order_release);
        m_run->wake->notify();
        return true;
    }
    std::uint64_t WindowWorkerPool::Lease::sample_ready() const noexcept {
        return m_run && !m_run->revoked.load(std::memory_order_acquire)
                   ? m_run->frontier.load(std::memory_order_acquire)
                   : 0;
    }
    WindowWorkerPool::Offer WindowWorkerPool::Lease::offer(const HyprimateWindowWorkerJobV1 &job,
        bool publish,
        WorkerSourceReservation source) noexcept {
        return offer_impl(std::span(&job, 1), publish, source, false).result;
    }

    WindowWorkerPool::BatchOffer WindowWorkerPool::Lease::offer_batch(
        std::span<const HyprimateWindowWorkerJobV1> jobs,
        WorkerSourceReservation source,
        bool publish,
        bool previews) noexcept {
        return offer_impl(jobs, publish, source, previews);
    }

    WindowWorkerPool::BatchOffer WindowWorkerPool::Lease::offer_impl(
        std::span<const HyprimateWindowWorkerJobV1> jobs,
        bool publish,
        WorkerSourceReservation source,
        bool previews) noexcept {
        if (jobs.empty()) return {Offer::Accepted, 0};
        if (!m_run || m_run->revoked.load(std::memory_order_acquire) ||
            m_run->status.load(std::memory_order_acquire) != Run::Status::Active)
            return {Offer::Retired, 0};
        if (m_run->close_pending.load(std::memory_order_acquire)) return {Offer::Full, 0};
        if (bool(source.token) != bool(source.declarations) ||
            (std::uint32_t{source.declarations} >> m_run->continuation_count))
            return {Offer::Invalid, 0};

        const auto write = m_run->input_write.load(std::memory_order_relaxed);
        const auto read = m_run->input_read.load(std::memory_order_acquire);
        // Snapshot the retirement credit before writing: the final available
        // input slot may overwrite the preceding consumed record.
        const auto consumedAdvance = m_run->inputs[(read - 1) % INPUT_COUNT].advance_total;
        auto offered_advance = m_run->offered_advance;
        auto last_serial = m_run->last_serial;
        auto began = m_run->began;
        std::size_t accepted = 0;
        auto result = Offer::Accepted;
        for (const auto &job : jobs) {
            // Only the last accepted job receives the source below, before the
            // producer publishes the prefix to the worker lane.
            if (job.reserved || !job.serial || (began && job.serial <= last_serial) ||
                (!began && job.op != HyprimateWindowWorkerBegin) ||
                (began && job.op != HyprimateWindowWorkerAdvance) ||
                !std::isfinite(job.advance_s) || job.advance_s < 0 ||
                job.advance_s > MAX_QUEUED_SECONDS || !std::isfinite(job.observation.sample_s) ||
                job.observation.sample_s < 0 ||
                (job.op == HyprimateWindowWorkerBegin && job.advance_s != 0)) {
                result = Offer::Invalid;
                break;
            }
            if (write - read + accepted >= INPUT_COUNT) {
                result = Offer::Full;
                break;
            }
            const auto advanceTime = charge(job.advance_s);
            if (offered_advance - consumedAdvance + advanceTime > MAX_QUEUED_TIME) {
                result = Offer::AdvanceLimit;
                break;
            }
            offered_advance += advanceTime;
            m_run->inputs[(write + accepted) % INPUT_COUNT] = {
                job, offered_advance, {}, false, previews};
            last_serial = job.serial;
            began = true;
            ++accepted;
        }
        if (accepted) {
            m_run->inputs[(write + accepted - 1) % INPUT_COUNT].source = source;
            m_run->inputs[(write + accepted - 1) % INPUT_COUNT].publish = publish;
            m_run->offered_advance = offered_advance;
            m_run->last_serial = last_serial;
            m_run->began = began;
#ifdef HYPRIMATE_WORKER_TIMING_TRACE
            if (WorkerPollTiming::enabled()) {
                // This measures enqueue-to-first-poll, not resumption wait.
                const auto queued_at = WorkerPollTiming::Clock::now();
                for (std::size_t i = 0; i < accepted; ++i)
                    m_run->inputs[(write + i) % INPUT_COUNT].queued_at = queued_at;
            }
#endif
            // The lane cannot see any member until the final publication flag
            // and the whole accepted prefix have been written.
            m_run->input_write.store(write + accepted, std::memory_order_release);
            m_run->wake->notify();
        }
        return {result, accepted};
    }

    WindowWorkerPool::Pin WindowWorkerPool::Lease::pin_serial(std::uint64_t serial) noexcept {
        if (!m_run || !serial || m_run->revoked.load(std::memory_order_acquire) ||
            m_run->pin_count >= 3)
            return {};
        for (std::size_t i = 0; i < OUTPUT_COUNT; ++i) {
            const auto &slot = m_run->slots[i];
            if (slot.state.load(std::memory_order_acquire) == Run::SlotState::Ready &&
                slot.serial == serial)
                return Pin(m_run, i);
        }
        return {};
    }

    WindowWorkerPool::Pin WindowWorkerPool::Lease::select(std::uint64_t cutoff) noexcept {
        if (!m_run || !cutoff || m_run->revoked.load(std::memory_order_acquire) ||
            m_run->pin_count >= 3)
            return {};
        std::size_t best = OUTPUT_COUNT;
        std::uint64_t sequence = 0;
        for (std::size_t i = 0; i < OUTPUT_COUNT; ++i) {
            const auto &slot = m_run->slots[i];
            if (slot.state.load(std::memory_order_acquire) == Run::SlotState::Ready &&
                slot.sequence <= cutoff && slot.sequence > sequence &&
                (!m_run->close_serial || slot.serial >= m_run->close_serial)) {
                sequence = slot.sequence;
                best = i;
            }
        }
        if (best == OUTPUT_COUNT) return {};
        m_run->selected = best;
        bool freed = false;
        for (std::size_t i = 0; i < OUTPUT_COUNT; ++i) {
            auto &slot = m_run->slots[i];
            if (i != best && slot.state.load(std::memory_order_acquire) == Run::SlotState::Ready &&
                slot.sequence < sequence && slot.pins == 0) {
                m_run->discard(slot, animation::PublicationResult::Rejected);
                slot.state.store(Run::SlotState::Free, std::memory_order_release);
                freed = true;
            }
        }
        if (freed) m_run->wake->notify();
        return Pin(m_run, best);
    }

    WindowWorkerPool::Pin::Pin(const std::shared_ptr<Run> &run, std::size_t slot) noexcept
        : m_run(run), m_slot_value2(slot) {
        ++m_run->slots[m_slot_value2].pins;
        ++m_run->pin_count;
    }
    WindowWorkerPool::Pin::~Pin() {
        release();
    }
    WindowWorkerPool::Pin::Pin(Pin &&other) noexcept
        : m_run(std::move(other.m_run)), m_slot_value2(other.m_slot_value2) {
    }
    WindowWorkerPool::Pin &WindowWorkerPool::Pin::operator=(Pin &&other) noexcept {
        if (this != &other) {
            release();
            m_run = std::move(other.m_run);
            m_slot_value2 = other.m_slot_value2;
        }
        return *this;
    }
    void WindowWorkerPool::Pin::release() noexcept {
        if (!m_run) return;
        auto &slot = m_run->slots[m_slot_value2];
        --slot.pins;
        --m_run->pin_count;
        if (slot.pins == 0 &&
            (m_run->selected != m_slot_value2 || m_run->revoked.load(std::memory_order_acquire))) {
            m_run->discard(slot,
                m_run->revoked.load(std::memory_order_acquire)
                    ? animation::PublicationResult::Revoked
                    : animation::PublicationResult::Rejected);
            slot.state.store(Run::SlotState::Free, std::memory_order_release);
            m_run->wake->notify();
        }
        m_run.reset();
    }
    std::uint64_t WindowWorkerPool::Pin::serial() const noexcept {
        return m_run->slots[m_slot_value2].serial;
    }
    WorkerStatus WindowWorkerPool::Pin::status() const noexcept {
        return m_run->slots[m_slot_value2].status;
    }
    const WorkerPacket &WindowWorkerPool::Pin::packet() const noexcept {
        return m_run->slots[m_slot_value2].packet;
    }
    std::span<const std::byte> WindowWorkerPool::Pin::output(std::size_t index) const noexcept {
        const auto &slot = m_run->slots[m_slot_value2];
        if (index >= slot.packet.output_count) return {};
        const auto start = index ? slot.packet.outputs[index - 1].end : 0;
        return std::span(m_run->storage->payloads[m_slot_value2])
            .subspan(start, slot.packet.outputs[index].end - start);
    }
    std::span<const std::byte> WindowWorkerPool::Pin::handoff() const noexcept {
        const auto &packet = m_run->slots[m_slot_value2].packet;
        if (m_run->revoked.load(std::memory_order_acquire) ||
            m_run->status.load(std::memory_order_acquire) == Run::Status::Fault)
            return {};
        const auto start = packet.output_count ? packet.outputs[packet.output_count - 1].end : 0;
        if (packet.handoff_end < start) return {};
        return std::span(m_run->storage->payloads[m_slot_value2])
            .subspan(start, packet.handoff_end - start);
    }
}  // namespace hyprimate::wasm
