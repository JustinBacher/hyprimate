#include "WindowMappedAdmission.hpp"

namespace hyprimate::animation {
    bool TrackedAdmissionState::note_observation(
        bool floating, bool animating_in, const Box &goal) noexcept {
        const bool opening = (floating || animating_in) && !opening_seen;
        if (opening) {
            opening_edge.reset();
            native_open_goal = goal;
        }
        if (!floating && !animating_in) native_open_goal.reset();
        opening_seen = floating || animating_in;
        return opening;
    }
    void TrackedAdmissionState::clear_rejected_unless(std::optional<MotionKind> active) noexcept {
        if (rejected_motion != active) rejected_motion.reset();
    }
    void TrackedAdmissionState::reject(std::optional<MotionKind> motion) noexcept {
        rejected_motion = motion;
    }
    void TrackedAdmissionState::clear_exclusive() noexcept {
        exclusive_open_goal.reset();
    }
    void TrackedAdmissionState::reset_for_reload(
        const std::optional<Observation> &previous) noexcept {
        opening_seen = previous && (previous->floating || previous->animating_in);
        native_open_goal = opening_seen ? std::optional{previous->goal_body} : std::nullopt;
        rejected_motion.reset();
    }
    std::optional<config::Style> WindowMappedAdmission::policy_motion_style(
        const MappedAdmissionFacts &facts, MotionKind kind) {
        if (kind == MotionKind::Resize) return facts.resize_style;
        if (kind == MotionKind::ConfiguredMove) return facts.policy_style;
        return facts.move_style;
    }
    bool WindowMappedAdmission::mapped_allowed(config::Style kind,
        bool has_entry,
        bool allows_blur,
        std::optional<MotionKind> starting_motion,
        bool no_screen_share,
        const MappedAdmissionHooks &hooks) {
        bool allowed = true;
        if (hooks.public_mapped_only(kind)) {
            allowed = hooks.public_source_allowed();
            if (!allowed) return false;
        }
        if (has_entry) return allows_blur || !hooks.blur_required();
        if (starting_motion)
            return hooks.can_begin_motion(kind, *starting_motion, hooks.blur_required)
                .value_or(false);
        const auto drawsUnderBlur = hooks.draws_mapped_under_blur(kind);
        if (drawsUnderBlur && !*drawsUnderBlur && hooks.blur_required())
            return hooks.supports_open_blur(kind).value_or(false);
        return true;
    }
    bool WindowMappedAdmission::independent_motion(bool has_motion,
        bool held,
        bool resize_held,
        bool workspace_shifted,
        const Box &goal_body,
        const Box &opening_goal,
        bool layout_animated,
        bool has_previous,
        bool previous_layout_animated) noexcept {
        return has_motion && (held || resize_held || workspace_shifted ||
                                 !detail::same_box(goal_body, opening_goal) ||
                                 (!layout_animated && !(has_previous && previous_layout_animated)));
    }
    bool WindowMappedAdmission::open_interpolation(const std::optional<Box> &exclusive_goal,
        const std::optional<Box> &native_goal,
        bool animating_in,
        bool opening_seen,
        const Box &goal_body,
        bool layout_animated,
        bool has_previous,
        bool previous_layout_animated,
        bool workspace_shifted) noexcept {
        const Box *open_goal = exclusive_goal                                  ? &*exclusive_goal
                               : native_goal && (animating_in || opening_seen) ? &*native_goal
                                                                               : nullptr;
        return open_goal && !workspace_shifted && detail::same_box(goal_body, *open_goal) &&
               (layout_animated || (has_previous && previous_layout_animated));
    }
    MappedAdmissionPlan WindowMappedAdmission::prepare(
        const MappedAdmissionFacts &facts, const MappedAdmissionHooks &hooks) {
        MappedAdmissionPlan plan;
        auto *state = hooks.admission();
        if (!state) {
            plan.aborted = true;
            return plan;
        }
        plan.opening = state->note_observation(facts.floating, facts.animating_in, facts.goal_body);
        plan.open_kind = facts.open_style.value_or(facts.policy_style);
        plan.open_override = plan.opening && facts.policy_opening && facts.policy_enabled &&
                             !facts.policy_inert && facts.open_style.has_value();
        plan.active_motion = facts.active_motion;
        const bool hasHandle = facts.current_handle.has_value();
        bool lifecycle = false;
        if (hasHandle) {
            const auto *phase = hooks.mapped_phase();
            const auto lifecycleValue = hooks.current_is_lifecycle();
            if (!phase || !lifecycleValue) {
                plan.aborted = true;
                return plan;
            }
            lifecycle = *lifecycleValue;
            if (lifecycle && plan.active_motion && phase->mapped_motion != plan.active_motion) {
                const auto latched = phase->mapped_motion;
                auto retained_kind = *plan.active_motion;
                auto retained_style = facts.motion_style_override
                                          ? facts.motion_style_override
                                          : policy_motion_style(facts, retained_kind);
                if (!latched && retained_kind == MotionKind::Resize && !retained_style) {
                    retained_kind = MotionKind::Move;
                    retained_style = facts.move_style;
                    const auto fallback = hooks.translated_resize_fallback(facts.policy_style);
                    if (!hooks.still_current()) {
                        plan.aborted = true;
                        return plan;
                    }
                    if (fallback) {
                        retained_kind = *fallback;
                        retained_style = facts.policy_style;
                    }
                }
                const bool splitSwitch =
                    latched && (*latched == MotionKind::ConfiguredMove ||
                                   retained_kind == MotionKind::ConfiguredMove);
                if (!splitSwitch && retained_style) {
                    const auto handle = hooks.current_handle();
                    if (!hooks.still_current() || !handle) {
                        plan.aborted = true;
                        return plan;
                    }
                    if (*retained_style == handle->style) {
                        plan.retain_open_motion =
                            hooks.retain_during_motion(*handle, retained_kind);
                        if (!hooks.still_current()) {
                            plan.aborted = true;
                            return plan;
                        }
                    }
                }
                phase = hooks.mapped_phase();
                if (!phase) {
                    plan.aborted = true;
                    return plan;
                }
                if (plan.retain_open_motion && phase->mapped_motion) {
                    plan.active_motion = phase->mapped_motion;
                    plan.retain_open_motion = false;
                }
                if (plan.retain_open_motion) plan.active_motion.reset();
            }
            if (!plan.active_motion && lifecycle && !facts.driven) {
                phase = hooks.mapped_phase();
                if (!phase) {
                    plan.aborted = true;
                    return plan;
                }
                plan.active_motion = phase->pending_lifecycle_motion;
            }
        }
        plan.motion_style =
            plan.active_motion ? policy_motion_style(facts, *plan.active_motion) : std::nullopt;
        if (plan.active_motion && facts.motion_style_override)
            plan.motion_style = facts.motion_style_override;
        if (hasHandle && plan.active_motion) {
            auto *phase = hooks.mapped_phase();
            if (!phase) {
                plan.aborted = true;
                return plan;
            }
            if (phase->mapped_motion == plan.active_motion) {
                const auto handle = hooks.current_handle();
                if (!hooks.still_current() || !handle) {
                    plan.aborted = true;
                    return plan;
                }
                plan.motion_style = handle->style;
            }
            phase = hooks.mapped_phase();
            if (!phase) {
                plan.aborted = true;
                return plan;
            }
            if (lifecycle && phase->pending_lifecycle_motion != plan.active_motion)
                phase->pending_lifecycle_motion.reset();
            plan.pending_handoff =
                lifecycle && phase->pending_lifecycle_motion == plan.active_motion;
        }
        if (plan.active_motion && plan.motion_style && !plan.pending_handoff) {
            bool probe = true;
            if (hasHandle) {
                const auto *phase = hooks.mapped_phase();
                if (!phase) {
                    plan.aborted = true;
                    return plan;
                }
                probe = phase->mapped_motion != plan.active_motion;
            }
            if (probe) {
                const auto selection =
                    hooks.motion_selection(*plan.motion_style, *plan.active_motion);
                if (!hooks.still_current()) {
                    plan.aborted = true;
                    return plan;
                }
                plan.profile_motion_selection = selection.lifecycle_selection.value_or(false);
                plan.eligible_motion = selection.accepts_sample.value_or(true);
            }
        }
        if (hasHandle && plan.active_motion && plan.motion_style) {
            const auto *phase = hooks.mapped_phase();
            if (!phase) {
                plan.aborted = true;
                return plan;
            }
            if (phase->mapped_motion != plan.active_motion && plan.eligible_motion) {
                const auto handle = hooks.current_handle();
                if (!hooks.still_current() || !handle) {
                    plan.aborted = true;
                    return plan;
                }
                if (*plan.motion_style == handle->style) {
                    plan.cross_effect = hooks.switches_effect(*handle, *plan.active_motion);
                    if (!hooks.still_current()) {
                        plan.aborted = true;
                        return plan;
                    }
                    plan.compatible_handoff =
                        lifecycle && !plan.cross_effect &&
                        hooks
                            .can_handoff_motion(*handle, *plan.active_motion, !plan.pending_handoff)
                            .value_or(false);
                    if (!hooks.still_current()) {
                        plan.aborted = true;
                        return plan;
                    }
                }
            }
        }
        if (!hooks.still_current()) {
            plan.aborted = true;
            return plan;
        }
        state = hooks.admission();
        if (!state) {
            plan.aborted = true;
            return plan;
        }
        state->clear_rejected_unless(plan.active_motion);
        if (plan.open_override) {
            plan.open_override = mapped_allowed(
                plan.open_kind, false, false, std::nullopt, facts.no_screen_share, hooks);
            if (!hooks.still_current()) {
                plan.aborted = true;
                plan.open_override = false;
                return plan;
            }
        }
        if (hooks.current_handle() != facts.current_handle || !hooks.still_current()) {
            plan.aborted = true;
            plan.open_override = false;
            return plan;
        }
        return plan;
    }
    bool WindowMappedAdmission::resolve_current(MappedAdmissionPlan &plan,
        const MappedAdmissionFacts &facts,
        const MappedAdmissionHooks &hooks) {
        if (plan.aborted) return false;
        if (hooks.current_handle() != facts.current_handle || !hooks.still_current()) {
            plan.aborted = true;
            return false;
        }
        const bool hasHandle = facts.current_handle.has_value();
        if (plan.open_override) {
            plan.exclusive_open = hooks.exclusive_open(plan.open_kind).value_or(false);
            if (!hooks.still_current()) {
                plan.aborted = true;
                plan.open_override = false;
                return false;
            }
            bool lifecycle_handoff = false;
            if (hasHandle && plan.compatible_handoff) {
                const auto lifecycle = hooks.current_is_lifecycle();
                if (!hooks.still_current() || !lifecycle) {
                    plan.aborted = true;
                    return false;
                }
                lifecycle_handoff = *lifecycle;
            }
            if (plan.exclusive_open && !((!plan.eligible_motion && plan.profile_motion_selection &&
                                             plan.motion_style == plan.open_kind) ||
                                           lifecycle_handoff)) {
                if (plan.motion_style)
                    plan.open_override = false;
                else {
                    const auto previous = hooks.previous_goal();
                    if (!hooks.still_current()) {
                        plan.aborted = true;
                        plan.open_override = false;
                        return false;
                    }
                    if (previous) {
                        const bool independent = hooks.independent_motion(*previous);
                        if (!hooks.still_current()) {
                            plan.aborted = true;
                            plan.open_override = false;
                            return false;
                        }
                        if (independent) {
                            const bool base = hooks.base_moves();
                            if (!hooks.still_current()) {
                                plan.aborted = true;
                                plan.open_override = false;
                                return false;
                            }
                            if (base) plan.open_override = false;
                        }
                    }
                }
            }
        }
        if (!hasHandle) return true;
        const auto lifecycle = hooks.current_is_lifecycle();
        if (!hooks.still_current() || !lifecycle) {
            plan.aborted = true;
            return false;
        }
        auto *phase = hooks.mapped_phase();
        if (!phase) {
            plan.aborted = true;
            return false;
        }
        plan.has_current = true;
        plan.profile = *lifecycle;
        plan.motion_handoff =
            plan.active_motion && plan.eligible_motion &&
            ((phase->mapped_motion && phase->mapped_motion != plan.active_motion) ||
                (plan.motion_style && phase->mapped_motion != plan.active_motion));
        plan.keep_open =
            plan.profile && plan.compatible_handoff && !phase->mapped_motion && facts.driven;
        plan.handoff = plan.profile && plan.compatible_handoff && !plan.keep_open;
        if (plan.keep_open) phase->pending_lifecycle_motion = plan.active_motion;
        const auto handle = hooks.current_handle();
        if (!hooks.still_current() || !handle) {
            plan.aborted = true;
            return false;
        }
        plan.current_allowed = mapped_allowed(handle->style,
            true,
            phase->allows_mapped_blur,
            std::nullopt,
            facts.no_screen_share,
            hooks);
        if (!hooks.still_current()) {
            plan.aborted = true;
            return false;
        }
        const auto freshHandle = hooks.current_handle();
        phase = hooks.mapped_phase();
        auto *state = hooks.admission();
        if (!freshHandle || !phase || !state) {
            plan.aborted = true;
            return false;
        }
        plan.interrupt_current =
            !plan.current_allowed ||
            (plan.motion_style && freshHandle->style != *plan.motion_style) ||
            (plan.opening && facts.open_style && !plan.active_motion &&
                freshHandle->style != *facts.open_style) ||
            (plan.motion_handoff && !plan.keep_open && !plan.handoff) ||
            (plan.open_override && (freshHandle->style != plan.open_kind || phase->mapped_motion));
        if (plan.interrupt_current) return true;
        if (state->exclusive_open_goal) {
            const bool independent = hooks.independent_motion(*state->exclusive_open_goal);
            if (!hooks.still_current()) {
                plan.aborted = true;
                return false;
            }
            if (independent) {
                const bool base = hooks.base_moves();
                if (!hooks.still_current()) {
                    plan.aborted = true;
                    return false;
                }
                plan.interrupt_current =
                    base && !plan.retain_open_motion &&
                    !(plan.profile && (!plan.eligible_motion || plan.compatible_handoff));
            }
        }
        return true;
    }
}  // namespace hyprimate::animation
