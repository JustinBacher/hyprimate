#pragma once

#include <utility>

#include "SlotPool.hpp"
#include "shared/StyleSettingsCache.hpp"

namespace hyprimate::animation {
    template <class State>
    struct Slot {
        template <class Factory>
        Slot(std::in_place_t /*tag*/, Factory &&factory) : state(std::forward<Factory>(factory)()) {
        }
        template <class... Args>
        explicit Slot(Args &&...args) : state(std::forward<Args>(args)...) {
        }
        State state;
    };
    template <class Settings, class Prepared>
    struct ResourcesData : hyprimate::SStyleSettingsCache<Settings, Prepared> {};
    template <class State, class Settings, class Prepared>
    struct ResourcesBase : ResourcesData<Settings, Prepared> {
        using AnimationPool = CSlotPool<Slot<State>>;
    };
}  // namespace hyprimate::animation
