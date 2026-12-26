#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/desktop/state/Fadeout.hpp>
#include <hyprland/src/desktop/state/FadingOutState.hpp>
#include <hyprland/src/desktop/state/WindowFadeout.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#ifdef HYPRIMATE_DIAGNOSTICS
#include <hyprland/src/event/EventBus.hpp>
#endif
#include <hyprland/src/helpers/memory/Memory.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/WindowRenderPresentation.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>
#include <hyprland/src/render/scene/SceneSelection.hpp>
#include <hyprutils/math/Box.hpp>
#include <hyprutils/math/Vector2D.hpp>

#include "AnimationCloseRenderer.hpp"
#include "AnimationCloseRendererPrivate.hpp"
#include "CloseRenderGuard.hpp"
#include "CornerRadiiCompat.hpp"
#include "HyprAnimationCanvas.hpp"
#include "HyprWindowPort.hpp"
#include "NativeFadeoutPass.hpp"
#include "StyleTypes.hpp"
#include "WindowAnimationPass.hpp"
#include "compositors/hyprland/CaptureScope.hpp"
#include "compositors/hyprland/window/HyprWindowAnimationBinding.hpp"
#include "diagnostics/WindowEvidence.hpp"
#include "window/WindowAnimationGeometry.hpp"

namespace hyprimate::animation::close_detail {
    bool capture_or_replay(const Render::CRenderContext &ctx) {
        return ctx.readOnlyEffects() || ctx.m_renderingCapture || ctx.m_renderingSnapshot ||
               WorkspaceCaptureScope::for_context(ctx) != nullptr ||
               WorkspaceCaptureScope::is_destination_live(ctx);
    }

    bool physical_monitor(const Render::CRenderContext &ctx, const PHLMONITOR &monitor) {
        return monitor && ctx.active() && ctx.m_mode == Render::RENDER_MODE_NORMAL &&
               ctx.m_data.pMonitor.lock() == monitor && !capture_or_replay(ctx);
    }

    bool bridge_physical_monitor(const Render::CRenderContext &ctx, const PHLMONITOR &monitor) {
        return physical_monitor(ctx, monitor) && !monitor->isMirror() && ctx.m_swapchainAcquired &&
               !ctx.m_gl.fakeFrame && !ctx.m_gl.applyFinalShader &&
               !ctx.m_data.renderingTransformedSource && ctx.m_data.mouseZoomFactor == 1.F;
    }

    bool supported_close_effects(const Desktop::SFadeoutRenderEffects &effects) {
        // Pre-blur has a separate route and policy check. The other effects
        // do not have a compatible package Close contract.
        return effects.dimAroundAlpha == 0.F && !effects.textureBlur.enabled;
    }

    bool same_box(const hyprimate::Box &a, const hyprimate::Box &b) {
        return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
    }

    hyprimate::Box monitor_box(const PHLMONITOR &monitor) {
        const auto box = monitor->logicalBox();
        return {box.x, box.y, box.w, box.h};
    }

    bool same_extent(const Vector2D &extent, const hyprimate::Vec2 &expected) {
        return extent.x == expected.x && extent.y == expected.y;
    }

    bool usable_monitor_image(
        const SP<Render::IFramebuffer> &image, const hyprimate::Vec2 &extent) {
        if (!image || !same_extent(image->m_size, extent)) {
            return false;
        }
        const auto texture = image->getTexture();
        return texture && texture->m_texID != 0 && same_extent(texture->m_size, extent);
    }

#ifdef HYPRIMATE_DIAGNOSTICS
    inline bool liquid_timing_trace_enabled() {
        static const bool enabled = std::getenv("HYPRIMATE_LIQUID_TIMING_TRACE") != nullptr;
        return enabled;
    }
#endif
}  // namespace hyprimate::animation::close_detail

namespace {
    CloseRenderGuard centered_native_guard(CloseRenderGuard guard) {
        guard.handle.reset();
        guard.authorization = CloseRenderGuard::Authorization::Native;
        guard.route = CloseRenderGuard::PlainRoute{};
        guard.snapshot.reset();
        guard.centered = CloseRenderGuard::CenteredClose::Ordinary;
        return guard;
    }
    CloseRenderGuard native_fallback_guard(CloseRenderGuard guard,
        const SP<Render::IFramebuffer> &framebuffer,
        CloseRenderGuard::NativeFallbackKind kind) {
        guard.authorization = CloseRenderGuard::Authorization::Native;
        guard.route = CloseRenderGuard::NativeFallbackRoute{kind};
        guard.centered = CloseRenderGuard::CenteredClose::Ordinary;
        guard.snapshot = framebuffer;
        guard.snapshot_texture = framebuffer->getTexture()->m_texID;
        return guard;
    }
}  // namespace

using namespace hyprimate::animation::close_detail;

CAnimationCloseRenderer::CAnimationCloseRenderer(
    HANDLE handle, HyprWindowAnimations &animations, CHyprWindowPort &port)
    : m_handle(handle), m_animations(animations), m_port(port) {
#ifdef HYPRIMATE_DIAGNOSTICS
    if (hyprimate::window_evidence::lifecycle_enabled()) {
        m_fadeout_tick = Event::bus()->m_events.tick.listen([this] { drain_expired_fadeouts(); });
    }
#endif
}

