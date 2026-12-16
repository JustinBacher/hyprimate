#include <algorithm>
#include <cmath>
#include <utility>

#include "WindowAnimationGeometry.hpp"
#include "WindowCloseBind.hpp"

namespace hyprimate::animation {
    namespace {
        bool encloses(const Box &outer, const Box &inner) {
            return is_usable(outer) && is_usable(inner) && std::isfinite(outer.x + outer.w) &&
                   std::isfinite(outer.y + outer.h) && std::isfinite(inner.x + inner.w) &&
                   std::isfinite(inner.y + inner.h) && outer.x <= inner.x && outer.y <= inner.y &&
                   outer.x + outer.w >= inner.x + inner.w && outer.y + outer.h >= inner.y + inner.h;
        }
    }  // namespace

    PendingCloseBindPlan WindowCloseBind::validate(
        const PendingCloseBindFacts &f, const PendingCloseBindHooks &h) {
        using Reason = PendingCloseBindPlan::Reason;
        PendingCloseBindPlan plan{
            .initialize_close = f.initialize_close, .initialize_style = f.initialize_style};
        plan.reason = Reason::Proceed;
        const auto fail = [&plan](Reason reason) {
            plan.reason = reason;
            return plan;
        };
        const auto facts_still_current = [&] {
            return h.still_pending() && h.facts_still_current();
        };
        if (!facts_still_current()) return fail(Reason::Stale);
        const auto &obs = f.observation;
        if (f.drawn_worker_close &&
            (!obs || obs->no_screen_share || f.fadeout.no_screen_share ||
                obs->output_transform != f.output_transform || obs->workspace != f.workspace ||
                f.fadeout.blurred || f.fadeout.pre_blur))
            return fail(Reason::DrawnWorker);
        if (!f.blur_allowed && f.requires_posed_blur) {
            h.report_blur_denied();
            if (!facts_still_current()) return fail(Reason::Stale);
        }
        if (f.public_close_only && obs && obs->monitor == f.monitor &&
            f.fadeout.monitor == f.monitor) {
            plan.public_source_valid = !f.no_screen_share && !obs->no_screen_share &&
                                       !f.fadeout.no_screen_share && obs->window == f.origin &&
                                       h.public_identity_allowed();
            if (!facts_still_current()) return fail(Reason::Stale);
        }
        const auto age = std::chrono::duration<double>(f.fadeout.now - f.since).count();
        if (!obs || obs->monitor != f.monitor || f.fadeout.monitor != f.monitor ||
            (f.public_close_only &&
                (!plan.public_source_valid || !is_usable(f.source_device) ||
                    (f.fadeout.workspace_bound && f.fadeout.workspace != f.workspace))) ||
            obs->scale != f.captured_scale || f.fadeout.scale != f.captured_scale ||
            !std::isfinite(f.fadeout.scale) || f.fadeout.scale <= 0 || f.fadeout.now < f.since ||
            age > 1.0 || f.fadeout.fadeout == 0 || !f.fadeout.alive || !f.fadeout.image_available ||
            f.fadeout.alpha <= 0 || !std::isfinite(f.fadeout.alpha) ||
            !is_usable(f.fadeout.native_box) || !std::isfinite(f.fadeout.image_size.x) ||
            !std::isfinite(f.fadeout.image_size.y) || f.fadeout.image_size.x <= 0 ||
            f.fadeout.image_size.y <= 0 || !f.blur_allowed || f.already_bound ||
            f.dying_count >= 16)
            return fail(Reason::Facts);
        if (f.recenter != RetainedCloseRecenter::None) {
            const auto &source = f.source_device;
            const bool available = f.centered_close_supported && !f.recenter_close &&
                                   !f.drawn_worker_close && !f.fadeout.blurred &&
                                   !f.fadeout.pre_blur && is_usable(source) &&
                                   std::floor(source.x) >= 0 && std::floor(source.y) >= 0 &&
                                   std::ceil(source.x + source.w) <= f.fadeout.image_size.x &&
                                   std::ceil(source.y + source.h) <= f.fadeout.image_size.y &&
                                   h.current_output_matches();
            if (!facts_still_current()) return fail(Reason::Stale);
            if (!available && (f.recenter == RetainedCloseRecenter::Required || f.recenter_close))
                return fail(Reason::RecenterRequired);
            plan.centered_close = available;
        }
        if (f.lifecycle) {
            const auto source = f.source_device;
            const Box crop{std::floor(source.x),
                std::floor(source.y),
                std::ceil(source.x + source.w) - std::floor(source.x),
                std::ceil(source.y + source.h) - std::floor(source.y)};
            const Box backing{0, 0, f.fadeout.image_size.x, f.fadeout.image_size.y};
            const bool overlaps = is_usable(crop) && is_usable(backing) && crop.x < backing.w &&
                                  crop.y < backing.h && crop.x + crop.w > 0 && crop.y + crop.h > 0;
            const bool partial = h.accepts_partial_source();
            if (!facts_still_current()) return fail(Reason::Stale);
            const auto &proof = f.fadeout.snapshot_paint;
            if ((!encloses(backing, crop) && !(partial && overlaps)) ||
                (proof && (!detail::same_box(proof->source_device, source) ||
                              !encloses(crop, proof->bounds_device))))
                return fail(Reason::LifecycleCrop);
            if (f.recenter_close && !proof) {
                Box presentation = source;
                presentation.x = f.fadeout.native_box.x + (f.fadeout.native_box.w - source.w) / 2;
                presentation.y = f.fadeout.native_box.y + (f.fadeout.native_box.h - source.h) / 2;
                if (!close_sampling_interior(source, presentation))
                    return fail(Reason::RecenterExterior);
                plan.close_interior_only = true;
            }
        }
        if (plan.initialize_style) {
            const auto source = f.source_device;
            const double left = std::clamp(-source.x, 0.0, source.w);
            const double top = std::clamp(-source.y, 0.0, source.h);
            const double right = std::clamp(f.fadeout.image_size.x - source.x, left, source.w);
            const double bottom = std::clamp(f.fadeout.image_size.y - source.y, top, source.h);
            plan.crop = {left / f.captured_scale,
                top / f.captured_scale,
                (right - left) / f.captured_scale,
                (bottom - top) / f.captured_scale};
            const bool crop_allowed = h.accepts_crop(plan.crop, source, f.captured_scale);
            if (!facts_still_current()) return fail(Reason::Stale);
            if (!crop_allowed) return fail(Reason::StyleCrop);
        }
        plan.proceed = true;
        return plan;
    }

