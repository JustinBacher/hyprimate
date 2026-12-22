#include "WindowMappedPublication.hpp"

namespace hyprimate::animation {
    std::optional<Observation> WindowMappedPublication::worker_source(
        const MappedWorkerSourceHooks &hooks) {
        const auto origin = hooks.origin();
        if (!origin) return std::nullopt;
        const auto borrow = hooks.borrow(*origin);
        if (!borrow) return std::nullopt;
        auto observation = hooks.observe(*borrow);
        if (!observation || !hooks.still_mapped(*borrow) || !hooks.has_previous(*borrow) ||
            !hooks.source_allowed(*borrow, *observation) || !hooks.still_mapped(*borrow) ||
            hooks.blur_required(*borrow) || !hooks.still_mapped(*borrow))
            return std::nullopt;
        return observation;
    }

    bool WindowMappedPublication::draw_valid(const MappedWorkerDrawFacts &facts,
        const MappedWorkerDrawHooks &hooks,
        Observation *validated,
        const WindowAnimationCore &core,
        Handle handle) {
        const auto *entry = core.record(handle);
        if (!entry || !entry->is_mapped() || !entry->window_lifecycle ||
            entry->mapped().mapped_failed || !entry->current.running ||
            entry->current.owner_pending || entry->current.native_presentation ||
            !facts.has_canvas || !facts.has_image || !facts.real_pass || !hooks.canvas_is_live() ||
            hooks.canvas_captures_pixels() || !hooks.draw_allowed() ||
            facts.includes_desktop_pixels || facts.close_bridge_serial || !facts.monitor ||
            facts.monitor != entry->monitor || !facts.frame || facts.frame != entry->last_frame ||
            !facts.window || facts.window != entry->ORIGIN || !facts.worker_raster_serial)
            return false;
        if (hooks.canvas_blur_mask()) return false;
        const auto observation = hooks.worker_source();
        if (!observation) return false;
        entry = core.mapped_record(handle);
        if (!entry) return false;
        const auto previous = hooks.recorded_previous(entry->ORIGIN);
        if (!previous) return false;
        if (entry->mapped().mapped_failed || !entry->current.running ||
            entry->current.owner_pending || entry->current.native_presentation ||
            facts.monitor != entry->monitor || facts.frame != entry->last_frame ||
            observation->monitor != entry->monitor || observation->scale != entry->captured_scale ||
            observation->scale != facts.scale || previous->scale != facts.scale ||
            observation->output_transform != facts.output_transform ||
            previous->output_transform != facts.output_transform ||
            observation->workspace != previous->workspace ||
            !detail::same_box(facts.source, detail::source_device(*observation)) ||
            !detail::same_box(facts.source, detail::source_device(*previous)))
            return false;
        if (validated) *validated = *observation;
        return true;
    }

    bool WindowMappedPublication::confirm_drawn(
        const MappedWorkerDrawnHooks &hooks, WindowAnimationCore &core, Handle handle) {
        if (!hooks.drawn_close_supported() || hooks.workspace_switch()) return false;
        Observation observation;
        if (!hooks.draw_valid(observation)) return false;
        const auto previous = hooks.recorded_previous(observation.window);
        if (!previous || observation.workspace_moving || observation.monitor != previous->monitor ||
            observation.pinned != previous->pinned ||
            !detail::same_box(observation.body, previous->body) ||
            !detail::same_box(observation.capture, previous->capture) ||
            !detail::same_box(observation.screen, previous->screen))
            return false;
        if (!hooks.confirm_by_style()) return false;
        auto *entry = core.record(handle);
        if (!entry || !entry->is_mapped()) return false;
        entry->mapped().drawn_worker_place = observation;
        return true;
    }

    bool WindowMappedPublication::confirm_best_effort(std::uint64_t serial,
        MonitorId monitor,
        FrameId frame,
        const MappedWorkerBestEffortHooks &hooks,
        const WindowAnimationCore &core,
        Handle handle) {
        const auto *entry = core.record(handle);
        if (!entry || !entry->is_mapped() || entry->mapped().mapped_failed ||
            !entry->current.running || entry->current.owner_pending ||
            entry->current.native_presentation || entry->monitor != monitor || !serial || !frame ||
            !entry->mapped().drawn_worker_place || hooks.workspace_switch() ||
            !hooks.session_unlocked())
            return false;
        const auto observation = hooks.worker_source();
        if (!observation) return false;
        entry = core.mapped_record(handle);
        if (!entry || entry->monitor != monitor || !entry->mapped().drawn_worker_place ||
            entry->mapped().mapped_failed || !entry->current.running ||
            entry->current.owner_pending || entry->current.native_presentation ||
            observation->monitor != monitor || observation->workspace_moving ||
            observation->workspace != entry->mapped().drawn_worker_place->workspace ||
            observation->scale != entry->mapped().drawn_worker_place->scale ||
            observation->output_transform != entry->mapped().drawn_worker_place->output_transform ||
            !detail::same_box(observation->body, entry->mapped().drawn_worker_place->body) ||
            !detail::same_box(observation->capture, entry->mapped().drawn_worker_place->capture))
            return false;
        return hooks.confirm_by_style();
    }
}  // namespace hyprimate::animation
