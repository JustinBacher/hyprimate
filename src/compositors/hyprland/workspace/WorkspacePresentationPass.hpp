#pragma once

#include <cstdint>
#include <memory>

#include "compositors/hyprland/workspace/WorkspaceAnimationImpl.hpp"

namespace hyprimate::workspace {

    inline constexpr const char *WORKSPACE_PRESENTATION_PASS_NAME =
        "hyprimate-workspace-presentation";
    inline constexpr const char *WORKSPACE_NATIVE_HUD_BLUR_PASS_NAME =
        "hyprimate-workspace-native-hud-blur";

    // Everything the queued presentation pass needs, captured at queue time.
    // The pass pins the owner, turn, and monitor state weakly and revalidates
    // the output submission before drawing, so a stale pass can never present.
    struct WorkspacePresentationPassParams {
        TurnTicket ticket;
        std::uint64_t output_serial;
        Render::CRenderContext *context;
        PHLMONITOR monitor;
        std::shared_ptr<WorkspaceTurn> turn;
        std::shared_ptr<CWorkspaceAnimation::Impl::MonitorState> entry;
        Time::steady_tp now;
        bool live_layers;
        WorkspaceFrame frame;
        bool matching_wallpaper;
        CWorkspaceAnimation::Impl::FrameFeedback feedback;
        hyprimate::perf::Key key;
    };

    UP<IPassElement> make_workspace_presentation_pass(WorkspacePresentationPassParams params);

    // Queued HUD blur refresh for the native-HUD replay steps: with
    // invalidate=false it re-blurs for the current turn, with true it only
    // dirties the shared cache after the last HUD reader.
    UP<IPassElement> make_workspace_hud_blur_pass(const std::shared_ptr<WorkspaceTurn> &turn,
        const PHLMONITOR &monitor,
        bool invalidate,
        bool *local_preblur = nullptr);

}  // namespace hyprimate::workspace

namespace workspace_animation_detail {

    bool workspace_on_output(const PHLWORKSPACE &workspace, const PHLMONITOR &monitor);
    bool workspace_output_context(const Render::CRenderContext &ctx, const PHLMONITOR &monitor);
    bool debug_pass_enabled();
    bool same_ticket(const hyprimate::workspace::TurnTicket &left,
        const hyprimate::workspace::TurnTicket &right);
    bool same_output_submission(const CWorkspaceAnimation::Impl *owner,
        Render::CRenderContext &ctx,
        const PHLMONITOR &monitor,
        std::uint64_t serial,
        const Render::CRenderPass *expected_pass = nullptr);
    hyprimate::workspace::WorkspaceViewGeneration view_generation(
        const hyprimate::workspace::WorkspaceCapture &capture);
    hyprimate::workspace::WorkspaceCapture stack_view_capture(
        const hyprimate::workspace::WorkspaceCapture &current,
        const CWorkspaceAnimation::Impl::MonitorState::CaptureBlend &blend,
        float mix);

}  // namespace workspace_animation_detail
