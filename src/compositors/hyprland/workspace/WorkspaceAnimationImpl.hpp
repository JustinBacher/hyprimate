#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <drm_fourcc.h>
#include <hyprland/protocols/wlr-layer-shell-unstable-v1.hpp>
#include <hyprland/src/animation/AnimationManager.hpp>
#include <hyprland/src/animation/WorkspaceAnimationController.hpp>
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

#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/gl/RawGlBracket.hpp"
#include "compositors/hyprland/perf/MonitorIdentity.hpp"
#include "compositors/hyprland/shader/SceneShader.hpp"
#include "compositors/hyprland/workspace/WorkspaceAnimation.hpp"
#include "compositors/hyprland/workspace/WorkspaceCapture.hpp"
#include "compositors/hyprland/workspace/WorkspaceCaptureBank.hpp"
#include "compositors/hyprland/workspace/WorkspaceFrame.hpp"
#include "compositors/hyprland/workspace/WorkspaceHookBridge.hpp"
#include "compositors/hyprland/workspace/WorkspaceInputMethodWatcher.hpp"
#include "compositors/hyprland/workspace/WorkspaceNamedCurves.hpp"
#include "compositors/hyprland/workspace/WorkspaceNativeTiming.hpp"
#include "compositors/hyprland/workspace/WorkspaceRenderOutputState.hpp"
#include "compositors/hyprland/workspace/WorkspaceSafetyOracle.hpp"
#include "gl/FramebufferAllocationState.hpp"
#include "perf/LiveProfiler.hpp"
#include "workspace/WorkspaceCallbackScope.hpp"
#include "workspace/WorkspaceCaptureActivity.hpp"
#include "workspace/WorkspaceCapturePlan.hpp"
#include "workspace/WorkspaceHookLifetime.hpp"
#include "workspace/WorkspaceIdentity.hpp"
#include "workspace/WorkspacePackageScene.hpp"
#include "workspace/WorkspaceProfiling.hpp"
#include "workspace/WorkspaceStyleList.hpp"
#include "workspace/WorkspaceTurn.hpp"

namespace workspace_animation_detail {
    using Clock = std::chrono::steady_clock;
    using TurnKind = hyprimate::workspace::CaptureKind;
    using hyprimate::workspace::Direction;
    using RenderFn = void (*)(Render::IHyprRenderer *,
        Render::CRenderContext &,
        PHLMONITOR,
        PHLWORKSPACE,
        const Time::steady_tp &,
        Render::eSceneMode,
        const Vector2D &,
        const float &);
    using DragFn = void (*)(
        Render::IHyprRenderer *, Render::CRenderContext &, PHLMONITOR, const Time::steady_tp &);
    // Borrow protected native draw methods without downcasting the renderer.
    struct PreviewDrawAccess : Render::IHyprRenderer {
        static constexpr auto BACKGROUND = &PreviewDrawAccess::renderBackground;
        static constexpr auto LAYER = &PreviewDrawAccess::renderLayer;
    };
    std::optional<std::uint32_t> numbered(const PHLWORKSPACE &workspace);
    enum class Coverage { Preserve, OpaqueTarget, ResetSource };
    enum class CopySource { Retained, BorrowedNative, VerifiedBorrowedNative };
    std::uint32_t capture_format(const PHLMONITOR &monitor);
    std::uint64_t framebuffer_bytes(const SP<Render::IFramebuffer> &framebuffer);
    bool copy_capture(const SP<Render::IFramebuffer> &source,
        const SP<Render::IFramebuffer> &target,
        Coverage coverage,
        bool downsample,
        const std::optional<CBox> &crop = std::nullopt,
        CopySource ownership = CopySource::Retained);
    bool copy_opaque(const SP<Render::IFramebuffer> &source,
        const SP<Render::IFramebuffer> &target,
        bool opaque = true,
        bool downsample = false);
}  // namespace workspace_animation_detail