CAnimationCloseRenderer::~CAnimationCloseRenderer() {
#ifdef HYPRIMATE_DIAGNOSTICS
    m_fadeout_tick.reset();
    drain_expired_fadeouts();
    m_state.fadeout_receipts.clear();
#endif
    unhook();
}
#ifdef HYPRIMATE_DIAGNOSTICS
void CAnimationCloseRenderer::drain_expired_fadeouts() {
    std::erase_if(m_state.fadeout_receipts, [](FadeoutReceipt &receipt) {
        if (!receipt.fadeout_expired && receipt.native.expired()) {
            std::fprintf(stderr,
                "[hyprimate] native fadeout expired owner=%llu fadeout=%llu address=%p\n",
                static_cast<unsigned long long>(receipt.owner),
                static_cast<unsigned long long>(receipt.fadeout),
                receipt.address);
            receipt.fadeout_expired = true;
        }
        if (!receipt.owner_expired && receipt.window.expired()) {
            std::fprintf(stderr,
                "[hyprimate] native close owner expired owner=%llu fadeout=%llu address=%p\n",
                static_cast<unsigned long long>(receipt.owner),
                static_cast<unsigned long long>(receipt.fadeout),
                receipt.owner_address);
            receipt.owner_expired = true;
        }
        return receipt.fadeout_expired && receipt.owner_expired;
    });
}
#endif

void CAnimationCloseRenderer::prune_records() {
    const auto callback = callback_ticket();
    const auto model = m_animations.callback_ticket();
    // Copy before native_finished: it can end an animation and synchronously reenter us.
    // Newly appended records belong to a later prune, not this invocation.
    std::optional<std::uint64_t> before;
    for (;;) {
        std::optional<Record> selected;
        for (const auto &record : m_state.records) {
            if ((!before || record.fadeout < *before) &&
                (!selected || record.fadeout > selected->fadeout)) {
                selected = record;
            }
        }
        if (!selected) {
            return;
        }
        const auto recordValue = *selected;
        before = recordValue.fadeout;  // Port IDs are monotonic; growth cannot enter this prune.
        const auto nativeValue = recordValue.native.lock();
        if (recordValue.binding_renderer.valid() && recordValue.binding_model.valid()) {
            continue;
        }
        if (!nativeValue || nativeValue->done()) {
            m_animations.native_finished(recordValue.fadeout);
            if (!callback.valid() || !model.valid()) {
                return;
            }
        }
        if (!m_animations.dying_view_for(recordValue.fadeout) &&
            !m_animations.suppresses(recordValue.fadeout)) {
            std::erase_if(m_state.records,
                [&](const Record &value) { return value.fadeout == recordValue.fadeout; });
        }
    }
}

void CAnimationCloseRenderer::clear_awaiting_physical_queue(std::uint64_t id) {
    const auto record = std::ranges::find(m_state.records, id, &Record::fadeout);
    if (record != m_state.records.end()) {
        record->awaiting_physical_queue = false;
    }
}

std::optional<hyprimate::animation::Handle> CAnimationCloseRenderer::pending_for(
    const PHLWINDOW &window) const {
    return window ? m_animations.pending_for(m_port.identity(PHLWINDOWREF{window})) : std::nullopt;
}

void CAnimationCloseRenderer::begin_monitor_frame(
    const PHLMONITOR &monitor, Render::CRenderContext &ctx) {
    if (!bridge_physical_monitor(ctx, monitor)) {
        return;
    }
    for (auto &record : m_state.records) {
        if (record.monitor.lock() != monitor) {
            continue;
        }
        const auto view = m_animations.dying_view_for(record.fadeout);
        record.awaiting_physical_queue =
            view && view->public_close_only &&
            (!view->owner_pending || (view->bridge && bridge_physical_monitor(ctx, monitor)));
    }
}

void CAnimationCloseRenderer::finish_monitor_frame(
    const PHLMONITOR &monitor, Render::CRenderContext &ctx) {
    if (!bridge_physical_monitor(ctx, monitor)) {
        return;
    }
    const auto callback = callback_ticket();
    const auto model = m_animations.callback_ticket();
    while (callback.valid() && model.valid()) {
        const auto found = std::ranges::find_if(m_state.records, [&](const Record &record) {
            return record.awaiting_physical_queue && record.monitor.lock() == monitor;
        });
        if (found == m_state.records.end()) {
            return;
        }
        found->awaiting_physical_queue = false;
        const auto view = m_animations.dying_view_for(found->fadeout);
        // A deliberate workspace fallback is not a failed physical submission.
        if (hyprimate::animation::missing_public_close_plane_failed(view && view->public_close_only,
                !ctx.m_data.finalDamage.empty(),
                m_animations.allows_draw(CHyprAnimationCanvas{ctx, m_port.canvas_resources()}))) {
            m_animations.interrupt_public_close(view->handle);
        }
    }
}

