#include <algorithm>
#include <cmath>
#include <new>
#include <ranges>

#include <drm_fourcc.h>
#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/desktop/state/Fadeout.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/render/scene/SceneSelection.hpp>
#ifdef HYPRIMATE_HAS_SNAPSHOT_PAINT
#include <hyprland/src/plugins/PluginSystem.hpp>
#endif

#include "AnimationCloseRenderer.hpp"
#include "AnimationCloseRendererPrivate.hpp"
#include "CornerRadiiCompat.hpp"
#include "HyprWindowPort.hpp"
#include "StyleTypes.hpp"
#include "compositors/hyprland/CaptureScope.hpp"
#include "compositors/hyprland/window/HyprWindowAnimationBinding.hpp"
#include "diagnostics/WindowEvidence.hpp"
#include "perf/LiveProfiler.hpp"
#include "window/WindowAnimationGeometry.hpp"

using namespace hyprimate::animation::close_detail;

namespace {
    bool supports_snapshot(Render::IFramebuffer &snapshot) {
        const auto image = snapshot.getTexture();
        if (!image || !snapshot.isAllocated() || snapshot.getMirrorTexture() ||
            (snapshot.m_drmFormat != DRM_FORMAT_ABGR8888 &&
                snapshot.m_drmFormat != DRM_FORMAT_ABGR16161616F) ||
            !image->m_texID || image->m_transform != HYPRUTILS_TRANSFORM_NORMAL ||
            image->m_type != Render::TEXTURE_RGBA || image->m_imageDescription.expired())
            return false;
        const auto &value = image->m_imageDescription->value();
        using namespace NColorManagement;
        const bool srgb = value.primariesNameSet
                              ? value.primariesNamed == CM_PRIMARIES_SRGB
                              : value.primaries == getPrimaries(CM_PRIMARIES_SRGB);
        return srgb && !value.icc.present &&
               (value.transferFunction == CM_TRANSFER_FUNCTION_SRGB ||
                   value.transferFunction == CM_TRANSFER_FUNCTION_GAMMA22);
    }
}  // namespace

void CAnimationCloseRenderer::restore_pre_unmap_snapshot(
    const PHLWINDOW &window, const SP<Render::IFramebuffer> &target) {
    m_port.restore_pre_unmap_snapshot(window, target);
}

void CAnimationCloseRenderer::note_monitor_snapshot(
    const PHLWINDOW &window, const PHLMONITOR &monitor, Render::CRenderContext &ctx) {
    using namespace hyprimate::animation;
#ifdef HYPRIMATE_HAS_SNAPSHOT_PAINT
    // The capable host renders monitor snapshots with isolated scene resources,
    // which are read-only for effects. Recording their provenance does not mutate
    // those resources; the geometry pointer is checked again at fadeout creation.
    const bool blockedReadOnly = ctx.readOnlyEffects() && !ctx.m_snapshotGeometry;
#else
    const bool blockedReadOnly = ctx.readOnlyEffects();
#endif
    if (m_port.capturing_pre_unmap() || !ctx.active() ||
        ctx.m_mode != Render::RENDER_MODE_FULL_FAKE || !ctx.m_renderingSnapshot ||
        ctx.m_renderingCapture || blockedReadOnly || WorkspaceCaptureScope::for_context(ctx) ||
        WorkspaceCaptureScope::is_destination_live(ctx) || !monitor ||
        ctx.m_data.pMonitor.lock() != monitor || !ctx.m_data.outFB || !m_port.session_unlocked()) {
        return;
    }
    const auto pendingValue = pending_for(window);
    if (!pendingValue) {
        return;
    }
    const auto expected = m_animations.pending_public_close(*pendingValue);
    if (!expected) {
        return;
    }
    std::erase_if(m_state.snapshots, [&](const Snapshot &receipt) {
        return receipt.pending == *pendingValue || receipt.producer.expired() ||
               !m_animations.pending_public_close(receipt.pending);
    });
    if (expected->drawn_worker_close && m_port.mapped_blur_required(PHLWINDOWREF{window})) return;
    if (m_state.snapshots.size() >= 16) {
        return;
    }

    // Stock makeSnapshotFB renders the monitor presentation (not workspace-neutral
    // coordinates) to outFB. As with its close-event observation, keep facts only.
    const auto observed = m_port.observe(PHLWINDOWREF{window});
    const auto &place = expected->place;
    if (!observed || !observed->mapped || observed->no_screen_share || observed->fullscreen ||
        observed->monitor != m_port.monitor_identity(monitor) ||
        observed->monitor != place.monitor || observed->workspace != place.workspace ||
        observed->pinned != place.pinned || observed->scale != expected->scale ||
        !same_box(observed->screen, place.screen) || !same_box(observed->body, place.body) ||
        !same_box(observed->capture, place.capture) || observed->body.w < 5. ||
        observed->body.h < 5.) {  // renderWindow clamps the surface to 5x5.
        return;
    }
    const auto source = detail::source_device(*observed);
    const hyprimate::Vec2 extentValue{monitor->m_transformedSize.x, monitor->m_transformedSize.y};
    if (!same_box(source, expected->source_device) ||
        !hyprimate::is_usable(detail::clip_output_bounds(source, extentValue)) ||
        !same_extent(ctx.m_data.outFB->m_size, extentValue)) {
        return;
    }
    m_state.snapshots.push_back({.pending = *pendingValue,
        .producer = WP<Render::IFramebuffer>{ctx.m_data.outFB},
        .monitor = monitor,
        .screen = observed->screen,
        .extent = extentValue,
        .transform = static_cast<std::uint32_t>(monitor->m_transform)
#ifdef HYPRIMATE_HAS_SNAPSHOT_PAINT
            ,
        .geometry = ctx.m_snapshotGeometry,
        .isolated = g_pPluginSystem && g_pPluginSystem->pluginCount() == 1 &&
                    g_pPluginSystem->getPluginByHandle(m_handle) && ctx.m_snapshotGeometry
#endif
    });
}

