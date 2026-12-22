#include "WindowMappedDrawAdmission.hpp"

namespace hyprimate::animation {
    WindowAnimationCore::Record *WindowMappedDrawAdmission::borrow_record() const {
        if (!m_ticket.valid()) return nullptr;
        auto *entry = m_core.record(m_handle);
        return entry && entry->phase.index() == m_phase ? entry : nullptr;
    }

    bool WindowMappedDrawAdmission::still_current(
        const MappedWorkerSourceBorrow &borrow, const Hooks &hooks) const {
        if (!borrow_record()) return false;
        const bool current = hooks.still_current(borrow);
        return current && borrow_record();
    }

    WindowMappedDrawAdmission::Result WindowMappedDrawAdmission::admit(
        const Facts &facts, const Hooks &hooks) {
        Result result;
        auto *entry = borrow_record();
        if (!entry || !entry->is_mapped()) {
            result.denial = Denial::NoBorrow;
            return result;
        }
        // Copy origin before any hook; never dereference the pre-hook record again.
        const WindowId origin = entry->origin;
        const auto tracked = hooks.borrow();
        entry = borrow_record();
        if (!entry || !tracked || tracked->origin != origin) {
            result.denial = entry ? Denial::NoBorrow : Denial::StaleOwner;
            return result;
        }
        const auto owner = *tracked;
        const auto check = [&] { return still_current(owner, hooks); };
        const auto stale = [&] {
            result.denial = Denial::StaleOwner;
            return result;
        };

        const auto observation = hooks.observe(owner);
        if (!check()) return stale();
        // Short-circuit preserved: source_allowed is not probed without an observation.
        const bool allowed_source = observation && hooks.source_allowed(owner, *observation);
        if (!check()) return stale();
        if (!observation) {
            result.denial = Denial::NoObservation;
            return result;
        }
        if (!allowed_source) {
            result.denial = Denial::SourceAdmission;
            return result;
        }

        entry = borrow_record();
        if (!entry || !entry->is_mapped()) return stale();
        // Short-circuit preserved: blur is not probed when mapped blur is allowed.
        const bool needs_blur = !entry->mapped().allows_mapped_blur && hooks.blur_required(owner);
        if (!check()) return stale();

        // One consistent previous receipt for every later comparison in this pass.
        const auto previous = hooks.previous(owner);
        if (!check()) return stale();
        if (needs_blur) {
            result.observation = observation;
            result.previous = previous;
            result.denial = Denial::BlurRequired;
            return result;
        }

        entry = borrow_record();
        if (!entry || !entry->is_mapped()) return stale();
        const bool window_lifecycle = entry->window_lifecycle;
        const bool publish_projected = entry->current.publish_projected_work;
        const MonitorId entry_monitor = entry->monitor;
        const double captured_scale = entry->captured_scale;
        const WindowId entry_origin = entry->origin;
        const FrameId entry_frame = entry->last_frame;
        const auto superseded = [&] {
            auto *now = borrow_record();
            return !now || !now->is_mapped() || now->monitor != entry_monitor ||
                   now->captured_scale != captured_scale || now->last_frame != entry_frame ||
                   now->origin != entry_origin;
        };

        // Handoff probe: the previous owner is only replaying the last
        // committed pose over its own isolated, freshly queued native
        // source while the new owner gets the next model step.
        // A lifecycle without a motion of its own (an Open still running
        // while the window is dragged) hands off the same way.
        const auto motion = entry->mapped().mapped_motion;
        if (window_lifecycle && (!motion || *motion == MotionKind::Move) &&
            !entry->current.owner_pending && facts.real_pass && !facts.includes_desktop_pixels &&
            facts.window == entry_origin && facts.monitor == entry_monitor && previous &&
            previous->monitor == facts.monitor && observation->monitor != 0 &&
            observation->monitor != facts.monitor && captured_scale == facts.scale &&
            facts.scale == observation->scale && previous->scale == facts.scale &&
            previous->output_transform == facts.output_transform &&
            facts.output_transform == observation->output_transform && facts.queued_source &&
            detail::same_observation(*facts.queued_source, *observation) &&
            facts.queued_source->output_transform == facts.output_transform) {
            auto projected = *observation;
            projected.screen = previous->screen;
            if (detail::same_box(facts.source, detail::source_device(projected))) {
                const bool live = hooks.canvas_pass() == PassKind::Live;
                if (!check() || superseded()) return stale();
                if (live) {
                    const bool captures = hooks.canvas_captures_pixels();
                    if (!check() || superseded()) return stale();
                    if (!captures) {
                        const auto output = hooks.monitor_facts(facts.monitor);
                        if (!check() || superseded()) return stale();
                        if (output && output->monitor == facts.monitor &&
                            output->scale == facts.scale &&
                            detail::same_box(output->screen, previous->screen)) {
                            result.allowed = result.handoff_replay = true;
                            return result;
                        }
                    }
                }
            }
        }
        if (window_lifecycle && publish_projected &&
            (observation->monitor != entry_monitor || !previous ||
                observation->workspace != previous->workspace)) {
            result.observation = observation;
            result.previous = previous;
            result.denial = Denial::ProjectedOwnerMismatch;
            return result;
        }

        bool profile_owner = false;
        if (window_lifecycle && facts.real_pass) {
            const bool captures = hooks.canvas_captures_pixels();
            if (!check() || superseded()) return stale();
            profile_owner = !captures && facts.monitor != 0 && facts.monitor == entry_monitor;
        }
        const auto queued_matches = [&] {
            if (!facts.queued_source || !previous) return false;
            const auto &queued = *facts.queued_source;
            auto current = *observation;
            current.capture = queued.capture;
            return detail::same_observation(queued, *previous) &&
                   detail::same_observation(queued, current) &&
                   queued.output_transform == observation->output_transform &&
                   queued.output_transform == previous->output_transform &&
                   detail::same_box(facts.source, detail::source_device(queued));
        };
        const bool allowed =
            !profile_owner ||
            (observation->monitor == entry_monitor && observation->scale == captured_scale &&
                previous &&
                (detail::same_box(facts.source, detail::source_device(*observation)) ||
                    queued_matches()) &&
                detail::same_box(facts.source, detail::source_device(*previous)));
        if (!allowed) {
            result.observation = observation;
            result.previous = previous;
            result.denial = Denial::OwnerSourceMismatch;
            return result;
        }

        // Short-circuit preserved in hook order: pass, then captures, then
        // only pure probe conjuncts, then monitor facts. Every fast return
        // first stores the hook result and revalidates after the hook.
        const bool workspace_source = hooks.canvas_pass() == PassKind::WorkspaceSource;
        if (!check() || superseded()) return stale();
        if (!workspace_source) {
            result.allowed = true;
            return result;
        }
        const bool captures_pixels = hooks.canvas_captures_pixels();
        if (!check() || superseded()) return stale();
        if (!captures_pixels) {
            result.allowed = true;
            return result;
        }
        if (!facts.includes_desktop_pixels && previous && observation->monitor == entry_monitor &&
            observation->scale == captured_scale &&
            (!facts.window || facts.window == entry_origin) &&
            facts.monitor == observation->monitor && facts.scale == observation->scale &&
            facts.output_transform == observation->output_transform &&
            previous->output_transform == observation->output_transform &&
            detail::same_observation(*observation, *previous) &&
            detail::same_box(facts.source, detail::source_device(*observation))) {
            const auto output = hooks.monitor_facts(observation->monitor);
            if (!check() || superseded()) return stale();
            if (output && output->monitor == observation->monitor &&
                output->scale == observation->scale &&
                detail::same_box(output->screen, observation->screen))
                result.capture_observation = observation;
        }
        result.allowed = true;
        return result;
    }
}  // namespace hyprimate::animation
