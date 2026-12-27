#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>

#include <dlfcn.h>
#include <pthread.h>

#include "Check.hpp"
#include "window/cloth/ClothResources.hpp"
#include "window/cloth/ClothWorkers.hpp"

using namespace hyprimate;

namespace {
    thread_local bool fail_next_thread = false;
    thread_local unsigned thread_attempts = 0;
    thread_local bool count_allocations = false;
    thread_local unsigned allocations = 0;

    constexpr Box WINDOW{.x = 200, .y = 150, .w = 400, .h = 300};
    constexpr Box SCREEN{.x = 0, .y = 0, .w = 1000, .h = 800};
    constexpr ClothCloseGeometry CLOSE{.edge = Edge::Bottom, .screen = SCREEN};

    bool registry_available() {
        const cloth_detail::WorkerAdmission admission;
        // Liveness, not capacity: a full pool is not a dead registry.
        return admission.registry_alive();
    }

    bool begin(SClothRuntimeResources &resources, ClothFlutter &cloth, Transition kind) {
        return resources.begin(cloth,
            kind,
            ClothParams{},
            123,
            WINDOW,
            {},
            kind == Transition::Close ? std::optional{CLOSE} : std::nullopt);
    }

    void no_owner_before_valid_admission() {
        SClothRuntimeResources resources;
        ClothFlutter cloth;
        const unsigned before = thread_attempts;
        CHECK(!registry_available());
        auto bad_params = ClothParams{};
        bad_params.shine = std::numeric_limits<double>::quiet_NaN();
        CHECK(!resources.begin(cloth, Transition::Open, bad_params, 1, WINDOW, {}));
        CHECK(!resources.begin(cloth, Transition::Close, bad_params, 1, WINDOW, {}, CLOSE));
        auto bad = WINDOW;
        bad.w = 0;
        resources.begin_movement(cloth, {}, 1, bad, WINDOW, 0);
        CHECK(!cloth.active());
        bad.w = 0.5;
        resources.begin_movement(cloth, {}, 1, WINDOW, bad, 0);
        CHECK(!cloth.active());
        for (const double elapsed :
            {-0.01, STALL_SECONDS + 0.01, std::numeric_limits<double>::quiet_NaN()}) {
            resources.begin_movement(cloth, {}, 1, WINDOW, WINDOW, elapsed);
            CHECK(!cloth.active());
        }
        auto bad_movement = ClothMovementParams{};
        bad_movement.gravity = std::numeric_limits<double>::quiet_NaN();
        resources.begin_movement(cloth, bad_movement, 1, WINDOW, WINDOW, 0);
        CHECK(!cloth.active());
        CHECK(ClothFlutter::can_update_movement(WINDOW, 0));
        CHECK(ClothFlutter::can_update_movement(WINDOW, STALL_SECONDS));
        CHECK(!registry_available());
        CHECK(thread_attempts == before);
    }

    void movement_only_and_retry() {
        SClothRuntimeResources resources;
        ClothFlutter cloth;
        const unsigned before = thread_attempts;
        fail_next_thread = true;  // The first thread is the registry reaper.
        resources.begin_movement(cloth, {}, 2, WINDOW, WINDOW, 0);
        CHECK(!fail_next_thread);
        CHECK(thread_attempts == before + 1);
        CHECK(!registry_available());
        CHECK(!cloth.active());

        resources.begin_movement(cloth, {}, 2, WINDOW, WINDOW, 0);
        CHECK(registry_available());
        CHECK(cloth.moving());
        const unsigned afterStart = thread_attempts;
        fail_next_thread = true;
        count_allocations = true;
        cloth.update_movement(WINDOW, 0);
        const bool running = cloth.advance(0);
        count_allocations = false;
        CHECK(running);
        CHECK(allocations == 0);
        CHECK(fail_next_thread);
        fail_next_thread = false;
        CHECK(thread_attempts == afterStart);
    }