void CAnimationCloseRenderer::on_fadeout_created(const PHLWINDOW &window,
    const SP<Desktop::CWindowFadeout> &created,
    hyprimate::animation::Handle pending
#ifdef HYPRIMATE_HAS_SNAPSHOT_PAINT
    ,
    const Desktop::SWindowSnapshotGeometry &geometry
#endif
) {
    using namespace hyprimate::animation;
    if (!window || pending_for(window) != pending) {
        return;
    }
    const auto callback = callback_ticket();
    const auto model = m_animations.callback_ticket();
    const auto windowId = m_port.identity(PHLWINDOWREF{window});
    prune_records();
    if (!callback.valid() || !model.valid() || pending_for(window) != pending) {
        return;
    }
    const auto fadeoutValue = created ? m_port.register_fadeout(created) : 0;
#ifdef HYPRIMATE_DIAGNOSTICS
    if (fadeoutValue && hyprimate::window_evidence::lifecycle_enabled() &&
        std::ranges::none_of(m_state.fadeout_receipts,
            [&](const FadeoutReceipt &receipt) { return receipt.fadeout == fadeoutValue; })) {
        try {
            m_state.fadeout_receipts.push_back({.owner = windowId,
                .fadeout = fadeoutValue,
                .address = created.get(),
                .owner_address = window.get(),
                .native = WP<Desktop::IFadeout>{created},
                .window = PHLWINDOWREF{window}});
            std::fprintf(stderr,
                "[hyprimate] native fadeout tracked owner=%llu fadeout=%llu address=%p "
                "owner_address=%p\n",
                static_cast<unsigned long long>(windowId),
                static_cast<unsigned long long>(fadeoutValue),
                static_cast<void *>(created.get()),
                static_cast<void *>(window.get()));
        } catch (const std::bad_alloc &) {
            // Diagnostic bookkeeping must not prevent the native association.
        }
    }
#endif
    auto facts = fadeoutValue != 0 ? m_port.fadeout_facts(fadeoutValue).value_or(FadeoutFacts{})
                                   : FadeoutFacts{};
    facts.now = Clock::now();
    const auto fadeoutMonitor = created ? created->monitor().lock() : PHLMONITOR{};
    facts.window_rounding = hyprimate::hyprland::corner_radii(window->presentation().rounding()) *
                            (fadeoutMonitor ? fadeoutMonitor->m_scale : 1.0);
    facts.window_rounding_power = window->presentation().roundingPower();
    const auto image = created ? created->framebuffer(Render::eSceneMode::MONITOR) : nullptr;
    WP<Render::IFramebuffer> verified_producer;
    std::uint32_t verified_transform = 0;
    if (const auto expected = m_animations.pending_public_close(pending)) {
        const auto foundValue = std::ranges::find(m_state.snapshots, pending, &Snapshot::pending);
        const auto snapshot = foundValue == m_state.snapshots.end() ? std::optional<Snapshot>{}
                                                                    : std::optional{*foundValue};
        if (foundValue != m_state.snapshots.end()) {
            m_state.snapshots.erase(foundValue);
        }
        const auto monitorValue = created ? created->monitor().lock() : PHLMONITOR{};
        if (!snapshot || !monitorValue || snapshot->monitor.lock() != monitorValue ||
            !same_box(snapshot->screen, monitor_box(monitorValue)) ||
            snapshot->transform != static_cast<std::uint32_t>(monitorValue->m_transform) ||
            snapshot->transform != expected->place.output_transform ||
            !same_extent(monitorValue->m_transformedSize, snapshot->extent) ||
            snapshot->producer.lock() != image || !usable_monitor_image(image, snapshot->extent) ||
            !supports_snapshot(*image) || !m_port.session_unlocked() || facts.no_screen_share ||
            facts.workspace != expected->place.workspace ||
            created->source().type != Desktop::eFadeoutSource::WINDOW ||
            !supported_close_effects(created->effects())) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (hyprimate::window_evidence::enabled())
                std::fprintf(stderr,
                    "[hyprimate] close association rejected snapshot=%d monitor=%d image=%d\n",
                    snapshot.has_value(),
                    static_cast<bool>(monitorValue),
                    static_cast<bool>(image));
#endif
            LOG(Log::WARN, "[hyprimate] shader close snapshot association denied");
            m_animations.interrupt_public_close(pending);
            return;
        }
        verified_producer = snapshot->producer;
        verified_transform = snapshot->transform;
        facts.continuation_owner = m_port.associate_continuation_fadeout(
            fadeoutValue, pending, windowId, expected->place, image);
#ifdef HYPRIMATE_HAS_SNAPSHOT_PAINT
        // The capable host clears a monitor-sized target and reports its final
        // composition paint extent. Its snapshot may otherwise contain sampled
        // desktop backdrop from another plugin; until the host certifies that
        // provenance, grant exterior transparency only with no other plugin.
        const auto &place = expected->place;
        const hyprimate::Box anchor{place.body.x - place.screen.x,
            place.body.y - place.screen.y,
            place.body.w,
            place.body.h};
        const hyprimate::Box observed_anchor{
            geometry.anchor.x, geometry.anchor.y, geometry.anchor.w, geometry.anchor.h};
        const hyprimate::Box paint{
            geometry.paint.x, geometry.paint.y, geometry.paint.w, geometry.paint.h};
        const auto native_paint = created->paintBox();
        const hyprimate::Box native_bounds{
            native_paint.x, native_paint.y, native_paint.w, native_paint.h};
        if (snapshot->isolated && snapshot->geometry == &geometry && g_pPluginSystem &&
            g_pPluginSystem->pluginCount() == 1 && g_pPluginSystem->getPluginByHandle(m_handle) &&
            same_box(anchor, observed_anchor) && same_box(paint, native_bounds) &&
            hyprimate::is_usable(paint)) {
            facts.snapshot_paint = m_port.certify_snapshot_paint(fadeoutValue,
                image,
                CloseSnapshotPaint{expected->source_device,
                    {paint.x * expected->scale,
                        paint.y * expected->scale,
                        paint.w * expected->scale,
                        paint.h * expected->scale}},
                native_bounds,
                facts);
        }
#endif
        if (expected->window_lifecycle && expected->recenter_close && !facts.snapshot_paint) {
            auto presentation = expected->source_device;
            presentation.x = facts.native_box.x + (facts.native_box.w - presentation.w) / 2;
            presentation.y = facts.native_box.y + (facts.native_box.h - presentation.h) / 2;
            if (!close_sampling_interior(expected->source_device, presentation)) {
                LOG(Log::WARN,
                    "[hyprimate] shader close declined: recentered snapshot exterior is not "
                    "certified; "
                    "leaving normal compositor presentation");
            }
        }
    }
    // Publish before binding can suppress native drawing or call back into this renderer.
    // No vector reference or iterator survives bind_fadeout; nested creation may grow it.
    const bool inserted = created && fadeoutValue != 0 &&
                          std::ranges::none_of(m_state.records,
                              [&](const Record &record) { return record.fadeout == fadeoutValue; });
    if (inserted) {
        const SP<Desktop::IFadeout> base = created;
        const auto workspaceValue = created->workspace();
        m_state.records.push_back(Record{.fadeout = fadeoutValue,
            .monitor = created->monitor(),
            .native = WP<Desktop::IFadeout>{base},
            .workspace = workspaceValue,
            .workspace_bound = static_cast<bool>(workspaceValue.lock()),
            .plane = Render::sceneFadeoutPlane(
                Render::eSceneMode::MONITOR, created->plane(), created->source().pinned),
            .z_index = created->zIndex(),
            .no_screen_share = created->source().noScreenShare,
            .producer = verified_producer,
            .transform = verified_transform,
            .binding_renderer = callback,
            .binding_model = model});
    }
    const auto finishBinding = [&] {
        if (!inserted || !callback.valid() || !model.valid()) {
            return;
        }
        const auto found = std::ranges::find(m_state.records, fadeoutValue, &Record::fadeout);
        if (found == m_state.records.end()) {
            return;
        }
        found->binding_renderer = {};
        found->binding_model = {};
        // A failed association must not make this plane eligible or leak its provisional record.
        if (!m_animations.dying_view_for(fadeoutValue) && !m_animations.suppresses(fadeoutValue)) {
            m_state.records.erase(found);
        }
    };
    try {
        const hyprimate::perf::OutsideOutputScope acquisition{facts.monitor, "close-bind"};
        m_animations.bind_fadeout(windowId, facts, image);
    } catch (...) {
        finishBinding();
        throw;
    }
    finishBinding();
}
