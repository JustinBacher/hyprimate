#include <bit>

#include "compositors/hyprland/workspace/WorkspaceAnimationImpl.hpp"
#include "compositors/hyprland/workspace/WorkspaceCaptureBank.hpp"
#include "compositors/hyprland/workspace/WorkspaceCaptureViews.hpp"
#include "gl/GlScopes.hpp"

using workspace_animation_detail::capture_format;
using workspace_animation_detail::copy_opaque;
using workspace_animation_detail::TurnKind;

namespace {
    using CaptureBank = hyprimate::workspace::WorkspaceCaptureBank;
    using BudgetedFramebuffer = hyprimate::workspace::BudgetedFramebuffer;

    CaptureBank::MonitorKey capture_monitor_key(const PHLMONITOR &monitor) {
        return std::bit_cast<CaptureBank::MonitorKey>(monitor.get());
    }

    // The caller has already validated Impl::ready(monitor), ownership of
    // entry, the active hook bridge, and entered the compositor context,
    // exactly as allocate_capture did before delegating.
    BudgetedFramebuffer allocate_budgeted(CWorkspaceAnimation::Impl::MonitorState &entry,
        const PHLMONITOR &monitor,
        std::optional<Vector2D> size = std::nullopt) {
        const auto sizeValue = size.value_or(monitor->m_transformedSize);
        const auto format = capture_format(monitor);
        auto outcome = entry.port.owner->m_capture_bank.allocate(
            capture_monitor_key(monitor), sizeValue, format, monitor->workBufferImageDescription());
        if (outcome) {
            return std::move(outcome.framebuffer);
        }
        if (outcome.outcome == hyprimate::workspace::CaptureAllocationOutcome::BudgetExceeded) {
            LOG(Log::DEBUG,
                "[hyprimate] workspace fallback reason=capture-budget monitor={} requested={} "
                "monitor_bytes={} total_bytes={}",
                monitor->m_name,
                outcome.bytes,
                outcome.monitor_bytes,
                outcome.total_bytes);
        } else if (outcome.outcome ==
                   hyprimate::workspace::CaptureAllocationOutcome::AllocationFailed) {
            entry.port.diagnostic("capture-allocation");
        }
        return {};
    }
}  // namespace

namespace workspace_animation_detail {
    std::uint32_t capture_format(const PHLMONITOR &monitor) {
        const auto format = monitor->m_drmFormat;
        return monitor->useFP16() || format == DRM_FORMAT_XRGB2101010 ||
                       format == DRM_FORMAT_XBGR2101010 || format == DRM_FORMAT_ARGB2101010 ||
                       format == DRM_FORMAT_ABGR2101010
                   ? DRM_FORMAT_ABGR16161616F
                   : DRM_FORMAT_ABGR8888;
    }

    std::uint64_t framebuffer_bytes(const SP<Render::IFramebuffer> &framebuffer) {
        return hyprimate::workspace::WorkspaceCaptureBank::framebuffer_bytes(framebuffer);
    }

