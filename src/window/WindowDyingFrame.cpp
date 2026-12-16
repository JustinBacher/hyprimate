#include <chrono>
#include <cmath>

#include "WindowAnimationGeometry.hpp"
#include "WindowDyingFrame.hpp"
#include "shared/Core.hpp"

namespace hyprimate::animation {
    namespace {
        WindowAnimationCore::Record *current_record(
            WindowAnimationCore &core, Handle handle, const DyingFrameGeneration &generation) {
            return generation.ticket.valid() ? core.record(handle) : nullptr;
        }

        DyingTerminalSnapshot terminal_snapshot(const WindowAnimationCore::Record &entry) {
            return {entry.current.running,
                entry.current.interrupted,
                entry.window_lifecycle,
                !entry.current.running && !entry.current.interrupted &&
                    entry.current.publish_continuation_observation,
                entry.current.publish_continuation_observation,
                entry.fadeout(),
                entry.dying().close_revision};
        }

        bool finite_publication_geometry(const DyingTerminalApprovalFacts &facts) {
            return is_usable(facts.step_capture) &&
                   std::isfinite(facts.step_capture.x + facts.step_capture.w) &&
                   std::isfinite(facts.step_capture.y + facts.step_capture.h) &&
                   is_usable(facts.step_body) &&
                   std::isfinite(facts.step_body.x + facts.step_body.w) &&
                   std::isfinite(facts.step_body.y + facts.step_body.h);
        }

        bool valid_owner(const WindowAnimationCore::Record &record,
            Handle handle,
            const ContinuationCloseIdentity &owner) {
            if (!owner.unambiguous || owner.window != record.origin ||
                (!owner.producer.incarnation) != (!owner.producer.prepared_generation) ||
                owner.producer.handle_index != handle.index ||
                owner.producer.handle_generation != handle.generation)
                return false;
            if (owner.scope.kind == ScopeKind::Pinned)
                return record.closing().place.pinned && owner.scope.workspace == 0;
            return !record.closing().place.pinned && owner.scope.workspace != 0 &&
                   (owner.scope.kind == ScopeKind::Regular ||
                       owner.scope.kind == ScopeKind::Special);
        }
    }  // namespace

    bool WindowDyingFrame::revoked(WindowAnimationCore &core,
        Handle handle,
        const CallbackLifetime::Ticket &ticket,
        const DyingPrivacyHooks &hooks) {
        const auto current = [&]() -> WindowAnimationCore::Record * {
            auto *entry = ticket.valid() ? core.record(handle) : nullptr;
            return entry && entry->is_owned() ? entry : nullptr;
        };
        auto *entry = current();
        if (!entry) return true;
        if (entry->dying().continuation_close_owner) {
            const auto privacy = hooks.owner_privacy(entry->origin);
            entry = current();
            if (!entry) return true;
            if (privacy &&
                (privacy->state == OwnerPrivacyState::Unknown || privacy->protected_owner))
                entry->no_screen_share = true;
        }
        entry = current();
        if (!entry) return true;
        const auto facts = hooks.fadeout_facts(entry->fadeout());
        entry = current();
        if (!entry) return true;
        if (facts) {
            entry->no_screen_share |= facts->no_screen_share;
            if (!WindowAnimationCore::close_blur_allowed(*entry, *facts)) return true;
        } else if (entry->closing().requires_posed_close_blur) {
            return true;
        }
        if (entry->no_screen_share) return true;
        const bool unlocked = hooks.session_unlocked();
        return !unlocked || !current();
    }

    DyingPendingPhase WindowDyingFrame::pending_phase(WindowAnimationCore &core,
        Handle handle,
        const CallbackLifetime::Ticket &ticket,
        Clock::time_point now) {
        const auto *entry = ticket.valid() ? core.record(handle) : nullptr;
        if (!entry || entry->is_mapped()) return DyingPendingPhase::Stale;
        if (!entry->is_pending()) return DyingPendingPhase::NotPending;
        return std::chrono::duration<double>(now - entry->pending().since).count() > 1.0
                   ? DyingPendingPhase::PendingTimeout
                   : DyingPendingPhase::Pending;
    }

