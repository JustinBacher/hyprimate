#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <future>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "shared/Core.hpp"
#include "window/cloth/ClothFlutter.hpp"
#include "window/cloth/ClothPrivate.hpp"
#include "window/cloth/ClothSimulation.hpp"
#include "window/cloth/ClothWorkers.hpp"

namespace {
    // Wall-clock bound for completion waits. Waits return as soon as the run finishes; the bound
    // only detects stalls, and Valgrind needs more headroom than native runs.
    constexpr double WAIT_SECONDS = 120.0;

    struct SpawnGate {
        pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
        pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
        bool fail = false, entered = false, release = false, wait_failed = false, contended = false;
    };

    // Only the launching thread is intercepted, never unrelated reaper/helper threads.
    thread_local SpawnGate *s_spawn_gate = nullptr;
    thread_local SpawnGate *s_shutdown_gate = nullptr;
    thread_local pthread_t *s_capture_reaper = nullptr;

    struct ReaperGate {
        pthread_t thread{};
        pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
        pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
        unsigned waits = 0;
    };
    // The gate remains alive until the observed registry has shut down.
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
    std::atomic<ReaperGate *> s_reaper_gate{nullptr};

    timespec deadline(time_t seconds = 10);

    void note_reaper_wait() {
        auto *gate = s_reaper_gate.load(std::memory_order_acquire);
        if (gate != nullptr && pthread_equal(pthread_self(), gate->thread)) {
            pthread_mutex_lock(&gate->mutex);
            ++gate->waits;
            pthread_cond_broadcast(&gate->changed);
            pthread_mutex_unlock(&gate->mutex);
        }
    }

    unsigned reaper_wait_count(ReaperGate &gate) {
        pthread_mutex_lock(&gate.mutex);
        const unsigned waitsValue = gate.waits;
        pthread_mutex_unlock(&gate.mutex);
        return waitsValue;
    }

    bool wait_for_reaper_wait(ReaperGate &gate) {
        const auto limit = deadline();
        pthread_mutex_lock(&gate.mutex);
        while (gate.waits < 1) {
            if (pthread_cond_timedwait(&gate.changed, &gate.mutex, &limit) != 0) {
                break;
            }
        }
        const bool waiting = gate.waits >= 1;
        pthread_mutex_unlock(&gate.mutex);
        return waiting;
    }

    enum class WorkerFault : std::uint8_t { None, Recording, Solver };
    struct FaultAttempt {
        WorkerFault fault;
        std::promise<bool> returned;
    };

    thread_local FaultAttempt *s_launch_fault = nullptr;
    thread_local WorkerFault s_worker_fault = WorkerFault::None;

    struct WorkerStart {
        void *(*entry)(void *);
        void *argument;
        FaultAttempt attempt;
    };

    void *start_faulting_worker(void *argument) {
        const std::unique_ptr<WorkerStart> start{static_cast<WorkerStart *>(argument)};
        s_worker_fault = start->attempt.fault;
        void *const result = start->entry(start->argument);
        // The entry has already published the terminal state and cannot log after this point.
        start->attempt.returned.set_value(s_worker_fault == WorkerFault::None);
        return result;
    }

    timespec deadline(time_t seconds) {
        timespec value{};
        clock_gettime(CLOCK_REALTIME, &value);
        value.tv_sec += seconds;
        return value;
    }

    bool wait_for_flag(SpawnGate &gate, const bool &flag) {
        const auto limit = deadline(static_cast<time_t>(WAIT_SECONDS));
        pthread_mutex_lock(&gate.mutex);
        while (!flag) {
            if (pthread_cond_timedwait(&gate.changed, &gate.mutex, &limit) != 0) {
                pthread_mutex_unlock(&gate.mutex);
                return false;
            }
        }
        pthread_mutex_unlock(&gate.mutex);
        return true;
    }

    void release_gate(SpawnGate &gate) {
        pthread_mutex_lock(&gate.mutex);
        gate.release = true;
        pthread_cond_broadcast(&gate.changed);
        pthread_mutex_unlock(&gate.mutex);
    }

    struct Attempt {
        unsigned allocations = 0;
        unsigned fail_at = 0;
        std::size_t fail_size = 0;
        unsigned outstanding = 0;  // Protected by Tracker::mutex.
        void *first_allocation = nullptr;  // Protected by Tracker::mutex.
        bool first_freed = false;  // Protected by Tracker::mutex.
        pthread_t first_freed_on{};  // Protected by Tracker::mutex.
        bool injected = false;
        bool tracker_exhausted = false;
    };

    // The worker publishes recording allocation tracking to this test's longer-lived Attempt.
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
    std::atomic<Attempt *> s_recording_tracker{nullptr};

    struct Slot {
        void *pointer = nullptr;
        Attempt *owner = nullptr;
    };

    struct Tracker {
        pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
        pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
        std::array<Slot, 4096> slots{};
    };

    Tracker &tracker() {
        static Tracker instance;
        return instance;
    }

    Attempt *&current_attempt() {
        static thread_local Attempt *current = nullptr;
        return current;
    }