bool CAnimationCloseRenderer::has_record_for(
    const PHLMONITOR &monitor, Desktop::eFadeoutPlane plane, const PHLWORKSPACE &workspace) const {
    // Lookup returns a value without touching shared view scratch or allocating.
    return std::ranges::any_of(m_state.records, [&](const Record &record) {
        const auto view = m_animations.dying_view_for(record.fadeout);
        if (!view && !m_animations.suppresses(record.fadeout)) {
            return false;
        }
        // Native weak workspaces that expire are global in the host's current scene scope.
        const auto nativeValue = record.native.lock();
        if (nativeValue && !nativeValue->done()) {
            const auto workspaceValue = nativeValue->workspace().lock();
            return nativeValue->monitor().lock() == monitor &&
                   Render::sceneFadeoutPlane(Render::eSceneMode::MONITOR,
                       nativeValue->plane(),
                       nativeValue->source().pinned) == plane &&
                   (!workspaceValue || workspaceValue == workspace);
        }
        // Retained pixels keep their original workspace authorization; expiration is not global.
        const auto workspaceValue2 = record.workspace.lock();
        return view && view->ownership == hyprimate::animation::CloseStart::Owned &&
               record.monitor.lock() == monitor && record.plane == plane &&
               (!record.workspace_bound || (workspaceValue2 && workspaceValue2 == workspace));
    });
}

void CAnimationCloseRenderer::render_batch(Render::CRenderContext &ctx,
    const PHLMONITOR &monitor,
    Desktop::eFadeoutPlane plane,
    const PHLWORKSPACE &workspace) {
    using namespace hyprimate::animation;
    if (!monitor) {
        return;
    }
    if (WorkspaceCaptureScope::for_context(ctx) == nullptr) {
        const auto callback = callback_ticket();
        try {
            prune_records();
        } catch (const std::bad_alloc &) {
            // Housekeeping is optional: collection and submission recheck live ownership.
        }
        if (!callback.valid()) {
            return;
        }
    }
    const auto callbackValue = callback_ticket();
    const auto model = m_animations.callback_ticket();
    draw_close_batch<BatchItem>(
        [&](auto &&emit) {
            if (callbackValue.valid() && model.valid()) {
                collect_batch(ctx, monitor, plane, workspace, emit);
            }
        },
        [&](const BatchItem &item) {
            if (!callbackValue.valid() || !model.valid()) {
                return;
            }
            try {
                draw_item(ctx, monitor, item);
            } catch (const std::bad_alloc &) {
                // Persistent allocation failure or an ambiguous host handoff is local to
                // this item. Never replay it or abandon the remaining guarded siblings.
            }
        });
}

template <class Emit>
void CAnimationCloseRenderer::collect_batch(Render::CRenderContext &ctx,
    const PHLMONITOR &monitor,
    Desktop::eFadeoutPlane plane,
    const PHLWORKSPACE &workspace,
    Emit &&emit) {
    using namespace hyprimate::animation;
    const auto matches = [&](const Record &record) {
        const auto workspaceValue = record.workspace.lock();
        return record.monitor.lock() == monitor && record.plane == plane &&
               (!record.workspace_bound || (workspaceValue && workspaceValue == workspace));
    };
    for (const auto &fadeout : Desktop::fadingOutState()->fadeouts()) {
        if (!fadeout || fadeout->monitor().lock() != monitor) {
            continue;
        }
        const auto sourceValue = fadeout->source();
        if (!ctx.shouldRenderContent(sourceValue.noScreenShare) ||
            Render::sceneFadeoutPlane(
                Render::eSceneMode::MONITOR, fadeout->plane(), sourceValue.pinned) != plane) {
            continue;
        }
        const auto nativeWorkspace = fadeout->workspace().lock();
        if (nativeWorkspace && nativeWorkspace != workspace) {
            continue;
        }
        const auto fadeoutId = m_port.fadeout_identity(fadeout);
        const auto found = std::ranges::find(m_state.records, fadeoutId, &Record::fadeout);
        const bool associated = fadeoutId != 0 && found != m_state.records.end() && matches(*found);
        const bool suppressedValue = fadeoutId != 0 && m_animations.suppresses(fadeoutId);
        if (fadeout->done()) {
            continue;
        }
        emit(BatchItem{.fadeout = fadeout,
            .fadeout_id = associated ? fadeoutId : 0,
            .view = associated ? m_animations.dying_view_for(fadeoutId) : std::nullopt,
            .suppressed = suppressedValue,
            .workspace = workspace,
            .plane = plane,
            .key = {.z_index = fadeout->zIndex(),
                .retained = false,
                .identity = reinterpret_cast<std::uintptr_t>(fadeout.get())}});
    }
    for (const auto &record : m_state.records) {
        const auto viewValue = m_animations.dying_view_for(record.fadeout);
        if (!viewValue || viewValue->ownership != CloseStart::Owned || !matches(record) ||
            !ctx.shouldRenderContent(record.no_screen_share)) {
            continue;
        }
        const auto nativeValue = record.native.lock();
        if (nativeValue && !nativeValue->done()) {
            continue;
        }
        emit(BatchItem{.fadeout = nullptr,
            .fadeout_id = record.fadeout,
            .view = viewValue,
            .suppressed = m_animations.suppresses(record.fadeout),
            .workspace = workspace,
            .plane = plane,
            .key = {.z_index = record.z_index, .retained = true, .identity = record.fadeout}});
    }
}

