#pragma once

#include <functional>
#include <span>

#include "WindowAnimationCore.hpp"

namespace hyprimate::animation {
    struct MappedPresentationGeometry {
        Box capture;
        Box footprint;
    };

    struct MappedPresentationHooks {
        // Pure lookup of the same mapped owner and frame. The record is
        // borrowed only until the next effect; nullptr cancels publication.
        std::function_ref<const WindowAnimationCore::Record *()> current;
        std::function_ref<void(const Box &, bool)> damage_footprint;
        std::function_ref<void(std::optional<MotionKind>, End)> retire;
        std::function_ref<void(bool native)> set_transformer;
        std::function_ref<void()> damage_window;
        // Port scratch, valid only until the next effect.
        std::function_ref<std::span<const MonitorId>(const Box &)> monitors_overlapping;
        std::function_ref<void(MonitorId)> schedule;
    };

    class WindowMappedPresentation {
      public:
        static MappedPresentationGeometry geometry(
            const Observation &observation, Box bounds) noexcept;
        static void present(const Box &footprint, const MappedPresentationHooks &hooks);
    };
}  // namespace hyprimate::animation
