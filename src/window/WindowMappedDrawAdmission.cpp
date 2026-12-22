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
        const bool allowedSource = observation && hooks.source_allowed(owner, *observation);
        if (!check()) return stale();
        if (!observation) {
            result.denial = Denial::NoObservation;
            return result;
        }
        if (!allowedSource) {
            result.denial = Denial::SourceAdmission;
            return result;
        }

        entry = borrow_record();
        if (!entry || !entry->is_mapped()) return stale();
        // Short-circuit preserved: blur is not probed when mapped blur is allowed.
        const bool needsBlur = !entry->mapped().allows_mapped_blur && hooks.blur_required(owner);
        if (!check()) return stale();

        // One consistent previous receipt for every later comparison in this pass.
        const auto previous = hooks.previous(owner);
        if (!check()) return stale();
        if (needsBlur) {
            result.observation = observation;
            result.previous = previous;
            result.denial = Denial::BlurRequired;
            return result;
        }

        entry = borrow_record();
        if (!entry || !entry->is_mapped()) return stale();
        const bool window_lifecycle = entry->window_lifecycle;
        const bool publishProjected = entry->current.publish_projected_work;
        const MonitorId entryMonitor = entry->monitor;
        const double captured_scale = entry->captured_scale;
        const WindowId entryOrigin = entry->origin;
        const FrameId entryFrame = entry->last_frame;
        const auto superseded = [&] {
            auto *now = borrow_record();
            return !now || !now->is_mapped() || now->monitor != entryMonitor ||
                   now->captured_scale != captured_scale || now->last_frame != entryFrame ||
                   now->origin != entryOrigin;
        };

        // Handoff probe: the previous owner is only replaying the last
        // committed pose over its own isolated, freshly queued native
        // source while the new owner gets the next model step.
        // A lifecycle without a motion of its own (an Open still running
        // while the window is dragged) hands off the same way.
        const auto motion = entry->mapped().mapped_motion;
        if (window_lifecycle && (!motion || *motion == MotionKind::Move) &&
            !entry->current.owner_pending && facts.real_pass && !facts.includes_desktop_pixels &&
            facts.window == entryOrigin && facts.monitor == entryMonitor && previous &&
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
        if (window_lifecycle && publishProjected &&
            (observation->monitor != entryMonitor || !previous ||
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
            profile_owner = !captures && facts.monitor != 0 && facts.monitor == entryMonitor;
        }
        const auto queuedMatches = [&] {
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
            (observation->monitor == entryMonitor && observation->scale == captured_scale &&
                previous &&
                (detail::same_box(facts.source, detail::source_device(*observation)) ||
                    queuedMatches()) &&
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
        const bool workspaceSource = hooks.canvas_pass() == PassKind::WorkspaceSource;
        if (!check() || superseded()) return stale();
        if (!workspaceSource) {
            result.allowed = true;
            return result;
        }
        const bool capturesPixels = hooks.canvas_captures_pixels();
        if (!check() || superseded()) return stale();
        if (!capturesPixels) {
            result.allowed = true;
            return result;
        }
        if (!facts.includes_desktop_pixels && previous && observation->monitor == entryMonitor &&
            observation->scale == captured_scale &&
            (!facts.window || facts.window == entryOrigin) &&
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
