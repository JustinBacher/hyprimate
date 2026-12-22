#include <array>
#include <cstdint>

#include <dlfcn.h>

#include "Check.hpp"
#include "PluginImports.hpp"

namespace {
    int our_calls = 0;
    int foreign_calls = 0;
    int replacement() {
        return 19;
    }
    int owned_render() {
        ++our_calls;
        return 19;
    }
    int owned_apply() {
        return 3;
    }
    int foreign_render() {
        ++foreign_calls;
        return 31;
    }
}  // namespace
int main(int argc, char *const *argv) {
    if (argc != 3) return 1;
    constexpr std::array names{"hyprimate_import_value", "hyprimate_import_bias"};
    // Reloads may reuse both the library handle and its virtual addresses. Slots
    // must be rediscovered, not borrowed from the unloaded mapping.
    for (int iteration = 0; iteration < 3; ++iteration) {
        void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
        CHECK(library != nullptr);
        if (library == nullptr) return 1;
        const auto consumerValue =
            reinterpret_cast<int (*)()>(dlsym(library, "hyprimate_import_consumer"));
        CHECK(consumerValue != nullptr);
        if (consumerValue == nullptr) return 1;
        CHECK(consumerValue() == 10);
        const auto slotsValue = hyprimate::writable_plugin_imports(library, names);
        CHECK(slotsValue[0] != nullptr && slotsValue[1] != nullptr);
        if (slotsValue[0] == nullptr || slotsValue[1] == nullptr) return 1;
        void *previous = *slotsValue[0];
        *slotsValue[0] = reinterpret_cast<void *>(&replacement);
        CHECK(consumerValue() == 22);
        *slotsValue[0] = previous;
        CHECK(consumerValue() == 10);
        const std::array ownedValue{
            reinterpret_cast<void *>(&owned_render), reinterpret_cast<void *>(&owned_apply)};
        const void *original_apply = *slotsValue[1];
        const int priorForeignCalls = foreign_calls;
        const int loadGeneration = iteration;
        hyprimate::PluginImportOwnership<2> ownership;
        ownership.install(slotsValue, ownedValue, &loadGeneration);
        CHECK(consumerValue() == 22);
        *slotsValue[0] = reinterpret_cast<void *>(&foreign_render);
        int conflict_reports = 0;
        if (ownership.observe(slotsValue, ownedValue, &loadGeneration)) ++conflict_reports;
        if (ownership.observe(slotsValue, ownedValue, &loadGeneration)) ++conflict_reports;
        CHECK(conflict_reports == 1);
        CHECK(*slotsValue[0] == reinterpret_cast<void *>(&foreign_render));
        ownership.restore(slotsValue, ownedValue);
        CHECK(*slotsValue[0] == reinterpret_cast<void *>(&foreign_render));
        CHECK(*slotsValue[1] == original_apply);
        const int priorOwnedCalls = our_calls;
        CHECK(consumerValue() == 34);
        CHECK(our_calls == priorOwnedCalls);
        CHECK(foreign_calls == priorForeignCalls + 1);
        CHECK(dlclose(library) == 0);
    }
    // Keep the adapter's ownership state across an unload and immediate reload.
    // The loader may recycle both the handle and slot addresses for the new DSO.
    {
        void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
        CHECK(library != nullptr);
        if (library == nullptr) return 1;
        const auto oldSlots = hyprimate::writable_plugin_imports(library, names);
        CHECK(oldSlots[0] != nullptr && oldSlots[1] != nullptr);
        if (oldSlots[0] == nullptr || oldSlots[1] == nullptr) return 1;
        [[maybe_unused]] const auto oldHandleAddress = reinterpret_cast<std::uintptr_t>(library);
        const std::array oldSlotAddresses{reinterpret_cast<std::uintptr_t>(oldSlots[0]),
            reinterpret_cast<std::uintptr_t>(oldSlots[1])};
        const std::array ownedValue{
            reinterpret_cast<void *>(&owned_render), reinterpret_cast<void *>(&owned_apply)};
        int old_generation = 0;
        int new_generation = 1;
        hyprimate::PluginImportOwnership<2> ownership;
        ownership.install(oldSlots, ownedValue, &old_generation);
        CHECK(dlclose(library) == 0);

        library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
        CHECK(library != nullptr);
        if (library == nullptr) return 1;
        const auto slots = hyprimate::writable_plugin_imports(library, names);
        CHECK(slots[0] != nullptr && slots[1] != nullptr);
        if (slots[0] == nullptr || slots[1] == nullptr) return 1;
#if !defined(__SANITIZE_ADDRESS__)
        // The dlopen handle is a malloc'd link_map whose immediate reuse
        // ASan's allocator quarantine legitimately prevents, unlike the
        // mmap'd GOT slot addresses checked on the following lines (which
        // are the recycling this scenario actually exercises).
        CHECK(reinterpret_cast<std::uintptr_t>(library) == oldHandleAddress);
#endif
        CHECK(reinterpret_cast<std::uintptr_t>(slots[0]) == oldSlotAddresses[0]);
        CHECK(reinterpret_cast<std::uintptr_t>(slots[1]) == oldSlotAddresses[1]);
        const auto consumer =
            reinterpret_cast<int (*)()>(dlsym(library, "hyprimate_import_consumer"));
        CHECK(consumer != nullptr);
        if (consumer == nullptr) return 1;

        // A new registry generation adopts fresh imports even when the loader
        // recycles its handle and GOT slot addresses.
        int conflict_reports = 0;
        if (ownership.observe(slots, ownedValue, &new_generation)) ++conflict_reports;
        if (!ownership.conflicted() && (*slots[0] != ownedValue[0] || *slots[1] != ownedValue[1])) {
            ownership.restore(slots, ownedValue);
            ownership.install(slots, ownedValue, &new_generation);
        }
        CHECK(conflict_reports == 0);
        CHECK(*slots[0] == ownedValue[0] && *slots[1] == ownedValue[1]);
        const int previousCalls = our_calls;
        CHECK(consumer() == 22);
        CHECK(our_calls == previousCalls + 1);
        ownership.restore(slots, ownedValue);
        CHECK(dlclose(library) == 0);
    }
    // A second loader reference keeps the original mapping alive while the
    // registry reference is closed and reopened under a new load token.
    {
        void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
        void *keeper = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
        CHECK(library != nullptr && keeper != nullptr);
        if (library == nullptr || keeper == nullptr) return 1;
        const auto slots = hyprimate::writable_plugin_imports(library, names);
        CHECK(slots[0] != nullptr && slots[1] != nullptr);
        if (slots[0] == nullptr || slots[1] == nullptr) return 1;
        const std::array originals{*slots[0], *slots[1]};
        const std::array owned{
            reinterpret_cast<void *>(&owned_render), reinterpret_cast<void *>(&owned_apply)};
        int first_generation = 0;
        int second_generation = 1;
        hyprimate::PluginImportOwnership<2> ownership;
        ownership.install(slots, owned, &first_generation);
        CHECK(dlclose(library) == 0);
        ownership.suspend();
        CHECK(ownership.suspended());
        library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
        CHECK(library != nullptr);
        if (library == nullptr) return 1;
        const auto reloadedSlots = hyprimate::writable_plugin_imports(library, names);
        CHECK(reloadedSlots == slots);
        CHECK(*reloadedSlots[0] == owned[0] && *reloadedSlots[1] == owned[1]);
        CHECK(!ownership.observe(reloadedSlots, owned, &second_generation));
        CHECK(!ownership.suspended());
        // Current refresh returns when both slots already contain our callbacks.
        ownership.restore(reloadedSlots, owned);
        CHECK(*reloadedSlots[0] == originals[0]);
        CHECK(*reloadedSlots[1] == originals[1]);
        CHECK(dlclose(library) == 0);
        CHECK(dlclose(keeper) == 0);
    }
    // Teardown after unregister resolves a temporary reference to the still-live
    // mapping; the ownership helper restores only currently installed callbacks.
    {
        void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
        void *keeper = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
        CHECK(library != nullptr && keeper != nullptr);
        if (library == nullptr || keeper == nullptr) return 1;
        const auto slots = hyprimate::writable_plugin_imports(library, names);
        CHECK(slots[0] != nullptr && slots[1] != nullptr);
        if (slots[0] == nullptr || slots[1] == nullptr) return 1;
        const std::array originals{*slots[0], *slots[1]};
        const std::array owned{
            reinterpret_cast<void *>(&owned_render), reinterpret_cast<void *>(&owned_apply)};
        int generation = 0;
        hyprimate::PluginImportOwnership<2> ownership;
        ownership.install(slots, owned, &generation);
        CHECK(dlclose(library) == 0);
        ownership.suspend();
        void *temporary = dlopen(argv[1], RTLD_LAZY | RTLD_NOLOAD);
        CHECK(temporary != nullptr);
        if (temporary == nullptr) return 1;
        const auto currentSlots = hyprimate::writable_plugin_imports(temporary, names);
        CHECK(currentSlots == slots);
        ownership.restore(currentSlots, owned);
        CHECK(*currentSlots[0] == originals[0]);
        CHECK(*currentSlots[1] == originals[1]);
        CHECK(dlclose(temporary) == 0);
        CHECK(dlclose(keeper) == 0);
    }
    // A full-RELRO build must be refused without relaxing loader protections.
    void *protected_library = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    CHECK(protected_library != nullptr);
    if (protected_library == nullptr) return 1;
    const auto protectedValue = hyprimate::writable_plugin_imports(protected_library, names);
    CHECK(protectedValue[0] == nullptr && protectedValue[1] == nullptr);
    const auto consumerValue =
        reinterpret_cast<int (*)()>(dlsym(protected_library, "hyprimate_import_consumer"));
    CHECK(consumerValue != nullptr && consumerValue() == 10);
    CHECK(dlclose(protected_library) == 0);
    return g_failures == 0 ? 0 : 1;
}