    // Visit only plugin-created captures. Native attachments and history images
    // borrowed by previews are absent. Count each color attachment's level zero
    // once; omit mipmaps, driver padding, depth/stencil and renderer-private data.
    void sample_resources(
        hyprimate::perf::Key key, CWorkspaceAnimation::Impl::MonitorState &entry) noexcept {
        if (!hyprimate::perf::enabled()) {
            return;
        }
        try {
            auto &attachments = entry.profile_attachments;
            attachments.clear();
            std::uint64_t gpu_bytes = 0;
            const auto add = [&](const SP<Render::IFramebuffer> &target) {
                if (!target || !hyprimate::gl::native_current(target) || !target->isAllocated() ||
                    (target->m_drmFormat != DRM_FORMAT_ABGR8888 &&
                        target->m_drmFormat != DRM_FORMAT_ABGR16161616F)) {
                    return;
                }
                const auto texture = target->getTexture();
                if (!texture || texture->m_texID == 0 ||
                    std::ranges::find(attachments, texture->m_texID) != attachments.end()) {
                    return;
                }
                const auto bytes = hyprimate::workspace::capture_extent_bytes(target->m_size.x,
                    target->m_size.y,
                    target->m_drmFormat == DRM_FORMAT_ABGR16161616F);
                if (!bytes || *bytes > std::numeric_limits<std::uint64_t>::max() - gpu_bytes) {
                    return;
                }
                attachments.push_back(texture->m_texID);
                gpu_bytes += *bytes;
            };
            const auto layerValue = [&](const hyprimate::workspace::WorkspaceLayer &layer) {
                add(layer.accumulated);
                add(layer.backdrop);
            };
            const auto floatingValue = [&](const auto &floating) {
                if (floating) {
                    for (const auto &window : *floating) {
                        layerValue(window.layer);
                        layerValue(window.previous_layer);
                    }
                }
            };
            const auto captureValue =
                [&](const auto &self,
                    const hyprimate::workspace::WorkspaceCapture &capture) -> void {
                add(capture.composite);
                add(capture.wallpaper);
                layerValue(capture.bottom);
                layerValue(capture.windows);
                layerValue(capture.top);
                floatingValue(capture.floating);
                if (capture.previous) {
                    self(self, *capture.previous);
                }
            };
            add(entry.source);
            add(entry.destination);
            add(entry.presentation);
            add(entry.source_wallpaper);
            add(entry.destination_wallpaper);
            add(entry.opaque_backdrop);
            if (entry.source_resources) {
                add(entry.source_resources->blurFramebuffer());
            }
            captureValue(captureValue, entry.source_frame);
            captureValue(captureValue, entry.destination_frame);
            for (const auto *blend : {&entry.source_blend, &entry.destination_blend}) {
                if (blend->stale) {
                    captureValue(captureValue, *blend->stale);
                }
                floatingValue(blend->presentation);
            }
            for (const auto &preview : entry.profile_previews) {
                add(preview.lock());
            }
            // Known owned object storage, not a total heap census.
            const auto cpuBytes = sizeof(entry) +
                                  entry.profile_previews.capacity() *
                                      sizeof(decltype(entry.profile_previews)::value_type) +
                                  entry.profile_attachments.capacity() * sizeof(GLuint);
            hyprimate::perf::resource_sample(key, cpuBytes, gpu_bytes);
        } catch (...) {
            // Optional accounting must not make an otherwise drawable frame fail.
        }
    }

    bool copy_capture(const SP<Render::IFramebuffer> &source,
        const SP<Render::IFramebuffer> &target,
        Coverage coverage,
        bool downsample,
        const std::optional<CBox> &crop,
        CopySource ownership) {
        if (!source || !target || source == target || !source->isAllocated() ||
            !target->isAllocated() || (!crop && !downsample && source->m_size != target->m_size)) {
            return false;
        }
        const hyprimate::gl::ScopedCompositorContext context{};
        if (!context) {
            return false;
        }
        if ((ownership == CopySource::Retained && !hyprimate::gl::native_current(source)) ||
            !hyprimate::gl::native_current(target)) {
            return false;
        }
        const bool checkCopy = ownership == CopySource::VerifiedBorrowedNative;
        if (checkCopy && glGetError() != GL_NO_ERROR) {
            return false;
        }
        auto *src = dynamic_cast<Render::GL::CGLFramebuffer *>(source.get());
        auto *dst = dynamic_cast<Render::GL::CGLFramebuffer *>(target.get());
        if (src == nullptr || dst == nullptr) {
            return false;
        }
        const auto sourceId = src->getFBID();
        const auto targetId = dst->getFBID();
        const auto left = crop ? static_cast<GLint>(crop->x) : 0;
        const auto bottom = crop ? static_cast<GLint>(crop->y) : 0;
        const auto width = static_cast<GLint>(target->m_size.x);
        const auto height = static_cast<GLint>(target->m_size.y);
        const auto sourceWidth = crop ? width : static_cast<GLint>(source->m_size.x);
        const auto sourceHeight = crop ? height : static_cast<GLint>(source->m_size.y);
        hyprimate::gl::detail::SHyprlandRawGlShadow shadow;
        const hyprimate::gl::FramebufferScissorScope framebufferScissor{shadow, sourceId, targetId};
        const hyprimate::gl::RasterizerDiscardDisabledScope rasterizerDiscard{};
        if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ||
            glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            return false;
        }
        const hyprimate::workspace::ProfileGpuScope gpu;
        glBlitFramebuffer(left,
            bottom,
            left + sourceWidth,
            bottom + sourceHeight,
            0,
            0,
            width,
            height,
            GL_COLOR_BUFFER_BIT,
            downsample ? GL_LINEAR : GL_NEAREST);
        if (checkCopy && glGetError() != GL_NO_ERROR) {
            return false;
        }
        if (coverage != Coverage::Preserve) {
            if (coverage == Coverage::ResetSource) {
                // FramebufferScissorScope exit restores the original bindings
                // and syncs the sanitized prior shadow to the host, so this
                // intermediate raw switch never leaks.
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, sourceId);
            }
            const std::array<GLfloat, 4> clear{
                0.F, 0.F, 0.F, coverage == Coverage::OpaqueTarget ? 1.F : 0.F};
            // Indexed slot 0 only; the prior mask is restored on scope exit.
            const hyprimate::gl::ColorMaskScope colorMask{
                std::array<GLboolean, 4>{GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE}};
            if (!colorMask) {
                return false;
            }
            glClearBufferfv(GL_COLOR, 0, clear.data());
        }
        return !checkCopy || glGetError() == GL_NO_ERROR;
    }

    bool copy_opaque(const SP<Render::IFramebuffer> &source,
        const SP<Render::IFramebuffer> &target,
        bool opaque,
        bool downsample) {
        return copy_capture(
            source, target, opaque ? Coverage::OpaqueTarget : Coverage::Preserve, downsample);
    }
}  // namespace workspace_animation_detail