class CWorkspaceAnimation::Impl : public std::enable_shared_from_this<Impl> {
  public:
    using Clock = workspace_animation_detail::Clock;
    using TurnKind = workspace_animation_detail::TurnKind;
    using Direction = workspace_animation_detail::Direction;
    using RenderFn = workspace_animation_detail::RenderFn;
    using DragFn = workspace_animation_detail::DragFn;
    using HookBridge = hyprimate::workspace::WorkspaceHookBridge;

    // The renderer reuses its context and work buffers. A serial, reset at each
    // normal RENDER_BEGIN, distinguishes their use in this output submission.
    struct OutputSubmission {
        // Who may draw this submission: nobody yet, the native fallback, or the
        // replacement turn holding the ticket. The state and ticket stay private
        // so consumers go through the claim/owns checks rather than the raw
        // ticket; the serial and output resources stay with the submission.
        struct Authority {
            enum class State : std::uint8_t { Unclaimed, Native, Replacement };

            bool unclaimed() const {
                return m_state == State::Unclaimed;
            }
            bool native() const {
                return m_state == State::Native;
            }
            bool has_replacement() const {
                return m_state == State::Replacement;
            }
            bool owns(const hyprimate::workspace::TurnTicket &ticket) const {
                return m_state == State::Replacement && m_ticket.ticket == ticket.ticket &&
                       m_ticket.revision == ticket.revision;
            }
            bool claim_native() {
                // A revalidated fallback submission lets native win, clearing any
                // replacement an inner/reentrant path may have claimed.
                if (m_state == State::Native) return true;
                m_state = State::Native;
                m_ticket = {};
                return true;
            }
            bool claim_replacement(const hyprimate::workspace::TurnTicket &ticket) {
                if (m_state != State::Unclaimed) return false;
                m_state = State::Replacement;
                m_ticket = ticket;
                return true;
            }

          private:
            State m_state = State::Unclaimed;
            hyprimate::workspace::TurnTicket m_ticket{};
        };

        std::uint64_t serial = 0;
        Authority authority;
        Render::CRenderContext *context = nullptr;
        PHLMONITORREF monitor;
        WP<Aquamarine::IOutput> output;
        WP<Aquamarine::IBuffer> buffer;
        WP<Render::IRenderbuffer> renderbuffer;
        WP<Render::IFramebuffer> work;
        WP<Render::IFramebuffer> out;
    };

    explicit Impl(HANDLE handle, CHyprWindowPort &port);
    std::function<bool(const PHLMONITOR &)> prepare_capture;
    ~Impl() {
        shutdown();
    }
    Impl(const Impl &) = delete;
    Impl &operator=(const Impl &) = delete;
    Impl(Impl &&) = delete;
    Impl &operator=(Impl &&) = delete;

    using WallpaperIdentity = hyprimate::workspace::WallpaperIdentity<SP<Render::ITexture>>;
    struct WallpaperResource {
        WP<CWLSurfaceResource> surface;
        std::uint64_t identity = 0;
        std::uint64_t generation = 0;
        std::optional<CBox> geometry;
        float alpha = 1.F;
        std::size_t plane = 0;
        CHyprSignalListener commit;
    };

    struct FrameFeedback {
        PHLWORKSPACEREF normal;
        PHLWORKSPACEREF special;
    };