    WindowAnimationCore::DyingState WindowCloseBind::plan_dying(
        WindowAnimationCore::PendingCapturePhase &&pending,
        const FadeoutFacts &fadeout,
        bool centered_close,
        bool close_interior_only,
        bool lifecycle) {
        const auto posed_blur = lifecycle && !pending.close.native_close_blur && fadeout.pre_blur
                                    ? fadeout.pre_blur_info
                                    : std::nullopt;
        return {.close = std::move(pending.close),
            .fadeout = fadeout.fadeout,
            .fadeout_info = fadeout,
            .close_blur_source = posed_blur,
            .continuation_close_owner = fadeout.continuation_owner,
            .close_revision = lifecycle ? std::uint64_t{1} : std::uint64_t{0},
            .centered_close = centered_close,
            .close_interior_only = close_interior_only};
    }

    WindowCloseBind::GeometryRollback WindowCloseBind::rollback_if_geometry_rejected(
        WindowAnimationCore &core,
        Handle handle,
        const CallbackLifetime::Ticket &ticket,
        std::uint64_t fadeout,
        const std::optional<DyingView> &view,
        WindowAnimationCore::PendingCapturePhase &&pending,
        const std::function_ref<bool(const WindowAnimationCore::Record &, const DyingView &)>
            &geometry_allowed) {
        if (!ticket.valid()) return GeometryRollback::Stale;
        auto *entry = core.record(handle);
        if (!entry || !entry->is_dying() || entry->fadeout() != fadeout)
            return GeometryRollback::Stale;
        const auto expected_revision = entry->dying().close_revision;
        const auto expected_frame = entry->last_frame;
        const bool candidate =
            entry->window_lifecycle && entry->current.running && !entry->current.owner_pending;
        bool rejected = false;
        if (candidate) rejected = !view || !geometry_allowed(*entry, *view);
        if (!ticket.valid()) return GeometryRollback::Stale;
        entry = core.record(handle);
        if (!entry || !entry->is_dying() || entry->fadeout() != fadeout ||
            entry->dying().close_revision != expected_revision ||
            entry->last_frame != expected_frame)
            return GeometryRollback::Stale;
        if (!rejected) return GeometryRollback::Accepted;
        entry->rollback_capture(std::move(pending));
        return GeometryRollback::RolledBack;
    }
}  // namespace hyprimate::animation
