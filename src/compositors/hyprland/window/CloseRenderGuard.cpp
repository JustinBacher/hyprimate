#include <ranges>

#include <hyprland/src/desktop/state/FadingOutState.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/render/scene/SceneSelection.hpp>

#include "AnimationCloseRendererPrivate.hpp"
#include "CloseRenderGuard.hpp"
#include "HyprAnimationCanvas.hpp"
#include "HyprWindowPort.hpp"
#include "StyleTypes.hpp"
#include "compositors/hyprland/window/HyprWindowAnimationBinding.hpp"
#include "diagnostics/WindowEvidence.hpp"
#include "diagnostics/WorkerReceiptMarker.hpp"

using namespace hyprimate::animation;
using namespace hyprimate::animation::close_detail;

bool CloseRenderGuard::bridge_current() const {
    const auto *bridge = bridge_receipt();
    if (!bridge || !handle || !renderer.valid() || !model.valid()) return false;
    const auto view = animations->dying_view_for(fadeout);
    return view && view->handle == *handle && view->bridge &&
           view->bridge->serial == bridge->serial && view->bridge->frame == bridge->frame;
}

void CloseRenderGuard::physical_failure(Render::CRenderContext &ctx) const {
    if (is_public_close_only() && handle && renderer.valid() && model.valid() &&
        bridge_physical_monitor(ctx, monitor) && (!bridge_route() || bridge_current())) {
        animations->interrupt_public_close(*handle);
    }
}

void CloseRenderGuard::physical_presented(Render::CRenderContext &ctx, bool submitted) const {
    if (const auto *bridge = bridge_receipt()) {
        if (submitted && bridge_current() && bridge_physical_monitor(ctx, monitor) && valid(ctx))
            animations->confirm_close_bridge_presented(*handle, fadeout, *bridge);
        else if (!submitted)
            physical_failure(ctx);
        return;
    }
    if (is_public_close_only() && handle && renderer.valid() && model.valid() &&
        bridge_physical_monitor(ctx, monitor)) {
        if (const auto *pose = pose_route()) {
            const bool confirmed = submitted && pose->is_owner && valid(ctx) &&
                                   animations->confirm_lifecycle_close_presented(
                                       *handle, fadeout, pose->receipt.revision, Clock::now());
#ifdef HYPRIMATE_DIAGNOSTICS
            // Diagnostics only: key the receipt to this guard's fadeout and
            // pose revision, and emit it only after the real lifecycle
            // confirmation above succeeded. Raster evidence is recorded
            // only for non-worker draws (WindowRenderer), so a worker pose
            // must not lose the receipt; with no raster its fields are 0
            // rather than borrowed from another frame. Plain and bridge
            // routes emit no line here.
            if (confirmed && hyprimate::window_evidence::enabled()) {
                const auto *scope = hyprimate::window_evidence::current;
                const bool have_raster = scope && scope->raster.valid;
                const auto monitor_id = port->monitor_identity(monitor);
                const auto output_frame = hyprimate::window_evidence::frame(monitor_id, &ctx);
                std::fprintf(stderr,
                    "[hyprimate] window-evidence close window=%llu handle=%u:%u renderer=%p "
                    "context=%p monitor=%llu frame=%llu output=%llu event=%u tick=%llu "
                    "acquisition=%llu fadeout=%llu revision=%llu source=%.17g,%.17g,%.17g,%.17g "
                    "bounds=%.17g,%.17g,%.17g,%.17g route=lifecycle-pose-owner\n",
                    have_raster ? static_cast<unsigned long long>(scope->raster.window) : 0ULL,
                    handle->index,
                    handle->generation,
                    have_raster ? const_cast<void *>(scope->raster.renderer) : nullptr,
                    static_cast<void *>(&ctx),
                    static_cast<unsigned long long>(
                        have_raster ? scope->raster.monitor : monitor_id),
                    have_raster ? static_cast<unsigned long long>(scope->raster.model_frame)
                                : static_cast<unsigned long long>(output_frame),
                    static_cast<unsigned long long>(output_frame),
                    have_raster ? scope->raster.event : 0U,
                    have_raster ? static_cast<unsigned long long>(scope->raster.tick) : 0ULL,
                    have_raster ? static_cast<unsigned long long>(scope->raster.acquisition) : 0ULL,
                    static_cast<unsigned long long>(fadeout),
                    static_cast<unsigned long long>(pose->receipt.revision),
                    snapshot_source.x,
                    snapshot_source.y,
                    snapshot_source.w,
                    snapshot_source.h,
                    pose->receipt.bounds_device.x,
                    pose->receipt.bounds_device.y,
                    pose->receipt.bounds_device.w,
                    pose->receipt.bounds_device.h);
            }
#endif
            if (!confirmed) {
                physical_failure(ctx);
            }
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
            else {
                hyprimate::diagnostics::worker_receipt::accept(handle->index,
                    handle->generation,
                    port->monitor_identity(monitor),
                    pose->receipt.revision,
                    true);
            }
#endif
        } else {
            if (valid(ctx))
                animations->confirm_public_close_presented(*handle, Clock::now(), submitted);
        }
    }
}