    void *allocate(std::size_t size, std::size_t alignment = 0) {
        constexpr std::size_t minRecordingBytes =
            hyprimate::SHEET_GRID_VERTICES * 6 * sizeof(float) * 100;
        if (s_worker_fault == WorkerFault::Solver ||
            (s_worker_fault == WorkerFault::Recording && size >= minRecordingBytes)) {
            s_worker_fault = WorkerFault::None;
            throw std::bad_alloc();
        }
        Attempt *owner_value = current_attempt();
        if (owner_value == nullptr && size >= minRecordingBytes) {
            owner_value = s_recording_tracker.load(std::memory_order_acquire);
        }
        if (owner_value != nullptr &&
            (++owner_value->allocations == owner_value->fail_at ||
                (owner_value->fail_size != 0 && size == owner_value->fail_size))) {
            owner_value->injected = true;
            throw std::bad_alloc();
        }
        void *pointer = nullptr;
        if (alignment != 0) {
            if (posix_memalign(&pointer, alignment, size != 0 ? size : 1) != 0) {
                pointer = nullptr;
            }
        } else {
            // Underlying allocation for the standalone new override; ownership passes to its
            // caller. NOLINTNEXTLINE(cppcoreguidelines-owning-memory,cppcoreguidelines-no-malloc)
            pointer = std::malloc(size != 0 ? size : 1);
        }
        if (pointer == nullptr) {
            throw std::bad_alloc();
        }
        if (owner_value != nullptr) {
            auto &state = tracker();
            pthread_mutex_lock(&state.mutex);
            Slot *empty = nullptr;
            for (auto &slot : state.slots) {
                if (slot.pointer == nullptr) {
                    empty = &slot;
                    break;
                }
            }
            if (empty == nullptr) {
                owner_value->tracker_exhausted = true;
                pthread_mutex_unlock(&state.mutex);
                // Release caller-bound storage when the tracker cannot record the allocation.
                // NOLINTNEXTLINE(cppcoreguidelines-owning-memory,cppcoreguidelines-no-malloc)
                std::free(pointer);
                throw std::bad_alloc();
            }
            *empty = {.pointer = pointer, .owner = owner_value};
            if (owner_value->first_allocation == nullptr) {
                owner_value->first_allocation = pointer;
            }
            ++owner_value->outstanding;
            pthread_mutex_unlock(&state.mutex);
        }
        return pointer;
    }

    void release(void *pointer) noexcept {
        if (pointer == nullptr) {
            return;
        }
        auto &state = tracker();
        pthread_mutex_lock(&state.mutex);
        for (auto &slot : state.slots) {
            if (slot.pointer == pointer) {
                if (!slot.owner->first_freed && slot.owner->first_allocation == pointer) {
                    slot.owner->first_freed = true;
                    slot.owner->first_freed_on = pthread_self();
                }
                --slot.owner->outstanding;
                slot = {};
                pthread_cond_broadcast(&state.changed);
                break;
            }
        }
        pthread_mutex_unlock(&state.mutex);
        // Underlying release for the standalone delete override, after updating borrowed tracker
        // slots. NOLINTNEXTLINE(cppcoreguidelines-owning-memory,cppcoreguidelines-no-malloc)
        std::free(pointer);
    }

    [[nodiscard]] unsigned wait_for_reclamation(const Attempt &attempt) {
        timespec deadline{};
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += 10;
        auto &state = tracker();
        pthread_mutex_lock(&state.mutex);
        while (attempt.outstanding != 0) {
            if (pthread_cond_timedwait(&state.changed, &state.mutex, &deadline) != 0) {
                break;
            }
        }
        const unsigned remaining = attempt.outstanding;
        pthread_mutex_unlock(&state.mutex);
        return remaining;
    }

    [[nodiscard]] bool wait_for_first_free(const Attempt &attempt) {
        timespec deadline{};
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += 10;
        auto &state = tracker();
        pthread_mutex_lock(&state.mutex);
        while (attempt.first_allocation != nullptr && !attempt.first_freed) {
            if (pthread_cond_timedwait(&state.changed, &state.mutex, &deadline) != 0) {
                break;
            }
        }
        const bool freed = attempt.first_allocation != nullptr && attempt.first_freed;
        pthread_mutex_unlock(&state.mutex);
        return freed;
    }

    [[nodiscard]] bool first_allocation_freed(const Attempt &attempt) {
        auto &state = tracker();
        pthread_mutex_lock(&state.mutex);
        const bool freed = attempt.first_allocation != nullptr && attempt.first_freed;
        pthread_mutex_unlock(&state.mutex);
        return freed;
    }
}  // namespace

// Interpose rather than --wrap: std::thread calls pthread_create from libstdc++.so.
extern "C" int __interceptor_pthread_create(
    pthread_t *, const pthread_attr_t *, void *(*)(void *), void *) __attribute__((weak));
