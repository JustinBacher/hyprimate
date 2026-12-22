#include <algorithm>
#include <cmath>

#include "window/liquid/LiquidLifecycle.hpp"

namespace hyprimate {
    namespace {
        Box driven_box(const LiquidObservation &observation, const EdgeTransition &transition) {
            const auto &body = observation.body;
            const auto &capture = observation.capture;
            const auto &rest = observation.rest_capture;
            const double left = body.x - capture.x;
            const double top = body.y - capture.y;
            const double right = capture.x + capture.w - body.x - body.w;
            const double bottom = capture.y + capture.h - body.y - body.h;
            const auto half = transition.bead_half({.x = rest.w, .y = rest.h});
            const auto centre = transition.bead_centre();
            return {.x = rest.x + (0.5 * rest.w) + centre.x - half.x + left,
                .y = rest.y + (0.5 * rest.h) + centre.y - half.y + top,
                .w = std::max(2.0, 2.0 * half.x - left - right),
                .h = std::max(2.0, 2.0 * half.y - top - bottom)};
        }
    }  // namespace

    LiquidLifecycle::LiquidLifecycle(LiquidParams movement, std::uint64_t seed) noexcept
        : mesh(movement, seed) {
    }

    bool LiquidLifecycle::begin_open(
        const EdgeFrame &frame, const TransitionParams &params, double strength) noexcept {
        if (params.duration_ms == 0.0 || !(strength > 0.0)) {
            return false;
        }
        EdgeTransition next;
        next.begin(Transition::Open, frame, params, strength);
        if (!next.active()) {
            return false;
        }
        transition = next;
        origin = frame.edge;
        box_driven = true;
        grid.invalidate();
        return true;
    }

    LiquidClose LiquidLifecycle::begin_close(const Box &body,
        const Box &goal_body,
        const std::optional<EdgeFrame> &frame,
        const TransitionParams &params,
        double strength,
        bool splash) noexcept {
        if (params.duration_ms == 0.0) {
            return LiquidClose::Declined;
        }
        dying = true;
        close_strength = strength;
        if (box_driven && is_usable(body) && is_usable(goal_body)) {
            constexpr double maxScale = 64.0;
            compensation = {.x = std::clamp(goal_body.w / body.w, 1.0 / maxScale, maxScale),
                .y = std::clamp(goal_body.h / body.h, 1.0 / maxScale, maxScale)};
        }
        box_driven = false;
        const auto retained = transition.active() ? std::optional{transition.frame()} : frame;
        if (retained && std::isfinite(close_strength) && close_strength > 0.0) {
            transition.begin(Transition::Close, *retained, params, close_strength, splash);
            owned = transition.active();
        } else {
            transition.reset();
        }
        grid.invalidate();
        if (owned) {
            return LiquidClose::Owned;
        }
        return mesh.settled() ? LiquidClose::Declined : LiquidClose::Native;
    }

    LiquidAdvance LiquidLifecycle::advance(const LiquidObservation &observation,
        const LiquidParams &movement,
        LiquidStrength strength,
        LiquidDrive emerge_drag) {
        if (!dying && mesh.params() != movement) {
            mesh.set_params(movement);
        }
        LiquidAdvance result{.running = false};
        if (!dying && !observation.open_enabled && box_driven) {
            transition.reset();
            box_driven = false;
            result.placement = LiquidPlacement::Release;
        }
        if (!dying && !observation.movement_enabled) {
            mesh.reset();
        }
        if (!dying && observation.movement_enabled && observation.translation) {
            const auto &motion = *observation.translation;
            mesh.record_translation(
                {.x = motion.body.x - motion.from_body.x, .y = motion.body.y - motion.from_body.y},
                {.x = observation.capture.w, .y = observation.capture.h},
                strength.value);
        }

        const Vec2 size{.x = observation.capture.w, .y = observation.capture.h};
        if (dying && !owned) {
            mesh.advance(observation.elapsed, size);
            grid.invalidate();
        } else {
            advance_liquid_pose(mesh,
                transition,
                grid,
                observation.elapsed,
                size,
                LiquidStrength{dying ? close_strength : strength.value},
                LiquidDrive{!dying && observation.movement_enabled ? emerge_drag.value : 0.0});
        }
        if (box_driven && !transition.active()) {
            box_driven = false;
            result.placement = LiquidPlacement::Release;
        }
        if (box_driven) {
            result.placement = LiquidPlacement::Drive;
            result.body = driven_box(observation, transition);
        }
        result.running =
            dying && owned ? transition.active() : transition.active() || !mesh.settled();
        return result;
    }

    LiquidPose LiquidLifecycle::pose() const noexcept {
        const Vec2 bead = box_driven ? transition.bead_centre() : Vec2{};
        return {.mesh = mesh,
            .transition = transition,
            .compensation = compensation,
            .open_offset = {.x = -bead.x, .y = -bead.y},
            .displacement_gain = displacement_gain,
            .box_pose = box_driven};
    }

    LiquidPose LiquidLifecycle::fit_pose(Vec2 size) {
        auto fitted = pose();
        displacement_gain = fit_liquid_pose_gain(fitted, size, &grid);
        fitted.displacement_gain = displacement_gain;
        return fitted;
    }
}  // namespace hyprimate