    DyingAwaitingPhase WindowDyingFrame::awaiting_phase(WindowAnimationCore &core,
        Handle handle,
        const CallbackLifetime::Ticket &ticket,
        const FrameStamp &stamp,
        std::optional<std::function_ref<bool(MonitorId)>> workspace_switch) {
        auto *entry = ticket.valid() ? core.record(handle) : nullptr;
        if (!entry || !entry->is_dying()) return DyingAwaitingPhase::Stale;
        if (!entry->dying().awaiting_close_presentation) return DyingAwaitingPhase::NotAwaiting;
        const auto expected_monitor = entry->monitor;
        const auto expected_frame = entry->last_frame;
        const auto expected_revision = entry->dying().close_revision;
        const bool switching = workspace_switch ? (*workspace_switch)(stamp.monitor) : false;
        entry = ticket.valid() ? core.record(handle) : nullptr;
        if (!entry || !entry->is_dying() || !entry->dying().awaiting_close_presentation ||
            entry->monitor != expected_monitor || entry->last_frame != expected_frame ||
            entry->monitor != stamp.monitor || entry->dying().close_revision != expected_revision)
            return DyingAwaitingPhase::Stale;
        if (switching) entry->last_step = stamp.now;
        return std::chrono::duration<double>(stamp.now - entry->last_step).count() >
                       STALL_WINDOW_SECONDS
                   ? DyingAwaitingPhase::PresentationTimeout
                   : DyingAwaitingPhase::Awaiting;
    }

    DyingPostAdvanceResult WindowDyingFrame::post_advance(WindowAnimationCore &core,
        Handle handle,
        const DyingPostAdvanceFacts &facts,
        const DyingPostAdvanceHooks &hooks) {
        const auto advance_current = [&]() -> WindowAnimationCore::Record * {
            auto *entry = current_record(core, handle, facts.generation);
            if (!entry || !entry->is_dying() ||
                !hooks.advance_current(
                    facts.generation.configure_revision, facts.generation.continuation_revision))
                return nullptr;
            return entry;
        };
        auto *entry = advance_current();
        if (!entry) return {};
        entry->current = facts.next;
        const auto view = WindowAnimationCore::dying_view(*entry);
        std::uint64_t expected_revision = entry->dying().close_revision;
        const auto expected_frame = entry->last_frame;
        const bool lifecycle = entry->window_lifecycle;
        const bool running = entry->current.running;
        const bool owner_pending = entry->current.owner_pending;
        if (lifecycle && running && owner_pending && view.bridge) {
            const bool allowed = hooks.geometry_allowed(*entry, view);
            entry = advance_current();
            if (!entry || entry->dying().close_revision != expected_revision ||
                entry->last_frame != expected_frame)
                return {};
            if (!allowed) return {.kind = DyingPostAdvanceResult::Kind::PendingGeometryRejected};
        }
        entry = advance_current();
        if (!entry || entry->dying().close_revision != expected_revision ||
            entry->last_frame != expected_frame)
            return {};
        if (lifecycle && running && !owner_pending) {
            const bool allowed = hooks.geometry_allowed(*entry, view);
            entry = advance_current();
            if (!entry || entry->dying().close_revision != expected_revision ||
                entry->last_frame != expected_frame)
                return {};
            if (!allowed) return {.kind = DyingPostAdvanceResult::Kind::GeometryRejected};
            ++entry->dying().close_revision;
            expected_revision = entry->dying().close_revision;
            if (!entry->dying().committed_close && !entry->dying().awaiting_close_presentation) {
                entry->dying().awaiting_close_presentation = true;
                entry->last_step = facts.now;
            }
        }
        if (entry->current.running && (!entry->current.owner_pending || view.bridge)) {
            hooks.damage_dying(*entry, view);
            entry = advance_current();
            if (!entry || entry->dying().close_revision != expected_revision ||
                entry->last_frame != expected_frame)
                return {};
        }
        return {
            .kind = DyingPostAdvanceResult::Kind::Continue, .terminal = terminal_snapshot(*entry)};
    }

