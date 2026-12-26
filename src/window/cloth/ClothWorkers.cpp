#include <algorithm>
#include <condition_variable>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

#include "perf/LiveProfiler.hpp"
#include "window/cloth/ClothPrivate.hpp"
#include "window/cloth/ClothSimulation.hpp"
#include "window/cloth/ClothWorkers.hpp"

namespace hyprimate {
    namespace {
        class Registry;
    }  // namespace

    namespace cloth_detail {
        // Workers share this test pause flag and threshold.
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
        std::atomic<bool> s_pause{false};
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
        std::atomic<int> s_pause_after{0};
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): Shared wake epoch
        // for the at most four simulation workers; see ClothPrivate.hpp for the protocol.
        std::atomic<unsigned> s_simulation_epoch{0};

        struct Lease {
            Lease() = default;
            Lease(const Lease &) = delete;
            Lease &operator=(const Lease &) = delete;
            Lease(Lease &&) = delete;
            Lease &operator=(Lease &&) = delete;

            std::shared_ptr<Run> run;
            std::weak_ptr<Registry> registry;
            ~Lease();
        };
    }  // namespace cloth_detail

    namespace {
        using cloth_detail::Run;
        using cloth_detail::TerminalReason;

        class Registry {
          public:
            // NOLINTNEXTLINE(performance-unnecessary-value-param): A reference adds a dependent
            // load per reaper scan in GCC -O2.
            Registry() : reaper([this](std::stop_token stop) { reap(stop); }) {
            }
            Registry(const Registry &) = delete;
            Registry &operator=(const Registry &) = delete;
            Registry(Registry &&) = delete;
            Registry &operator=(Registry &&) = delete;
            ~Registry() {
                reaper.request_stop();
                wake();
                reaper.join();
                for (const auto &run : runs) {
                    run->request_stop();
                }
                for (const auto &run : runs) {
                    if (run->worker.joinable()) {
                        run->worker.join();
                    }
                }
                runs.clear();
            }
            // Publish-then-wake: callers store their flag before wake(), whose lock
            // synchronizes with the reaper predicate, so no retirement wakeup is lost.
            void wake() {
                const std::scoped_lock lock(mutex);
                changed.notify_all();
            }
            // Each run owns a thread, so cap the runs that are still simulating for a live
            // playback. A released run has been asked to stop and is winding down, so it does not
            // block its replacement. Only the admission holder (under the lifecycle lock) launches,
            // so a true result stays valid. Match the WASM WindowWorkerPool: leave CPU headroom
            // for Hyprland and other clients.
            [[nodiscard]] bool has_capacity(const Run *replaced = nullptr) {
                static const auto LIMIT =
                    std::clamp(std::thread::hardware_concurrency() / 3U, 1U, 4U);
                const std::scoped_lock lock(mutex);
                // `replaced` is the caller's exclusively leased run: superseding it stops and
                // releases it, so it cannot block its own replacement.
                const auto running =
                    std::ranges::count_if(runs, [&](const std::shared_ptr<Run> &run) {
                        return run.get() != replaced && !run->finished() &&
                               !run->released.load(std::memory_order_acquire);
                    });
                return static_cast<unsigned>(running) < LIMIT;
            }
            template <typename Work>
            void launch(const std::shared_ptr<Run> &run, Work &&work) {
                const std::scoped_lock lock(mutex);
                runs.push_back(run);
                try {
                    // A terminal reason can be published before the thread constructor returns.
                    // Serialize member publication with the reaper's inspection.
                    run->worker =
                        std::thread([this, run = run, work = std::forward<Work>(work)] mutable {
                            auto reason = TerminalReason::SolverFailure;
                            try {
                                reason = work(*run);
                            } catch (...) {
                                // Any unexpected exception terminates this attempt, not the
                                // runtime.
                            }
                            if (reason != TerminalReason::Completed && run->stop.stop_requested()) {
                                reason = TerminalReason::Cancelled;
                            }
                            // Drop emitting ownership before publishing: finished() then implies
                            // this capture is gone. The runs entry retains Run (this thread is
                            // joined before that entry is erased), keeping state valid here.
                            Run &state = *run;
                            run.reset();
                            state.terminal.store(reason, std::memory_order_release);
                            wake();
                        });
                } catch (...) {
                    runs.pop_back();
                    throw;
                }
                changed.notify_all();
            }

          private:
            void reap(const std::stop_token &stop) {
                std::unique_lock lock(mutex);
                while (!stop.stop_requested()) {
                    changed.wait(lock, [&] {
                        return stop.stop_requested() ||
                               std::ranges::any_of(runs, [](const std::shared_ptr<Run> &run) {
                                   return run->finished() &&
                                          run->released.load(std::memory_order_acquire);
                               });
                    });
                    for (auto iterator = runs.begin(); iterator != runs.end();) {
                        // finished implies the worker capture was dropped before terminal
                        // publication, and released implies the Lease dropped its run before
                        // publication. This entry is therefore the last production owner and
                        // can move to the reaper thread for join/free.
                        if (!(*iterator)->finished() ||
                            !(*iterator)->released.load(std::memory_order_acquire)) {
                            ++iterator;
                            continue;
                        }
                        auto done = std::move(*iterator);
                        iterator = runs.erase(iterator);
                        lock.unlock();
                        if (done->worker.joinable()) {
                            done->worker.join();
                        }
                        {
                            const perf::CpuScope profile{
                                {perf::Domain::Window,
                                    "cloth",
                                    done->live
                                        ? "move"
                                        : (done->kind == Transition::Close ? "close" : "open")},
                                perf::Phase::Worker};
                            done.reset();  // Free the recording off the playback thread.
                        }
                        lock.lock();
                        iterator = runs.begin();  // add() may have reallocated the vector while the
                                                  // lock was released
                    }
                }
            }
            std::mutex mutex;
            std::condition_variable changed;
            std::vector<std::shared_ptr<Run>> runs;
            std::jthread reaper;
        };
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): Physics lifetime owns
        // the shared worker reaper.
        std::shared_ptr<Registry> s_registry;
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): Serializes worker
        // runtime ownership and admission.
        std::mutex s_lifecycle_mutex;
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): Protected by
        // s_lifecycle_mutex.
        unsigned s_physics_owners = 0;
    }  // namespace

    namespace cloth_detail {
        // Holding live keeps the registry (and its runs retention of Run) alive across
        // publication after dropping emitting ownership, so released then implies the Lease
        // member is gone. An expired registry already owned retirement in its shutdown joins.
        Lease::~Lease() {
            if (!run) {
                return;
            }
            run->request_stop();
            if (const auto live = registry.lock()) {
                Run *const raw = run.get();
                run.reset();
                raw->released.store(true, std::memory_order_release);
                live->wake();
            } else {
                run.reset();
            }
        }

        WorkerAdmission::WorkerAdmission() : m_lock(s_lifecycle_mutex) {
        }

        bool WorkerAdmission::registry_alive() const noexcept {
            return s_registry != nullptr;
        }

        bool WorkerAdmission::available(const Run *replaced) const noexcept {
            return s_registry && s_registry->has_capacity(replaced);
        }

        std::shared_ptr<Lease> WorkerAdmission::launch_transition(
            const std::shared_ptr<Run> &run, SimInput &&input) const {
            auto lease = std::make_shared<Lease>();
            lease->run = run;
            lease->registry = s_registry;
            s_registry->launch(
                run, [input = std::move(input)](Run &run) { return simulate(run, input); });
            return lease;
        }

        std::shared_ptr<Lease> WorkerAdmission::launch_movement(
            const std::shared_ptr<Run> &run, double phase) const {
            auto lease = std::make_shared<Lease>();
            lease->run = run;
            lease->registry = s_registry;
            s_registry->launch(run, [phase](Run &run) { return simulate_movement(run, phase); });
            return lease;
        }
    }  // namespace cloth_detail

    ClothPhysics::ClothPhysics() {
        const std::scoped_lock lock(s_lifecycle_mutex);
        if (s_physics_owners != 0) {
            ++s_physics_owners;
            return;
        }
        s_registry = std::make_shared<Registry>();
        s_physics_owners = 1;
    }
    ClothPhysics::~ClothPhysics() {
        const std::scoped_lock lock(s_lifecycle_mutex);
        if (--s_physics_owners != 0) {
            return;
        }
        s_registry.reset();
        cloth_detail::s_pause.store(false, std::memory_order_release);
        cloth_detail::wake_simulation_workers();
    }
    void ClothPhysics::pause_workers_for_testing(bool pause, int after_snapshots_count) noexcept {
        cloth_detail::s_pause_after.store(
            std::max(0, after_snapshots_count), std::memory_order_relaxed);
        cloth_detail::s_pause.store(pause, std::memory_order_release);
        // Both pause words are published above; bump only now so a worker that obtained the
        // epoch before checking them rechecks instead of sleeping through the change.
        cloth_detail::wake_simulation_workers();
    }
}  // namespace hyprimate