// This definition suppresses ASan's create-interceptor archive member, so resolving
// libc directly via RTLD_NEXT leaves ASan thread tracking desynced and a recycled
// pthread_t abort with "Joining already joined thread"; routing through ASan's
// interceptor when present keeps registration.
extern "C" int pthread_create(pthread_t *thread,
    const pthread_attr_t *attributes,
    void *(*entry)(void *),
    void *argument) noexcept {
    using Create = int (*)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
    static const auto CREATE = __interceptor_pthread_create != nullptr
                                   ? __interceptor_pthread_create
                                   : std::bit_cast<Create>(dlsym(RTLD_NEXT, "pthread_create"));
    if (CREATE == nullptr) {
        return EAGAIN;
    }
    auto *gate = s_spawn_gate;
    if (gate != nullptr && gate->fail) {
        gate->entered = true;
        return EAGAIN;
    }
    WorkerStart *start = nullptr;
    if (s_launch_fault != nullptr) {
        // Test-only trampoline context; the worker takes ownership on successful creation.
        start = new (std::nothrow) WorkerStart{entry, argument, std::move(*s_launch_fault)};
        if (!start) {
            return ENOMEM;
        }
    }
    const int result =
        CREATE(thread, attributes, start ? start_faulting_worker : entry, start ? start : argument);
    if (result != 0) {
        delete start;
    }
    if (result == 0 && s_capture_reaper != nullptr) {
        *s_capture_reaper = *thread;
    }
    if (gate != nullptr && result == 0) {
        pthread_mutex_lock(&gate->mutex);
        gate->entered = true;
        pthread_cond_broadcast(&gate->changed);
        while (!gate->release) {
            // The bounded coordinator always releases this gate after observing
            // (or failing to observe) shutdown contention, so the paused launch must
            // not race a second independent timeout.
            if (pthread_cond_wait(&gate->changed, &gate->mutex) != 0) {
                gate->wait_failed = true;
                break;
            }
        }
        pthread_mutex_unlock(&gate->mutex);
    }
    return result;
}

// Observe the real reaper's condition-variable cycles without changing worker production code.
extern "C" int pthread_cond_timedwait(
    pthread_cond_t *condition, pthread_mutex_t *mutex, const timespec *limit) {
    using Wait = int (*)(pthread_cond_t *, pthread_mutex_t *, const timespec *);
    static const auto WAIT = std::bit_cast<Wait>(dlsym(RTLD_NEXT, "pthread_cond_timedwait"));
    note_reaper_wait();
    return WAIT != nullptr ? WAIT(condition, mutex, limit) : EINVAL;
}

extern "C" int pthread_cond_clockwait(
    pthread_cond_t *condition, pthread_mutex_t *mutex, clockid_t clock, const timespec *limit) {
    using Wait = int (*)(pthread_cond_t *, pthread_mutex_t *, clockid_t, const timespec *);
    static const auto WAIT = std::bit_cast<Wait>(dlsym(RTLD_NEXT, "pthread_cond_clockwait"));
    note_reaper_wait();
    return WAIT != nullptr ? WAIT(condition, mutex, clock, limit) : EINVAL;
}

extern "C" int pthread_cond_wait(pthread_cond_t *condition, pthread_mutex_t *mutex) {
    using Wait = int (*)(pthread_cond_t *, pthread_mutex_t *);
    static const auto WAIT = std::bit_cast<Wait>(dlsym(RTLD_NEXT, "pthread_cond_wait"));
    note_reaper_wait();
    return WAIT != nullptr ? WAIT(condition, mutex) : EINVAL;
}

extern "C" int __real_pthread_mutex_lock(pthread_mutex_t *mutex) noexcept;
extern "C" int __wrap_pthread_mutex_lock(pthread_mutex_t *mutex) noexcept {
    auto *gate = s_shutdown_gate;
    if (gate != nullptr) {
        s_shutdown_gate = nullptr;
        // The destructor's first lock is the lifecycle mutex. A failed trylock proves
        // shutdown actually contends with the paused launch, rather than merely being queued.
        const int result = pthread_mutex_trylock(mutex);
        if (result == 0) {
            pthread_mutex_unlock(mutex);
        }
        __real_pthread_mutex_lock(&gate->mutex);
        gate->contended = result == EBUSY;
        gate->entered = true;
        pthread_cond_broadcast(&gate->changed);
        pthread_mutex_unlock(&gate->mutex);
    }
    return __real_pthread_mutex_lock(mutex);
}

void *operator new(std::size_t size) {
    return allocate(size);
}
void *operator new[](std::size_t size) {
    return allocate(size);
}
void *operator new(std::size_t size, std::align_val_t alignment) {
    return allocate(size, static_cast<std::size_t>(alignment));
}
void *operator new[](std::size_t size, std::align_val_t alignment) {
    return allocate(size, static_cast<std::size_t>(alignment));
}
void *operator new(std::size_t size, const std::nothrow_t & /*tag*/) noexcept {
    try {
        return allocate(size);
    } catch (...) {
        return nullptr;
    }
}
void *operator new[](std::size_t size, const std::nothrow_t & /*tag*/) noexcept {
    try {
        return allocate(size);
    } catch (...) {
        return nullptr;
    }
}
void *operator new(
    std::size_t size, std::align_val_t alignment, const std::nothrow_t & /*tag*/) noexcept {
    try {
        return allocate(size, static_cast<std::size_t>(alignment));
    } catch (...) {
        return nullptr;
    }
}
void *operator new[](
    std::size_t size, std::align_val_t alignment, const std::nothrow_t & /*tag*/) noexcept {
    try {
        return allocate(size, static_cast<std::size_t>(alignment));
    } catch (...) {
        return nullptr;
    }
}
void operator delete(void *pointer) noexcept {
    release(pointer);
}
void operator delete[](void *pointer) noexcept {
    release(pointer);
}
void operator delete(void *pointer, std::size_t /*size*/) noexcept {
    release(pointer);
}
void operator delete[](void *pointer, std::size_t /*size*/) noexcept {
    release(pointer);
}
void operator delete(void *pointer, std::align_val_t /*alignment*/) noexcept {
    release(pointer);
}
void operator delete[](void *pointer, std::align_val_t /*alignment*/) noexcept {
    release(pointer);
}
void operator delete(void *pointer, std::size_t /*size*/, std::align_val_t /*alignment*/) noexcept {
    release(pointer);
}
void operator delete[](
    void *pointer, std::size_t /*size*/, std::align_val_t /*alignment*/) noexcept {
    release(pointer);
}
void operator delete(void *pointer, const std::nothrow_t & /*tag*/) noexcept {
    release(pointer);
}
void operator delete[](void *pointer, const std::nothrow_t & /*tag*/) noexcept {
    release(pointer);
}
void operator delete(
    void *pointer, std::align_val_t /*alignment*/, const std::nothrow_t & /*tag*/) noexcept {
    release(pointer);
}
void operator delete[](
    void *pointer, std::align_val_t /*alignment*/, const std::nothrow_t & /*tag*/) noexcept {
    release(pointer);
}