    struct MonitorState;
    struct TurnPort : public hyprimate::workspace::IWorkspaceTurnPort {
        using Workspace = hyprimate::workspace::WorkspaceAssociation;
        using Preview = hyprimate::workspace::WorkspacePreview;
        TurnPort(Impl *owner_value, MonitorState *entry_value)
            : owner(owner_value), entry(entry_value) {
        }
        Impl *owner;
        MonitorState *entry;
        [[nodiscard]] bool buffers(bool active) override;
        [[nodiscard]] bool scene_safe() override;
        [[nodiscard]] bool hud_safe() override;
        [[nodiscard]] bool capture(TurnKind kind,
            const hyprimate::workspace::TurnComposition<Workspace> &composition) override;
        [[nodiscard]] double duration(const hyprimate::workspace::JourneyEndpoint &from,
            const hyprimate::workspace::JourneyEndpoint &destination,
            double base) override;
        [[nodiscard]] std::optional<std::pair<double, hyprimate::workspace::Transition::Curve>>
        next_pair(const hyprimate::workspace::JourneyEndpoint &from,
            const hyprimate::workspace::JourneyEndpoint &destination) override;
        [[nodiscard]] hyprimate::workspace::WorkspaceTravel travel() const override {
            return owner->m_style_capabilities.scene.travel;
        }
        [[nodiscard]] double live_boundary() const override;
        [[nodiscard]] bool reuse_captures() const override;
        [[nodiscard]] double max_frame_gap() const override {
            return owner->m_style_capabilities.scene.max_frame_gap;
        }
        [[nodiscard]] bool layered() const override {
            return owner->m_style_capabilities.planes.layered;
        }
        [[nodiscard]] bool native_hud() const override {
            return owner->replays_layers();
        }
        [[nodiscard]] double now() const override {
            return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
        }
        [[nodiscard]] bool clone_capture(TurnKind kind) override;
        void release_blend(TurnKind kind) override;
        [[nodiscard]] hyprimate::workspace::InactiveSourceFacts inactive_source_facts(
            const hyprimate::workspace::TurnComposition<Workspace> &composition) override;
        [[nodiscard]] bool capture_inactive_source(
            const hyprimate::workspace::TurnComposition<Workspace> &composition) override;
        void swap_slots() override;
        void damage() override;
        void diagnostic(std::string_view reason) override;
        void landed() override;
    };
    struct MonitorState {
        explicit MonitorState(Impl *owner) : port(owner, this) {
        }
        void latch_effect() {
            effect_program = port.owner->m_effect_config.program;
            base_duration = port.owner->m_turns.duration();
            curve = port.owner->m_turns.curve();
            effect.reset();
            effect_generation = 0;
            effect_declined = false;
        }
        PHLMONITORREF monitor;
        WP<Aquamarine::IOutput> output;
        SP<Render::IFramebuffer> source;
        SP<Render::IFramebuffer> destination;
        // Strong owners for the slot frames' workspaces, set when that slot's capture succeeds.
        PHLWORKSPACE source_workspace;
        PHLWORKSPACE destination_workspace;
        // One simulation per presented endpoint pair, including reversals.
        std::shared_ptr<hyprimate::shader::SceneProgram> effect_program;
        bool effect_declined = false;
        double base_duration = 0.0;
        hyprimate::workspace::Transition::Curve curve;
        std::unique_ptr<hyprimate::shader::SceneShader> effect;
        hyprimate::workspace::WorkspacePackageScene package_scene;
        std::uint64_t effect_generation = 0;
        std::uint64_t effect_seed = 0;
        SP<Render::IFramebuffer> presentation;
        SP<Render::IFramebuffer> source_wallpaper;
        SP<Render::IFramebuffer> destination_wallpaper;
        SP<Render::IFramebuffer> opaque_backdrop;
        std::vector<WallpaperIdentity> source_wallpaper_identity;
        std::vector<WallpaperIdentity> destination_wallpaper_identity;
        std::vector<std::unique_ptr<WallpaperResource>> wallpaper_resources;
        std::uint64_t next_wallpaper_identity = 0;
        bool wallpaper_captured = false;
        hyprimate::workspace::WorkspaceCapture source_frame;
        hyprimate::workspace::WorkspaceCapture destination_frame;
        hyprimate::workspace::CaptureSession capture_policy;
        bool capture_failed = false;
        std::uint64_t capture_serial = 0;
        bool allow_feedback_capture = false;
        FrameFeedback frame_feedback;
        std::size_t floating_used = 0;
        struct CaptureBlend {
            std::shared_ptr<hyprimate::workspace::WorkspaceCapture> stale;
            std::shared_ptr<std::vector<hyprimate::workspace::WorkspaceFloating>> presentation;
            bool published = false;  // SceneStack has presented this history bank at least once.
        };
        CaptureBlend source_blend;
        CaptureBlend destination_blend;
        std::vector<WallpaperIdentity> source_shell_identity;
        std::vector<WallpaperIdentity> destination_shell_identity;
        Vector2D logical_size;
        std::vector<WallpaperIdentity> shell_probe_identity;
        double scale = 0;
        wl_output_transform transform = WL_OUTPUT_TRANSFORM_NORMAL;
        uint32_t output_format = 0;
        SP<Render::CSceneResources> source_resources;
        std::shared_ptr<std::vector<hyprimate::workspace::WorkspacePreview>> neighbors;
        // Provenance for opt-in accounting only. History wallpaper images are
        // shared across turns and must not be charged to this animation.
        std::vector<WP<Render::IFramebuffer>> profile_previews;
        std::vector<GLuint> profile_attachments;
        Clock::time_point last = Clock::now();
        std::optional<Clock::time_point> render_start;
        double completed_render_time = 0.0;
        TurnPort port;
    };
    [[nodiscard]] static std::shared_ptr<void> image_handle(const SP<Render::IFramebuffer> &image) {
        return image ? std::shared_ptr<void>{std::make_shared<SP<Render::IFramebuffer>>(image)}
                     : std::shared_ptr<void>{};
    }
    [[nodiscard]] static SP<Render::IFramebuffer> image_from_handle(
        const std::shared_ptr<void> &handle) {
        return handle ? *std::static_pointer_cast<const SP<Render::IFramebuffer>>(handle)
                      : SP<Render::IFramebuffer>{};
    }
    struct InventoryPort : public hyprimate::workspace::IWorkspaceInventoryPort {
        InventoryPort(Impl *owner_value,
            MonitorState *entry_value,
            const PHLMONITOR &monitor_value,
            hyprimate::workspace::WorkspaceTurn *turn_identity_value,
            std::uint64_t turn_revision_value,
            std::uint64_t inventory_revision_value,
            std::int64_t composition_identity_value)
            : owner(owner_value),
              entry(entry_value),
              monitor(monitor_value),
              turn_identity(turn_identity_value),
              turn_revision(turn_revision_value),
              inventory_revision(inventory_revision_value),
              composition_identity(composition_identity_value) {
        }
        Impl *owner;
        MonitorState *entry;
        PHLMONITOR monitor;
        hyprimate::workspace::WorkspaceTurn *turn_identity = nullptr;
        std::uint64_t turn_revision = 0;
        std::uint64_t inventory_revision = 0;
        std::int64_t composition_identity = 0;
        mutable bool revoked = false;
        [[nodiscard]] bool owns(hyprimate::workspace::WorkspaceAssociation workspace,
            std::uint64_t identity) const override {
            return owner->owns_workspace(workspace, identity);
        }
        [[nodiscard]] bool allowed() const override;
        [[nodiscard]] std::uint64_t revision() const override {
            return owner->m_inventory_revision;
        }
        [[nodiscard]] double now() const override {
            return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
        }
        [[nodiscard]] std::size_t workspace_count() const override {
            return static_cast<std::size_t>(
                std::ranges::distance(State::Workspace::state()->workspaces()));
        }
        [[nodiscard]] std::vector<hyprimate::workspace::InventoryWorkspaceFact> workspaces()
            const override;
        [[nodiscard]] bool includes(const hyprimate::workspace::JourneyEndpoint &candidate,
            const hyprimate::workspace::JourneyEndpoint &source,
            const hyprimate::workspace::JourneyEndpoint &destination) const override {
            bool included = false;
            owner->m_styles.for_each([&]<class Style>(const auto &resources) {
                if (Style::KIND != owner->m_style_kind) {
                    return;
                }
                if constexpr (requires {
                                  Style::includes_workspace(
                                      resources, candidate, source, destination);
                              }) {
                    included = Style::includes_workspace(resources, candidate, source, destination);
                }
            });
            return included;
        }
        [[nodiscard]] hyprimate::workspace::PreviewCaptureFacts capture_facts(
            hyprimate::workspace::WorkspaceAssociation workspace) const override;
        [[nodiscard]] hyprimate::workspace::CompositionPlacements &placements() const override {
            return owner->m_placements;
        }
        [[nodiscard]] std::shared_ptr<void> local_wallpaper(int side) const override;
        [[nodiscard]] std::shared_ptr<void> capture(
            hyprimate::workspace::WorkspaceAssociation workspace,
            const std::shared_ptr<void> &wallpaper,
            hyprimate::workspace::PreviewCapturePlan plan) const override;
        void publish(std::shared_ptr<std::vector<hyprimate::workspace::InventoryPreview>> previews)
            const override {
            // prepare() has authorized the retained vector after its last callback.
            auto converted =
                std::make_shared<std::vector<hyprimate::workspace::WorkspacePreview>>();
            if (previews) {
                converted->reserve(previews->size());
                for (const auto &preview : *previews) {
                    converted->push_back({.endpoint = preview.endpoint,
                        .image = CWorkspaceAnimation::Impl::image_from_handle(preview.image),
                        .previous_image =
                            CWorkspaceAnimation::Impl::image_from_handle(preview.previous_image),
                        .live_mix = preview.live_mix});
                }
            }
            entry->neighbors = std::move(converted);
        }
    };
    [[nodiscard]] bool replays_layers() const {
        return m_style_capabilities.scene.native_hud || m_effect_config.policy.live_layers;
    }
    [[nodiscard]] bool scene_safe() {
        return m_safety.scene_safe(m_input_method_watcher.composing());
    }
    [[nodiscard]] bool hud_safe(const PHLMONITOR &monitor) const {
        return m_safety.hud_safe(monitor);
    }
    [[nodiscard]] hyprimate::workspace::CaptureFeatures capture_features() const {
        return {.wallpaper = m_style_capabilities.planes.uses_wallpaper,
            .layered = m_style_capabilities.planes.layered,
            .individual = m_style_capabilities.scene.individual_windows,
            .native_hud = replays_layers(),
            .strict_boundaries = m_effect_config.policy.capture_profile ==
                                     hyprimate::shader::WorkspaceCaptureProfile::WindowCoverage ||
                                 m_effect_config.policy.capture_profile ==
                                     hyprimate::shader::WorkspaceCaptureProfile::SceneStack,
            .verify_boundary_copies = m_effect_config.policy.capture_profile ==
                                      hyprimate::shader::WorkspaceCaptureProfile::SceneStack};
    }

