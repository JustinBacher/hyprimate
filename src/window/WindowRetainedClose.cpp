#include "WindowAnimationCore.hpp"
#include "WindowAnimationGeometry.hpp"

namespace hyprimate::animation {
    namespace {
        using Record = WindowAnimationCore::Record;

        bool same_retained_source(const Record &entry, const FadeoutFacts &facts) {
            const auto &frozen = entry.dying().fadeout_info;
            return facts.image_available && facts.fadeout == entry.fadeout() &&
                   facts.monitor == entry.monitor && facts.scale == entry.captured_scale &&
                   facts.workspace_bound == frozen.workspace_bound &&
                   (!facts.workspace_bound || facts.workspace == entry.workspace) &&
                   facts.image_size.x == frozen.image_size.x &&
                   facts.image_size.y == frozen.image_size.y;
        }

        bool same_snapshot_paint(const FadeoutFacts &old, const FadeoutFacts &current) {
            const auto &a = old.snapshot_paint;
            const auto &b = current.snapshot_paint;
            return bool(a) == bool(b) &&
                   (!a || (detail::same_box(a->source_device, b->source_device) &&
                              detail::same_box(a->bounds_device, b->bounds_device)));
        }
    }  // namespace

    bool WindowAnimationCore::refresh_fadeout(Handle handle,
        const std::optional<FadeoutFacts> &fadeout,
        const CallbackLifetime::Ticket &ticket,
        std::function_ref<std::optional<ScreenFacts>(MonitorId)> read_output,
        SuppressNative suppress_native) {
        const auto current = [&]() -> Record * {
            auto *entry = ticket.valid() ? record(handle) : nullptr;
            return entry && entry->is_dying() ? entry : nullptr;
        };
        auto *entry = current();
        if (!entry) return false;
        // The restriction belongs to the retained pixels, not the native producer's lifetime.
        if (fadeout && fadeout->no_screen_share) entry->no_screen_share = true;
        if (entry->dying().centered_close) {
            const auto output = read_output(entry->monitor);
            entry = current();
            if (!entry || !output || output->scale != entry->captured_scale ||
                !detail::same_box(output->screen, entry->closing().place.screen))
                return false;
            // Expiry is not by itself a revocation of retained pixels. Recheck mutable native
            // facts while the producer still exists.
            if (fadeout && (fadeout->no_screen_share ||
                               (fadeout->alive && (!same_retained_source(*entry, *fadeout) ||
                                                      fadeout->blurred || fadeout->pre_blur))))
                return false;
        }
        if (!fadeout || !fadeout->alive) {
            if (entry->is_native() || entry->closing().requires_posed_close_blur) return false;
            suppress_native(entry->fadeout(), false);
            return true;
        }
        auto &dying = entry->dying();
        if (entry->window_lifecycle) {
            if (!same_retained_source(*entry, *fadeout) || !is_usable(fadeout->native_box) ||
                (entry->current.owner_pending && entry->current.close_bridge_serial &&
                    !same_snapshot_paint(dying.fadeout_info, *fadeout)) ||
                !close_blur_allowed(*entry, *fadeout) || fadeout->no_screen_share)
                return false;
            if (dying.awaiting_close_presentation) {
                // Keep the snapshot and placement frozen until first presentation. Only the
                // pre-blur facts track live changes; posed blur still selects the frozen source.
                dying.fadeout_info.pre_blur = fadeout->pre_blur;
                dying.fadeout_info.pre_blur_info = fadeout->pre_blur_info;
                return true;
            }
        } else if (entry->closing().public_close_only && entry->is_owned()) {
            return true;
        }
        auto refreshed = *fadeout;
        refreshed.window_rounding = dying.fadeout_info.window_rounding;
        refreshed.window_rounding_power = dying.fadeout_info.window_rounding_power;
        dying.fadeout_info = refreshed;
        return true;
    }

