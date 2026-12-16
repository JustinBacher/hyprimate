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
// scene-capture entry point, the profile key, and the entry-owned scratch
// presentation target, scene resources, capture depth and profile-preview
// list). Callers keep those borrows alive for the duration of a call, as the
// InventoryPort helpers did before this extraction. The nested scene
// capture provenance is preserved in capture_preview: a local capture reuses
// the entry presentation scratch and source resources, while a remote capture
// allocates a fresh full-size scratch target with its own blur resources.

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/helpers/time/Time.hpp>
#include <hyprland/src/render/scene/SceneSelection.hpp>
#include <hyprutils/math/Vector2D.hpp>
#include <hyprutils/memory/SharedPtr.hpp>

#include "compositors/hyprland/workspace/WorkspaceFrame.hpp"
#include "perf/LiveProfiler.hpp"
#include "workspace/WorkspaceCaptureActivity.hpp"
#include "workspace/WorkspaceInventory.hpp"

namespace Render {
    class CRenderContext;
    class CSceneResources;
    class IHyprRenderer;
}  // namespace Render

namespace hyprimate::workspace {
    class WorkspaceSceneCapturer;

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
        // capture_scope supplies the typed depth guard; profile_previews may be
        // null when no entry list is to be tracked.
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
            WorkspaceSceneCapturer *scene_capturer = nullptr;
            WorkspacePreviewRenderFn original = nullptr;
            perf::Key profile_key{
                .domain = perf::Domain::Workspace, .style = {}, .operation = "transition"};
            std::function_ref<CaptureDepthTracker::Scope()> capture_scope;
            std::vector<WP<Render::IFramebuffer>> *profile_previews = nullptr;
        };

        explicit WorkspacePreviewService(WorkspacePreviewBorrows borrows);

        [[nodiscard]] SP<Render::IFramebuffer> preview_target(
            const PHLMONITOR &monitor, int longest_side) const;

        template <class Allowed>
        bool write_thumbnail(const SP<Render::IFramebuffer> &source,
            const SP<Render::IFramebuffer> &thumbnail,
            const Allowed &allowed) const {
            return write_thumbnail_allowed(source, thumbnail, allowed);
        }

        bool write_thumbnail(const SP<Render::IFramebuffer> &source,
            const SP<Render::IFramebuffer> &thumbnail) const;

        static void track_preview(std::vector<WP<Render::IFramebuffer>> &previews,
            const SP<Render::IFramebuffer> &image) noexcept;

        [[nodiscard]] static PreviewCaptureFacts capture_facts(
            bool ready, bool local, const PHLMONITOR &monitor);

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

        [[nodiscard]] SP<Render::IFramebuffer> capture_preview(const CaptureRequest &request) const;

      private:
        bool write_thumbnail_allowed(const SP<Render::IFramebuffer> &source,
            const SP<Render::IFramebuffer> &thumbnail,
            std::function_ref<bool()> allowed) const;

        WorkspacePreviewBorrows m_borrows;
    };

}  // namespace hyprimate::workspace
