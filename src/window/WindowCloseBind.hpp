#pragma once

#include <functional>
#include <optional>

#include "WindowAnimationCore.hpp"

namespace hyprimate::animation {
    struct PendingCloseBindFacts {
        FadeoutFacts fadeout;
        std::optional<Observation> observation;
        WindowId origin = 0;
        Handle handle{};
        MonitorId monitor = 0;
        WorkspaceId workspace = 0;
        std::uint32_t output_transform = 0;
        Clock::time_point since{};
        Box source_device{};
        double captured_scale = 1;
        std::size_t dying_count = 0;
        bool public_close_only = false;
        bool no_screen_share = false;
        bool requires_posed_blur = false;
        bool drawn_worker_close = false;
        bool centered_close_supported = true;
        bool lifecycle = false;
        bool recenter_close = false;
        bool blur_allowed = false;
        bool already_bound = false;
        bool initialize_close = false;
        bool initialize_style = false;
        RetainedCloseRecenter recenter = RetainedCloseRecenter::None;
    };

    struct PendingCloseBindHooks {
        std::function_ref<bool()> still_pending;
        std::function_ref<bool()> facts_still_current;
        std::function_ref<void()> report_blur_denied;
        std::function_ref<bool()> public_identity_allowed;
        std::function_ref<bool()> current_output_matches;
        std::function_ref<bool()> accepts_partial_source;
        std::function_ref<bool(const Box &, const Box &, double)> accepts_crop;
    };

    struct PendingCloseBindPlan {
        enum class Reason {
            Proceed,
            Stale,
            DrawnWorker,
            Facts,
            RecenterRequired,
            LifecycleCrop,
            RecenterExterior,
            StyleCrop
        };
        bool proceed = false;
        bool centered_close = false;
        bool close_interior_only = false;
        bool initialize_close = false;
        bool initialize_style = false;
        bool public_source_valid = true;
        Box crop{};
        Reason reason = Reason::Facts;
    };

    class WindowCloseBind {
      public:
        enum class GeometryRollback { Accepted, RolledBack, Stale };

        static PendingCloseBindPlan validate(
            const PendingCloseBindFacts &facts, const PendingCloseBindHooks &hooks);
        static WindowAnimationCore::DyingState plan_dying(
            WindowAnimationCore::PendingCapturePhase &&pending,
            const FadeoutFacts &fadeout,
            bool centered_close,
            bool close_interior_only,
            bool lifecycle);
        static GeometryRollback rollback_if_geometry_rejected(WindowAnimationCore &core,
            Handle handle,
            const CallbackLifetime::Ticket &ticket,
            std::uint64_t fadeout,
            const std::optional<DyingView> &initial_view,
            WindowAnimationCore::PendingCapturePhase &&pending,
            const std::function_ref<bool(const WindowAnimationCore::Record &, const DyingView &)>
                &geometry_allowed);
    };
}  // namespace hyprimate::animation
