#include <chrono>

#include "WindowDyingFrame.hpp"
#include "shared/Core.hpp"

namespace hyprimate::animation {
    bool WindowDyingFrame::revoked(WindowAnimationCore &core, Handle handle,
        const CallbackLifetime::Ticket &ticket, const DyingPrivacyHooks &hooks) {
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
            if (privacy && (privacy->state == OwnerPrivacyState::Unknown || privacy->protected_owner))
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

    DyingPendingPhase WindowDyingFrame::pending_phase(WindowAnimationCore &core, Handle handle,
        const CallbackLifetime::Ticket &ticket, Clock::time_point now) {
        const auto *entry = ticket.valid() ? core.record(handle) : nullptr;
        if (!entry || entry->is_mapped()) return DyingPendingPhase::Stale;
        if (!entry->is_pending()) return DyingPendingPhase::NotPending;
        return std::chrono::duration<double>(now - entry->pending().since).count() > 1.0
            ? DyingPendingPhase::PendingTimeout : DyingPendingPhase::Pending;
    }

    DyingAwaitingPhase WindowDyingFrame::awaiting_phase(WindowAnimationCore &core, Handle handle,
        const CallbackLifetime::Ticket &ticket, const FrameStamp &stamp,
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
        return std::chrono::duration<double>(stamp.now - entry->last_step).count() > STALL_WINDOW_SECONDS
            ? DyingAwaitingPhase::PresentationTimeout : DyingAwaitingPhase::Awaiting;
    }
}  // namespace hyprimate::animation