    void transition_owner_failure_and_retry(Transition kind) {
        SClothRuntimeResources resources;
        ClothFlutter cloth;
        fail_next_thread = true;
        CHECK(!begin(resources, cloth, kind));
        CHECK(!fail_next_thread);
        CHECK(!registry_available());
        CHECK(begin(resources, cloth, kind));
        CHECK(cloth.active());
    }

    void transition_first_and_pool_teardown() {
        ClothFlutter retained;
        ClothFlutter retained_from_live_slot;
        {
            SClothRuntimeResources resources;
            const auto slotHandle = resources.animations.emplace();
            auto *slot = resources.animations.get(slotHandle);
            CHECK(slot != nullptr);
            if (slot == nullptr) {
                return;
            }
            // A software-instrumented worker can take longer than the production default; the wait
            // returns immediately upon completion.
            constexpr double RECORDING_DEADLINE_SECONDS = 120.0;
            CHECK(begin(resources, slot->state.cloth, Transition::Open));
            CHECK(slot->state.cloth.wait_for_recording(RECORDING_DEADLINE_SECONDS));
            retained = slot->state.cloth;
            resources.animations.clear();
            CHECK(registry_available());
            CHECK(retained.active());
            CHECK(retained.wait_for_recording(0));
            CHECK(retained.advance(0));
            const auto liveHandle = resources.animations.emplace();
            auto *live = resources.animations.get(liveHandle);
            CHECK(live != nullptr);
            if (live != nullptr) {
                CHECK(begin(resources, live->state.cloth, Transition::Open));
                CHECK(live->state.cloth.wait_for_recording(RECORDING_DEADLINE_SECONDS));
                retained_from_live_slot = live->state.cloth;
                CHECK(retained_from_live_slot.wait_for_recording(0));
            }
            CHECK(resources.animations.size() == 1);
        }
        CHECK(!registry_available());
        CHECK(retained.wait_for_recording(0));
        CHECK(retained_from_live_slot.wait_for_recording(0));
        CHECK(retained_from_live_slot.advance(0.1));
        CHECK(retained.advance(0.1));
        CHECK(retained.advance(0));
    }
}  // namespace

void *operator new(std::size_t size) {
    if (count_allocations) {
        ++allocations;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory)
    if (void *memory = std::malloc(size == 0 ? 1 : size)) {
        return memory;
    }
    throw std::bad_alloc();
}

void operator delete(void *memory) noexcept {
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory)
    std::free(memory);
}

void operator delete(void *memory, std::size_t) noexcept {
    ::operator delete(memory);
}

extern "C" int __interceptor_pthread_create(
    pthread_t *, const pthread_attr_t *, void *(*)(void *), void *) __attribute__((weak));
// Suppresses ASan's create-interceptor archive member; resolving libc directly via RTLD_NEXT
// leaves ASan thread tracking desynced and a recycled pthread_t abort with "Joining already
// joined thread"; routing through ASan's interceptor when present keeps registration.
// std::thread calls pthread_create in libstdc++, so interpose the first creation on this thread.
extern "C" int pthread_create(pthread_t *thread,
    const pthread_attr_t *attributes,
    void *(*entry)(void *),
    void *argument) noexcept {
    using Create = int (*)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
    static const auto CREATE = __interceptor_pthread_create != nullptr
                                   ? __interceptor_pthread_create
                                   : std::bit_cast<Create>(dlsym(RTLD_NEXT, "pthread_create"));
    ++thread_attempts;
    if (fail_next_thread) {
        fail_next_thread = false;
        return EAGAIN;
    }
    return CREATE != nullptr ? CREATE(thread, attributes, entry, argument) : EAGAIN;
}

int main() {
    try {
        static_assert(!std::is_copy_constructible_v<SClothRuntimeResources>);
        no_owner_before_valid_admission();
        transition_owner_failure_and_retry(Transition::Open);
        transition_owner_failure_and_retry(Transition::Close);
        movement_only_and_retry();
        transition_first_and_pool_teardown();
        return g_failures == 0 ? 0 : 1;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "non-std exception escaped main\n");
        return 1;
    }
}