    bool WindowAnimationCore::close_bridge_receipt_valid(Handle handle,
        std::uint64_t fadeout,
        const CloseBridgeReceipt &bridge,
        const CallbackLifetime::Ticket &ticket,
        const RetainedCloseReceiptHooks &hooks) {
        // Revocation and workspace hooks run only after the bridge's running/owner-pending
        // identity holds, in that order; every hook is followed by re-resolution so a hook
        // that retires the record or invalidates the ticket fails closed.
        const auto still_bridge_entry = [&]() -> Record * {
            auto *current_entry = ticket.valid() ? record(handle) : nullptr;
            return current_entry && current_entry->window_lifecycle && current_entry->is_owned() &&
                           current_entry->fadeout() == fadeout && current_entry->current.running &&
                           current_entry->current.owner_pending
                       ? current_entry
                       : nullptr;
        };
        auto *entry = record(handle);
        if (!entry || !entry->window_lifecycle || !entry->is_owned() ||
            entry->fadeout() != fadeout || !entry->current.running || !entry->current.owner_pending)
            return false;
        if (hooks.revoked(*entry)) return false;
        entry = still_bridge_entry();
        if (!entry) return false;
        if (!hooks.allowed_workspace(entry->monitor)) return false;
        entry = still_bridge_entry();
        if (!entry) return false;
        const auto view = dying_view(*entry);
        if (!view.bridge || !bridge.serial || !bridge.frame ||
            view.bridge->serial != bridge.serial || view.bridge->frame != bridge.frame ||
            !detail::same_box(view.bridge->presentation, bridge.presentation) ||
            !detail::same_box(view.bridge->bounds_device, bridge.bounds_device))
            return false;
        if (!hooks.geometry_supported(*entry, view)) return false;
        entry = still_bridge_entry();
        if (!entry) return false;
        if (entry->dying().close_interior_only &&
            !close_sampling_interior(entry->source_device, bridge.presentation))
            return false;
        const auto facts = hooks.read_fadeout(fadeout);
        entry = still_bridge_entry();
        if (!entry || !facts || !facts->alive || facts->no_screen_share || facts->blurred ||
            facts->pre_blur || !same_retained_source(*entry, *facts) ||
            !detail::same_box(facts->native_box, entry->dying().fadeout_info.native_box) ||
            !close_blur_allowed(*entry, *facts))
            return false;
        return same_snapshot_paint(entry->dying().fadeout_info, *facts);
    }

    bool WindowAnimationCore::lifecycle_close_receipt_valid(Handle handle,
        std::uint64_t fadeout,
        const ClosePoseReceipt &pose,
        bool owner,
        const CallbackLifetime::Ticket &ticket,
        const RetainedCloseReceiptHooks &hooks) {
        // Unlike the bridge, the pose check has no running/owner-pending, workspace, or
        // geometry gate, and absent/native-dead fadeout facts do not by themselves revoke
        // it. Revocation still precedes the receipt comparison, and the record is
        // re-resolved after both borrowed hooks before any live fact is trusted.
        const auto still_owner_entry = [&]() -> Record * {
            auto *current_entry = ticket.valid() ? record(handle) : nullptr;
            return current_entry && current_entry->window_lifecycle && current_entry->is_owned() &&
                           current_entry->fadeout() == fadeout
                       ? current_entry
                       : nullptr;
        };
        auto *entry = record(handle);
        if (!entry || !entry->window_lifecycle || !entry->is_owned() || entry->fadeout() != fadeout)
            return false;
        if (hooks.revoked(*entry)) return false;
        entry = still_owner_entry();
        if (!entry) return false;
        const auto view = dying_view(*entry);
        const auto &expected = owner ? view.staged : view.committed;
        if (!expected || expected->revision != pose.revision ||
            !detail::same_box(expected->presentation, pose.presentation) ||
            !detail::same_box(expected->bounds_device, pose.bounds_device) ||
            expected->pre_blur != pose.pre_blur ||
            (entry->dying().close_interior_only &&
                !close_sampling_interior(entry->source_device, pose.presentation)))
            return false;
        const auto facts = hooks.read_fadeout(fadeout);
        entry = still_owner_entry();
        if (!entry) return false;
        if (facts && facts->alive) {
            if (!same_retained_source(*entry, *facts) || !is_usable(facts->native_box) ||
                !close_blur_allowed(*entry, *facts) || facts->no_screen_share ||
                pose.pre_blur != close_pose_blur(*entry, *facts))
                return false;
            if (owner && entry->closing().recenter_close &&
                !entry->dying().awaiting_close_presentation) {
                Box latest = entry->source_device;
                latest.x = facts->native_box.x + (facts->native_box.w - latest.w) / 2;
                latest.y = facts->native_box.y + (facts->native_box.h - latest.h) / 2;
                if (!detail::same_box(latest, pose.presentation)) return false;
            }
        }
        return true;
    }
}  // namespace hyprimate::animation
