#pragma once

#include <functional>
#include <optional>

#include "WindowAnimationCore.hpp"
#include "WindowAnimationGeometry.hpp"

namespace hyprimate::animation {
    enum class MappedLifecycleDecision { Allow, Interrupt, Rebind };

    struct MappedPreRebindRequest {
        const WindowAnimationCore::Record &entry;
        bool geometry_changed = false;
        bool supports_output_geometry = false;
        bool allows_mapped_blur = true;
        std::function_ref<bool()> public_source_allowed;
        std::function_ref<bool()> output_matches;
        std::function_ref<bool()> blur_required;
    };

    struct MappedPostBeginRequest {
        const WindowAnimationCore::Record &entry;
        bool geometry_changed = false;
        bool allows_mapped_blur = true;
        std::function_ref<bool()> owner_output_matches;
        std::function_ref<bool()> reborrow_valid;
        std::function_ref<bool()> public_source_allowed;
        std::function_ref<bool()> blur_required;
    };

    struct MappedRebindReceipt {
        MonitorId old_monitor = 0;
        Box old_footprint{};
        bool monitor_changed = false;
    };

    struct MappedStepFacts {
        const Box &goal_body;
        const std::optional<Motion> &motion;
        double elapsed = 0;
        WindowId window = 0;
        bool movement_enabled = false;
        bool open_enabled = false;
        bool workspace_bypass = false;
        FrameId model_frame = 0;
        std::uint64_t event_seed = 0;
    };

    class WindowMappedLifecycle {
      public:
        static MappedLifecycleDecision decide(const MappedPreRebindRequest &request);
        static MappedLifecycleDecision decide(const MappedPostBeginRequest &request);
        static MappedRebindReceipt apply_rebind(
            WindowAnimationCore::Record &entry, const Observation &observation) noexcept;
        static Step prepare_step(const Observation &observation, const MappedStepFacts &facts);
        static Step rebind_step(
            WindowId window, const Observation &observation, FrameId model_frame);
        static MotionKind sampled_motion_kind(
            const Observation &sample, const Box &previous_body) noexcept;
    };
}  // namespace hyprimate::animation
