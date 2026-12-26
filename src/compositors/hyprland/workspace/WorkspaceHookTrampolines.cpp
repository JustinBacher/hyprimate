#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <drm_fourcc.h>
#include <hyprland/protocols/wlr-layer-shell-unstable-v1.hpp>
#include <hyprland/src/animation/AnimationManager.hpp>
#include <hyprland/src/animation/WorkspaceAnimationController.hpp>
#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprland/src/config/shared/animation/AnimationTree.hpp>
#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/desktop/rule/layerRule/LayerRuleApplicator.hpp>
#include <hyprland/src/desktop/rule/windowRule/WindowRuleApplicator.hpp>
#include <hyprland/src/desktop/state/Fadeout.hpp>
#include <hyprland/src/desktop/state/FadingOutState.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/LayerState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/LayerSurface.hpp>
#include <hyprland/src/desktop/view/Popup.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowEffectsController.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/managers/SessionLockManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/managers/input/InputMethodRelay.hpp>
#include <hyprland/src/managers/input/UnifiedWorkspaceSwipeGesture.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/output/MonitorResources.hpp>
#include <hyprland/src/protocols/InputMethodV2.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/SceneResources.hpp>
#include <hyprland/src/render/decorations/IHyprWindowDecoration.hpp>
#include <hyprland/src/render/gl/GLFramebuffer.hpp>
#include <hyprland/src/render/pass/ClearPassElement.hpp>
#include <hyprland/src/render/pass/PassElement.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>
#include <hyprland/src/render/scene/SceneSelection.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <hyprland/src/state/WorkspaceState.hpp>
#include <hyprland/src/state/workspace/PlacementController.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>
#include <hyprutils/math/Box.hpp>
#include <hyprutils/math/Vector2D.hpp>
#include <hyprutils/memory/UniquePtr.hpp>

#include "compositors/hyprland/RenderPassCleanup.hpp"
#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/gl/RawGlBracket.hpp"
#include "compositors/hyprland/perf/MonitorIdentity.hpp"
#include "compositors/hyprland/shader/SceneShader.hpp"
#include "compositors/hyprland/workspace/WorkspaceAnimation.hpp"
#include "compositors/hyprland/workspace/WorkspaceAnimationImpl.hpp"
#include "compositors/hyprland/workspace/WorkspaceCapture.hpp"
#include "compositors/hyprland/workspace/WorkspaceCaptureViews.hpp"
#include "compositors/hyprland/workspace/WorkspaceFrame.hpp"
#include "compositors/hyprland/workspace/WorkspaceHookTrampolines.hpp"
#include "compositors/hyprland/workspace/WorkspacePresentationPass.hpp"
#include "compositors/hyprland/workspace/WorkspaceSafetyOracle.hpp"
#include "gl/FramebufferAllocationState.hpp"
#include "perf/LiveProfiler.hpp"
#include "workspace/WorkspaceCallbackScope.hpp"
#include "workspace/WorkspaceCapturePlan.hpp"
#include "workspace/WorkspaceIdentity.hpp"
#include "workspace/WorkspaceProfiling.hpp"
#include "workspace/WorkspaceTurn.hpp"

using WorkspaceHookBridge = hyprimate::workspace::WorkspaceHookBridge;

namespace workspace_animation_detail {

    CWorkspaceAnimation::Impl *active() {
        return WorkspaceHookBridge::active<CWorkspaceAnimation::Impl>();
    }