namespace {
    using namespace hyprimate;
    constexpr Box WINDOW{.x = 0, .y = 0, .w = 640, .h = 480};
    constexpr unsigned MAX_ALLOCATIONS = 256;

    enum class Startup : std::uint8_t { Transition, Movement };

    void start(ClothFlutter &cloth, Startup startup) {
        if (startup == Startup::Movement) {
            cloth.begin_movement((ClothMovementParams{}), 123, WINDOW);
        } else {
            constexpr std::array obstacles{Box{.x = 700, .y = 0, .w = 80, .h = 200},
                Box{.x = -100, .y = 0, .w = 80, .h = 200}};
            cloth.begin(Transition::Open, (ClothParams{}), 123, WINDOW, obstacles);
        }
    }

    struct Result {
        bool active;
        bool real_simulation;
        bool threw;
        bool retried;
        unsigned remaining;
        unsigned allocations;
    };

    [[nodiscard]] Result run_attempt(Attempt &attempt, Startup startup, unsigned fail_at) {
        bool active = false;
        bool real_simulation = false;
        bool threw = false;
        unsigned allocations = 0;
        {
            ClothFlutter cloth;
            attempt.fail_at = fail_at;
            current_attempt() = &attempt;
            try {
                start(cloth, startup);
            } catch (const std::bad_alloc &) {
                threw = true;
            }
            current_attempt() = nullptr;
            allocations = attempt.allocations;
            if (fail_at == 0) {
                real_simulation = startup == Startup::Movement
                                      ? cloth.wait_for_snapshots(2, WAIT_SECONDS)
                                      : cloth.wait_for_recording(WAIT_SECONDS);
            }
            active = cloth.active();
            cloth.reset();
        }
        const unsigned remainingValue = wait_for_reclamation(attempt);
        ClothFlutter retry;
        start(retry, startup);
        const bool retriedValue = startup == Startup::Movement
                                      ? retry.wait_for_snapshots(2, WAIT_SECONDS)
                                      : retry.wait_for_recording(WAIT_SECONDS);
        return {
            .active = active,
            .real_simulation = real_simulation,
            .threw = threw,
            .retried = retriedValue,
            .remaining = remainingValue,
            .allocations = allocations,
        };
    }

    class StderrCapture {
      public:
        StderrCapture() {
            const char *directory = std::getenv("TMPDIR");
            std::string path = directory && *directory ? directory : "/tmp";
            path += "/hyprimate-cloth-stderr-XXXXXX";
            const int fd = ::mkstemp(path.data());
            if (fd < 0) {
                return;
            }
            if (::unlink(path.c_str()) != 0) {
                (void)::close(fd);
                return;
            }
            m_file = ::fdopen(fd, "w+");
            if (!m_file) {
                (void)::close(fd);
                return;
            }
            if (std::fflush(stderr) == 0 && !std::ferror(stderr)) {
                m_saved = ::dup(STDERR_FILENO);
                m_redirected = m_saved >= 0 && ::dup2(::fileno(m_file), STDERR_FILENO) >= 0;
            }
        }
        ~StderrCapture() {
            if (m_redirected) {
                (void)std::fflush(stderr);
                (void)::dup2(m_saved, STDERR_FILENO);
            }
            if (m_saved >= 0) {
                (void)::close(m_saved);
            }
            if (m_file) {
                (void)std::fclose(m_file);
            }
        }
        StderrCapture(const StderrCapture &) = delete;
        StderrCapture &operator=(const StderrCapture &) = delete;
        StderrCapture(StderrCapture &&) = delete;
        StderrCapture &operator=(StderrCapture &&) = delete;

        [[nodiscard]] bool matches(std::string_view expected) const {
            std::array<char, 256> buffer{};
            if (!m_redirected || expected.size() >= buffer.size() || std::fflush(stderr) != 0 ||
                std::ferror(stderr)) {
                return false;
            }
            const auto sizeValue = ::pread(::fileno(m_file), buffer.data(), expected.size() + 1, 0);
            return sizeValue == static_cast<ssize_t>(expected.size()) &&
                   std::string_view{buffer.data(), expected.size()} == expected;
        }

      private:
        std::FILE *m_file = nullptr;
        int m_saved = -1;
        bool m_redirected = false;
    };

    constexpr std::string_view RECORDING_FAILURE_DIAGNOSTIC =
        "hyprimate: cloth worker operation=open seed=123 recorded=0: recording allocation failed\n";