CAnimationCloseRenderer::RetainedClosePlan CAnimationCloseRenderer::prepare_owner_pending_bridge(
    Render::CRenderContext &ctx,
    const PHLMONITOR &monitor,
    const BatchItem &item,
    const std::optional<hyprimate::animation::DyingView> &view,
    CloseRenderGuard &guard) {
    using namespace hyprimate::animation;
    RetainedClosePlan plan;
    if (!view || !view->owner_pending) return plan;
    if (!view->bridge || !bridge_physical_monitor(ctx, monitor) ||
        !m_animations.allows_draw(CHyprAnimationCanvas{ctx, m_port.canvas_resources()})) {
        // Native visibility does not authorize a worker receipt.
        plan.kind = RetainedClosePlan::Kind::NativeFallbackPending;
        return plan;
    }
    // The bridge is a physical-only predecessor, never a replay or native fallback.
    const auto record = std::ranges::find(m_state.records, item.fadeout_id, &Record::fadeout);
    const auto imageValue = m_port.fadeout_image(view->handle);
    guard.route = CloseRenderGuard::BridgeRoute{*view->bridge};
    const auto &bridge = std::get<CloseRenderGuard::BridgeRoute>(guard.route).receipt;
    if (record == m_state.records.end() || record->producer.lock() != imageValue ||
        record->transform != static_cast<std::uint32_t>(monitor->m_transform) || !item.fadeout ||
        !usable_monitor_image(imageValue, view->image_size)) {
        guard.physical_failure(ctx);
        plan.kind = RetainedClosePlan::Kind::NativeFallbackDenied;
        return plan;
    }
    guard.snapshot = imageValue;
    guard.snapshot_texture = imageValue->getTexture()->m_texID;
    guard.snapshot_source = view->source_device;
    guard.monitor_transform = record->transform;
    const auto bounds = detail::clip_output_bounds(bridge.bounds_device, view->image_size);
    const auto stable = detail::stable_canvas(bridge.bounds_device, view->image_size);
    if (!hyprimate::is_usable(bounds) || !hyprimate::is_usable(stable)) {
        // Same committed-terminal excuse as the staged pose: present
        // empty only through the receipt-gated bridge confirmation.
        // A finite, raster-safe pose wholly beyond the capture is
        // allowed; the committed gate is the physical presentation.
        if (!view->committed || !detail::raster_safe(bridge.bounds_device, 1) ||
            !guard.valid(ctx) ||
            !m_animations.confirm_close_bridge_presented(view->handle, item.fadeout_id, bridge)) {
            guard.physical_failure(ctx);
            plan.kind = RetainedClosePlan::Kind::HandledNoop;
            return plan;
        }
        plan.kind = RetainedClosePlan::Kind::BridgeEmptyPresented;
        return plan;
    }
    plan.kind = RetainedClosePlan::Kind::SubmitBridge;
    plan.image = imageValue;
    plan.source = bridge.presentation;
    plan.output = bounds;
    plan.canvas_box = stable;
    plan.image_size = view->image_size;
    plan.scale = view->scale;
    plan.window_rounding = view->window_rounding;
    plan.window_rounding_power = view->window_rounding_power;
    plan.alpha = 1.F;
    plan.frame = bridge.frame;
    plan.monitor = view->monitor;
    return plan;
}

