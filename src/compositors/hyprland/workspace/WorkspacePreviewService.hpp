#pragma once

// Preview capture for inactive workspaces: thumbnail allocation, the opaque
// downsampling copy with mipmap completion, the nested DestinationIsolated
// scene capture that fills a thumbnail, profile tracking of the retained
// thumbnails, and publication of inventoried previews as WorkspacePreviews.
//
// The service is stateless and owns no animation state. It borrows only the
// typed facts and callbacks in WorkspacePreviewBorrows (the native format and
// copy helpers and the scene-safety gate of the workspace animation) and, per
// capture, in CaptureRequest (the inventory gate, the original render and
// beginRender entry points, the profile key, and the entry-owned scratch
// presentation target, scene resources, capture depth and profile-preview
// list). Callers keep those borrows alive for the duration of a call, as the
// inline InventoryPort helpers did before this extraction. The nested scene
// capture provenance is preserved in capture_preview: a local capture reuses
// the entry presentation scratch and source resources, while a remote capture
// allocates a fresh full-size scratch target with its own blur resources.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include <hyprland/protocols/wlr-layer-shell-unstable-v1.hpp>
#include <hyprland/src/helpers/time/Time.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/SceneResources.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>
#include <hyprland/src/render/scene/SceneSelection.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>
#include <hyprutils/math/Vector2D.hpp>
#include <hyprutils/memory/SharedPtr.hpp>
#include <hyprutils/memory/UniquePtr.hpp>

#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/gl/RawGlBracket.hpp"
#include "compositors/hyprland/workspace/WorkspaceCapture.hpp"
#include "compositors/hyprland/workspace/WorkspaceFrame.hpp"
#include "gl/FramebufferAllocationState.hpp"
#include "gl/GlScopes.hpp"
#include "perf/LiveProfiler.hpp"
#include "workspace/WorkspaceInventory.hpp"
#include "workspace/WorkspaceProfiling.hpp"

namespace hyprimate::workspace {

    // Borrow protected native draw methods without downcasting the renderer.
    struct WorkspacePreviewDrawAccess : Render::IHyprRenderer {
        static constexpr auto BACKGROUND = &WorkspacePreviewDrawAccess::renderBackground;
        static constexpr auto LAYER = &WorkspacePreviewDrawAccess::renderLayer;
    };

    // Exact ABI of the animation's original scene-render entry point.
    using WorkspacePreviewRenderFn = void (*)(Render::IHyprRenderer *,
        Render::CRenderContext &,
        PHLMONITOR,
        PHLWORKSPACE,
        const Time::steady_tp &,
        Render::eSceneMode,
        const Vector2D &,
        const float &);

    struct WorkspacePreviewBorrows {
        // Native framebuffer format for a monitor's preview target.
        std::function_ref<std::uint32_t(const PHLMONITOR &)> capture_format;
        // Opaque downsampling copy into a plugin-owned thumbnail.
        std::function_ref<bool(
            const SP<Render::IFramebuffer> &, const SP<Render::IFramebuffer> &, bool, bool)>
            copy_opaque;
        // Scene-safety gate for the default (wallpaper) thumbnail write.
        std::function_ref<bool()> scene_safe;
    };

    class WorkspacePreviewService {
      public:
        // Per-capture borrows and typed facts. Nothing is owned beyond the
        // call: the gate callbacks, monitor/workspace handles, scratch and
        // resources, capture depth and profile list all belong to the caller.
        // capture_depth must be non-null; profile_previews may be null when
        // no entry list is to be tracked.
        struct CaptureRequest {
            PHLWORKSPACE workspace;
            SP<Render::IFramebuffer> wallpaper;
            PreviewCapturePlan plan;
            std::function_ref<bool()> allowed;
            std::function_ref<void()> revoke;
            std::function_ref<bool(const PHLMONITOR &)> ready;
            PHLMONITOR port_monitor;
            SP<Render::IFramebuffer> presentation;
            SP<Render::CSceneResources> source_resources;
            BeginRender begin_render = nullptr;
            WorkspacePreviewRenderFn original = nullptr;
            perf::Key profile_key{
                .domain = perf::Domain::Workspace, .style = {}, .operation = "transition"};
            int *capture_depth = nullptr;
            std::vector<WP<Render::IFramebuffer>> *profile_previews = nullptr;
        };