    bool start_failed_worker(ClothFlutter &cloth, WorkerFault fault) {
        FaultAttempt attempt{.fault = fault, .returned = {}};
        auto returned = attempt.returned.get_future();
        s_launch_fault = &attempt;
        const bool recording = fault == WorkerFault::Recording;
        start(cloth, recording ? Startup::Transition : Startup::Movement);
        s_launch_fault = nullptr;
        if (!cloth.active() ||
            returned.wait_for(std::chrono::duration<double>(WAIT_SECONDS)) !=
                std::future_status::ready ||
            !returned.get()) {
            return false;
        }
        return recording ? !cloth.wait_for_recording(0) : !cloth.wait_for_snapshots(2, 0);
    }

    bool worker_failure_diagnostic(WorkerFault fault) {
        const StderrCapture capture;
        const bool recording = fault == WorkerFault::Recording;
        const std::string_view expected =
            recording
                ? RECORDING_FAILURE_DIAGNOSTIC
                : "hyprimate: cloth worker operation=move seed=123 recorded=0: solver failure\n";
        ClothFlutter cloth;
        if (!start_failed_worker(cloth, fault) || !capture.matches("")) {
            return false;
        }
        // A second playback of a failed transition shares its run and report claim.
        auto retained = recording ? cloth : ClothFlutter{};
        const bool fallback = cloth.active() && cloth.advance(0);
        if (!fallback || !capture.matches(expected)) {
            return false;
        }
        const bool retainedFallback = !recording || (retained.active() && retained.advance(0));
        cloth.advance(.2);
        retained.advance(.2);
        const bool recovered = !cloth.active() && cloth.opacity() == 1 &&
                               (!recording || (!retained.active() && retained.opacity() == 1));
        start(cloth, recording ? Startup::Transition : Startup::Movement);
        const bool retried = recording ? cloth.wait_for_recording(WAIT_SECONDS)
                                       : cloth.wait_for_snapshots(2, WAIT_SECONDS);
        return retainedFallback && recovered && retried && capture.matches(expected);
    }

    bool superseded_playback_does_not_claim_failure(bool keep_retained) {
        const StderrCapture capture;
        ClothFlutter cloth;
        if (!start_failed_worker(cloth, WorkerFault::Recording) || !capture.matches("")) {
            return false;
        }
        auto retained = keep_retained ? cloth : ClothFlutter{};
        // Replace the completed failure without advancing its playback.
        start(cloth, Startup::Movement);
        const bool quiet =
            cloth.wait_for_snapshots(2, WAIT_SECONDS) && cloth.advance(0) && capture.matches("");
        if (!keep_retained) {
            return quiet;
        }
        // The retained copy still owns the old generation and can claim its diagnostic.
        const bool retainedFallback = retained.active() && retained.advance(0);
        retained.advance(.2);
        return quiet && retainedFallback && !retained.active() &&
               capture.matches(RECORDING_FAILURE_DIAGNOSTIC);
    }

    bool worker_cancellation_is_quiet(bool fail_before_stop) {
        const StderrCapture capture;
        ClothFlutter cloth;
        bool prepared = true;
        {
            const ClothPhysics physics;
            if (fail_before_stop) {
                prepared =
                    start_failed_worker(cloth, WorkerFault::Recording) && capture.matches("");
            } else {
                ClothPhysics::pause_workers_for_testing(true);
                start(cloth, Startup::Transition);
            }
            // Shutdown cancels the generation before its still-committed playback can claim it.
        }
        if (!prepared || !capture.matches("") || !cloth.active() || cloth.wait_for_recording(0) ||
            !cloth.advance(0)) {
            return false;
        }
        cloth.advance(.2);
        return !cloth.active() && cloth.opacity() == 1 && capture.matches("");
    }

    bool invalid_sample_preserves_published_prefix() {
        const auto run = std::make_unique<ClothFlutter::Run>();
        run->kind = Transition::Close;
        run->window = run->screen = WINDOW;
        run->frames = 4;
        run->outside_frame.store(run->frames, std::memory_order_relaxed);
        run->start = cloth_detail::rest_grid();
        cloth_detail::SimInput input;
        input.flutter = 0.5;
        // A close records its initial pose before using the gust phase on its first step.
        input.phase_b = std::numeric_limits<double>::quiet_NaN();
        const auto reason = cloth_detail::simulate(*run, input);
        return reason == cloth_detail::TerminalReason::RecordingFailure &&
               run->recorded.load(std::memory_order_acquire) == 1;
    }

    bool restart_allocation_failure() {
        ClothFlutter cloth;
        cloth.begin_movement({}, 1, WINDOW);
        bool ready = cloth.wait_for_snapshots(2, WAIT_SECONDS);
        for (int step = 1; step <= 64 && ready; ++step) {
            // At step 64 the sheet has reached the settling fallback, before it expires.
            cloth.advance(1.0 / 120);
            if (step < 60) {
                ready = cloth.wait_for_snapshots(step + 2, WAIT_SECONDS);
            }
        }
        Attempt attempt;
        attempt.fail_at = 1;
        current_attempt() = &attempt;
        cloth.update_movement(Box{.x = 10, .y = 0, .w = 640, .h = 480}, 1.0 / 120);
        current_attempt() = nullptr;
        const bool active = cloth.active();
        const bool injected = ready && attempt.injected;
        const unsigned remaining = injected && !active ? wait_for_reclamation(attempt) : 0;
        const bool failedSafely = injected && !active && remaining == 0;
        cloth.begin_movement({}, 2, WINDOW);
        const bool retried = cloth.wait_for_snapshots(2, WAIT_SECONDS);
        if (!failedSafely || !retried) {
            (void)std::fprintf(stderr,
                "movement restart allocation failure: "
                "ready=%d injected=%d active=%d "
                "remaining=%u retried=%d\n",
                static_cast<int>(ready),
                static_cast<int>(injected),
                static_cast<int>(active),
                remaining,
                static_cast<int>(retried));
        }
        return failedSafely && retried;
    }