    using Composition =
        hyprimate::workspace::TurnComposition<hyprimate::workspace::WorkspaceAssociation>;
    struct Snapshot {
        PHLMONITOR monitor;
        Composition composition;
        bool ready = false;
        std::shared_ptr<MonitorState> state;
        std::shared_ptr<hyprimate::workspace::WorkspaceTurn> turn;
        std::uint64_t revision = 0;
        std::uint64_t lifecycle = 0;
        std::optional<Direction> native_direction = std::nullopt;
    };
    struct MutationSession {
        MutationSession(Impl &owner_value, std::vector<Snapshot> &&snapshots_value)
            : owner(&owner_value), snapshots(std::move(snapshots_value)) {
            owner->m_mutation_session = this;
        }
        ~MutationSession() {
            visible = false;
            if (owner->m_mutation_session == this) {
                owner->m_mutation_session = nullptr;
            }
        }
        MutationSession(const MutationSession &) = delete;
        MutationSession &operator=(const MutationSession &) = delete;
        MutationSession(MutationSession &&) = delete;
        MutationSession &operator=(MutationSession &&) = delete;
        Impl *owner;
        std::vector<Snapshot> snapshots;
        bool visible = false;
    };
    int mutation_depth() const {
        return m_mutation_session != nullptr ? 1 : 0;
    }
    Composition composition(const PHLMONITOR &monitor, bool ordered = false) {
        const auto number = workspace_animation_detail::numbered(monitor->m_activeWorkspace);
        std::uint32_t order = 0;
        if (ordered && number) {
            for (const auto &candidate : State::Workspace::state()->workspaces()) {
                const auto numberId = candidate->numberedID();
                if (numberId && *numberId < *number &&
                    candidate->type() != Workspace::eWorkspaceType::SPECIAL) {
                    ++order;
                }
            }
        }
        std::uint64_t placement = 0;
        if (ordered && monitor->m_activeWorkspace) {
            if (number && !monitor->m_activeSpecialWorkspace) {
                placement = m_placements.get(number, {}, std::nullopt);
            } else {
                const auto normal = monitor->m_activeWorkspace->addressableName();
                if (monitor->m_activeSpecialWorkspace) {
                    const auto specialValue = monitor->m_activeSpecialWorkspace->addressableName();
                    placement = m_placements.get(std::nullopt, {}, std::string_view{specialValue});
                } else {
                    placement = m_placements.get(number, normal, std::nullopt);
                }
            }
        }
        return {.identity = composition_id(monitor),
            .workspace = association_for(monitor->m_activeWorkspace),
            .numbered = number,
            .special = monitor->m_activeSpecialWorkspace != nullptr,
            .logical_order = order,
            .placement = placement,
            .owner = static_cast<std::uint64_t>(monitor->m_id),
            .monitor_x = monitor->m_position.x,
            .monitor_y = monitor->m_position.y,
            .monitor_width = monitor->m_size.x,
            .monitor_height = monitor->m_size.y};
    }
    hyprimate::workspace::WorkspaceAssociation association_for(const PHLWORKSPACE &workspace);
    [[nodiscard]] PHLWORKSPACE resolve_workspace(
        hyprimate::workspace::WorkspaceAssociation association) const;
    [[nodiscard]] bool owns_workspace(
        hyprimate::workspace::WorkspaceAssociation workspace, std::uint64_t identity) const {
        const auto workspaceValue = resolve_workspace(workspace);
        const auto monitor = workspaceValue ? workspaceValue->m_monitor.lock() : nullptr;
        return monitor && monitor->m_enabled && monitor->m_output &&
               static_cast<std::uint64_t>(monitor->m_id) == identity;
    }
    std::int64_t composition_id(const PHLMONITOR &monitor) {
        return monitor ? m_compositions.get(
                             monitor->m_activeWorkspace, monitor->m_activeSpecialWorkspace)
                       : 0;
    }

