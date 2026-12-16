#include <vector>

#include "WindowAnimationGeometry.hpp"
#include "WindowMappedPresentation.hpp"

namespace hyprimate::animation {
    MappedPresentationGeometry WindowMappedPresentation::geometry(
        const Observation &observation, Box bounds) noexcept {
        const Vec2 offset{observation.workspace_offset.x + observation.floating_offset.x,
            observation.workspace_offset.y + observation.floating_offset.y};
        const auto capture = detail::translated(observation.capture, offset);
        return {capture, detail::translated(bounds, {capture.x, capture.y})};
    }

    void WindowMappedPresentation::present(
        const Box &footprint, const MappedPresentationHooks &hooks) {
        const auto *entry = hooks.current();
        if (!entry) return;
        if (is_usable(footprint)) {
            hooks.damage_footprint(footprint, entry->window_lifecycle);
            entry = hooks.current();
            if (!entry) return;
        }
        if (!entry->current.running) {
            const bool interrupted = entry->current.interrupted;
            hooks.retire(interrupted ? entry->mapped().mapped_motion : std::nullopt,
                interrupted ? End::Interrupted : End::Completed);
            return;
        }
        hooks.set_transformer(entry->current.native_presentation);
        entry = hooks.current();
        if (!entry) return;
        if (!entry->window_lifecycle) {
            hooks.damage_window();
            if (!hooks.current()) return;
        }
        const auto monitors = hooks.monitors_overlapping(footprint);
        if (monitors.size() <= 1) {
            if (!monitors.empty() && hooks.current()) hooks.schedule(monitors.front());
            return;
        }
        // Scheduling can reenter the overlap query and overwrite its scratch list.
        const std::vector<MonitorId> pending(monitors.begin(), monitors.end());
        for (const auto monitor : pending) {
            if (!hooks.current()) return;
            hooks.schedule(monitor);
        }
    }
}  // namespace hyprimate::animation