    // Hook trampolines below must match Hyprland's original signatures exactly (ABI), so their
    // smart-pointer and optional parameters stay by value.
    // NOLINTBEGIN(performance-unnecessary-value-param)
    SP<Render::IFramebuffer> hook_blur(Render::IHyprRenderer *renderer,
        Render::CRenderContext &ctx,
        SP<Render::IFramebuffer> source,
        float strength,
        const CRegion &damage,
        const Render::SBlurContext &context) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        auto function = manager != nullptr ? manager->m_hook_bridge.original<BlurFn>(
                                                 WorkspaceHookBridge::Hook::Blur)
                                           : nullptr;
        if (function == nullptr) {
            return nullptr;
        }
        if (manager != nullptr && manager->m_capture_activity.active_entry() &&
            manager->m_capture_activity.entry()->wallpaper_captured && source &&
            source->m_size == manager->m_capture_activity.entry()->source->m_size) {
            const auto backdrop = manager->m_capture_activity.entry()->opaque_backdrop;
            if (!copy_capture(source,
                    backdrop,
                    Coverage::OpaqueTarget,
                    false,
                    std::nullopt,
                    CopySource::BorrowedNative)) {
                manager->m_capture_activity.fail_active(true);
                return nullptr;
            }
            const auto result = function(renderer, ctx, backdrop, strength, damage, context);
            if (!result) {
                manager->m_capture_activity.fail_active();
            }
            return result;
        }
        return function(renderer, ctx, source, strength, damage, context);
    }

    void hook_layer(Render::IHyprRenderer *renderer,
        Render::CRenderContext &ctx,
        PHLLS layer,
        PHLMONITOR monitor,
        const Time::steady_tp &now,
        bool popups,
        bool lockscreen,
        bool workspace_scene) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        const auto originalValue = manager != nullptr ? manager->m_hook_bridge.original<LayerFn>(
                                                            WorkspaceHookBridge::Hook::Layer)
                                                      : nullptr;
        if (originalValue == nullptr) {
            return;
        }
        // Capture only the world. Native layer drawing bakes blur RGB into the
        // target before coverage alpha is recorded; subtracting wallpaper later
        // cannot make that old blur sample the animated planetary scene.
        if (manager != nullptr && manager->m_capture_activity.busy() && layer != nullptr &&
            !hyprimate::workspace::CaptureSession{manager->capture_features()}.include_layer(
                {.background = layer->m_layer == ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,
                    .popup = popups})) {
            return;
        }
        // Copy ABI owners: optimized native callers may lend their argument slots.
        originalValue(renderer, ctx, layer, monitor, now, popups, lockscreen, workspace_scene);
    }

    void hook_change(Monitor::CMonitor *self,
        const PHLWORKSPACE &workspace,
        bool internal,
        bool no_mouse_move,
        bool no_focus) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        auto function = manager != nullptr ? manager->m_hook_bridge.original<ChangeFn>(
                                                 WorkspaceHookBridge::Hook::Change)
                                           : nullptr;
        if (function == nullptr) {
            return;
        }
        const auto monitor = self->m_self.lock();
        const auto previous = workspace && workspace->type() == Workspace::eWorkspaceType::SPECIAL
                                  ? workspace->m_monitor.lock()
                                  : PHLMONITOR{};
        const bool specialTarget =
            workspace && workspace->type() == Workspace::eWorkspaceType::SPECIAL;
        if (manager != nullptr && manager->m_style_capabilities.planes.window_planes &&
            (!manager->window_plane_capture_safe(monitor, specialTarget) ||
                (previous && !manager->window_plane_capture_safe(previous, specialTarget)))) {
            if (specialTarget || manager->special_workspace_in_native_scene()) {
                manager->cancel_all_window_plane_transitions();
            } else {
                manager->cancel_window_plane_transitions({monitor, previous});
            }
            function(self, workspace, internal, no_mouse_move, no_focus);
            return;
        }
        if (manager != nullptr && workspace) {
            const auto &normal = specialTarget ? self->m_activeWorkspace : workspace;
            const auto &special = specialTarget ? workspace : self->m_activeSpecialWorkspace;
            if (!manager->transition_destination_allowed(monitor, normal, special)) {
                manager->cancel_transition(monitor);
                function(self, workspace, internal, no_mouse_move, no_focus);
                return;
            }
        }
        if (manager == nullptr || !manager->request_enabled() || !workspace ||
            workspace == self->m_activeWorkspace || workspace == self->m_activeSpecialWorkspace) {
            function(self, workspace, internal, no_mouse_move, no_focus);
            return;
        }
        manager->mutate({monitor, previous},
            [&] { function(self, workspace, internal, no_mouse_move, no_focus); });
    }

    void hook_special(Monitor::CMonitor *self, const PHLWORKSPACE &workspace, bool no_focus) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        auto function = manager != nullptr ? manager->m_hook_bridge.original<SpecialFn>(
                                                 WorkspaceHookBridge::Hook::Special)
                                           : nullptr;
        if (function == nullptr) {
            return;
        }
        const auto monitor = self->m_self.lock();
        const auto previous = workspace ? workspace->m_monitor.lock() : PHLMONITOR{};
        if (manager != nullptr && manager->m_style_capabilities.planes.window_planes &&
            (!manager->window_plane_capture_safe(monitor, workspace != nullptr) ||
                (previous &&
                    !manager->window_plane_capture_safe(previous, workspace != nullptr)))) {
            if (workspace || manager->special_workspace_in_native_scene()) {
                manager->cancel_all_window_plane_transitions();
            } else {
                manager->cancel_window_plane_transitions({monitor, previous});
            }
            function(self, workspace, no_focus);
            return;
        }
        if (manager != nullptr &&
            !manager->transition_destination_allowed(monitor, self->m_activeWorkspace, workspace)) {
            manager->cancel_transition(monitor);
            function(self, workspace, no_focus);
            return;
        }
        if (manager == nullptr || !manager->request_enabled() ||
            workspace == self->m_activeSpecialWorkspace) {
            function(self, workspace, no_focus);
            return;
        }
        manager->mutate({monitor, previous}, [&] { function(self, workspace, no_focus); });
    }

    void hook_move(const State::Workspace::CPlacementController *self,
        PHLWORKSPACE workspace,
        PHLMONITOR monitor,
        bool no_warp,
        bool carry_focus,
        bool replace) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        auto function = manager != nullptr ? manager->m_hook_bridge.original<MoveFn>(
                                                 WorkspaceHookBridge::Hook::Move)
                                           : nullptr;
        if (function == nullptr) {
            return;
        }
        const auto oldMonitor = workspace ? workspace->m_monitor.lock() : PHLMONITOR{};
        const bool specialTarget =
            workspace && workspace->type() == Workspace::eWorkspaceType::SPECIAL;
        if (manager != nullptr && manager->m_style_capabilities.planes.window_planes &&
            (!manager->window_plane_capture_safe(oldMonitor, specialTarget) ||
                !manager->window_plane_capture_safe(monitor, specialTarget))) {
            if (specialTarget || manager->special_workspace_in_native_scene()) {
                manager->cancel_all_window_plane_transitions();
            } else {
                manager->cancel_window_plane_transitions({oldMonitor, monitor});
            }
            function(self, workspace, monitor, no_warp, carry_focus, replace);
            return;
        }
        if (manager != nullptr && !manager->m_effect_config.admit_turns) {
            const auto *old_turn = manager->turn(oldMonitor);
            const auto *new_turn = manager->turn(monitor);
            if ((old_turn && old_turn->active()) || (new_turn && new_turn->active())) {
                manager->cancel_window_plane_transitions({oldMonitor, monitor});
                function(self, workspace, monitor, no_warp, carry_focus, replace);
                return;
            }
        }
        if (manager == nullptr || !manager->request_enabled()) {
            function(self, workspace, monitor, no_warp, carry_focus, replace);
            return;
        }
        manager->mutate({oldMonitor, monitor},
            [&] { function(self, workspace, monitor, no_warp, carry_focus, replace); });
    }

    void hook_swap(
        const State::Workspace::CPlacementController *self, PHLMONITOR first, PHLMONITOR second) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        auto function = manager != nullptr ? manager->m_hook_bridge.original<SwapFn>(
                                                 WorkspaceHookBridge::Hook::Swap)
                                           : nullptr;
        if (function == nullptr) {
            return;
        }
        if (manager != nullptr && manager->m_style_capabilities.planes.window_planes &&
            (!manager->window_plane_capture_safe(first) ||
                !manager->window_plane_capture_safe(second))) {
            if (manager->special_workspace_in_native_scene()) {
                manager->cancel_all_window_plane_transitions();
            } else {
                manager->cancel_window_plane_transitions({first, second});
            }
            function(self, first, second);
            return;
        }
        if (manager != nullptr && !manager->m_effect_config.admit_turns) {
            const auto *first_turn = manager->turn(first);
            const auto *second_turn = manager->turn(second);
            if ((first_turn && first_turn->active()) || (second_turn && second_turn->active())) {
                manager->cancel_window_plane_transitions({first, second});
                function(self, first, second);
                return;
            }
        }
        if (manager == nullptr || !manager->request_enabled()) {
            function(self, first, second);
            return;
        }
        manager->mutate({first, second}, [&] { function(self, first, second); });
    }

    void hook_animate(PHLWORKSPACE workspace,
        Animation::Workspace::eAnimationType type,
        bool left,
        bool instant,
        std::optional<std::string> style) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        auto function = manager != nullptr ? manager->m_hook_bridge.original<AnimateFn>(
                                                 WorkspaceHookBridge::Hook::Animate)
                                           : nullptr;
        if (function == nullptr) {
            return;
        }
        // Still let Hyprland establish its incoming/outgoing workspace state and callbacks.
        // Suppressing the call entirely leaves previously hidden workspaces transparent or
        // offset; instant completion avoids a competing native animation.
        const auto monitor = workspace ? workspace->m_monitor.lock() : PHLMONITOR{};
        auto *staged =
            manager != nullptr && workspace ? manager->staged_mutation(monitor) : nullptr;
        if (manager != nullptr && manager->m_style_capabilities.planes.window_planes &&
            !manager->window_plane_capture_safe(
                monitor, workspace && workspace->type() == Workspace::eWorkspaceType::SPECIAL)) {
            if ((workspace && workspace->type() == Workspace::eWorkspaceType::SPECIAL) ||
                manager->special_workspace_in_native_scene()) {
                manager->cancel_all_window_plane_transitions();
            } else {
                manager->cancel_window_plane_transitions({monitor});
            }
            staged = nullptr;
        }
        const bool incoming = type == Animation::Workspace::ANIMATION_TYPE_IN;
        if (staged != nullptr && !instant &&
            manager->m_style_capabilities.planes.native_direction &&
            (incoming || !staged->native_direction)) {
            std::string_view effective_style;
            if (style) {
                effective_style = *style;
            } else if (const auto &tree = Config::animationTree()) {
                const bool special = workspace->type() == Workspace::eWorkspaceType::SPECIAL;
                const char *leaf = incoming ? "workspacesIn" : "workspacesOut";
                if (special) {
                    leaf = incoming ? "specialWorkspaceIn" : "specialWorkspaceOut";
                }
                const auto node = tree->getAnimationPropertyConfig(leaf);
                const auto values = node ? node->pValues.lock() : nullptr;
                if (values) {
                    effective_style = values->internalStyle;
                }
            }
            staged->native_direction =
                hyprimate::workspace::animation_direction(left, effective_style);
        }
        if (staged != nullptr) {
            staged = manager->staged_mutation(monitor);
        }
        if (manager != nullptr && monitor &&
            !manager->transition_destination_allowed(monitor, manager->composition_id(monitor))) {
            manager->cancel_transition(monitor);
            staged = nullptr;
        }
        const bool suppressed = staged != nullptr;
        if (manager != nullptr && manager->m_turns.enabled() && !suppressed && !instant &&
            manager->mutation_depth() == 0 && !manager->m_capture_activity.busy() && workspace) {
            LOG(Log::DEBUG,
                "[hyprimate] workspace native-animation-unintercepted workspace={} type={}",
                workspace->addressableName(),
                static_cast<int>(type));
        }
        function(workspace, type, left, instant || suppressed, std::move(style));
    }

    void hook_render(Render::IHyprRenderer *renderer,
        Render::CRenderContext &ctx,
        PHLMONITOR monitor,
        PHLWORKSPACE workspace,
        const Time::steady_tp &now,
        Render::eSceneMode mode,
        const Vector2D &translate,
        const float &scale) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        auto function = manager != nullptr ? manager->render_original() : nullptr;
        if (function == nullptr) {
            return;
        }
        if (manager != nullptr && mode == Render::eSceneMode::MONITOR &&
            !manager->m_capture_activity.busy() && !ctx.m_renderingCapture &&
            !ctx.m_renderingSnapshot && !ctx.readOnlyEffects() &&
            same_output_submission(manager, ctx, monitor, manager->m_output_submission.serial)) {
            const auto serial = manager->m_output_submission.serial;
            // Authored packages replace only the ordinary, full-monitor workspace draw.
            const bool replaceable = manager->m_effect_config.policy.capture_profile ==
                                         hyprimate::shader::WorkspaceCaptureProfile::Legacy ||
                                     (workspace && workspace == monitor->m_activeWorkspace &&
                                         translate == Vector2D{} && scale == 1.F);
            const auto ticket =
                replaceable ? manager->queue(ctx, monitor, now, serial) : std::nullopt;
            if (ticket && same_output_submission(manager, ctx, monitor, serial) &&
                manager->m_output_submission.authority.unclaimed()) {
                if (manager->m_output_submission.authority.claim_replacement(*ticket)) {
                    if (auto drag = manager->drag_original(); drag != nullptr) {
                        drag(renderer, ctx, monitor, now);
                    }
                    return;
                }
            }
            if (same_output_submission(manager, ctx, monitor, serial)) {
                manager->m_output_submission.authority.claim_native();
            }
        }
        function(renderer, ctx, monitor, workspace, now, mode, translate, scale);
    }

    void hook_render_output(Render::IHyprRenderer *renderer, PHLMONITOR monitor, bool commit) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        using Fn = void (*)(Render::IHyprRenderer *, PHLMONITOR, bool);
        const auto originalRender =
            manager ? manager->m_hook_bridge.original<Fn>(WorkspaceHookBridge::Hook::RenderOutput)
                    : nullptr;
        if (!originalRender) return;
        const auto *slot = manager->m_effect_config.policy.capture_profile ==
                                   hyprimate::shader::WorkspaceCaptureProfile::SceneStack
                               ? manager->state_slot(monitor)
                               : nullptr;
        const auto entry = slot ? *slot : nullptr;
        if (!entry) return originalRender(renderer, monitor, commit);
        const hyprimate::workspace::ScopedRestore renderStart{entry->render_start};
        entry->render_start = Clock::now();
        originalRender(renderer, monitor, commit);
        if (active() == manager && manager->state(monitor) == entry.get() &&
            entry->last >= *entry->render_start && entry->completed_render_time > 0.0) {
            // RENDER_POST is before output submission, which can synchronously copy
            // the rendered output for screencast clients. That work is not idle time.
            entry->completed_render_time =
                std::chrono::duration<double>(Clock::now() - entry->last).count();
        }
    }

    void hook_drag(Render::IHyprRenderer *renderer,
        Render::CRenderContext &ctx,
        PHLMONITOR monitor,
        const Time::steady_tp &now) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        auto function = manager != nullptr ? manager->drag_original() : nullptr;
        if (function == nullptr || (manager != nullptr && manager->m_capture_activity.busy())) {
            return;
        }
        function(renderer, ctx, monitor, now);
    }

    bool hook_gesture_begin(CUnifiedWorkspaceSwipeGesture *gesture, PHLMONITOR monitor) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        auto function = manager != nullptr ? manager->m_hook_bridge.original<GestureBeginFn>(
                                                 WorkspaceHookBridge::Hook::GestureBegin)
                                           : nullptr;
        if (function == nullptr) {
            return false;
        }
        if (manager != nullptr && manager->request_enabled()) {
            manager->capture_gesture(monitor);
        }
        const auto gestureRevision = manager ? manager->m_gesture_revision : 0;
        const bool begun = function(gesture, monitor);
        if (!begun && manager != nullptr && manager->m_gesture_revision == gestureRevision) {
            manager->clear_gesture();
        }
        return begun;
    }
    // NOLINTEND(performance-unnecessary-value-param)

    bool hook_gesture_end(CUnifiedWorkspaceSwipeGesture *gesture) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        auto function = manager != nullptr ? manager->m_hook_bridge.original<GestureEndFn>(
                                                 WorkspaceHookBridge::Hook::GestureEnd)
                                           : nullptr;
        // Detach the outgoing gesture before native code can begin another one.
        if (manager != nullptr) {
            manager->clear_gesture();
        }
        return function != nullptr ? function(gesture) : false;
    }

    void hook_gesture_cancel(CUnifiedWorkspaceSwipeGesture *gesture) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        auto function = manager != nullptr ? manager->m_hook_bridge.original<GestureVoidFn>(
                                                 WorkspaceHookBridge::Hook::GestureCancel)
                                           : nullptr;
        if (manager != nullptr) {
            manager->clear_gesture();
        }
        if (function != nullptr) {
            function(gesture);
        }
    }

    namespace {
        // Preserve native backdrop RGB for blur and glass effects, while recording foreground
        // coverage in alpha. The final shader can remove the wallpaper contribution exactly.
        class CWorkspaceWallpaperPass final : public IPassElement {
          public:
            CWorkspaceWallpaperPass(SP<Render::IFramebuffer> target,
                bool &captured,
                bool *failed = nullptr,
                bool reset = true,
                std::optional<CBox> crop = std::nullopt,
                const WorkspaceCaptureScope *capture = nullptr,
                hyprimate::workspace::CaptureSession *policy = nullptr,
                std::optional<hyprimate::workspace::CaptureBoundary> boundary = std::nullopt,
                bool *wallpaper_comparable = nullptr)
                : m_target(std::move(target)),
                  m_captured(&captured),
                  m_failed(failed),
                  m_reset(reset),
                  m_crop(crop),
                  m_capture(capture),
                  m_policy(policy),
                  m_boundary(boundary),
                  m_wallpaper_comparable(wallpaper_comparable) {
            }

            std::vector<UP<IPassElement>> draw(Render::CRenderContext &ctx) override {
                if (m_capture && m_capture != WorkspaceCaptureScope::current_session(ctx)) {
                    if (m_policy && m_boundary) m_policy->copied(*m_boundary, false);
                    if (m_failed) *m_failed = true;
                    return {};
                }
                *m_captured = copy_capture(ctx.m_data.currentFB,
                    m_target,
                    m_reset ? Coverage::ResetSource : Coverage::Preserve,
                    false,
                    m_crop,
                    m_capture ? CopySource::VerifiedBorrowedNative : CopySource::BorrowedNative);
                if (m_policy && m_boundary) m_policy->copied(*m_boundary, *m_captured);
                if (m_wallpaper_comparable) {
                    auto *owner = active();
                    const auto ownerPin = owner ? owner->weak_from_this().lock() : nullptr;
                    const auto monitor = ctx.m_data.pMonitor.lock();
                    *m_wallpaper_comparable =
                        *m_captured && m_capture && !m_capture->wallpaper_replayed() && ownerPin &&
                        monitor && !ownerPin->m_safety.background_fadeout(monitor);
                }
                if (!*m_captured && m_failed != nullptr) {
                    *m_failed = true;
                }
                return {};
            }
            bool needsLiveBlur(Render::CRenderContext & /*ctx*/) override {
                return false;
            }
            bool needsPrecomputeBlur(Render::CRenderContext & /*ctx*/) override {
                return false;
            }
            bool undiscardable(Render::CRenderContext & /*ctx*/) override {
                return true;
            }
            bool disableSimplification(Render::CRenderContext & /*ctx*/) override {
                return true;
            }
            bool requiresFullDamage(Render::CRenderContext & /*ctx*/) override {
                return true;
            }
            const char *passName() override {
                return WORKSPACE_WALLPAPER_PASS_NAME;
            }
            ePassElementType type() override {
                return EK_CUSTOM;
            }

          private:
            SP<Render::IFramebuffer> m_target;
            bool *m_captured;
            bool *m_failed;
            bool m_reset;
            std::optional<CBox> m_crop;
            const WorkspaceCaptureScope *m_capture;
            hyprimate::workspace::CaptureSession *m_policy;
            std::optional<hyprimate::workspace::CaptureBoundary> m_boundary;
            bool *m_wallpaper_comparable;
        };

        void read_window_capture_details(hyprimate::workspace::CaptureWindowFacts &facts,
            const PHLWINDOW &window,
            const PHLMONITOR &monitor,
            bool decorate) {
            if (facts.popup_pass) {
                if (const auto head = window->popupHead(); head != nullptr) {
                    head->breadthfirst(
                        [&](const WP<Desktop::View::CPopup> &weak, void * /*unused*/) {
                            const auto popup = weak.lock();
                            facts.visible_popup =
                                facts.visible_popup || (popup != nullptr && popup->mapped());
                        },
                        nullptr);
                }
                if (decorate) {
                    for (const auto &decoration : window->presentation().decorations()) {
                        facts.overlay = facts.overlay || decoration->getDecorationLayer() ==
                                                             DECORATION_LAYER_OVERLAY;
                    }
                }
            }
            const auto box =
                window->effects().transformedExtents(window->getFullWindowBoundingBox());
            facts.bounds = {.left = (box.x - monitor->m_position.x) * monitor->m_scale,
                .top = (box.y - monitor->m_position.y) * monitor->m_scale,
                .right = (box.x + box.width - monitor->m_position.x) * monitor->m_scale,
                .bottom = (box.y + box.height - monitor->m_position.y) * monitor->m_scale};
            facts.output_width = monitor->m_transformedSize.x;
            facts.output_height = monitor->m_transformedSize.y;
        }

        void prepare_window_capture_target(CWorkspaceAnimation::Impl &manager,
            CWorkspaceAnimation::Impl::MonitorState &entry,
            const PHLMONITOR &monitor,
            SP<Render::IFramebuffer> &target,
            const Vector2D &extent) {
            const auto plan =
                hyprimate::workspace::capture_target_plan({.present = target != nullptr,
                    .matching_extent = target != nullptr && target->m_size == extent});
            if (plan.release) {
                target.reset();
            }
            if (plan.allocate) {
                target = manager.allocate_capture(entry, monitor, extent);
            }
        }
    }  // namespace

    UP<IPassElement> make_workspace_wallpaper_pass(SP<Render::IFramebuffer> target,
        bool &captured,
        bool *failed,
        bool reset,
        std::optional<CBox> crop,
        const WorkspaceCaptureScope *capture,
        hyprimate::workspace::CaptureSession *policy,
        std::optional<hyprimate::workspace::CaptureBoundary> boundary,
        bool *wallpaper_comparable) {
        return makeUnique<CWorkspaceWallpaperPass>(std::move(target),
            captured,
            failed,
            reset,
            crop,
            capture,
            policy,
            boundary,
            wallpaper_comparable);
    }

    // Hook trampoline: must match Hyprland's original signature exactly (ABI).
    // NOLINTBEGIN(performance-unnecessary-value-param)
    void hook_window(Render::IHyprRenderer *renderer,
        Render::CRenderContext &ctx,
        PHLWINDOW window,
        PHLMONITOR monitor,
        const Render::SWindowRenderPresentation &presentation,
        const Time::steady_tp &now,
        bool decorate,
        Render::eRenderPassMode pass,
        bool ignore_position,
        bool standalone) {
        auto *manager = active();
        const hyprimate::workspace::WorkspaceHookLifetime::Scope scope{manager};
        const auto originalValue = manager != nullptr ? manager->m_hook_bridge.original<WindowFn>(
                                                            WorkspaceHookBridge::Hook::Window)
                                                      : nullptr;
        if (originalValue == nullptr) {
            return;
        }
        auto *entry = manager != nullptr && manager->m_capture_activity.active_entry()
                          ? manager->m_capture_activity.entry()
                          : nullptr;
        auto *frame = entry != nullptr ? manager->m_capture_activity.active_frame() : nullptr;
        hyprimate::workspace::CaptureWindowFacts facts;
        facts.present = window != nullptr;
        facts.mapped = window != nullptr && window->mapped();
        facts.hidden = window != nullptr && window->isHidden();
        facts.visible = presentation.alphaVisible;
        facts.popup_pass = pass == Render::RENDER_PASS_POPUP;
        if (frame == nullptr || entry->capture_failed ||
            !entry->capture_policy.needs_window_details(facts)) {
            originalValue(renderer,
                ctx,
                window,
                monitor,
                presentation,
                now,
                decorate,
                pass,
                ignore_position,
                standalone);
            return;
        }
        read_window_capture_details(facts, window, monitor, decorate);
        SP<Render::IFramebuffer> accumulated;
        std::optional<CBox> crop;
        const auto boundary = [&](const SP<Render::IFramebuffer> &target,
                                  std::optional<CBox> region = std::nullopt) {
            const auto *capture = manager->m_effect_config.policy.item_scene
                                      ? WorkspaceCaptureScope::current_session(ctx)
                                      : nullptr;
            if (manager->m_effect_config.policy.item_scene && !capture) {
                manager->m_capture_activity.fail_active();
                return;
            }
            Render::IHyprRenderer::addPassElement(ctx,
                makeUnique<CWorkspaceWallpaperPass>(target,
                    entry->wallpaper_captured,
                    &entry->capture_failed,
                    true,
                    region,
                    capture));
        };
        const auto plan = entry->capture_policy.window(facts);
        if (plan.crop.has_value()) {
            crop = CBox{plan.crop->x, plan.crop->y, plan.crop->width, plan.crop->height};
            const auto sizeValue = monitor->m_transformedSize;
            if (frame->floating == nullptr) {
                frame->floating =
                    std::make_shared<std::vector<hyprimate::workspace::WorkspaceFloating>>();
            }
            const auto slot = manager->m_capture_activity.take_floating_slot();
            if (slot) {
                if (frame->floating->size() <= *slot) {
                    frame->floating->emplace_back();
                }
                auto &item = (*frame->floating)[*slot];
                const Vector2D extent{crop->width, crop->height};
                prepare_window_capture_target(
                    *manager, *entry, monitor, item.layer.backdrop, extent);
                prepare_window_capture_target(
                    *manager, *entry, monitor, item.layer.accumulated, extent);
                if (item.layer.accumulated == nullptr || item.layer.backdrop == nullptr) {
                    manager->m_capture_activity.fail_active();
                } else {
                    accumulated = item.layer.accumulated;
                    // Retain the framebuffer, not a vector element across native callbacks.
                    item.identity = (manager->m_window_identities.get(window, PHLWINDOW{}) * 4) +
                                    static_cast<std::int64_t>(pass);
                    item.rect = {crop->x / sizeValue.x,
                        crop->y / sizeValue.y,
                        crop->width / sizeValue.x,
                        crop->height / sizeValue.y};
                    item.order = static_cast<double>(*slot);
                    boundary(item.layer.backdrop, crop);
                }
            }
        }
        originalValue(renderer,
            ctx,
            window,
            monitor,
            presentation,
            now,
            decorate,
            pass,
            ignore_position,
            standalone);
        if (accumulated != nullptr) {
            boundary(accumulated, crop);
        }
    }
    // NOLINTEND(performance-unnecessary-value-param)
}  // namespace workspace_animation_detail