bool CloseRenderGuard::valid(Render::CRenderContext &ctx, bool require_native) const {
    if (!renderer.valid() || !model.valid()) {
        return false;
    }
    // An obsolete queued bridge must not revoke a newer real Close.
    if (bridge_route() && (!bridge_physical_monitor(ctx, monitor) || !bridge_current()))
        return false;
    const auto deny = [&] {
        if (!require_native) {
            physical_failure(ctx);
        }
        return false;
    };
    if (is_public_close_only() &&
        (!port->session_unlocked() || !monitor || ctx.m_data.pMonitor.lock() != monitor)) {
        return deny();
    }
    const bool capture = capture_or_replay(ctx);
    const auto allowed = [&](bool private_content) {
        return ctx.shouldRenderContent(private_content) &&
               (!(is_public_close_only() || capture) || !private_content);
    };
    if (!allowed(is_no_screen_share())) {
        return deny();
    }
    const auto id = native ? port->fadeout_identity(native) : fadeout;
    if (native) {
        const auto sourceValue = native->source();
        const auto workspaceValue = native->workspace().lock();
        if (!allowed(sourceValue.noScreenShare) || native->monitor().lock() != monitor ||
            (workspaceValue && workspaceValue != workspace) ||
            Render::sceneFadeoutPlane(
                Render::eSceneMode::MONITOR, native->plane(), sourceValue.pinned) != plane) {
            return deny();
        }
        if (is_public_close_only() &&
            (workspaceValue != workspace || !supported_close_effects(native->effects()))) {
            return deny();
        }
        if ((is_public_close_only() || pose_route() || bridge_route() || is_centered_close() ||
                native_fallback_kind() == NativeFallbackKind::Pending ||
                native_fallback_kind() == NativeFallbackKind::Denied) &&
            snapshot && native->framebuffer(Render::eSceneMode::MONITOR) != snapshot) {
            return deny();
        }
    }
    const bool nativeLive = native && !native->done() &&
                            std::ranges::any_of(Desktop::fadingOutState()->fadeouts(),
                                [&](const auto &value) { return value.get() == native.get(); });
    if (require_native && !nativeLive) {
        return false;
    }
    if (is_centered_close()) {
        const auto facts = port->fadeout_facts(fadeout);
        if ((facts && facts->no_screen_share) ||
            (nativeLive &&
                (!facts || !facts->alive || !facts->image_available || facts->blurred ||
                    facts->pre_blur || facts->monitor != port->monitor_identity(monitor) ||
                    facts->scale != monitor->m_scale ||
                    !same_extent(monitor->m_transformedSize, facts->image_size))))
            return deny();
    }
    if (native_fallback_kind() == NativeFallbackKind::Pending) {
        const auto view = animations->dying_view_for(fadeout);
        return nativeLive && id == fadeout && handle && view && view->handle == *handle &&
               view->owner_pending && snapshot && snapshot->getTexture() &&
               snapshot->getTexture()->m_texID == snapshot_texture;
    }
    if (native_fallback_kind() == NativeFallbackKind::Denied) {
        const auto view = animations->dying_view_for(fadeout);
        return nativeLive && id == fadeout && handle &&
               (view ? view->handle == *handle : !animations->suppresses(fadeout)) && snapshot &&
               snapshot->getTexture() && snapshot->getTexture()->m_texID == snapshot_texture;
    }
    if (native_fallback_kind() == NativeFallbackKind::Workspace) {
        const CHyprAnimationCanvas canvas{ctx, port->canvas_resources()};
        return workspace_native_fallback_valid(
            *animations, handle, fadeout, id, nativeLive, animations->allows_draw(canvas));
    }
    const bool allowedAssociation = close_association_valid(
        *animations, *port, handle, fadeout, id, nativeLive, [&](const auto &view) {
            if ((view.ownership != CloseStart::Owned && !nativeLive) ||
                view.monitor != port->monitor_identity(monitor) || !allowed(view.no_screen_share) ||
                (is_public_close_only() &&
                    (!view.public_close_only || monitor->m_scale != view.scale ||
                        !same_extent(monitor->m_transformedSize, view.image_size) ||
                        view.workspace != port->workspace_identity(workspace)))) {
                return false;
            }
            if (const auto *bridge = bridge_route()) {
                return nativeLive && native &&
                       native->source().type == Desktop::eFadeoutSource::WINDOW &&
                       !native->effects().preBlur && !native->effects().textureBlur.enabled &&
                       snapshot && snapshot_texture != 0 && snapshot->getTexture() &&
                       snapshot->getTexture()->m_texID == snapshot_texture &&
                       usable_monitor_image(snapshot, view.image_size) &&
                       port->fadeout_image(*handle) == snapshot &&
                       static_cast<std::uint32_t>(monitor->m_transform) == monitor_transform &&
                       same_box(view.source_device, snapshot_source) &&
                       animations->close_bridge_receipt_valid(*handle, fadeout, bridge->receipt);
            }
            if (const auto *pose = pose_route()) {
                const auto &receipt = pose->receipt;
                const auto &expected = pose->is_owner ? view.staged : view.committed;
                return snapshot && snapshot_texture != 0 && snapshot->getTexture() &&
                       snapshot->getTexture()->m_texID == snapshot_texture &&
                       bridge_physical_monitor(ctx, monitor) == pose->is_owner &&
                       port->fadeout_image(*handle) == snapshot &&
                       static_cast<std::uint32_t>(monitor->m_transform) == monitor_transform &&
                       same_box(view.source_device, snapshot_source) && expected &&
                       expected->revision == receipt.revision &&
                       same_box(expected->presentation, receipt.presentation) &&
                       same_box(expected->bounds_device, receipt.bounds_device) &&
                       expected->pre_blur == receipt.pre_blur &&
                       (!view.interior_only ||
                           close_sampling_interior(view.source_device, receipt.presentation)) &&
                       animations->lifecycle_close_receipt_valid(
                           *handle, fadeout, receipt, pose->is_owner);
            }
            return !view.staged &&
                   (!snapshot ||
                       (snapshot_texture != 0 && snapshot->getTexture() &&
                           snapshot->getTexture()->m_texID == snapshot_texture &&
                           port->fadeout_image(*handle) == snapshot &&
                           static_cast<std::uint32_t>(monitor->m_transform) == monitor_transform &&
                           same_box(view.source_device, snapshot_source) &&
                           usable_monitor_image(snapshot, view.image_size)));
        });
    return allowedAssociation || deny();
}