    bool interrupted_close_allocation_failure() {
        ClothFlutter cloth;
        cloth.begin_movement({}, 1, WINDOW);
        if (!cloth.wait_for_snapshots(2, WAIT_SECONDS)) {
            return false;
        }
        Attempt attempt;
        attempt.fail_size = sizeof(ClothFlutter::Run::SolverInput);
        current_attempt() = &attempt;
        cloth.begin(Transition::Close, {}, 2, WINDOW, {});
        current_attempt() = nullptr;
        const bool failedSafely =
            attempt.injected && !cloth.active() && wait_for_reclamation(attempt) == 0;
        cloth.begin(Transition::Close, {}, 3, WINDOW, {});
        return failedSafely && cloth.wait_for_recording(WAIT_SECONDS);
    }

    struct Launch {
        ClothFlutter cloth;
        Startup startup = Startup::Movement;
        SpawnGate gate;
    };

    void *launch_thread(void *argument) {
        auto &launch = *static_cast<Launch *>(argument);
        s_spawn_gate = &launch.gate;
        start(launch.cloth, launch.startup);
        s_spawn_gate = nullptr;
        return nullptr;
    }

    struct Shutdown {
        std::unique_ptr<ClothPhysics> physics;
        SpawnGate gate;
    };

    void *shutdown_thread(void *argument) {
        auto &shutdown = *static_cast<Shutdown *>(argument);
        s_shutdown_gate = &shutdown.gate;
        shutdown.physics.reset();
        s_shutdown_gate = nullptr;
        release_gate(shutdown.gate);  // completed
        return nullptr;
    }

    bool movement_copy_does_not_keep_an_idle_worker() {
        Attempt attempt;  // Outlives any tracked allocations reclaimed by the reaper.
        const ClothPhysics physics;
        ClothFlutter producer;
        current_attempt() = &attempt;
        start(producer, Startup::Movement);
        current_attempt() = nullptr;
        if (!attempt.first_allocation || !producer.wait_for_snapshots(2, WAIT_SECONDS)) {
            return false;
        }
        auto retained = producer;
        producer.reset();
        // The retained pose can still play, but nobody can post another movement target.
        return wait_for_first_free(attempt) && retained.advance(0);
    }