// Narrow legacy wrapper: budgeted allocation policy lives in
// WorkspaceCaptureBank; the returned SP borrow keeps the bank record alive
// for exactly as long as any slot holds the image.
SP<Render::IFramebuffer> CWorkspaceAnimation::Impl::allocate_capture(
    MonitorState &entry, const PHLMONITOR &monitor, std::optional<Vector2D> size) {
    if (!g_pHyprRenderer || !ready(monitor)) {
        return nullptr;
    }
    const hyprimate::gl::ScopedCompositorContext context{};
    if (!context) {
        return nullptr;
    }
    return allocate_budgeted(entry, monitor, size).framebuffer();
}

bool CWorkspaceAnimation::Impl::capture_signature_matches(
    const MonitorState &entry, const PHLMONITOR &monitor) {
    return entry.source && monitor && monitor->m_enabled && monitor->m_output &&
           entry.monitor.lock() == monitor && entry.output.lock() == monitor->m_output &&
           entry.logical_size == monitor->m_size && entry.scale == monitor->m_scale &&
           entry.transform == monitor->m_transform && entry.output_format == monitor->m_drmFormat &&
           entry.source->m_drmFormat == capture_format(monitor) &&
           entry.source->imageDescription() == monitor->workBufferImageDescription();
}

hyprimate::workspace::CaptureBufferFacts CWorkspaceAnimation::Impl::buffer_facts(
    const MonitorState &entry, const PHLMONITOR &monitor) {
    hyprimate::workspace::CaptureBufferFacts facts;
    facts.native_ready = monitor->m_activeWorkspace != nullptr &&
                         g_pHyprRenderer->type() == Render::IHyprRenderer::RT_GL &&
                         g_pHyprRenderer->glBackend() != nullptr;
    facts.compatible = !entry.source || capture_signature_matches(entry, monitor);
    // Safety reads the live input method and HUD state, which can dispatch a
    // nested native callback. Consume them only while this Impl is still the
    // active bridge owner; any other owner (e.g. a reentrant capture) declines.
    const auto owner = Impl::HookBridge::active<Impl>();
    facts.scene_safe = owner == this && owner->scene_safe();
    facts.hud_safe = owner == this && owner->hud_safe(monitor);
    const auto *const activeTurn = turn(monitor);
    facts.active = activeTurn != nullptr && activeTurn->active();
    const auto usable = [&](const SP<Render::IFramebuffer> &framebuffer) {
        return framebuffer != nullptr && hyprimate::gl::native_current(framebuffer) &&
               framebuffer->isAllocated() && framebuffer->m_size == monitor->m_transformedSize &&
               framebuffer->getTexture() != nullptr;
    };
    facts.base = {usable(entry.source),
        usable(entry.destination),
        usable(entry.presentation),
        usable(entry.source_wallpaper),
        usable(entry.destination_wallpaper),
        usable(entry.opaque_backdrop)};
    facts.planes = {usable(entry.source_frame.bottom.accumulated),
        usable(entry.source_frame.windows.accumulated),
        usable(entry.source_frame.top.backdrop),
        usable(entry.destination_frame.bottom.accumulated),
        usable(entry.destination_frame.windows.accumulated),
        usable(entry.destination_frame.top.backdrop)};
    return facts;
}

