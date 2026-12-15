#include "WindowMappedLifecycle.hpp"

namespace hyprimate::animation {
    MappedLifecycleDecision WindowMappedLifecycle::decide(const MappedPreRebindRequest &request) {
        const auto &entry = request.entry;
        if (!entry.is_mapped()) return MappedLifecycleDecision::Interrupt;
        if (!entry.window_lifecycle) return MappedLifecycleDecision::Allow;
        const auto &mapped = entry.mapped();
        if (mapped.mapped_failed ||
            (!request.supports_output_geometry && request.geometry_changed) ||
            !request.public_source_allowed() ||
            (request.supports_output_geometry && !request.output_matches()) ||
            (!request.allows_mapped_blur && request.blur_required()))
            return MappedLifecycleDecision::Interrupt;
        return request.geometry_changed ? MappedLifecycleDecision::Rebind
                                        : MappedLifecycleDecision::Allow;
    }

    MappedLifecycleDecision WindowMappedLifecycle::decide(const MappedPostBeginRequest &request) {
        const auto &entry = request.entry;
        if (!entry.is_mapped()) return MappedLifecycleDecision::Interrupt;
        if (!entry.window_lifecycle) return MappedLifecycleDecision::Allow;
        const auto &mapped = entry.mapped();
        if (mapped.mapped_failed || request.geometry_changed || !request.owner_output_matches() ||
            !request.reborrow_valid() || !request.public_source_allowed() ||
            (!request.allows_mapped_blur && request.blur_required()))
            return MappedLifecycleDecision::Interrupt;
        return MappedLifecycleDecision::Allow;
    }

    MappedRebindReceipt WindowMappedLifecycle::apply_rebind(
        WindowAnimationCore::Record &entry, const Observation &observation) noexcept {
        MappedRebindReceipt receipt;
        if (!entry.is_mapped()) return receipt;
        receipt.old_monitor = entry.monitor;
        receipt.old_footprint = entry.footprint;
        receipt.monitor_changed = entry.monitor != observation.monitor;
        entry.monitor = observation.monitor;
        entry.workspace = observation.workspace;
        entry.captured_scale = observation.scale;
        entry.mapped().publication_frame = 0;
        entry.source_device = {};
        entry.current.publish_projected_work = false;
        if (receipt.monitor_changed) {
            entry.stepped = false;
            entry.stall_count = 0;
        }
        return receipt;
    }

    Step WindowMappedLifecycle::prepare_step(
        const Observation &observation, const MappedStepFacts &facts) {
        return Step{.elapsed = facts.elapsed,
            .stalled = facts.elapsed > STALL_SECONDS,
            .body = observation.body,
            .capture = observation.capture,
            .goal_body = facts.goal_body,
            .rest_capture = detail::rest_capture(observation, facts.goal_body),
            .screen = observation.screen,
            .work_area = observation.work_area,
            .motion = facts.motion,
            .movement_enabled = facts.movement_enabled,
            .open_enabled = facts.open_enabled,
            .held = observation.held,
            .workspace_visible = observation.workspace_visible,
            .workspace_moving = observation.workspace_moving,
            .monitor = observation.monitor,
            .workspace = observation.workspace,
            .pinned = observation.pinned,
            .window = facts.window,
            .resize_held = observation.resize_held,
            .scale = observation.scale,
            .fullscreen = observation.fullscreen,
            .workspace_bypass = facts.workspace_bypass,
            .model_frame = facts.model_frame,
            .event_seed = facts.event_seed,
            .presentation_offset = {observation.workspace_offset.x + observation.floating_offset.x,
                observation.workspace_offset.y + observation.floating_offset.y}};
    }

    Step WindowMappedLifecycle::rebind_step(
        WindowId window, const Observation &observation, FrameId model_frame) {
        return Step{.body = observation.body,
            .capture = observation.capture,
            .goal_body = observation.goal_body,
            .rest_capture = detail::rest_capture(observation, observation.goal_body),
            .screen = observation.screen,
            .work_area = observation.work_area,
            .monitor = observation.monitor,
            .workspace = observation.workspace,
            .window = window,
            .scale = observation.scale,
            .model_frame = model_frame};
    }

    MotionKind WindowMappedLifecycle::sampled_motion_kind(
        const Observation &sample, const Box &previous_body) noexcept {
        if (sample.resize_held) return MotionKind::Resize;
        if (sample.held) return MotionKind::Move;
        return sample.body.w != previous_body.w || sample.body.h != previous_body.h
                   ? MotionKind::Resize
                   : MotionKind::Move;
    }
}  // namespace hyprimate::animation
