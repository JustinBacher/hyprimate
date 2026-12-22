#include <algorithm>
#include <cmath>
#include <utility>

#include <hyprland/protocols/wlr-layer-shell-unstable-v1.hpp>
#include <hyprland/src/desktop/view/LayerSurface.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/SceneResources.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>
#include <hyprutils/memory/UniquePtr.hpp>

#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/workspace/WorkspaceCapture.hpp"
#include "compositors/hyprland/workspace/WorkspacePreviewService.hpp"
#include "gl/FramebufferAllocationState.hpp"
#include "gl/GlScopes.hpp"
#include "workspace/WorkspaceProfiling.hpp"

namespace hyprimate::workspace {
    namespace {
        // Borrow protected native draw methods without downcasting the renderer.
        struct WorkspacePreviewDrawAccess : Render::IHyprRenderer {
            static constexpr auto BACKGROUND = &WorkspacePreviewDrawAccess::renderBackground;
            static constexpr auto LAYER = &WorkspacePreviewDrawAccess::renderLayer;
        };
    }  // namespace

    WorkspacePreviewService::WorkspacePreviewService(WorkspacePreviewBorrows borrows)
        : m_borrows(borrows) {
    }

    SP<Render::IFramebuffer> WorkspacePreviewService::preview_target(
        const PHLMONITOR &monitor, int longest_side) const {
        const hyprimate::gl::ScopedCompositorContext context{};
        if (!context) {
            return {};
        }
        const auto size = monitor->m_transformedSize;
        const double scale = std::min(1.0, longest_side / std::max(size.x, size.y));
        auto image =
            hyprimate::gl::retain_native(g_pHyprRenderer->createFB("hyprimate workspace preview"));
        if (!image) {
            return {};
        }
        const Render::GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
        const hyprimate::gl::FramebufferAllocationState state;
        if (!image->alloc(std::max(1, static_cast<int>(std::lround(size.x * scale))),
                std::max(1, static_cast<int>(std::lround(size.y * scale))),
                m_borrows.capture_format(monitor))) {
            return {};
        }
        image->setImageDescription(monitor->workBufferImageDescription());
        return image;
    }

    bool WorkspacePreviewService::write_thumbnail_allowed(const SP<Render::IFramebuffer> &source,
        const SP<Render::IFramebuffer> &thumbnail,
        std::function_ref<bool()> allowed) const {
        const hyprimate::gl::ScopedCompositorContext context{};
        if (!context) {
            return false;
        }
        if (!allowed() || !m_borrows.copy_opaque(source, thumbnail, true, true) || !allowed()) {
            return false;
        }
        if (!hyprimate::gl::native_current(thumbnail)) {
            return false;
        }
        // Only plugin-owned thumbnails receive mip levels; never modify a native
        // client texture.
        const Render::GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
        const hyprimate::gl::Texture2DBindingScope state{thumbnail->getTexture()->m_texID};
        const ProfileGpuScope gpu;
        glGenerateMipmap(GL_TEXTURE_2D);
        return allowed();
    }

    bool WorkspacePreviewService::write_thumbnail(
        const SP<Render::IFramebuffer> &source, const SP<Render::IFramebuffer> &thumbnail) const {
        return write_thumbnail_allowed(source, thumbnail, m_borrows.scene_safe);
    }

    void WorkspacePreviewService::track_preview(std::vector<WP<Render::IFramebuffer>> &previews,
        const SP<Render::IFramebuffer> &image) noexcept {
        if (!perf::enabled() || !image) {
            return;
        }
        try {
            std::erase_if(previews, [](const auto &item) { return item.expired(); });
            previews.emplace_back(image);
        } catch (...) {
            // Losing an optional lower-bound sample must not cancel a capture.
        }
    }

    PreviewCaptureFacts WorkspacePreviewService::capture_facts(
        bool ready, bool local, const PHLMONITOR &monitor) {
        return {.ready = ready,
            .local = local,
            .pixels = monitor ? monitor->m_transformedSize.x * monitor->m_transformedSize.y : 0.0};
    }