bool CWorkspaceAnimation::Impl::ensure_buffers(MonitorState &entry, const PHLMONITOR &monitor) {
    const auto key = profile_key();
    const hyprimate::workspace::ProfileCpuScope cpu{key, hyprimate::perf::Phase::Setup};
    const hyprimate::workspace::ProfileAttribution attribution{key};
    if (!g_pHyprRenderer || !ready(monitor)) {
        return false;
    }
    // A completed native POST frame, not resources(), is the readiness proof
    // during connect/disconnect.
    const auto facts = buffer_facts(entry, monitor);
    const auto plan = hyprimate::workspace::capture_buffer_plan(facts, capture_features());
    if (plan == hyprimate::workspace::CaptureBufferAction::Reject) {
        LOG(Log::DEBUG,
            "[hyprimate] workspace fallback reason=buffer-policy monitor={} native_ready={} "
            "compatible={} scene_safe={} hud_safe={} active={}",
            monitor->m_name,
            facts.native_ready,
            facts.compatible,
            facts.scene_safe,
            facts.hud_safe,
            facts.active);
        return false;
    }
    if (plan == hyprimate::workspace::CaptureBufferAction::Allocate) {
        const auto layout = hyprimate::workspace::capture_plane_layout(capture_features());
        const auto allocate = [&] { return allocate_budgeted(entry, monitor); };
        // Assemble the whole bank in locals first. A refusal frees them by
        // destruction (records expire with the borrows) and leaves the old
        // slots untouched; there is no partial commit to account for.
        const auto source = allocate();
        const auto destination = allocate();
        const auto presentation = allocate();
        BudgetedFramebuffer source_wallpaper;
        BudgetedFramebuffer destination_wallpaper;
        BudgetedFramebuffer opaque_backdrop;
        if (m_style_capabilities.planes.uses_wallpaper) {
            source_wallpaper = allocate();
            destination_wallpaper = allocate();
            opaque_backdrop = allocate();
        }
        BudgetedFramebuffer source_bottom;
        BudgetedFramebuffer source_windows;
        BudgetedFramebuffer source_top;
        BudgetedFramebuffer destination_bottom;
        BudgetedFramebuffer destination_windows;
        BudgetedFramebuffer destination_top;
        if (layout.layered) {
            source_bottom = allocate();
            destination_bottom = allocate();
            if (layout.separate_windows) {
                source_windows = allocate();
                destination_windows = allocate();
            }
            if (layout.separate_top_backdrop) {
                source_top = allocate();
                destination_top = allocate();
            }
        }
        const bool complete =
            source && destination && presentation &&
            (!m_style_capabilities.planes.uses_wallpaper ||
                (source_wallpaper && destination_wallpaper && opaque_backdrop)) &&
            (!layout.layered ||
                (source_bottom && destination_bottom &&
                    (!layout.separate_windows || (source_windows && destination_windows)) &&
                    (!layout.separate_top_backdrop || (source_top && destination_top))));
        if (!complete) {
            return false;
        }
        entry.source = source.framebuffer();
        entry.destination = destination.framebuffer();
        entry.presentation = presentation.framebuffer();
        if (m_style_capabilities.planes.uses_wallpaper) {
            entry.source_wallpaper = source_wallpaper.framebuffer();
            entry.destination_wallpaper = destination_wallpaper.framebuffer();
            entry.opaque_backdrop = opaque_backdrop.framebuffer();
        }
        entry.output = monitor->m_output;
        entry.source_resources.reset();
        entry.logical_size = monitor->m_size;
        entry.scale = monitor->m_scale;
        entry.transform = monitor->m_transform;
        entry.output_format = monitor->m_drmFormat;
        const auto prepare = [&](hyprimate::workspace::WorkspaceCapture &frame,
                                 const SP<Render::IFramebuffer> &composite,
                                 const SP<Render::IFramebuffer> &wallpaper,
                                 const BudgetedFramebuffer &bottom,
                                 const BudgetedFramebuffer &windows,
                                 const BudgetedFramebuffer &top) {
            frame.composite = composite;
            frame.wallpaper = wallpaper;
            frame.layered = layout.layered;
            if (layout.layered) {
                frame.bottom = {.accumulated = bottom.framebuffer(), .backdrop = wallpaper};
                frame.windows = {.accumulated = layout.separate_windows ? windows.framebuffer()
                                                                        : bottom.framebuffer(),
                    .backdrop = frame.bottom.accumulated};
                frame.top = {.accumulated = composite,
                    .backdrop = layout.separate_top_backdrop ? top.framebuffer()
                                                             : frame.windows.accumulated};
            }
        };
        prepare(entry.source_frame,
            entry.source,
            entry.source_wallpaper,
            source_bottom,
            source_windows,
            source_top);
        prepare(entry.destination_frame,
            entry.destination,
            entry.destination_wallpaper,
            destination_bottom,
            destination_windows,
            destination_top);
    }
    if (hyprimate::workspace::capture_buffer_plan(buffer_facts(entry, monitor),
            capture_features()) != hyprimate::workspace::CaptureBufferAction::Reuse) {
        return false;
    }
    if (entry.source_resources &&
        !hyprimate::gl::native_current(entry.source_resources->blurFramebuffer())) {
        entry.source_resources.reset();
    }
    if (!entry.source_resources) {
        const bool charged = m_effect_config.policy.capture_profile ==
                             hyprimate::shader::WorkspaceCaptureProfile::SceneStack;
        const auto blur = charged ? allocate_budgeted(entry, monitor)
                                  : entry.port.owner->m_capture_bank.make_unbudgeted(
                                        "hyprimate workspace source blur");
        if (!blur) {
            return false;
        }
        entry.source_resources =
            hyprimate::gl::retain_native(makeShared<Render::CSceneResources>(blur.framebuffer(),
                Render::SSceneBufferDescription{.format = entry.source->m_drmFormat,
                    .imageDescription = entry.source->imageDescription()}));
        if (!entry.source_resources) {
            return false;
        }
    }
    return true;
}