    bool install(std::string &error);
    void shutdown();
    void finish_shutdown();
    void on_render_stage(const Event::SRenderStageEvent &event);
    void configure(const hyprimate::config::SWorkspaceSettings &settings, bool force);
    template <class Style>
    void configure_style(bool enabled, bool package_window_planes, Style::Resources &resources);
    bool request_enabled();
    void pre_checks(const PHLMONITOR &monitor);
    void pre_render(const PHLMONITOR &monitor);
    void remove_monitor(const PHLMONITOR &monitor);
    std::uint64_t clear();

    std::vector<Snapshot> snapshot(std::initializer_list<PHLMONITOR> monitors);
    void finish(std::vector<Snapshot> &snapshots);
    void mutate(const std::vector<PHLMONITOR> &monitors, const std::function<void()> &original);
    Snapshot *staged_mutation(const PHLMONITOR &monitor);
    bool window_plane_capture_safe(const PHLMONITOR &monitor, bool special_request = false) const;
    bool special_workspace_in_native_scene() const;
    void cancel_window_plane_transitions(std::initializer_list<PHLMONITOR> monitors);
    bool transition_destination_allowed(
        const PHLMONITOR &monitor, const PHLWORKSPACE &normal, const PHLWORKSPACE &special);
    bool transition_destination_allowed(const PHLMONITOR &monitor, std::int64_t identity);
    void cancel_transition(const PHLMONITOR &monitor);
    void cancel_all_window_plane_transitions();
    bool latched_shader_turn(const std::shared_ptr<MonitorState> &entry);
    bool has_latched_shader_turn();
    void expire_unlatched_turns();
    void capture_gesture(const PHLMONITOR &monitor);
    void clear_gesture();
    std::optional<hyprimate::workspace::TurnTicket> queue(Render::CRenderContext &ctx,
        const PHLMONITOR &monitor,
        const Time::steady_tp &now,
        std::uint64_t output_serial);
    bool ready(const PHLMONITOR &monitor) const;
    void prime_outputs() const;
    RenderFn render_original() const {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Hyprland exposes original
        // hook functions as void pointers.
        return reinterpret_cast<RenderFn>(m_hook_bridge.original(HookBridge::Hook::Render));
    }
    DragFn drag_original() const {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Hyprland exposes original
        // hook functions as void pointers.
        return reinterpret_cast<DragFn>(m_hook_bridge.original(HookBridge::Hook::Drag));
    }

