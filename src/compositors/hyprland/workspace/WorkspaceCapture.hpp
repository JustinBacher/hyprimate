#pragma once

#include <optional>

#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/SceneResources.hpp>

#include "compositors/hyprland/CaptureScope.hpp"
#include "workspace/WorkspaceCapturePolicy.hpp"

namespace hyprimate::workspace {

    // Exact ABI of the protected Hyprland 0.57 beginRender overload. The bridge resolves it by
    // exported signature; calling the public full-fake convenience method would use live caches.
    using BeginRender = bool (*)(Render::IHyprRenderer *,
        PHLMONITOR,
        CRegion &,
        Render::eRenderMode,
        SP<IHLBuffer>,
        SP<Render::IFramebuffer>,
        bool,
        const Render::SRenderOptions &,
        std::optional<Monitor::CDamageRing::CTransaction> *);
    using CaptureDraw = void (*)(void *, Render::CRenderContext &);
    using CaptureAuthorize = bool (*)(void *);

    // Scene capture execution only: renders one already-allocated target
    // through a begin/draw/end pass. It never allocates, budgets or retains
    // storage. The target and scene resources are borrowed for the duration
    // of the call; owning them (allocation, charge, slot lifetime) is the
    // caller's job — WorkspaceCaptureBank for the image, the monitor's
    // scene resources for the resources. Both must outlive the call.
    class WorkspaceSceneCapturer {
      public:
        WorkspaceSceneCapturer(Render::IHyprRenderer &renderer, BeginRender begin)
            : m_renderer(renderer), m_begin(begin) {
        }

        [[nodiscard]] bool capture(const PHLMONITOR &monitor,
            SP<Render::IFramebuffer> target,
            const SP<Render::CSceneResources> &resources,
            CaptureKind kind,
            CaptureDraw draw,
            void *userdata,
            CaptureAuthorize authorize = nullptr) const;

      private:
        Render::IHyprRenderer &m_renderer;
        BeginRender m_begin;
    };

    // Delegates to WorkspaceSceneCapturer; retained for existing callers.
    bool capture_workspace(Render::IHyprRenderer &renderer,
        BeginRender begin,
        const PHLMONITOR &monitor,
        SP<Render::IFramebuffer> target,
        const SP<Render::CSceneResources> &resources,
        CaptureKind kind,
        CaptureDraw draw,
        void *userdata,
        CaptureAuthorize authorize = nullptr);

}  // namespace hyprimate::workspace