void CWorkspaceAnimation::Impl::release_floating_tail(
    MonitorState &entry, hyprimate::workspace::WorkspaceCapture &frame) {
    if (!frame.floating || frame.floating->size() <= entry.floating_used) {
        return;
    }
    // Resizing destroys the tail borrows; their bank records expire when the
    // last borrow (including any queued presentation) dies. No subtraction.
    frame.floating->resize(entry.floating_used);
}

void CWorkspaceAnimation::Impl::release_blend(
    MonitorState &entry, MonitorState::CaptureBlend &blend) {
    blend.presentation.reset();
    blend.stale.reset();
    blend.published = false;
}

bool CWorkspaceAnimation::Impl::begin_refresh(
    MonitorState &entry, const PHLMONITOR &monitor, TurnKind kind) {
    auto &blend = kind == TurnKind::SourceIsolated ? entry.source_blend : entry.destination_blend;
    const auto key = profile_key();
    const hyprimate::workspace::ProfileCpuScope cpu{key, hyprimate::perf::Phase::Setup};
    const hyprimate::workspace::ProfileAttribution attribution{key};
    const hyprimate::gl::ScopedCompositorContext context{};
    if (!context) {
        return false;
    }
    const auto &live =
        kind == TurnKind::SourceIsolated ? entry.source_frame : entry.destination_frame;
    if (m_effect_config.policy.capture_profile ==
        hyprimate::shader::WorkspaceCaptureProfile::SceneStack) {
        // Transfer the sealed generation to history; write the next capture
        // directly into a complete, budgeted replacement bank. No clone blits.
        if (m_capture_activity.leased() || blend.stale || !live.shader_receipt ||
            !hyprimate::workspace::aggregate_endpoint_layout(
                live, false, m_effect_config.policy.item_scene) ||
            live.bottom.backdrop != live.wallpaper)
            return false;
        std::shared_ptr<hyprimate::workspace::WorkspaceCapture> stale;
        try {
            stale = std::make_shared<hyprimate::workspace::WorkspaceCapture>(live);
            stale->previous.reset();
            stale->live_mix = 1.0;
        } catch (...) {
            return false;
        }
        const auto compositeImage = allocate_budgeted(entry, monitor);
        const auto wallpaperImage = allocate_budgeted(entry, monitor);
        const auto bottomImage = allocate_budgeted(entry, monitor);
        const auto windowsImage = allocate_budgeted(entry, monitor);
        if (!compositeImage || !wallpaperImage || !bottomImage || !windowsImage) {
            return false;
        }
        hyprimate::workspace::WorkspaceCapture candidate{};
        candidate.composite = compositeImage.framebuffer();
        candidate.wallpaper = wallpaperImage.framebuffer();
        candidate.bottom.accumulated = bottomImage.framebuffer();
        candidate.windows.accumulated = windowsImage.framebuffer();
        candidate.identity = live.identity;
        candidate.endpoint = live.endpoint;
        candidate.layered = true;
        candidate.bottom.backdrop = candidate.wallpaper;
        candidate.windows.backdrop = candidate.bottom.accumulated;
        candidate.top = {
            .accumulated = candidate.composite, .backdrop = candidate.windows.accumulated};
        auto &current =
            kind == TurnKind::SourceIsolated ? entry.source_frame : entry.destination_frame;
        auto &composite = kind == TurnKind::SourceIsolated ? entry.source : entry.destination;
        auto &wallpaper =
            kind == TurnKind::SourceIsolated ? entry.source_wallpaper : entry.destination_wallpaper;
        blend.stale = std::move(stale);
        blend.published = false;
        current = std::move(candidate);
        composite = current.composite;
        wallpaper = current.wallpaper;
        return true;
    }
    const auto clone = [&](const SP<Render::IFramebuffer> &input,
                           SP<Render::IFramebuffer> &output) {
        output = input ? allocate_budgeted(entry, monitor, input->m_size).framebuffer()
                       : SP<Render::IFramebuffer>{};
        return input && output && copy_opaque(input, output, false);
    };
    try {
        // Build the sealed clone locally and commit only on complete success;
        // a failed clone destroys its borrows and leaves blend untouched.
        auto stale = std::make_shared<hyprimate::workspace::WorkspaceCapture>();
        auto &old = *stale;
        old.identity = live.identity;
        old.endpoint = live.endpoint;
        old.layered = live.layered;
        if (!clone(live.composite, old.composite) || !clone(live.wallpaper, old.wallpaper) ||
            !clone(live.bottom.accumulated, old.bottom.accumulated)) {
            return false;
        }
        old.bottom.backdrop = old.wallpaper;
        old.windows.backdrop = old.bottom.accumulated;
        old.top.accumulated = old.composite;
        if (live.windows.accumulated == live.bottom.accumulated) {
            old.windows.accumulated = old.bottom.accumulated;
        } else if (!clone(live.windows.accumulated, old.windows.accumulated)) {
            return false;
        }
        if (live.top.backdrop == live.windows.accumulated) {
            old.top.backdrop = old.windows.accumulated;
        } else if (!clone(live.top.backdrop, old.top.backdrop)) {
            return false;
        }
        if (live.floating) {
            old.floating = std::make_shared<std::vector<hyprimate::workspace::WorkspaceFloating>>();
            old.floating->reserve(live.floating->size());
            for (const auto &window : *live.floating) {
                old.floating->emplace_back();
                auto &item = old.floating->back();
                item.identity = window.identity;
                item.rect = window.rect;
                item.order = window.order;
                if (!clone(window.layer.accumulated, item.layer.accumulated) ||
                    !clone(window.layer.backdrop, item.layer.backdrop)) {
                    return false;
                }
            }
        }
        blend.stale = std::move(stale);
    } catch (...) {
        return false;
    }
    return true;
}

void CWorkspaceAnimation::Impl::TurnPort::swap_slots() {
    std::swap(entry->source, entry->destination);
    std::swap(entry->source_wallpaper, entry->destination_wallpaper);
    std::swap(entry->source_wallpaper_identity, entry->destination_wallpaper_identity);
    std::swap(entry->source_workspace, entry->destination_workspace);
    std::swap(entry->source_frame, entry->destination_frame);
    std::swap(entry->source_shell_identity, entry->destination_shell_identity);
    std::swap(entry->source_blend, entry->destination_blend);
}