    static std::uintptr_t monitor_key(const PHLMONITOR &monitor) {
        return std::bit_cast<std::uintptr_t>(monitor.get());
    }
    [[nodiscard]] hyprimate::perf::Key profile_key() const noexcept {
        hyprimate::perf::Key key{hyprimate::perf::Domain::Workspace, {}, "transition"};
        m_styles.for_each([&]<class Style>(const auto &) {
            if (Style::KIND == m_style_kind) {
                key.style = Style::NAME;
            }
        });
        return key;
    }
    hyprimate::workspace::WorkspaceTurn *turn(const PHLMONITOR &monitor) {
        return monitor ? m_turns.find(monitor_key(monitor)) : nullptr;
    }
    const std::shared_ptr<MonitorState> *state_slot(const PHLMONITOR &monitor) const;
    MonitorState *state(const PHLMONITOR &monitor) const {
        const auto *slot = state_slot(monitor);
        return slot ? slot->get() : nullptr;
    }
    std::shared_ptr<MonitorState> ensure_state(const PHLMONITOR &monitor);
    bool ensure_buffers(MonitorState &entry, const PHLMONITOR &monitor);
    static bool capture_signature_matches(const MonitorState &entry, const PHLMONITOR &monitor);
    [[nodiscard]] bool authored_endpoints_current(const MonitorState &entry,
        const PHLMONITOR &monitor,
        const hyprimate::workspace::WorkspaceTurn &turn) const;
    hyprimate::workspace::CaptureBufferFacts buffer_facts(
        const MonitorState &entry, const PHLMONITOR &monitor);
    static void release_floating_tail(
        MonitorState &entry, hyprimate::workspace::WorkspaceCapture &frame);
    bool capture(MonitorState &entry,
        const PHLMONITOR &monitor,
        const PHLWORKSPACE &workspace,
        hyprimate::workspace::CaptureKind kind,
        const SP<Render::IFramebuffer> &target,
        bool inactive = false);
    SP<Render::IFramebuffer> allocate_capture(MonitorState &entry,
        const PHLMONITOR &monitor,
        std::optional<Vector2D> size = std::nullopt);
    bool begin_refresh(MonitorState &entry, const PHLMONITOR &monitor, TurnKind kind);
    bool prepare_frame(MonitorState &entry,
        TurnKind kind,
        hyprimate::workspace::WorkspaceCapture &frame,
        double mix);
    static void release_blend(MonitorState &entry, MonitorState::CaptureBlend &blend);
    struct IdentityScan {
        MonitorState *state;
        std::vector<WallpaperIdentity> *identity;
        Vector2D position;
        float alpha = 1.F;
        std::size_t plane = 0;
        bool distinguish_resources = false;
    };
    static void scan_wallpaper_surface(
        const SP<CWLSurfaceResource> &child, const Vector2D &offset, void *opaque);
    void capture_wallpaper_identity(MonitorState &entry,
        const PHLMONITOR &monitor,
        std::vector<WallpaperIdentity> &identity,
        bool shell = false) const;
    void remember_wallpaper(const PHLMONITOR &monitor,
        const PHLWORKSPACE &workspace,
        const SP<Render::IFramebuffer> &source);
    SP<Render::IFramebuffer> capture_preview(const InventoryPort &port,
        const PHLWORKSPACE &workspace,
        const SP<Render::IFramebuffer> &paper,
        hyprimate::workspace::PreviewCapturePlan plan);
    void erase_state(const PHLMONITOR &monitor);
    void release_endpoints(MonitorState &entry);
    static void damage(const PHLMONITOR &monitor);

