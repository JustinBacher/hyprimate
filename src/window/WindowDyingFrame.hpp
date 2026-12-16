#pragma once

#include <functional>
#include <optional>

#include "WindowAnimationCore.hpp"

namespace hyprimate::animation {
    struct DyingPrivacyHooks {
        std::function_ref<std::optional<OwnerPrivacy>(WindowId)> owner_privacy;
        std::function_ref<std::optional<FadeoutFacts>(std::uint64_t)> fadeout_facts;
        std::function_ref<bool()> session_unlocked;
    };

    enum class DyingPendingPhase { NotPending, Pending, PendingTimeout, Stale };
    enum class DyingAwaitingPhase { NotAwaiting, Awaiting, PresentationTimeout, Stale };

    // Facade-owned callback/revision generation, copied before host hooks run.
    struct DyingFrameGeneration {
        CallbackLifetime::Ticket ticket;
        std::uint64_t configure_revision = 0;
        std::uint64_t continuation_revision = 0;
    };

    struct DyingTerminalSnapshot {
        bool running = false;
        bool interrupted = false;
        bool window_lifecycle = false;
        bool terminal_observation = false;
        bool observation_requested = false;
        std::uint64_t fadeout = 0;
        std::uint64_t close_revision = 0;
    };

    struct DyingPostAdvanceFacts {
        Frame next{};
        Clock::time_point now{};
        DyingFrameGeneration generation{};
    };

    struct DyingPostAdvanceHooks {
        std::function_ref<bool(
            std::uint64_t configure_revision, std::uint64_t continuation_revision)>
            advance_current;
        std::function_ref<bool(const WindowAnimationCore::Record &, const DyingView &)>
            geometry_allowed;
        std::function_ref<void(WindowAnimationCore::Record &, const DyingView &)> damage_dying;
    };

    struct DyingPostAdvanceResult {
        enum class Kind { Stale, PendingGeometryRejected, GeometryRejected, Continue };
        Kind kind = Kind::Stale;
        DyingTerminalSnapshot terminal{};
    };

    struct DyingTerminalPhaseResult {
        enum class Kind { EndFrame, Observe };
        Kind kind = Kind::EndFrame;
        DyingTerminalSnapshot facts{};
    };

    enum class DyingTerminalAvailability { Available, Unavailable };

    enum class DyingFirstCloseReason {
        None,
        NoFacts,
        Dead,
        NoImage,
        Protected,
        NoCloseOwner,
        Owner,
        Monitor,
        Scale,
        Box,
        Locked,
        GeometryOrSwitch
    };

    enum class DyingFirstCloseOutcome { Approved, Passed, Rejected, Stale };

    struct DyingFirstCloseFacts {
        FrameStamp stamp{};
        std::uint64_t fadeout = 0;
        bool during_workspace_switch = false;
        bool diagnostics = false;
    };

    struct DyingFirstCloseHooks {
        std::function_ref<std::optional<FadeoutFacts>(std::uint64_t)> close_facts;
        std::function_ref<bool()> session_unlocked;
        std::function_ref<bool(MonitorId)> workspace_switch;
        std::function_ref<bool(const WindowAnimationCore::Record &, const DyingView &)>
            geometry_allowed;
        std::function_ref<void(Handle,
            const FadeoutFacts &,
            const FrameStamp &,
            const ContinuationObservationGeometry &)>
            approve;
        std::function_ref<DyingFrameGeneration()> generation;
        std::function_ref<bool(const DyingFrameGeneration &)> generation_current;
    };

    struct DyingFirstCloseResult {
        DyingFirstCloseOutcome outcome = DyingFirstCloseOutcome::Stale;
        DyingFirstCloseReason reason = DyingFirstCloseReason::None;
        bool publish_requested = false;
    };

    enum class DyingTerminalApprovalReason {
        None,
        Record,
        Lifecycle,
        Life,
        FadeoutId,
        Revision,
        LastFrame,
        Interrupted,
        NotRunning,
        OwnerPending,
        NoFacts,
        Dead,
        NoImage,
        Protected,
        NoCloseOwner,
        NoFadeoutOwner,
        OwnerMismatch,
        InvalidOwner,
        Locked,
        Monitor,
        Scale,
        Blur,
        WorkspaceSwitch,
        Geometry
    };

    enum class DyingTerminalApprovalOutcome { Approved, Rejected, Unavailable };

    struct DyingTerminalApprovalFacts {
        FrameStamp stamp{};
        std::uint64_t fadeout = 0;
        std::uint64_t revision = 0;
        bool terminal_observation = false;
        bool during_workspace_switch = false;
        bool diagnostics = false;
        Box step_capture{};
        Box step_body{};
        std::uint64_t event_seed = 0;
        DyingFrameGeneration generation{};
    };

    struct DyingTerminalApprovalHooks {
        std::function_ref<std::optional<FadeoutFacts>(std::uint64_t)> close_facts;
        std::function_ref<bool()> session_unlocked;
        std::function_ref<bool(MonitorId)> workspace_switch;
        std::function_ref<bool(const WindowAnimationCore::Record &, const DyingView &)>
            geometry_allowed;
        std::function_ref<void(Handle,
            const FadeoutFacts &,
            const FrameStamp &,
            const ContinuationObservationGeometry &)>
            approve;
        std::function_ref<bool(const DyingFrameGeneration &)> revisions_current;
    };

    struct DyingTerminalApprovalResult {
        DyingTerminalApprovalOutcome outcome = DyingTerminalApprovalOutcome::Unavailable;
        DyingTerminalApprovalReason reason = DyingTerminalApprovalReason::None;
    };

    // Compiled, reentrant decisions for privacy revocation and dying-frame
    // phases. Hooks borrow host state; records are always re-resolved afterwards.
    class WindowDyingFrame {
      public:
        static bool revoked(WindowAnimationCore &core,
            Handle handle,
            const CallbackLifetime::Ticket &ticket,
            const DyingPrivacyHooks &hooks);
        static DyingPendingPhase pending_phase(WindowAnimationCore &core,
            Handle handle,
            const CallbackLifetime::Ticket &ticket,
            Clock::time_point now);
        static DyingAwaitingPhase awaiting_phase(WindowAnimationCore &core,
            Handle handle,
            const CallbackLifetime::Ticket &ticket,
            const FrameStamp &stamp,
            std::optional<std::function_ref<bool(MonitorId)>> workspace_switch);
        static DyingPostAdvanceResult post_advance(WindowAnimationCore &core,
            Handle handle,
            const DyingPostAdvanceFacts &facts,
            const DyingPostAdvanceHooks &hooks);
        static DyingTerminalPhaseResult terminal_phase(DyingTerminalSnapshot facts);
        static DyingTerminalAvailability terminal_availability(bool observation_requested,
            const DyingFrameGeneration &generation,
            std::function_ref<bool(const DyingFrameGeneration &)> revisions_current);
        static DyingFirstCloseResult first_close_approval(WindowAnimationCore &core,
            Handle handle,
            const CallbackLifetime::Ticket &ticket,
            const DyingFirstCloseFacts &facts,
            const DyingFirstCloseHooks &hooks);
        static DyingTerminalApprovalResult terminal_approval(WindowAnimationCore &core,
            Handle handle,
            const DyingTerminalApprovalFacts &facts,
            const DyingTerminalApprovalHooks &hooks);
    };
}  // namespace hyprimate::animation
