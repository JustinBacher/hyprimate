#include <exception>
#include <utility>

#include <hyprland/src/managers/SessionLockManager.hpp>
#include <hyprland/src/output/MonitorResources.hpp>
#include <hyprland/src/render/OpenGL.hpp>

#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/workspace/WorkspaceCapture.hpp"
#include "gl/FramebufferAllocationState.hpp"
#include "gl/Storage.hpp"
#include "workspace/WorkspaceCapturePlan.hpp"
#include "workspace/WorkspaceProfiling.hpp"

namespace hyprimate::workspace {

    // The capturer borrows target and resources for this pass only. It
    // allocates no storage and extends no borrow beyond the call; the
    // caller keeps both alive (bank-charged slot / monitor resources).
    bool WorkspaceSceneCapturer::capture(Render::IHyprRenderer &renderer,
        const PHLMONITOR &monitor,
        SP<Render::IFramebuffer> target,
        const SP<Render::CSceneResources> &resources,
        CaptureKind kind,
        CaptureDraw draw,
        void *userdata,
        CaptureAuthorize authorize) const try {
        if (!g_pSessionLockManager || g_pSessionLockManager->isSessionLocked() ||
            m_begin == nullptr || draw == nullptr || !monitor || !target ||
            !target->isAllocated() || !resources || !monitor->m_enabled || !monitor->m_output ||
            monitor->m_drmFormat == DRM_FORMAT_INVALID || monitor->m_transformedSize.x <= 0 ||
            monitor->m_transformedSize.y <= 0 ||
            (uses_isolated_scene(kind) && !resources->isolated()) ||
            (kind == CaptureKind::DestinationLive &&
                (!monitor->resources() || resources != monitor->resources()->sceneResources())) ||
            renderer.context().active()) {
            return false;
        }
        const auto backend = renderer.glBackend();
        if (renderer.type() != Render::IHyprRenderer::RT_GL || !backend) {
            return false;
        }
        // Mutation hooks can run outside a rendering session. Restore the caller's
        // exact EGL display, context and read/draw surfaces after the native pass.
        const gl::ScopedCompositorContext contextValue{};
        if (!contextValue) {
            return false;
        }
        if (!gl::native_current(target) ||
            (resources->isolated() && !gl::native_current(resources->blurFramebuffer()))) {
            return false;
        }
        // The compositor shares this context with other plugins. Start clean
        // before begin, not at each plane copy: errors from this capture must
        // still fail the verified copies.
        if (!gl::clear_preexisting_gl_errors()) return false;
        // begin/end execute native GL work; draw() itself may only enqueue it.
        // Keep the query inside the compositor context and across pass execution.
        const ProfileGpuScope gpu;

        CRegion damage{0, 0, monitor->m_transformedSize.x, monitor->m_transformedSize.y};
        Render::SRenderOptions options;
        options.sceneResources = resources;
        // Hyprland rolls back a partial begin itself. On refusal there is no
        // session to abort: a reentrant caller may already own the context.
        {
            const gl::FramebufferAllocationState allocation;
            if (!m_begin(&renderer,
                    monitor,
                    damage,
                    Render::RENDER_MODE_FULL_FAKE,
                    {},
                    target,
                    true,
                    options,
                    nullptr)) {
                return false;
            }
        }

        auto &context = renderer.context();
        const WorkspaceCaptureScope capture{context, kind, *target, *options.sceneResources};
        const auto ownsValue = [&] { return capture.owns(context); };
        return run_capture_pass(
            ownsValue,
            [&] {
                // DestinationLive delivers surface feedback once for this output;
                // FULL_FAKE transfers sampled buffers to the next normal submission.
                context.m_blockSurfaceFeedback = blocks_surface_feedback(kind);
                renderer.draw(context, CClearPassElement::SClearData{CHyprColor(0, 0, 0, 0)});
                renderer.startRenderPass(context);
                draw(userdata, context);
                return authorize == nullptr || authorize(userdata);
            },
            [&] {
                renderer.endRender();
                return !context.active();
            },
            [&] { renderer.abortRender(); });
    } catch (const std::exception &error) {
        LOG(Log::WARN,
            "[hyprimate] workspace capture failed kind={} monitor={}: {}",
            static_cast<int>(kind),
            monitor ? monitor->m_id : -1,
            error.what());
        return false;
    } catch (...) {
        LOG(Log::WARN,
            "[hyprimate] workspace capture failed kind={} monitor={}: unknown exception",
            static_cast<int>(kind),
            monitor ? monitor->m_id : -1);
        return false;
    }

}  // namespace hyprimate::workspace