CAnimationCloseRenderer::RetainedClosePlan CAnimationCloseRenderer::prepare_retained_close(
    Render::CRenderContext &ctx,
    const PHLMONITOR &monitor,
    const BatchItem &item,
    const hyprimate::animation::DyingView &view,
    CloseRenderGuard &guard) {
    using namespace hyprimate::animation;
    RetainedClosePlan plan;
    const auto imageValue = m_port.fadeout_image(view.handle);
    const auto record = std::ranges::find(m_state.records, item.fadeout_id, &Record::fadeout);
    if ((view.public_close_only || view.staged || view.retained_close_recenter) &&
        (record == m_state.records.end() || record->producer.lock() != imageValue ||
            record->transform != static_cast<std::uint32_t>(monitor->m_transform))) {
        guard.physical_failure(ctx);
        plan.kind = RetainedClosePlan::Kind::NativeFallbackDenied;
        return plan;
    }
    if (view.staged) {
        const bool poseIsOwner = bridge_physical_monitor(ctx, monitor);
        const auto poseReceipt = poseIsOwner ? view.staged : view.committed;
        if (!poseReceipt) {
            // No committed pose on a non-physical (non-owner) route: show the
            // already-authorized native fadeout, never the private plugin
            // image and never a receipt. The recenter route is intended to
            // use queue_centered_native and is unchanged.
            plan.kind = view.retained_close_recenter
                            ? RetainedClosePlan::Kind::CenteredNative
                            : RetainedClosePlan::Kind::NativeFallbackDenied;
            return plan;
        }
        guard.route = CloseRenderGuard::PoseRoute{*poseReceipt, poseIsOwner};
        guard.snapshot = imageValue;
        guard.snapshot_texture =
            imageValue && imageValue->getTexture() ? imageValue->getTexture()->m_texID : 0;
        guard.snapshot_source = view.source_device;
        guard.monitor_transform = record->transform;
    }
    if ((view.public_close_only || view.retained_close_recenter) && !view.staged) {
        guard.snapshot = imageValue;
        guard.snapshot_texture =
            imageValue && imageValue->getTexture() ? imageValue->getTexture()->m_texID : 0;
        guard.snapshot_source = view.source_device;
        guard.monitor_transform = record->transform;
    }
    guard.centered = view.retained_close_recenter ? CloseRenderGuard::CenteredClose::Centered
                                                  : CloseRenderGuard::CenteredClose::Ordinary;
    if (view.retained_close_recenter && !physical_monitor(ctx, monitor) &&
        !view.retained_close_presented) {
        plan.kind = RetainedClosePlan::Kind::CenteredNative;
        return plan;
    }
    const auto drawBounds =
        guard.pose_receipt() ? guard.pose_receipt()->bounds_device : view.bounds_device;
    const auto bounds = view.public_close_only
                            ? detail::clip_output_bounds(drawBounds, view.image_size)
                            : drawBounds;
    if (view.public_close_only && !usable_monitor_image(imageValue, view.image_size)) {
        guard.physical_failure(ctx);
        plan.kind = RetainedClosePlan::Kind::NativeFallbackDenied;
        return plan;
    }
    if (view.public_close_only && !hyprimate::is_usable(bounds)) {
        // A fully disappeared pose after a physical commit is presented
        // empty: the receipt still gates it (physical_presented fails
        // closed), no pass is queued for pixels outside the capture,
        // and capture/replay of the committed empty pose stays blank.
        // A finite, raster-safe pose wholly beyond the capture is
        // allowed; the committed gate is the physical presentation.
        if (!view.committed || !detail::raster_safe(drawBounds, 1)) {
            guard.physical_failure(ctx);
            // Degenerate bounds with no committed pose: the recenter
            // helper is a no-op here, so show the authorized native
            // fadeout instead (no private image, no receipt granted;
            // physical_failure above owns any owner cancellation).
            plan.kind = view.retained_close_recenter
                            ? RetainedClosePlan::Kind::CenteredNative
                            : RetainedClosePlan::Kind::NativeFallbackDenied;
            return plan;
        }
        plan.kind = guard.is_pose_owner() ? RetainedClosePlan::Kind::EmptyPresented
                                          : RetainedClosePlan::Kind::HandledNoop;
        return plan;
    }
    if (!imageValue || !imageValue->getTexture()) {
        plan.kind = RetainedClosePlan::Kind::Fallthrough;
        return plan;
    }
    const bool nativeBlur = view.public_close_only && view.native_close_blur;
    Desktop::SFadeoutRenderEffects effects_value;
    if (item.fadeout && !view.public_close_only) {
        effects_value = item.fadeout->effects();
    } else if (item.fadeout && nativeBlur && !guard.pose_route()) {
        // A plain package has no posed receipt; Hyprland keeps blurring the native
        // rectangle.
        effects_value.preBlur = item.fadeout->effects().preBlur;
    } else if (item.fadeout && nativeBlur && guard.pose_route() &&
               guard.pose_route()->receipt.pre_blur) {
        // Replay the blur parameters belonging to this exact candidate or
        // committed pose, not a newer native fadeout observation.
        const auto &blur = *guard.pose_route()->receipt.pre_blur;
        effects_value.preBlur = Desktop::SFadeoutPreBlur{
            .box = {blur.box.x, blur.box.y, blur.box.w, blur.box.h},
            .round =
                hyprimate::hyprland::native_corner_radii<decltype(Desktop::SFadeoutPreBlur::round)>(
                    blur.round),
            .roundingPower = blur.rounding_power,
            .xray = blur.xray,
            .alpha = blur.alpha};
    }
    // A posed Close prepares color and coverage together in its guarded
    // pass. Only the explicit unwarped policy queues a native rectangle.
    const hyprimate::Box snapped{.x = std::floor(bounds.x),
        .y = std::floor(bounds.y),
        .w = std::ceil(bounds.x + bounds.w) - std::floor(bounds.x),
        .h = std::ceil(bounds.y + bounds.h) - std::floor(bounds.y)};
    const hyprimate::Box stable = view.public_close_only
                                      ? detail::stable_canvas(drawBounds, view.image_size)
                                      : hyprimate::Box{};
    const hyprimate::Box canvas = hyprimate::is_usable(stable) ? stable : snapped;
    plan.kind = RetainedClosePlan::Kind::SubmitRetained;
    plan.image = imageValue;
    plan.source = guard.pose_receipt() ? guard.pose_receipt()->presentation : view.render_box;
    plan.output = bounds;
    plan.canvas_box = canvas;
    plan.image_size = view.image_size;
    plan.scale = view.scale;
    plan.window_rounding = view.window_rounding;
    plan.window_rounding_power = view.window_rounding_power;
    plan.alpha = view.public_close_only ? 1.F : view.alpha;
    plan.monitor = view.monitor;
    plan.effects = effects_value;
    plan.posed_blur = view.public_close_only && !nativeBlur && guard.pose_route() &&
                      guard.pose_route()->receipt.pre_blur.has_value();
    plan.draw_backdrop = !view.public_close_only || nativeBlur;
    plan.recenter_after_submit = view.retained_close_recenter;
    plan.public_close_only = view.public_close_only;
    return plan;
}

