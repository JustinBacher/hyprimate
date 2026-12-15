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
}  // namespace hyprimate::animation