    DyingTerminalPhaseResult WindowDyingFrame::terminal_phase(DyingTerminalSnapshot facts) {
        if (!facts.running && !facts.terminal_observation)
            return {DyingTerminalPhaseResult::Kind::EndFrame, facts};
        return {DyingTerminalPhaseResult::Kind::Observe, facts};
    }

    DyingTerminalAvailability WindowDyingFrame::terminal_availability(bool observation_requested,
        const DyingFrameGeneration &generation,
        std::function_ref<bool(const DyingFrameGeneration &)> revisions_current) {
        if (!observation_requested || !generation.ticket.valid() || !revisions_current(generation))
            return DyingTerminalAvailability::Unavailable;
        return DyingTerminalAvailability::Available;
    }

    DyingFirstCloseResult WindowDyingFrame::first_close_approval(WindowAnimationCore &core,
        Handle handle,
        const CallbackLifetime::Ticket &ticket,
        const DyingFirstCloseFacts &facts,
        const DyingFirstCloseHooks &hooks) {
        auto *entry = ticket.valid() ? core.record(handle) : nullptr;
        if (!entry || !entry->is_owned()) return {};
        const auto generation = hooks.generation();
        const auto is_current = [&]() -> WindowAnimationCore::Record * {
            if (!generation.ticket.valid() || !hooks.generation_current(generation) ||
                !ticket.valid())
                return nullptr;
            auto *fresh = core.record(handle);
            return fresh && fresh->is_owned() ? fresh : nullptr;
        };
        const auto close_facts = hooks.close_facts(facts.fadeout);
        entry = is_current();
        if (!entry) return {};
        const bool requested = entry->current.publish_continuation_observation;
        const bool basic =
            requested && close_facts && close_facts->alive && close_facts->image_available &&
            !close_facts->no_screen_share && entry->dying().continuation_close_owner &&
            close_facts->continuation_owner == entry->dying().continuation_close_owner &&
            close_facts->monitor == entry->monitor && close_facts->scale == entry->captured_scale &&
            close_facts->workspace_bound == entry->dying().fadeout_info.workspace_bound &&
            (!close_facts->workspace_bound || close_facts->workspace == entry->workspace) &&
            detail::same_box(close_facts->native_box, entry->dying().fadeout_info.native_box) &&
            close_facts->image_size.x == entry->dying().fadeout_info.image_size.x &&
            close_facts->image_size.y == entry->dying().fadeout_info.image_size.y;
        if (!basic) {
            DyingFirstCloseReason reason = DyingFirstCloseReason::None;
            if (facts.diagnostics && requested) {
                const bool has_owner = entry->dying().continuation_close_owner.has_value();
                const bool owner_matches =
                    close_facts &&
                    close_facts->continuation_owner == entry->dying().continuation_close_owner;
                const bool monitor_matches = close_facts && close_facts->monitor == entry->monitor;
                const bool scale_matches =
                    close_facts && close_facts->scale == entry->captured_scale;
                const bool box_matches = close_facts && detail::same_box(close_facts->native_box,
                                                            entry->dying().fadeout_info.native_box);
                if (!close_facts)
                    reason = DyingFirstCloseReason::NoFacts;
                else if (!close_facts->alive)
                    reason = DyingFirstCloseReason::Dead;
                else if (!close_facts->image_available)
                    reason = DyingFirstCloseReason::NoImage;
                else if (close_facts->no_screen_share)
                    reason = DyingFirstCloseReason::Protected;
                else if (!has_owner)
                    reason = DyingFirstCloseReason::NoCloseOwner;
                else if (!owner_matches)
                    reason = DyingFirstCloseReason::Owner;
                else if (!monitor_matches)
                    reason = DyingFirstCloseReason::Monitor;
                else if (!scale_matches)
                    reason = DyingFirstCloseReason::Scale;
                else if (!box_matches)
                    reason = DyingFirstCloseReason::Box;
                else if (!hooks.session_unlocked())
                    reason = DyingFirstCloseReason::Locked;
                else
                    reason = DyingFirstCloseReason::GeometryOrSwitch;
            }
            return {DyingFirstCloseOutcome::Rejected, reason, requested};
        }
        if (!hooks.session_unlocked())
            return {DyingFirstCloseOutcome::Rejected, DyingFirstCloseReason::Locked, requested};
        entry = is_current();
        if (!entry) return {};
        if (!facts.during_workspace_switch && hooks.workspace_switch(facts.stamp.monitor)) {
            if (!is_current()) return {};
            return {DyingFirstCloseOutcome::Rejected,
                DyingFirstCloseReason::GeometryOrSwitch,
                requested};
        }
        entry = is_current();
        if (!entry) return {};
        const auto view = WindowAnimationCore::dying_view(*entry);
        const bool geometry = hooks.geometry_allowed(*entry, view);
        entry = is_current();
        if (!entry) return {};
        if (!geometry)
            return {DyingFirstCloseOutcome::Rejected,
                DyingFirstCloseReason::GeometryOrSwitch,
                requested};
        entry->current.publish_continuation_observation = false;
        const auto step = detail::dying_step(entry->closing().place,
            entry->source_device,
            entry->captured_scale,
            true,
            entry->monitor,
            0);
        const auto finite_step =
            is_usable(step.capture) && std::isfinite(step.capture.x + step.capture.w) &&
            std::isfinite(step.capture.y + step.capture.h) && is_usable(step.body) &&
            std::isfinite(step.body.x + step.body.w) && std::isfinite(step.body.y + step.body.h);
        const auto seed = entry->continuation_event_seed;
        if (!finite_step)
            return {DyingFirstCloseOutcome::Passed, DyingFirstCloseReason::None, requested};
        hooks.approve(handle,
            *close_facts,
            facts.stamp,
            {.footprint = step.capture,
                .body = step.body,
                .capture = step.capture,
                .event_seed = seed,
                .observation_requested = true});
        if (!is_current()) return {};
        return {DyingFirstCloseOutcome::Approved, DyingFirstCloseReason::None, requested};
    }