void CAnimationCloseRenderer::draw_item(
    Render::CRenderContext &ctx, const PHLMONITOR &monitor, const BatchItem &item) {
    using namespace hyprimate::animation;
    CNativeFadeoutPass native{ctx, monitor};
    // Re-query by identity: a preceding sibling may have removed this association.
    const auto found = m_animations.dying_view_for(item.fadeout_id);
    CloseRenderGuard guard{
        .renderer = callback_ticket(),
        .model = m_animations.callback_ticket(),
        .animations = &m_animations,
        .port = &m_port,
        .native = item.fadeout,
        .monitor = monitor,
        .workspace = item.workspace,
        .plane = item.plane,
        .fadeout = item.fadeout_id,
        .handle = found ? std::optional{found->handle} : std::nullopt,
        .authorization = found && found->public_close_only
                             ? CloseRenderGuard::Authorization::PublicCloseOnly
                             : CloseRenderGuard::Authorization::Native,
        .screen_share = found && found->no_screen_share ? CloseRenderGuard::ScreenShare::Private
                                                        : CloseRenderGuard::ScreenShare::Allowed,
    };
    // Do not turn a stale owned item into native content after association removal.
    if (item.view && (!found || found->handle != item.view->handle)) {
        return;
    }
    const auto submit = [&](UP<IPassElement> content) {
        Render::IHyprRenderer::addPassElement(ctx, std::move(content));
    };
    const CHyprAnimationCanvas canvas{ctx, m_port.canvas_resources()};
    auto &handoff = m_port.effect_handoff();
    const auto handoffOutput =
        CWindowEffectHandoff::output_of(monitor, m_port.monitor_identity(monitor));
    const auto *outgoing = found && found->public_close_only && !found->no_screen_share &&
                                   physical_monitor(ctx, monitor) && !monitor->isMirror() &&
                                   m_port.session_unlocked()
                               ? handoff.outgoing(found->handle, handoffOutput)
                               : nullptr;
    const auto queueCenteredNative = [&] {
        if (!found || !found->retained_close_recenter || !item.fadeout ||
            (found->retained_close_presented && !physical_monitor(ctx, monitor)))
            return;
        const auto framebuffer = item.fadeout->framebuffer(Render::eSceneMode::MONITOR);
        if (!framebuffer || !framebuffer->getTexture()) return;
        const auto nativeGuard = centered_native_guard(guard);
        const auto effects = item.fadeout->effects();
        if (effects.preBlur || effects.dimAroundAlpha > 0.F)
            native.draw_backdrop(effects, nativeGuard);
        submit(
            native.prepare_texture(*item.fadeout, framebuffer->getTexture(), effects, nativeGuard));
    };
    const auto queueNativeFallback = [&](bool pending) {
        if (!item.fadeout) return;
        const auto framebuffer = item.fadeout->framebuffer(Render::eSceneMode::MONITOR);
        if (!framebuffer || !framebuffer->getTexture()) return;
        auto native_guard = native_fallback_guard(guard,
            framebuffer,
            pending ? CloseRenderGuard::NativeFallbackKind::Pending
                    : CloseRenderGuard::NativeFallbackKind::Denied);
        // The next effect has not drawn yet; keep the previous one's last image up.
        if (pending && outgoing && native_guard.valid(ctx, true)) {
            const auto &box = outgoing->box;
            CTexPassElement::SRenderData held;
            held.tex = outgoing->color->getTexture();
            held.box = CBox{box.x, box.y, box.w, box.h};
            submit(makeUnique<CTexPassElement>(std::move(held)));
            return;
        }
        const auto effects = item.fadeout->effects();
        [[maybe_unused]] const bool queuedValue =
            submit_close([&] { return native_guard.valid(ctx, true); },
                [&] {
                    return native.prepare_texture(
                        *item.fadeout, framebuffer->getTexture(), effects, native_guard);
                },
                [&] { native.draw_backdrop(effects, native_guard); },
                submit);
#if defined(HYPRIMATE_CONTINUATION_WITNESS) || defined(HYPRIMATE_DIAGNOSTICS)
        if (pending && queuedValue && physical_monitor(ctx, monitor)) {
            const char *witness = std::getenv("HYPRIMATE_CLOSE_WORKER_WITNESS_HOLD");
            if (witness && *witness) {
                const auto FADEOUT_ID =
                    item.fadeout_id ? item.fadeout_id : m_port.fadeout_identity(item.fadeout);
                std::fprintf(stderr,
                    "[hyprimate] close-worker-witness pending-native fadeout=%llu\n",
                    static_cast<unsigned long long>(FADEOUT_ID));
            }
        }
#endif
    };
    {
        const auto bridgePlan = prepare_owner_pending_bridge(ctx, monitor, item, found, guard);
        switch (bridgePlan.kind) {
            case RetainedClosePlan::Kind::NotApplicable:
                break;
            case RetainedClosePlan::Kind::NativeFallbackPending:
                queueNativeFallback(true);
                return;
            case RetainedClosePlan::Kind::NativeFallbackDenied:
                queueNativeFallback(false);
                return;
            case RetainedClosePlan::Kind::BridgeEmptyPresented:
                clear_awaiting_physical_queue(item.fadeout_id);
                return;
            case RetainedClosePlan::Kind::HandledNoop:
                return;
            case RetainedClosePlan::Kind::SubmitBridge: {
                bool queued = false;
                try {
                    queued = submit_close([&] { return guard.valid(ctx); },
                        [&] {
                            return makeUnique<CWindowAnimationPass>(
                                CWindowAnimationPass::SData{.resources = &m_port.canvas_resources(),
                                    .animations = &m_animations,
                                    .handle = found->handle,
                                    .image = bridgePlan.image,
                                    .image_owner = m_port.visual_cache(found->handle).fadeout_owner,
                                    .source = bridgePlan.source,
                                    .output = bridgePlan.output,
                                    .canvas_box = bridgePlan.canvas_box,
                                    .image_origin = {},
                                    .image_size = bridgePlan.image_size,
                                    .scale = bridgePlan.scale,
                                    .window_rounding = bridgePlan.window_rounding,
                                    .window_rounding_power = bridgePlan.window_rounding_power,
                                    .alpha = bridgePlan.alpha,
                                    .frame = bridgePlan.frame,
                                    .monitor = bridgePlan.monitor,
                                    .native_monitor = guard.monitor,
                                    .damage = native.damage(),
                                    .close_guard = guard});
                        },
                        [] {},
                        submit);
                } catch (const std::bad_alloc &) {
                    guard.physical_failure(ctx);
                    return;
                }
                if (!queued) guard.physical_failure(ctx);
                if (queued && guard.renderer.valid() && guard.model.valid()) {
                    clear_awaiting_physical_queue(item.fadeout_id);
                }
                return;
            }
            default:
                break;
        }
    }
    if (!m_animations.allows_draw(canvas) && !item.fadeout) {
        return;  // A retained-only plugin close has no native fadeout to show.
    }
    const auto tryWorkspaceFallback = [&]() -> bool {
        if (m_animations.allows_draw(canvas) || !(item.view || item.suppressed)) return false;
        // The native fadeout remains owned by the compositor. Bypass plugin
        // suppression only during the switch, without changing the live close.
        guard.fadeout = m_port.fadeout_identity(item.fadeout);
        guard.authorization = CloseRenderGuard::Authorization::Native;
        guard.route =
            CloseRenderGuard::NativeFallbackRoute{CloseRenderGuard::NativeFallbackKind::Workspace};
        const auto framebufferValue = item.fadeout->framebuffer(Render::eSceneMode::MONITOR);
        if (framebufferValue && framebufferValue->getTexture()) {
            const auto effectsValue = item.fadeout->effects();
            const bool queuedValue2 = submit_close([&] { return guard.valid(ctx, true); },
                [&] {
                    return native.prepare_texture(
                        *item.fadeout, framebufferValue->getTexture(), effectsValue, guard);
                },
                [&] { native.draw_backdrop(effectsValue, guard); },
                submit);
#ifdef HYPRIMATE_DIAGNOSTICS
            if (queuedValue2 && hyprimate::window_evidence::enabled() &&
                physical_monitor(ctx, monitor))
                std::fprintf(stderr,
                    "[hyprimate] window-evidence fallback fadeout=%llu handle=%u:%u "
                    "reason=workspace\n",
                    static_cast<unsigned long long>(item.fadeout_id),
                    guard.handle ? guard.handle->index : 0,
                    guard.handle ? guard.handle->generation : 0);
#endif
            if (queuedValue2 && guard.renderer.valid() && guard.model.valid() &&
                physical_monitor(ctx, monitor)) {
                const auto record =
                    std::ranges::find(m_state.records, item.fadeout_id, &Record::fadeout);
                if (record != m_state.records.end()) {
                    record->awaiting_physical_queue = false;
                }
            }
        }
        return true;
    };
    if (tryWorkspaceFallback()) return;
    if (found) {
        const auto plan = prepare_retained_close(ctx, monitor, item, *found, guard);
        switch (plan.kind) {
            case RetainedClosePlan::Kind::CenteredNative:
                queueCenteredNative();
                return;
            case RetainedClosePlan::Kind::NativeFallbackDenied:
                queueNativeFallback(false);
                return;
            case RetainedClosePlan::Kind::EmptyPresented:
                guard.physical_presented(ctx, true);
                clear_awaiting_physical_queue(item.fadeout_id);
                return;
            case RetainedClosePlan::Kind::HandledNoop:
                return;
            case RetainedClosePlan::Kind::Fallthrough:
                break;
            case RetainedClosePlan::Kind::SubmitRetained: {
                const bool queuedValue3 = submit_close([&] { return guard.valid(ctx); },
                    [&] {
                        return makeUnique<CWindowAnimationPass>(CWindowAnimationPass::SData{
                            .resources = &m_port.canvas_resources(),
                            .animations = &m_animations,
                            .handle = found->handle,
                            .image = plan.image,
                            .image_owner = m_port.visual_cache(found->handle).fadeout_owner,
                            .source = plan.source,
                            .output = plan.output,
                            .canvas_box = plan.canvas_box,
                            .image_origin = {},
                            .image_size = plan.image_size,
                            .scale = plan.scale,
                            .window_rounding = plan.window_rounding,
                            .window_rounding_power = plan.window_rounding_power,
                            // Stock MONITOR capture already premultiplied these host alpha
                            // channels.
                            .alpha = plan.alpha,
                            .monitor = plan.monitor,
                            .native_monitor = guard.monitor,
                            .damage = native.damage(),
                            .posed_blur = plan.posed_blur,
                            .handoff = outgoing && !plan.recenter_after_submit ? &handoff : nullptr,
                            .handoff_output = handoffOutput,
                            .handoff_box = outgoing ? outgoing->box : hyprimate::Box{},
                            .close_guard = guard});
                    },
                    [&] {
                        if (plan.draw_backdrop) {
                            native.draw_backdrop(plan.effects, guard);
                        }
                    },
                    submit);
                if (plan.recenter_after_submit) {
                    if (!queuedValue3) guard.physical_failure(ctx);
                    queueCenteredNative();
                }
#ifdef HYPRIMATE_DIAGNOSTICS
                if (queuedValue3 && guard.renderer.valid() && guard.model.valid() &&
                    physical_monitor(ctx, monitor) && liquid_timing_trace_enabled()) {
                    const auto RECORD =
                        std::ranges::find(m_state.records, item.fadeout_id, &Record::fadeout);
                    if (RECORD != m_state.records.end() && !RECORD->liquid_bench_close_reported) {
                        RECORD->liquid_bench_close_reported = true;
                        const auto PRESENTATION = plan.source;
                        auto native_box = found->render_box;
                        if (item.fadeout) {
                            const auto box = item.fadeout->renderBox();
                            native_box = {box.x, box.y, box.w, box.h};
                        }
                        std::fprintf(stderr,
                            "liquid-bench-close route=%s monitor=%llu fadeout=%llu revision=%llu "
                            "scale=%.17g "
                            "source=%.17g,%.17g,%.17g,%.17g presentation=%.17g,%.17g,%.17g,%.17g "
                            "native_box=%.17g,%.17g,%.17g,%.17g\n",
                            found->public_close_only ? "package" : "native",
                            static_cast<unsigned long long>(found->monitor),
                            static_cast<unsigned long long>(item.fadeout_id),
                            static_cast<unsigned long long>(
                                guard.pose_receipt() ? guard.pose_receipt()->revision : 0),
                            found->scale,
                            found->source_device.x,
                            found->source_device.y,
                            found->source_device.w,
                            found->source_device.h,
                            PRESENTATION.x,
                            PRESENTATION.y,
                            PRESENTATION.w,
                            PRESENTATION.h,
                            native_box.x,
                            native_box.y,
                            native_box.w,
                            native_box.h);
                    }
                }
#endif
                if (plan.public_close_only && queuedValue3 && guard.renderer.valid() &&
                    guard.model.valid() && bridge_physical_monitor(ctx, monitor)) {
                    const auto recordValue =
                        std::ranges::find(m_state.records, item.fadeout_id, &Record::fadeout);
                    if (recordValue != m_state.records.end()) {
                        recordValue->awaiting_physical_queue = false;
                        if (!recordValue->close_blur_reported && plan.effects.preBlur.has_value()) {
                            recordValue->close_blur_reported = true;
                            LOG(Log::DEBUG,
                                "[hyprimate] shader close blur queued: native_unwarped");
                        }
                    }
                }
                return;
            }
            default:
                break;
        }
    }
    if (item.suppressed || m_animations.suppresses(item.fadeout_id) || !item.fadeout) {
        return;
    }
    const auto framebufferValue2 = item.fadeout->framebuffer(Render::eSceneMode::MONITOR);
    if (!framebufferValue2 || !framebufferValue2->getTexture()) {
        return;
    }
    const auto effectsValue2 = item.fadeout->effects();
    guard.handle.reset();
#ifdef HYPRIMATE_DIAGNOSTICS
    const bool QUEUED =
#endif
        submit_close([&] { return guard.valid(ctx); },
            [&] {
                return native.prepare_texture(
                    *item.fadeout, framebufferValue2->getTexture(), effectsValue2, guard);
            },
            [&] { native.draw_backdrop(effectsValue2, guard); },
            submit);
#ifdef HYPRIMATE_DIAGNOSTICS
    if (QUEUED && hyprimate::window_evidence::enabled() && physical_monitor(ctx, monitor))
        std::fprintf(stderr,
            "[hyprimate] window-evidence fallback fadeout=%llu handle=0:0 reason=native\n",
            static_cast<unsigned long long>(m_port.fadeout_identity(item.fadeout)));
#endif
}