    SP<Render::IFramebuffer> WorkspacePreviewService::capture_preview(
        const CaptureRequest &request) const {
        const ProfileCpuScope cpu{request.profile_key, perf::Phase::Setup};
        const ProfileAttribution attribution{request.profile_key};
        // Local isolated scene resources can switch EGL when destroyed.
        const hyprimate::gl::ScopedCompositorContext contextValue{};
        if (!contextValue) {
            return {};
        }
        struct DrawData {
            WorkspacePreviewRenderFn original;
            PHLMONITOR monitor;
            PHLWORKSPACE workspace;
            SP<Render::IFramebuffer> wallpaper;
            bool native_background = false;
            bool remote = false;
            std::function_ref<bool()> gate_allowed;
            std::function_ref<void()> revoke;
            std::function_ref<bool(const PHLMONITOR &)> ready;
            PHLMONITOR port_monitor;
            [[nodiscard]] bool allowed() const {
                if (!gate_allowed() || workspace->m_monitor.lock() != monitor || !ready(monitor) ||
                    remote != (monitor != port_monitor) ||
                    (wallpaper && !hyprimate::gl::native_current(wallpaper))) {
                    revoke();
                    return false;
                }
                return true;
            }
        } data{.original = request.original,
            .monitor = request.workspace->m_monitor.lock(),
            .workspace = request.workspace,
            .wallpaper = request.wallpaper,
            .native_background = request.plan.native_background,
            .remote = request.plan.remote,
            .gate_allowed = request.allowed,
            .revoke = request.revoke,
            .ready = request.ready,
            .port_monitor = request.port_monitor};
        const auto allowedValue = [&] { return data.allowed(); };
        if (!allowedValue()) {
            return {};
        }
        const auto owner = data.monitor;
        const auto captureScope = request.capture_scope();
        // The presentation target is scratch only before the ordinary output pass.
        auto scratch = request.presentation;
        auto resources = request.source_resources;
        if (request.plan.remote) {
            const auto extent = owner->m_transformedSize;
            scratch = preview_target(owner, static_cast<int>(std::max(extent.x, extent.y)));
            if (!scratch) {
                return {};
            }
            const auto blur = hyprimate::gl::retain_native(
                g_pHyprRenderer->createFB("hyprimate workspace preview blur"));
            if (!blur) {
                return {};
            }
            resources = hyprimate::gl::retain_native(makeShared<Render::CSceneResources>(blur,
                Render::SSceneBufferDescription{.format = scratch->m_drmFormat,
                    .imageDescription = scratch->imageDescription()}));
        }
        if (!scratch || !hyprimate::gl::native_current(scratch) || !resources ||
            !hyprimate::gl::native_current(resources->blurFramebuffer())) {
            return {};
        }
        const auto draw = [](void *context, Render::CRenderContext &ctx) {
            const auto &args = *static_cast<DrawData *>(context);
            if (!args.allowed()) {
                return;
            }
            auto &renderer = *g_pHyprRenderer;
            const auto now = Time::steadyNow();
            if (!args.native_background) {
                CTexPassElement::SRenderData layer;
                // The queued pass retains the attachment independently of its FB.
                layer.tex = args.wallpaper
                                ? hyprimate::gl::retain_native(args.wallpaper->getTexture())
                                : nullptr;
                if (!layer.tex) {
                    args.revoke();
                    return;
                }
                layer.box = {
                    0, 0, args.monitor->m_transformedSize.x, args.monitor->m_transformedSize.y};
                Render::IHyprRenderer::addPassElement(
                    ctx, makeUnique<CTexPassElement>(std::move(layer)));
            } else {
                // Wallpaper clients expose a current background, not
                // workspace-specific images.
                (renderer.*WorkspacePreviewDrawAccess::BACKGROUND)(ctx, args.monitor);
                if (!args.allowed()) {
                    return;
                }
                // Native render callbacks may remove layers while building the pass.
                const auto layers =
                    args.monitor->m_layerSurfaceLayers[ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND];
                for (const auto &layer : layers) {
                    if (const auto surface = layer.lock()) {
                        (renderer.*WorkspacePreviewDrawAccess::LAYER)(
                            ctx, surface, args.monitor, now, false, false, true);
                        if (!args.allowed()) {
                            return;
                        }
                    }
                }
            }
            args.original(&renderer,
                ctx,
                args.monitor,
                args.workspace,
                now,
                Render::eSceneMode::WORKSPACE_WINDOWS,
                {},
                1.F);
        };
        // NOLINTNEXTLINE(misc-const-correctness): moved from below
        auto image = preview_target(owner, request.plan.side);
        const bool captured =
            image && data.original && allowedValue() && g_pHyprRenderer && request.scene_capturer &&
            request.scene_capturer->capture(*g_pHyprRenderer,
                owner,
                scratch,
                resources,
                CaptureKind::DestinationIsolated,
                draw,
                &data,
                [](void *context) { return static_cast<DrawData *>(context)->allowed(); }) &&
            write_thumbnail_allowed(scratch, image, allowedValue);
        if (!captured) {
            return nullptr;
        }
        if (request.profile_previews) {
            track_preview(*request.profile_previews, image);
        }
        return image;
    }
}  // namespace hyprimate::workspace