        explicit WorkspacePreviewService(WorkspacePreviewBorrows borrows) : m_borrows(borrows) {
        }

        [[nodiscard]] SP<Render::IFramebuffer> preview_target(
            const PHLMONITOR &monitor, int longest_side) const {
            const hyprimate::gl::ScopedCompositorContext CONTEXT{};
            if (!CONTEXT) {
                return {};
            }
            const auto SIZE = monitor->m_transformedSize;
            const double SCALE = std::min(1.0, longest_side / std::max(SIZE.x, SIZE.y));
            auto image = hyprimate::gl::retain_native(
                g_pHyprRenderer->createFB("hyprimate workspace preview"));
            if (!image) {
                return {};
            }
            const Render::GL::CFramebufferBindingGuard BINDINGS{g_pHyprRenderer->glBackend()};
            const hyprimate::gl::FramebufferAllocationState STATE;
            if (!image->alloc(std::max(1, static_cast<int>(std::lround(SIZE.x * SCALE))),
                    std::max(1, static_cast<int>(std::lround(SIZE.y * SCALE))),
                    m_borrows.capture_format(monitor))) {
                return {};
            }
            image->setImageDescription(monitor->workBufferImageDescription());
            return image;
        }

        template <class Allowed>
        bool write_thumbnail(const SP<Render::IFramebuffer> &source,
            const SP<Render::IFramebuffer> &thumbnail,
            const Allowed &allowed) const {
            const hyprimate::gl::ScopedCompositorContext CONTEXT{};
            if (!CONTEXT) {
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
            const Render::GL::CFramebufferBindingGuard BINDINGS{g_pHyprRenderer->glBackend()};
            hyprimate::gl::detail::SHyprlandRawGlShadow shadow;
            const hyprimate::gl::Texture2DBindingScope<hyprimate::gl::detail::SHyprlandRawGlShadow>
                STATE{shadow, thumbnail->getTexture()->m_texID};
            const ProfileGpuScope GPU;
            glGenerateMipmap(GL_TEXTURE_2D);
            return allowed();
        }

        bool write_thumbnail(const SP<Render::IFramebuffer> &source,
            const SP<Render::IFramebuffer> &thumbnail) const {
            return write_thumbnail(source, thumbnail, m_borrows.scene_safe);
        }

        static void track_preview(std::vector<WP<Render::IFramebuffer>> &previews,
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

        [[nodiscard]] static PreviewCaptureFacts capture_facts(
            bool ready, bool local, const PHLMONITOR &monitor) {
            return {.ready = ready,
                .local = local,
                .pixels =
                    monitor ? monitor->m_transformedSize.x * monitor->m_transformedSize.y : 0.0};
        }

        // Converts inventoried previews (opaque image handles) into the
        // published WorkspacePreview records consumed by presentation. The
        // handle conversion stays with the caller, which owns the images.
        template <class ImageFromHandle>
        [[nodiscard]] static std::shared_ptr<std::vector<WorkspacePreview>> publish(
            const std::shared_ptr<std::vector<InventoryPreview>> &previews,
            ImageFromHandle &&image_from_handle) {
            auto converted = std::make_shared<std::vector<WorkspacePreview>>();
            if (previews) {
                converted->reserve(previews->size());
                for (const auto &preview : *previews) {
                    converted->push_back({.endpoint = preview.endpoint,
                        .image = image_from_handle(preview.image),
                        .previous_image = image_from_handle(preview.previous_image),
                        .live_mix = preview.live_mix});
                }
            }
            return converted;
        }

        [[nodiscard]] SP<Render::IFramebuffer> capture_preview(
            const CaptureRequest &request) const {
            const ProfileCpuScope CPU{request.profile_key, perf::Phase::Setup};
            const ProfileAttribution ATTRIBUTION{request.profile_key};
            // Local isolated scene resources can switch EGL when destroyed.
            const hyprimate::gl::ScopedCompositorContext CONTEXT{};
            if (!CONTEXT) {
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
                    if (!gate_allowed() || workspace->m_monitor.lock() != monitor ||
                        !ready(monitor) || remote != (monitor != port_monitor) ||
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
            const auto ALLOWED = [&] { return data.allowed(); };
            if (!ALLOWED()) {
                return {};
            }
            const auto OWNER = data.monitor;
            const CaptureDepthScope CAPTURE_SCOPE{*request.capture_depth};
            // The presentation target is scratch only before the ordinary output pass.
            auto scratch = request.presentation;
            auto resources = request.source_resources;
            if (request.plan.remote) {
                const auto EXTENT = OWNER->m_transformedSize;
                scratch = preview_target(OWNER, static_cast<int>(std::max(EXTENT.x, EXTENT.y)));
                if (!scratch) {
                    return {};
                }
                const auto BLUR = hyprimate::gl::retain_native(
                    g_pHyprRenderer->createFB("hyprimate workspace preview blur"));
                if (!BLUR) {
                    return {};
                }
                resources = hyprimate::gl::retain_native(makeShared<Render::CSceneResources>(BLUR,
                    Render::SSceneBufferDescription{.format = scratch->m_drmFormat,
                        .imageDescription = scratch->imageDescription()}));
            }
            if (!scratch || !hyprimate::gl::native_current(scratch) || !resources ||
                !hyprimate::gl::native_current(resources->blurFramebuffer())) {
                return {};
            }
            const auto DRAW = [](void *context, Render::CRenderContext &ctx) {
                const auto &args = *static_cast<DrawData *>(context);
                if (!args.allowed()) {
                    return;
                }
                auto &renderer = *g_pHyprRenderer;
                const auto NOW = Time::steadyNow();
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
                    const auto LAYERS =
                        args.monitor->m_layerSurfaceLayers[ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND];
                    for (const auto &layer : LAYERS) {
                        if (const auto SURFACE = layer.lock()) {
                            (renderer.*WorkspacePreviewDrawAccess::LAYER)(
                                ctx, SURFACE, args.monitor, NOW, false, false, true);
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
                    NOW,
                    Render::eSceneMode::WORKSPACE_WINDOWS,
                    {},
                    1.F);
            };
            const auto IMAGE = preview_target(OWNER, request.plan.side);
            const bool CAPTURED =
                IMAGE && data.original && ALLOWED() &&
                capture_workspace(*g_pHyprRenderer,
                    request.begin_render,
                    OWNER,
                    scratch,
                    resources,
                    CaptureKind::DestinationIsolated,
                    DRAW,
                    &data,
                    [](void *context) { return static_cast<DrawData *>(context)->allowed(); }) &&
                write_thumbnail(scratch, IMAGE, ALLOWED);
            if (!CAPTURED) {
                return nullptr;
            }
            if (request.profile_previews) {
                track_preview(*request.profile_previews, IMAGE);
            }
            return IMAGE;
        }

      private:
        // Native draw callbacks can synchronously dispatch another workspace
        // request. Never capture recursively from an offscreen pass.
        struct CaptureDepthScope {
            explicit CaptureDepthScope(int &depth) : m_depth(depth) {
                ++m_depth;
            }
            ~CaptureDepthScope() {
                --m_depth;
            }
            CaptureDepthScope(const CaptureDepthScope &) = delete;
            CaptureDepthScope &operator=(const CaptureDepthScope &) = delete;
            CaptureDepthScope(CaptureDepthScope &&) = delete;
            CaptureDepthScope &operator=(CaptureDepthScope &&) = delete;

          private:
            int &m_depth;
        };

        WorkspacePreviewBorrows m_borrows;
    };

}  // namespace hyprimate::workspace