    bool recording_is_destroyed_on_reaper() {
        // Strong owners are exactly the registry entry, the worker capture and the Lease.
        // Holding only a weak handle lets both emitters drop before publication, which is
        // what makes finished() && released() a last-owner proof for the reaper.
        ReaperGate gate;
        s_capture_reaper = &gate.thread;
        const ClothPhysics physics;
        s_capture_reaper = nullptr;
        s_reaper_gate.store(&gate, std::memory_order_release);
        ClothPhysics::pause_workers_for_testing(true, 1);
        static Attempt recording;  // Outlives a timeout and any asynchronous reclamation.
        auto run = std::make_shared<ClothFlutter::Run>();
        run->kind = Transition::Close;
        run->window = run->screen = WINDOW;
        run->frames = 169;
        run->outside_frame.store(run->frames, std::memory_order_relaxed);
        run->start = cloth_detail::rest_grid();
        const std::weak_ptr<ClothFlutter::Run> observed = run;
        std::shared_ptr<cloth_detail::Lease> lease;
        s_recording_tracker.store(&recording, std::memory_order_release);
        {
            const cloth_detail::WorkerAdmission admission;
            if (admission.available()) {
                lease = admission.launch_transition(run, cloth_detail::SimInput{});
            }
        }
        run.reset();
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        bool recorded = false;
        while (std::chrono::steady_clock::now() < limit) {
            if (const auto observedRun = observed.lock()) {
                recorded = observedRun->recorded.load(std::memory_order_acquire) >= 1;
                if (recorded || observedRun->finished()) {
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const bool recordedValue = lease && recorded && !first_allocation_freed(recording);
        const bool reaperWaiting = recordedValue && wait_for_reaper_wait(gate);
        const unsigned waitsAtIdle = reaper_wait_count(gate);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        // No timed wait drives retirement: an idle reaper stays in its predicate wait.
        const bool idleNoPoll = reaperWaiting && reaper_wait_count(gate) == waitsAtIdle &&
                                !first_allocation_freed(recording) && !observed.expired();
        lease.reset();
        const bool freed = wait_for_first_free(recording);
        s_reaper_gate.store(nullptr, std::memory_order_release);
        s_recording_tracker.store(nullptr, std::memory_order_release);
        bool expired = observed.expired();
        while (!expired && std::chrono::steady_clock::now() < limit) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            expired = observed.expired();
        }
        return recordedValue && idleNoPoll && freed && expired &&
               pthread_equal(recording.first_freed_on, gate.thread);
    }

    bool shutdown_during_launch(Startup startup) {
        Shutdown shutdown{.physics = std::make_unique<ClothPhysics>(), .gate = {}};
        Launch launch;
        launch.startup = startup;
        pthread_t launcher{};
        if (pthread_create(&launcher, nullptr, launch_thread, &launch) != 0) {
            return false;
        }
        const bool launchEntered = wait_for_flag(launch.gate, launch.gate.entered);
        pthread_t closer{};
        const int closerError = pthread_create(&closer, nullptr, shutdown_thread, &shutdown);
        const bool closerStarted = closerError == 0;
        const bool shutdownEntered =
            closerStarted && wait_for_flag(shutdown.gate, shutdown.gate.entered);
        pthread_mutex_lock(&shutdown.gate.mutex);
        const bool shutdownBlocked = shutdown.gate.contended && !shutdown.gate.release;
        pthread_mutex_unlock(&shutdown.gate.mutex);
        release_gate(launch.gate);
        pthread_join(launcher, nullptr);
        if (closerStarted) {
            pthread_join(closer, nullptr);
        }
        launch.cloth.reset();
        start(launch.cloth, startup);
        const bool noRuntimeIdle = !launch.cloth.active();
        const ClothPhysics retry;
        start(launch.cloth, startup);
        const bool ready = startup == Startup::Movement
                               ? launch.cloth.wait_for_snapshots(2, WAIT_SECONDS)
                               : launch.cloth.wait_for_recording(WAIT_SECONDS);
        const bool passedValue = launchEntered && shutdownEntered && shutdownBlocked &&
                                 !launch.gate.wait_failed && noRuntimeIdle && ready;
        if (!passedValue) {
            const char *const name = startup == Startup::Movement ? "movement" : "transition";
            (void)std::fprintf(stderr,
                "%s shutdown during launch failed: "
                "launch_entered=%d shutdown_entered=%d closer_error=%d "
                "shutdown_blocked=%d launch_wait_failed=%d "
                "no_runtime_idle=%d ready=%d\n",
                name,
                static_cast<int>(launchEntered),
                static_cast<int>(shutdownEntered),
                static_cast<int>(closerError),
                static_cast<int>(shutdownBlocked),
                static_cast<int>(launch.gate.wait_failed),
                static_cast<int>(noRuntimeIdle),
                static_cast<int>(ready));
        }
        return passedValue;
    }

    // First-owner allocation failures must also leave the runtime retryable.
    bool owner_lifetimes() {
        for (unsigned fail_at = 1; fail_at <= 2; ++fail_at) {
            Attempt attempt;
            attempt.fail_at = fail_at;
            bool allocation_failed = false;
            current_attempt() = &attempt;
            try {
                const ClothPhysics failValue;
            } catch (const std::bad_alloc &) {
                allocation_failed = true;
            }
            current_attempt() = nullptr;
            const unsigned remaining =
                allocation_failed && attempt.injected ? wait_for_reclamation(attempt) : 0;
            if (!allocation_failed || !attempt.injected || remaining != 0) {
                (void)std::fprintf(stderr,
                    "owner lifetime: first-owner allocation %u "
                    "failed: threw=%d injected=%d remaining=%u\n",
                    fail_at,
                    static_cast<int>(allocation_failed),
                    static_cast<int>(attempt.injected),
                    remaining);
                return false;
            }
        }
        // Reaper construction failure must not poison the next first owner.
        SpawnGate failure;
        failure.fail = true;
        bool threw = false;
        s_spawn_gate = &failure;
        try {
            const ClothPhysics failValue;
        } catch (const std::system_error &) {
            threw = true;
        }
        s_spawn_gate = nullptr;
        if (!threw || !failure.entered) {
            (void)std::fprintf(stderr,
                "owner lifetime: reaper construction failure "
                "not observed: threw=%d entered=%d\n",
                static_cast<int>(threw),
                static_cast<int>(failure.entered));
            return false;
        }
        auto first = std::make_unique<ClothPhysics>();
        const ClothPhysics second;
        ClothFlutter cloth;
        start(cloth, Startup::Movement);
        first.reset();
        const bool ready = cloth.wait_for_snapshots(2, WAIT_SECONDS);
        if (!ready) {
            (void)std::fprintf(stderr,
                "owner lifetime: first owner did not start "
                "after reaper construction failure\n");
        }
        return ready;
    }
}  // namespace

int main() {
    // Attempts outlive physics shutdown, including any timed-out worker cleanup.
    std::array<std::array<Attempt, MAX_ALLOCATIONS + 1>, 2> attempts{};
    Attempt warm_attempt;
    bool passed = owner_lifetimes();
    if (!movement_copy_does_not_keep_an_idle_worker()) {
        std::fputs("retained movement kept its cancelled producer alive\n", stderr);
        passed = false;
    }
    passed = shutdown_during_launch(Startup::Transition) && passed;
    passed = shutdown_during_launch(Startup::Movement) && passed;
    if (!recording_is_destroyed_on_reaper()) {
        std::fputs("cloth recording was not reclaimed by its reaper\n", stderr);
        passed = false;
    }
    if (!worker_cancellation_is_quiet(false)) {
        std::fputs("cancelled cloth worker did not fall back silently\n", stderr);
        passed = false;
    }
    if (!worker_cancellation_is_quiet(true)) {
        std::fputs("shutdown did not suppress an unclaimed cloth failure\n", stderr);
        passed = false;
    }
    const ClothPhysics physics;
    if (!worker_failure_diagnostic(WorkerFault::Recording)) {
        std::fputs("worker recording allocation failure diagnostic/retry failed\n", stderr);
        passed = false;
    }
    if (!worker_failure_diagnostic(WorkerFault::Solver)) {
        std::fputs("worker solver failure diagnostic/retry failed\n", stderr);
        passed = false;
    }
    if (!superseded_playback_does_not_claim_failure(false)) {
        std::fputs("superseded cloth failure was not discarded quietly\n", stderr);
        passed = false;
    }
    if (!superseded_playback_does_not_claim_failure(true)) {
        std::fputs(
            "retained cloth playback did not claim the superseded original's failure\n", stderr);
        passed = false;
    }
    if (!invalid_sample_preserves_published_prefix()) {
        std::fputs("cloth recording rejection did not preserve its published prefix\n", stderr);
        passed = false;
    }
    if (!interrupted_close_allocation_failure()) {
        std::fputs("interrupted cloth close allocation failure/retry failed\n", stderr);
        passed = false;
    }
    // Filling every admissible slot (admission caps live runs) sizes the registry; reaping the
    // first run leaves one free slot. The warm attempt can own retained registry storage and
    // must outlive physics.
    {
        const auto warmCount = std::clamp(std::thread::hardware_concurrency() / 3U, 1U, 4U);
        std::vector<ClothFlutter> warm(warmCount);
        current_attempt() = &warm_attempt;
        start(warm.front(), Startup::Movement);
        current_attempt() = nullptr;
        if (!warm.front().moving() || warm_attempt.tracker_exhausted) {
            (void)std::fprintf(stderr,
                "cloth registry warmup failed: moving=%d tracker_exhausted=%d\n",
                static_cast<int>(warm.front().moving()),
                static_cast<int>(warm_attempt.tracker_exhausted));
            return 1;
        }
        for (std::size_t index = 1; index < warm.size(); ++index) {
            start(warm.at(index), Startup::Movement);
            if (!warm.at(index).moving()) {
                (void)std::fprintf(
                    stderr, "cloth registry warmup failed: slot %zu not moving\n", index);
                return 1;
            }
        }
        warm.front().reset();
        if (!wait_for_first_free(warm_attempt)) {
            (void)std::fputs("cloth registry warmup reclamation timed out\n", stderr);
            return 1;
        }
        for (std::size_t index = 1; index < warm.size(); ++index) {
            warm.at(index).reset();
        }
    }

    passed = restart_allocation_failure() && passed;
    {
        ClothFlutter cloth;
        cloth.begin_movement({}, 123, WINDOW);
        const bool ready = cloth.wait_for_snapshots(2, WAIT_SECONDS);
        Attempt retune_attempt;
        retune_attempt.fail_at = 1;
        current_attempt() = &retune_attempt;
        cloth.set_movement_params(ClothMovementParams{.gravity = 2});
        cloth.advance(1.0 / 120);
        current_attempt() = nullptr;
        if (!ready || !cloth.moving() || retune_attempt.allocations != 0 ||
            retune_attempt.injected) {
            (void)std::fprintf(stderr, "movement retune allocated or lost its lease\n");
            passed = false;
        }
    }
    for (const auto startupValue : {Startup::Transition, Startup::Movement}) {
        SpawnGate failure;
        failure.fail = true;
        ClothFlutter cloth;
        s_spawn_gate = &failure;
        start(cloth, startupValue);
        s_spawn_gate = nullptr;
        const bool failedSafely = failure.entered && !cloth.active();
        start(cloth, startupValue);
        const bool retriedValue = startupValue == Startup::Movement
                                      ? cloth.wait_for_snapshots(2, WAIT_SECONDS)
                                      : cloth.wait_for_recording(WAIT_SECONDS);
        if (!failedSafely || !retriedValue) {
            (void)std::fprintf(stderr, "thread spawn failure/retry failed\n");
            passed = false;
        }
    }
    constexpr std::array modes{Startup::Transition, Startup::Movement};
    for (std::size_t mode_index = 0; mode_index < modes.size(); ++mode_index) {
        const Startup startupValue = modes.at(mode_index);
        const char *const name = startupValue == Startup::Movement ? "movement" : "transition";
        auto &cases = attempts.at(mode_index);
        const Result baseline = run_attempt(cases.front(), startupValue, 0);
        const unsigned count = baseline.allocations;
        if (!baseline.active || !baseline.real_simulation || baseline.threw ||
            baseline.remaining != 0 || cases.front().injected || cases.front().tracker_exhausted ||
            count == 0 || count > MAX_ALLOCATIONS) {
            (void)std::fprintf(stderr,
                "%s baseline failed: active=%d real_simulation=%d threw=%d remaining=%u "
                "allocations=%u tracker_exhausted=%d\n",
                name,
                static_cast<int>(baseline.active),
                static_cast<int>(baseline.real_simulation),
                static_cast<int>(baseline.threw),
                baseline.remaining,
                count,
                static_cast<int>(cases.front().tracker_exhausted));
            passed = false;
        }
        const unsigned limit = count < MAX_ALLOCATIONS ? count : MAX_ALLOCATIONS;
        for (unsigned index = 1; index <= limit; ++index) {
            Attempt &attempt = cases.at(index);
            const Result result = run_attempt(attempt, startupValue, index);
            if (!attempt.injected || attempt.tracker_exhausted || result.remaining != 0 ||
                result.threw || !result.retried) {
                (void)std::fprintf(stderr,
                    "%s allocation %u failed: injected=%d remaining=%u tracker_exhausted=%d\n",
                    name,
                    index,
                    static_cast<int>(attempt.injected),
                    result.remaining,
                    static_cast<int>(attempt.tracker_exhausted));
                passed = false;
            }
        }
    }
    if (!passed) {
        (void)std::fprintf(stderr, "cloth runtime lifetime/failure regression failed\n");
    }
    return passed ? 0 : 1;
}
