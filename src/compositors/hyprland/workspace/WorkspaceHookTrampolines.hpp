#pragma once

#include <optional>
#include <string>

#include "compositors/hyprland/CaptureScope.hpp"
#include "compositors/hyprland/workspace/WorkspaceAnimationImpl.hpp"

namespace workspace_animation_detail {

    inline constexpr const char *WORKSPACE_WALLPAPER_PASS_NAME = "hyprimate-workspace-wallpaper";

    using ChangeFn = void (*)(Monitor::CMonitor *, const PHLWORKSPACE &, bool, bool, bool);
    using SpecialFn = void (*)(Monitor::CMonitor *, const PHLWORKSPACE &, bool);
    using MoveFn = void (*)(
        const State::Workspace::CPlacementController *, PHLWORKSPACE, PHLMONITOR, bool, bool, bool);
    using SwapFn = void (*)(const State::Workspace::CPlacementController *, PHLMONITOR, PHLMONITOR);
    using AnimateFn = void (*)(
        PHLWORKSPACE, Animation::Workspace::eAnimationType, bool, bool, std::optional<std::string>);
    using BlurFn = SP<Render::IFramebuffer> (*)(Render::IHyprRenderer *,
        Render::CRenderContext &,
        SP<Render::IFramebuffer>,
        float,
        const CRegion &,
        const Render::SBlurContext &);
    using GestureBeginFn = bool (*)(CUnifiedWorkspaceSwipeGesture *, PHLMONITOR);
    using GestureEndFn = bool (*)(CUnifiedWorkspaceSwipeGesture *);
    using GestureVoidFn = void (*)(CUnifiedWorkspaceSwipeGesture *);
    using WindowFn = void (*)(Render::IHyprRenderer *,
        Render::CRenderContext &,
        PHLWINDOW,
        PHLMONITOR,
        const Render::SWindowRenderPresentation &,
        const Time::steady_tp &,
        bool,
        Render::eRenderPassMode,
        bool,
        bool);
    using LayerFn = void (*)(Render::IHyprRenderer *,
        Render::CRenderContext &,
        PHLLS,
        PHLMONITOR,
        const Time::steady_tp &,
        bool,
        bool,
        bool);

    // The one active workspace animation owner consulted by every hook
    // trampoline; mirrors WorkspaceHookBridge::active_owner().
    CWorkspaceAnimation::Impl *active();

    // The boundary-copy pass queued by hook_window and by
    // Impl::on_render_stage. Defined beside the trampolines because its
    // draw() revalidates the active owner and capture session before copying.
    UP<IPassElement> make_workspace_wallpaper_pass(SP<Render::IFramebuffer> target,
        bool &captured,
        bool *failed = nullptr,
        bool reset = true,
        std::optional<CBox> crop = std::nullopt,
        const WorkspaceCaptureScope *capture = nullptr,
        hyprimate::workspace::CaptureSession *policy = nullptr,
        std::optional<hyprimate::workspace::CaptureBoundary> boundary = std::nullopt,
        bool *wallpaper_comparable = nullptr);

    // Hook trampolines. Each signature must match Hyprland's original exactly
    // (ABI), so smart-pointer and optional parameters stay by value. The
    // suppression and queued-draw decisions inside hook_animate and
    // hook_render are unchanged from their WorkspaceAnimation.cpp forms.
    SP<Render::IFramebuffer> hook_blur(Render::IHyprRenderer *renderer,
        Render::CRenderContext &ctx,
        SP<Render::IFramebuffer> source,
        float strength,
        const CRegion &damage,
        const Render::SBlurContext &context);
    void hook_layer(Render::IHyprRenderer *renderer,
        Render::CRenderContext &ctx,
        PHLLS layer,
        PHLMONITOR monitor,
        const Time::steady_tp &now,
        bool popups,
        bool lockscreen,
        bool workspace_scene);
    void hook_change(Monitor::CMonitor *self,
        const PHLWORKSPACE &workspace,
        bool internal,
        bool no_mouse_move,
        bool no_focus);
    void hook_special(Monitor::CMonitor *self, const PHLWORKSPACE &workspace, bool no_focus);
    void hook_move(const State::Workspace::CPlacementController *self,
        PHLWORKSPACE workspace,
        PHLMONITOR monitor,
        bool no_warp,
        bool carry_focus,
        bool replace);
    void hook_swap(
        const State::Workspace::CPlacementController *self, PHLMONITOR first, PHLMONITOR second);
    void hook_animate(PHLWORKSPACE workspace,
        Animation::Workspace::eAnimationType type,
        bool left,
        bool instant,
        std::optional<std::string> style);
    void hook_render(Render::IHyprRenderer *renderer,
        Render::CRenderContext &ctx,
        PHLMONITOR monitor,
        PHLWORKSPACE workspace,
        const Time::steady_tp &now,
        Render::eSceneMode mode,
        const Vector2D &translate,
        const float &scale);
    void hook_render_output(Render::IHyprRenderer *renderer, PHLMONITOR monitor, bool commit);
    void hook_drag(Render::IHyprRenderer *renderer,
        Render::CRenderContext &ctx,
        PHLMONITOR monitor,
        const Time::steady_tp &now);
    bool hook_gesture_begin(CUnifiedWorkspaceSwipeGesture *gesture, PHLMONITOR monitor);
    bool hook_gesture_end(CUnifiedWorkspaceSwipeGesture *gesture);
    void hook_gesture_cancel(CUnifiedWorkspaceSwipeGesture *gesture);
    void hook_window(Render::IHyprRenderer *renderer,
        Render::CRenderContext &ctx,
        PHLWINDOW window,
        PHLMONITOR monitor,
        const Render::SWindowRenderPresentation &presentation,
        const Time::steady_tp &now,
        bool decorate,
        Render::eRenderPassMode pass,
        bool ignore_position,
        bool standalone);

}  // namespace workspace_animation_detail