    DyingTerminalApprovalResult WindowDyingFrame::terminal_approval(WindowAnimationCore &core,
        Handle handle,
        const DyingTerminalApprovalFacts &facts,
        const DyingTerminalApprovalHooks &hooks) {
        const auto still_current = [&]() -> WindowAnimationCore::Record * {
            if (!facts.generation.ticket.valid() || !hooks.revisions_current(facts.generation))
                return nullptr;
            auto *fresh = core.record(handle);
            return fresh && fresh->is_owned() ? fresh : nullptr;
        };
        const auto close_facts = hooks.close_facts(facts.fadeout);
        auto *entry = still_current();
        if (!entry) return {};
        const auto fail = [&](DyingTerminalApprovalReason reason) {
            return DyingTerminalApprovalResult{DyingTerminalApprovalOutcome::Rejected, reason};
        };
        if (!entry->window_lifecycle) return fail(DyingTerminalApprovalReason::Lifecycle);
        if (entry->fadeout() != facts.fadeout) return fail(DyingTerminalApprovalReason::FadeoutId);
        if (entry->dying().close_revision != facts.revision)
            return fail(DyingTerminalApprovalReason::Revision);
        if (entry->last_frame != facts.stamp.frame)
            return fail(DyingTerminalApprovalReason::LastFrame);
        if (entry->current.interrupted) return fail(DyingTerminalApprovalReason::Interrupted);
        if (!entry->current.running && !facts.terminal_observation)
            return fail(DyingTerminalApprovalReason::NotRunning);
        if (entry->current.owner_pending) return fail(DyingTerminalApprovalReason::OwnerPending);
        if (!close_facts) return fail(DyingTerminalApprovalReason::NoFacts);
        if (!close_facts->alive) return fail(DyingTerminalApprovalReason::Dead);
        if (!close_facts->image_available) return fail(DyingTerminalApprovalReason::NoImage);
        if (close_facts->no_screen_share) return fail(DyingTerminalApprovalReason::Protected);
        if (!entry->dying().continuation_close_owner)
            return fail(DyingTerminalApprovalReason::NoCloseOwner);
        if (!close_facts->continuation_owner)
            return fail(DyingTerminalApprovalReason::NoFadeoutOwner);
        if (*entry->dying().continuation_close_owner != *close_facts->continuation_owner)
            return fail(DyingTerminalApprovalReason::OwnerMismatch);
        if (!valid_owner(*entry, handle, *close_facts->continuation_owner))
            return fail(DyingTerminalApprovalReason::InvalidOwner);
        const auto expected_fadeout = entry->fadeout();
        const auto expected_frame = entry->last_frame;
        const auto expected_revision = entry->dying().close_revision;
        auto same_publication = [&]() -> WindowAnimationCore::Record * {
            auto *fresh = still_current();
            return fresh && fresh->fadeout() == expected_fadeout &&
                           fresh->last_frame == expected_frame &&
                           fresh->dying().close_revision == expected_revision
                       ? fresh
                       : nullptr;
        };
        if (!hooks.session_unlocked())
            return still_current() && !same_publication()
                       ? DyingTerminalApprovalResult{}
                       : fail(DyingTerminalApprovalReason::Locked);
        entry = same_publication();
        if (!entry) return {};
        if (close_facts->monitor != entry->monitor)
            return fail(DyingTerminalApprovalReason::Monitor);
        if (close_facts->scale != entry->captured_scale)
            return fail(DyingTerminalApprovalReason::Scale);
        if (close_facts->workspace_bound != entry->dying().fadeout_info.workspace_bound ||
            (close_facts->workspace_bound && close_facts->workspace != entry->workspace) ||
            !detail::same_box(close_facts->native_box, entry->dying().fadeout_info.native_box) ||
            close_facts->image_size.x != entry->dying().fadeout_info.image_size.x ||
            close_facts->image_size.y != entry->dying().fadeout_info.image_size.y)
            return fail(DyingTerminalApprovalReason::Geometry);
        if (!WindowAnimationCore::close_blur_allowed(*entry, *close_facts))
            return fail(DyingTerminalApprovalReason::Blur);
        const bool switched =
            !facts.during_workspace_switch && hooks.workspace_switch(facts.stamp.monitor);
        entry = same_publication();
        if (!entry) return {};
        if (switched) return fail(DyingTerminalApprovalReason::WorkspaceSwitch);
        const auto view = WindowAnimationCore::dying_view(*entry);
        const bool geometry = hooks.geometry_allowed(*entry, view);
        entry = same_publication();
        if (!entry) return {};
        if (!geometry && !(facts.terminal_observation && entry->dying().committed_close))
            return fail(DyingTerminalApprovalReason::Geometry);
        if (!finite_publication_geometry(facts)) return fail(DyingTerminalApprovalReason::Geometry);
        hooks.approve(handle,
            *close_facts,
            facts.stamp,
            {.footprint = facts.step_capture,
                .body = facts.step_body,
                .capture = facts.step_capture,
                .event_seed = facts.event_seed,
                .observation_requested = true,
                .completed = facts.terminal_observation});
        if (!same_publication()) return {};
        return {DyingTerminalApprovalOutcome::Approved};
    }
}  // namespace hyprimate::animation
