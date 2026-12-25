#pragma once

#include <functional>
#include <optional>

#include "WindowAnimationCore.hpp"
#include "WindowAnimationFacts.hpp"
#include "WindowAnimationGeometry.hpp"

namespace hyprimate::animation {
    // Explicitly owned admission sub-state of a tracked window. Regular value
    // semantics (copyable and movable; never move-only) so the façade can store
    // it by value inside Tracked and reborrow it after every callback.
    struct TrackedAdmissionState {
        std::optional<Edge> opening_edge;
        std::optional<Box> exclusive_open_goal;
        std::optional<Box> native_open_goal;
        std::optional<MotionKind> rejected_motion;
        bool opening_seen = false;

        TrackedAdmissionState() = default;
        TrackedAdmissionState(const TrackedAdmissionState &) = default;
        TrackedAdmissionState &operator=(const TrackedAdmissionState &) = default;
        TrackedAdmissionState(TrackedAdmissionState &&) = default;
        TrackedAdmissionState &operator=(TrackedAdmissionState &&) = default;

        // Applies the entry opening writes and reports whether this
        // observation is the first observation of a floating window or a
        // native opening.
        bool note_observation(bool floating, bool animating_in, const Box &goal) noexcept;
        void clear_rejected_unless(std::optional<MotionKind> active) noexcept;
        void reject(std::optional<MotionKind> motion) noexcept;
        void clear_exclusive() noexcept;
        void reset_for_reload(const std::optional<Observation> &previous) noexcept;
    };

    struct MappedMotionSelectionProbe {
        // nullopt: the selected style has no such probe (façade defaults apply).
        std::optional<bool> lifecycle_selection;
        std::optional<bool> accepts_sample;
    };

    // Lazy style/port probes and fail-closed borrows for mapped admission.
    // Hooks are invoked only at the original probe points, never precomputed.
    // The borrow hooks re-resolve ticket + incarnation + handle on every call
    // and return nullptr once that identity is gone; the owner checks them
    // before any storage through a borrowed pointer.
    struct MappedAdmissionHooks {
        std::function_ref<bool(config::Style)> public_mapped_only;
        std::function_ref<bool()> public_source_allowed;
        std::function_ref<bool()> blur_required;
        // nullopt: the style declares no DRAWS_MAPPED_UNDER_BLUR constant.
        std::function_ref<std::optional<bool>(config::Style)> draws_mapped_under_blur;
        // nullopt: the style has no supports_open_blur probe.
        std::function_ref<std::optional<bool>(config::Style)> supports_open_blur;
        // nullopt: the style has no can_begin_motion probe for the motion.
        std::function_ref<std::optional<bool>(config::Style, MotionKind, std::function_ref<bool()>)>
            can_begin_motion;
        std::function_ref<std::optional<bool>(config::Style)> exclusive_open;
        std::function_ref<bool()> base_moves;
        std::function_ref<bool(Box)> independent_motion;
        std::function_ref<std::optional<Box>()> previous_goal;
        std::function_ref<std::optional<MotionKind>(config::Style)> translated_resize_fallback;
        std::function_ref<bool(Handle, MotionKind)> retain_during_motion;
        std::function_ref<MappedMotionSelectionProbe(config::Style, MotionKind)> motion_selection;
        // nullopt: the current style has no can_handoff_motion probe.
        std::function_ref<std::optional<bool>(Handle, MotionKind, bool)> can_handoff_motion;
        // Whether the motion belongs to another effect of the same style.
        std::function_ref<bool(Handle, MotionKind)> switches_effect;
        // Fresh borrows; nullptr when ticket/incarnation/handle no longer match.
        std::function_ref<TrackedAdmissionState *()> admission;
        std::function_ref<WindowAnimationCore::MappedPhase *()> mapped_phase;
        std::function_ref<std::optional<Handle>()> current_handle;
        std::function_ref<std::optional<bool>()> current_is_lifecycle;
        // Original-stage checkpoint: ticket valid, same incarnation, same handle.
        std::function_ref<bool()> still_current;
    };

    // Scalar snapshot taken by the façade at a stage boundary. No Tracked or
    // Record borrow crosses a hook; fresh phase state is re-read through the
    // borrow hooks above at the original read points.
    struct MappedAdmissionFacts {
        bool floating = false;
        bool animating_in = false;
        bool no_screen_share = false;
        bool driven = false;
        Box goal_body{};
        config::Style policy_style{};
        std::optional<config::Style> open_style{};
        std::optional<config::Style> move_style{};
        std::optional<config::Style> resize_style{};
        bool policy_opening = false;
        bool policy_enabled = false;
        bool policy_inert = false;
        std::optional<MotionKind> active_motion;
        std::optional<config::Style> motion_style_override;
        std::optional<Handle> current_handle;
    };

    struct MappedAdmissionPlan {
        bool aborted = false;
        bool opening = false;
        bool open_override = false;
        config::Style open_kind{};
        std::optional<MotionKind> active_motion;
        std::optional<config::Style> motion_style;
        bool retain_open_motion = false;
        bool pending_handoff = false;
        bool eligible_motion = true;
        bool profile_motion_selection = false;
        bool compatible_handoff = false;
        // Another effect takes the window over; it inherits no simulation state.
        bool cross_effect = false;
        bool exclusive_open = false;
        bool has_current = false;
        bool profile = false;
        bool keep_open = false;
        bool handoff = false;
        bool motion_handoff = false;
        bool current_allowed = false;
        bool interrupt_current = false;
    };

    // Compiled routing for begin_mapped admission: prepare runs branches 1-9
    // (opening writes through the open-override probe, ending in the first
    // reborrow checkpoint); resolve_current runs the exclusive-open
    // suppression and current-record gate (branches 10-11, ending in the
    // second checkpoint). Interrupt/handoff/open/motion execution, seeds and
    // rereads stay in the façade and consume this plan. Mutations the owner
    // makes before an abort persist exactly as the inline code did.
    class WindowMappedAdmission {
      public:
        static std::optional<config::Style> policy_motion_style(
            const MappedAdmissionFacts &facts, MotionKind kind);
        static bool mapped_allowed(config::Style kind,
            bool has_entry,
            bool allows_blur,
            std::optional<MotionKind> starting_motion,
            bool no_screen_share,
            const MappedAdmissionHooks &hooks);
        static bool independent_motion(bool has_motion,
            bool held,
            bool resize_held,
            bool workspace_shifted,
            const Box &goal_body,
            const Box &opening_goal,
            bool layout_animated,
            bool has_previous,
            bool previous_layout_animated) noexcept;
        static bool open_interpolation(const std::optional<Box> &exclusive_goal,
            const std::optional<Box> &native_goal,
            bool animating_in,
            bool opening_seen,
            const Box &goal_body,
            bool layout_animated,
            bool has_previous,
            bool previous_layout_animated,
            bool workspace_shifted) noexcept;

        static MappedAdmissionPlan prepare(
            const MappedAdmissionFacts &facts, const MappedAdmissionHooks &hooks);
        static bool resolve_current(MappedAdmissionPlan &plan,
            const MappedAdmissionFacts &facts,
            const MappedAdmissionHooks &hooks);
    };
}  // namespace hyprimate::animation