    HANDLE m_handle = nullptr;
    CHyprWindowPort &m_window_port;
    HookBridge m_hook_bridge;
    hyprimate::workspace::WorkspaceHookLifetime m_hook_lifetime;
    std::uint64_t m_lifecycle = 0;
    std::uint64_t m_gesture_revision = 0;
    hyprimate::workspace::WorkspaceStyleCapabilities m_style_capabilities;
    struct WallpaperAllocation {
        Vector2D size;
        std::uint32_t format = 0;
        std::remove_cvref_t<decltype(std::declval<Render::IFramebuffer>().imageDescription())>
            description;
        bool operator==(const WallpaperAllocation &) const = default;
    };
    struct WallpaperSignature {
        WallpaperAllocation allocation;
        wl_output_transform transform = WL_OUTPUT_TRANSFORM_NORMAL;
        bool operator==(const WallpaperSignature &) const = default;
    };
    hyprimate::workspace::WallpaperHistory<PHLWORKSPACEREF,
        PHLMONITORREF,
        SP<Render::IFramebuffer>,
        WallpaperSignature>
        m_observed;
    std::uint64_t m_inventory_revision = 1;
    std::array<CHyprSignalListener, 4> m_inventory_listeners;
    bool m_settings_changed = true;
    std::optional<hyprimate::config::SWorkspaceSettings> m_last_settings;
    hyprimate::workspace::WorkspaceNativeTiming m_package_timing;
    hyprimate::workspace::WorkspaceEffectConfig m_effect_config;
    std::shared_ptr<const hyprimate::shader::Package> m_effect_package;
    std::string m_effect_path;
    hyprimate::shader::Values m_effect_values;
    std::optional<std::string> m_invalid_curve;
    CHyprSignalListener m_lock_listener;
    CHyprSignalListener m_wallpaper_listener;
    hyprimate::workspace::CaptureActivity<MonitorState,
        SP<Render::IFramebuffer>,
        hyprimate::workspace::WorkspaceCapture>
        m_capture_activity;
    MutationSession *m_mutation_session = nullptr;
    PHLMONITORREF m_gesture_monitor;
    std::vector<std::shared_ptr<MonitorState>> m_states;
    hyprimate::workspace::WorkspaceRenderOutputState m_render_output_state;
    struct WorkspaceAssociationEntry {
        PHLWORKSPACEREF workspace;
        hyprimate::workspace::WorkspaceAssociation association;
    };
    std::vector<WorkspaceAssociationEntry> m_workspace_associations;
    std::uint64_t m_next_workspace_association = 0;
    hyprimate::workspace::WorkspaceTurns m_turns;
    hyprimate::workspace::CompositionIdentities<PHLWORKSPACE, PHLWORKSPACEREF> m_compositions;
    hyprimate::workspace::CompositionPlacements m_placements;
    hyprimate::config::WorkspaceStyle m_style_kind{};
    using WorkspaceStyles =
        hyprimate::workspace::WorkspaceStyles<hyprimate::workspace::WorkspaceNativeTiming,
            hyprimate::workspace::WorkspaceNamedCurves>;
    static_assert(hyprimate::workspace::WorkspaceStyleCoverage<WorkspaceStyles>::valid());
    hyprimate::animation::StyleResources<WorkspaceStyles> m_styles;
    hyprimate::workspace::CompositionIdentities<PHLWINDOW, PHLWINDOWREF> m_window_identities;
    std::optional<hyprimate::workspace::WorkspaceSceneCapturer> m_scene_capturer;
    hyprimate::workspace::WorkspaceCaptureBank m_capture_bank;
    hyprimate::workspace::WorkspaceSafetyOracle m_safety;
    hyprimate::workspace::WorkspaceInputMethodWatcher m_input_method_watcher;
    OutputSubmission m_output_submission;
    std::uint64_t m_output_serial = 0;
};

namespace workspace_animation_detail {
    void sample_resources(
        hyprimate::perf::Key key, CWorkspaceAnimation::Impl::MonitorState &entry) noexcept;
}
