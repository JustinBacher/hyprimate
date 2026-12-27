#include <cstdio>
#include <exception>
#include <memory>
#include <vector>

#include "Check.hpp"
#include "window/TrackedWindows.hpp"
#include "window/WindowAnimationFacts.hpp"
#include "window/WindowAnimationHandle.hpp"

using namespace hyprimate::animation;

namespace {
    struct Entry {
        WindowId id;
        std::weak_ptr<int> window{};
        std::uint64_t incarnation = 0;
        bool expired = false;
        std::optional<Handle> handle{};
    };
}  // namespace

int main() {
    try {
        TrackedWindows<Entry> windows;
        CallbackLifetime callbacks;
        windows.admit({.id = 1});
        windows.admit({.id = 2});
        windows.admit({.id = 3, .expired = true, .handle = Handle{}});
        const auto first = windows.find(1)->incarnation;
        const auto second = windows.find(2)->incarnation;
        const auto *third = windows.find(3);
        windows.forget(3, third->incarnation);
        CHECK(windows.find(3) == third);
        CHECK(!windows.take_expired());

        std::vector<WindowId> visited;
        windows.for_each_existing(callbacks.ticket(), [&](const Entry &entry) {
            visited.push_back(entry.id);
            if (entry.id != 1) return;
            windows.forget(1, first);
            windows.forget(2, second);
            windows.admit({.id = 1});
            for (WindowId id = 4; id <= 1000; ++id) windows.admit({.id = id});
        });
        CHECK((visited == std::vector<WindowId>{1, 3}));
        CHECK(windows.find(3) == third);
        CHECK(windows.find(1)->incarnation > first);
        windows.forget(1, first);
        CHECK(windows.find(1));
        windows.find(3)->handle.reset();
        CHECK(windows.take_expired() == 3);
        CHECK(!windows.find(3));

        visited.clear();
        std::as_const(windows).for_each_existing(callbacks.ticket(), [&](const Entry &entry) {
            visited.push_back(entry.id);
            callbacks.invalidate();
        });
        CHECK((visited == std::vector<WindowId>{1}));

        auto object = std::make_shared<int>(7);
        windows.admit({.id = 1001, .window = object, .handle = Handle{.generation = 1}});
        const auto old = windows.borrow(*windows.find(1001), callbacks.ticket());
        constexpr Handle original{.generation = 1}, replacement{.generation = 2};
        CHECK(old.reborrow_owner(windows, original));
        CHECK(!old.reborrow_owner(windows, replacement));
        CHECK(object.use_count() == 1);

        callbacks.invalidate();
        CHECK(!old.reborrow(windows));
        CHECK(old.reborrow_for_cleanup(windows, original));
        auto *retiring = old.reborrow_for_cleanup(windows, original);
        if (!retiring) return 1;
        retiring->handle.reset();
        windows.forget(old.id(), old.incarnation());
        object.reset();
        CHECK(old.reference().expired());
        windows.admit({.id = old.id(), .handle = original});
        CHECK(!old.reborrow_for_cleanup(windows, original));
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "non-std exception escaped main\n");
        return 1;
    }
}
