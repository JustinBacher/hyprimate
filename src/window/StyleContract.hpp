#pragma once

#include <concepts>

#include "WindowAnimationFacts.hpp"

namespace hyprimate::animation {
    // The single fact set a style may inspect before projected mapped work is
    // published. Mapped projection and both Close paths authorize exactly
    // these facts through authorize_projected_mapped below; callers pin
    // `source_device` before the style call (freshly derived from the
    // observed capture in Mapped, the capture-pinned entry copy in Close), so
    // re-entrant callbacks during authorization cannot drift the source.
    struct ProjectedMappedFacts {
        const Box &source_device;
        const Step &step;
    };

    // Canonical hook: authorize_projected_mapped(state, resources, source_device, step).
    // Dispatch priority is canonical hook first, source-aware legacy form
    // second, deny otherwise; a bare (state, resources) hook is deliberately
    // ineligible on both paths because it cannot authorize against the pinned
    // source_device or reserve the continuation worker sample from Step, which
    // the canonical hook performs before projected work publishes. Every probe
    // is typed (exact argument types, `bool` result) so an unrelated overload
    // can never be selected by arity drift.
    template <class Style, class State, class Resources>
    concept AuthorizesProjectedMappedStep =
        requires(State &state, Resources &resources, const ProjectedMappedFacts &facts) {
            {
                Style::authorize_projected_mapped(state, resources, facts.source_device, facts.step)
            } -> std::same_as<bool>;
        };

    template <class Style, class State, class Resources>
    concept AuthorizesProjectedMappedSource =
        requires(State &state, Resources &resources, const ProjectedMappedFacts &facts) {
            {
                Style::authorize_projected_mapped(state, resources, facts.source_device)
            } -> std::same_as<bool>;
        };

    template <class Style, class State, class Resources>
    [[nodiscard]] inline bool authorize_projected_mapped(
        State &state, Resources &resources, const ProjectedMappedFacts &facts) {
        if constexpr (AuthorizesProjectedMappedStep<Style, State, Resources>) {
            return Style::authorize_projected_mapped(
                state, resources, facts.source_device, facts.step);
        } else if constexpr (AuthorizesProjectedMappedSource<Style, State, Resources>) {
            return Style::authorize_projected_mapped(state, resources, facts.source_device);
        }
        return false;
    }

    // Optional hooks remain independent and preserve the exact broad
    // expression-validity semantics used by the controller before extraction.
    template <class Style, class Resources>
    concept ScreenNeedsFrame = requires(const Resources &resources, MonitorId monitor) {
        Style::Screen::needs_frame(resources, monitor);
    };
    template <class Style, class Resources>
    concept ScreenTicks = requires(
        Resources &resources, const ScreenFacts &facts) { Style::Screen::tick(resources, facts); };
    template <class Style, class Resources>
    concept ScreenClears = requires(Resources &resources, std::optional<MonitorId> monitor) {
        Style::Screen::clear(resources, monitor);
    };
    template <class Style, class Resources, class Draw>
    concept ScreenUnderWindow = requires(
        Resources &resources, const Draw &draw) { Style::Screen::under_window(resources, draw); };
    template <class Style, class Resources, class Draw>
    concept ScreenBeforeWindows = requires(
        Resources &resources, const Draw &draw) { Style::Screen::before_windows(resources, draw); };
    template <class Style, class Resources, class Draw>
    concept ScreenAfterWindows = requires(
        Resources &resources, const Draw &draw) { Style::Screen::after_windows(resources, draw); };
    template <class Port, class Handle>
    concept InterruptsContinuation =
        requires(Port &port, Handle handle) { port.interrupt_continuation(handle); };
    template <class Port>
    concept SupportsDrawnWorkerClose = requires(Port &port) { port.supports_drawn_worker_close(); };
    template <class Port, class Handle, class Window, class Canvas>
    concept CapturesBackdropWithLifecycle =
        requires(Port &port, Handle handle, const Window &window, Canvas &canvas, FrameId frame) {
            port.capture_backdrop(handle, window, canvas, true, frame);
        };
}  // namespace hyprimate::animation
