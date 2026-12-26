#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <optional>

#include "Profiling.hpp"
#include "WindowAnimationClock.hpp"
#include "WindowAnimationGeometry.hpp"
#include "WindowAnimationRuntime.hpp"
#include "WindowMappedLifecycle.hpp"
#include "WindowMappedPresentation.hpp"
#include "WindowTracker.hpp"
#include "diagnostics/WindowEvidence.hpp"
#include "perf/Diagnostics.hpp"
#include "shared/ScopeExit.hpp"

namespace hyprimate::animation {
    namespace detail {
        inline Box mapped_capture(const Observation &observation) noexcept {
            return translated(observation.capture,
                {observation.workspace_offset.x + observation.floating_offset.x,
                    observation.workspace_offset.y + observation.floating_offset.y});
        }

        inline bool mapped_drive_allowed(const Box &box, const Step &step) noexcept {
            if (!finite_box(box) || !finite_box(step.screen) || !finite_box(step.goal_body) ||
                !finite_box(step.rest_capture)) {
                return false;
            }
            const auto fits = [](double start,
                                  double extent,
                                  double screen_start,
                                  double screen_extent,
                                  double goal_extent,
                                  double rest_extent) {
                const double margin = 256 + .25 * screen_extent;
                const double lower = screen_start - margin;
                const double upper = screen_start + screen_extent + margin;
                const double cap = 1.25 * std::max(goal_extent, rest_extent) + 256;
                return std::isfinite(lower) && std::isfinite(upper) && std::isfinite(cap) &&
                       start >= lower && start + extent <= upper && extent <= cap;
            };
            return fits(box.x,
                       box.w,
                       step.screen.x,
                       step.screen.w,
                       step.goal_body.w,
                       step.rest_capture.w) &&
                   fits(box.y,
                       box.h,
                       step.screen.y,
                       step.screen.h,
                       step.goal_body.h,
                       step.rest_capture.h);
        }
    }  // namespace detail

    void WindowAnimationRuntime::warp_body(
        const NativeWindowRef &window, WindowId id, std::uint64_t incarnation, const Box &box) {
        const auto ticket = callback_ticket();
        NativeWarp::Scope flight{m_warps, window, id, incarnation, ticket};
        const auto *owner = tracked(id);
        const auto currentHandle = owner ? owner->handle : std::nullopt;
        const bool restoring = owner == nullptr || !owner->driven;
        const auto trackedFacts =
            [&](WindowId wanted, const std::optional<Handle> &entry_handle) -> WarpTrackedFacts {
            WarpTrackedFacts facts;
            const auto *current = tracked(wanted);
            if (current == nullptr) return facts;
            const auto *entry = entry_handle ? record(*entry_handle) : nullptr;
            facts.present = true;
            facts.incarnation = current->incarnation;
            facts.driven = current->driven;
            facts.handle = current->handle;
            facts.entry_mapped = entry != nullptr && entry->is_mapped();
            return facts;
        };
        const auto continuing = [&] {
            if (!ticket.valid()) return false;
            return warp_continuing(ticket,
                restoring,
                incarnation,
                currentHandle,
                trackedFacts(id, restoring ? std::nullopt : currentHandle));
        };
        const auto finish = [&] {
            flight.finish(NativeWarp::FinishHooks{
                .tracked_facts =
                    [&](WindowId wanted) { return trackedFacts(wanted, std::nullopt); },
                .warp_body =
                    [&](const NativeWindowRef &w,
                        WindowId restore_id,
                        std::uint64_t restore_incarnation,
                        const Box &restore_box) {
                        warp_body(w, restore_id, restore_incarnation, restore_box);
                    },
                .damage_window = [&](const NativeWindowRef &w) { m_port.damage_window(w); },
                .take_deferred_warp_end = [&] { return m_core.take_deferred_warp_end(); },
                .end = [&](Handle handle, End why) { end(handle, why); },
                .expired_without_handle =
                    [&](WindowId origin) {
                        const auto *current = tracked(origin);
                        return current != nullptr && current->expired && !current->handle;
                    },
                .unmap = [&](WindowId origin) { unmap(origin); },
                .detach_transformer = [&](const NativeWindowRef &w,
                                          Handle handle) { m_port.detach_transformer(w, handle); },
            });
        };
        try {
            m_port.warp_body(flight.flight().window,
                box,
                {.state = &continuing, .check = [](const void *state) {
                     return (*static_cast<const decltype(continuing) *>(state))();
                 }});
        } catch (...) {
            if (ticket.alive()) finish();
            throw;
        }
        if (ticket.alive()) finish();
    }
    void WindowAnimationRuntime::detach_transformer(const NativeWindowRef &window, Handle handle) {
        if (!m_warps.active()) {
            m_port.detach_transformer(window, handle);
            return;
        }
        m_warps.defer_detach(window, handle);
    }
    void WindowAnimationRuntime::release_drive(Tracked &tracked_window) {
        if (!tracked_window.driven) {
            return;
        }
        const auto windowValue = tracked_window.window;
        const auto idValue = tracked_window.id;
        const auto incarnationValue = tracked_window.incarnation;
        const auto ticket = callback_ticket();
        const auto lastWarp = tracked_window.last_warp;
        const auto currentHandle = tracked_window.handle;
        auto goal = tracked_window.goal;
        // A warp can synchronously re-enter release through unmap or close.
        tracked_window.driven = false;
        const auto observed = m_port.drive_restore_goal(windowValue);
        if (!ticket.alive()) return;
        if ((!observed && !m_port.window_alive(windowValue)) || !ticket.alive()) {
            return;
        }
        if (!m_warps.active() && observed && is_usable(*observed) &&
            !detail::same_box(*observed, lastWarp)) {
            goal = *observed;
        }
        if (auto *current = tracked(idValue); current != nullptr) {
            if (current->incarnation != incarnationValue || current->driven ||
                (current->handle && current->handle != currentHandle)) {
                return;
            }
            current->goal = goal;
        }
        if (auto *outermost = m_warps.find_restore_target(idValue, incarnationValue)) {
            NativeWarp::queue_restore(*outermost, goal, currentHandle);
            return;
        }
        warp_body(windowValue, idValue, incarnationValue, goal);
        if (ticket.alive()) m_port.damage_window(windowValue);
    }
    bool WindowAnimationRuntime::prepare_workspace_capture(MonitorId monitor) {
        // A callback may request a capture while a native box write is only
        // partly applied.  The caller must take its incomplete-capture path.
        if (m_warps.active()) {
            return false;
        }
        if (m_core.policy().during_workspace_switch) {
            return true;
        }
        const auto ticket = callback_ticket();
        m_tracked.for_each_existing(ticket, [&](Tracked &window) {
            if (!window.driven) return;
            const auto id = window.id;
            const auto incarnation = window.incarnation;
            const auto ref = window.window;
            const auto reborrow = [&] {
                return ticket.valid() ? m_tracked.find(id, incarnation) : nullptr;
            };
            const auto observation = m_port.observe(ref);
            auto *current = reborrow();
            if (!observation || observation->monitor != monitor || !current || !current->driven)
                return;
            release_drive(*current);
            if (!reborrow()) return;
            auto after = m_port.observe(ref);
            if (auto *refreshed = reborrow()) refreshed->previous = std::move(after);
        });
        return ticket.valid() && !m_warps.active();
    }
    bool WindowAnimationRuntime::apply(
        Tracked &tracked_window, const Observation &observation, const Effects &effects) {
        if ((effects.drive_body && effects.snap_to_goal) ||
            (effects.drive_body && !is_usable(*effects.drive_body)) ||
            (effects.snap_to_goal && !is_usable(observation.goal_body))) {
            return false;
        }
        const auto idValue = tracked_window.id;
        const auto incarnationValue = tracked_window.incarnation;
        const auto currentHandle = tracked_window.handle;
        const auto windowValue = tracked_window.window;
        const auto configureRevision = m_core.configure_revision();
        const auto ticket = callback_ticket();
        const auto unchanged = [&] {
            return ticket.valid() && m_core.configure_revision() == configureRevision;
        };
        const auto current = [&]() -> Tracked * {
            if (!unchanged()) return nullptr;
            auto *window = tracked(idValue);
            const auto *entry = currentHandle ? record(*currentHandle) : nullptr;
            return window != nullptr && window->incarnation == incarnationValue &&
                           window->handle == currentHandle && entry != nullptr && entry->is_mapped()
                       ? window
                       : nullptr;
        };
        if (tracked_window.driven &&
            !detail::same_box(observation.goal_body, tracked_window.last_warp)) {
            tracked_window.goal = observation.goal_body;
        }
        if (effects.release_body) {
            release_drive(tracked_window);
            if (!unchanged()) return false;
        }
        auto *window = current();
        if (window == nullptr) return false;
        const bool switching = !m_core.policy().during_workspace_switch &&
                               m_port.workspace_switch(observation.monitor);
        window = current();
        if (window == nullptr) return false;
        if (switching) {
            release_drive(*window);
            if (current() == nullptr) return false;
            if (effects.settle_native_open_alpha) {
                m_port.settle_open_alpha(windowValue);
            }
            return current() != nullptr;
        }
        if (effects.drive_body || effects.snap_to_goal) {
            if (!window->driven) {
                window->goal = observation.goal_body;
            }
            const auto box = effects.drive_body ? *effects.drive_body : observation.goal_body;
            // Publish ownership before warp; a synchronous unmap must restore it.
            window->last_warp = box;
            window->driven = true;
            warp_body(windowValue, idValue, incarnationValue, box);
            if (current() == nullptr) return false;
        }
        if (effects.settle_native_open_alpha) {
            m_port.settle_open_alpha(windowValue);
        }
        return current() != nullptr;
    }
    void WindowAnimationRuntime::interrupt_mapped(Handle handle) {
        if (mapped_record(handle)) end(handle, End::Interrupted);
    }
    void WindowAnimationRuntime::begin_mapped(Tracked &initial_window,
        std::optional<Observation> &sample,
        const std::optional<Motion> &motion,
        std::optional<MotionKind> active_motion,
        std::optional<config::Style> motion_style_override,
        bool open_interpolation) {
        const auto &observation = *sample;
        auto *window = &initial_window;
        const auto native = m_tracked.borrow(initial_window, callback_ticket());
        const auto &window_value = native.reference();
        const auto reborrow = [&] {
            window = native.reborrow(m_tracked);
            return window != nullptr;
        };
        const auto blurRequired = [&] { return m_port.mapped_blur_required(window_value); };
        const auto mappedAllowed = [&](config::Style kind,
                                       const Record *entry,
                                       std::optional<MotionKind> starting_motion = {}) {
            bool allowed = true;
            const bool allowsBlur = entry && entry->mapped().allows_mapped_blur;
            selected(kind, [&](IWindowEffectBackend &backend) {
                if (backend.traits().public_mapped_only)
                    allowed = public_mapped_source_allowed(*window, observation);
                if (allowed && entry) {
                    allowed = allowsBlur || !blurRequired();
                } else if (allowed && starting_motion) {
                    allowed =
                        backend.can_begin_motion(*starting_motion, blurRequired).value_or(false);
                } else if (allowed && !backend.traits().draws_mapped_under_blur.value_or(true) &&
                           blurRequired()) {
                    allowed = backend.supports_open_blur().value_or(false);
                }
            });
            return allowed;
        };
        const auto baseMoves = [&] {
            return motion && m_core.policy().movement && m_core.policy().enabled &&
                   !m_core.policy().inert && motion->translated;
        };
        const auto independentMotion = [&](const Box &opening_goal) {
            // Ignore native pop-in/slide interpolation toward the original layout
            // goal, not an actual drag, workspace slide or layout retarget.
            return motion &&
                   (observation.held || observation.resize_held || motion->workspace_shifted ||
                       !detail::same_box(observation.goal_body, opening_goal) ||
                       (!observation.layout_animated &&
                           !(window->previous && window->previous->layout_animated)));
        };
        std::optional<Handle> admission_expected = window->handle;
        const MappedAdmissionFacts admissionFacts{
            .floating = observation.floating,
            .animating_in = observation.animating_in,
            .no_screen_share = observation.no_screen_share,
            .driven = window->driven,
            .goal_body = observation.goal_body,
            .policy_style = m_core.policy().style,
            .open_style = m_core.policy().open_style,
            .move_style = m_core.policy().move_style,
            .resize_style = m_core.policy().resize_style,
            .policy_opening = m_core.policy().opening,
            .policy_enabled = m_core.policy().enabled,
            .policy_inert = m_core.policy().inert,
            .active_motion = active_motion,
            .motion_style_override = motion_style_override,
            .current_handle = window->handle,
        };
        const auto admissionPublicOnly = [&](config::Style kind) {
            bool value = false;
            selected(kind, [&](IWindowEffectBackend &backend) {
                value = backend.traits().public_mapped_only;
            });
            return value;
        };
        const auto admissionPublicSource = [&] {
            return reborrow() && public_mapped_source_allowed(*window, observation);
        };
        const auto admissionDrawsUnderBlur = [&](config::Style kind) {
            std::optional<bool> value;
            selected(kind, [&](IWindowEffectBackend &backend) {
                value = backend.traits().draws_mapped_under_blur;
            });
            return value;
        };
        const auto admissionSupportsBlur = [&](config::Style kind) {
            std::optional<bool> value;
            selected(
                kind, [&](IWindowEffectBackend &backend) { value = backend.supports_open_blur(); });
            return value;
        };
        const auto admissionCanBegin =
            [&](config::Style kind, MotionKind starting, std::function_ref<bool()> required) {
                std::optional<bool> value;
                selected(kind, [&](IWindowEffectBackend &backend) {
                    value = backend.can_begin_motion(starting, required);
                });
                return value;
            };
        const auto admissionExclusive = [&](config::Style kind) {
            std::optional<bool> value;
            selected(kind,
                [&](IWindowEffectBackend &backend) { value = backend.traits().exclusive_open; });
            return value;
        };
        const auto admissionBaseMoves = [&] { return baseMoves(); };
        const auto admissionIndependent = [&](Box opening_goal) {
            return reborrow() && independentMotion(opening_goal);
        };
        const auto admissionPreviousGoal = [&]() -> std::optional<Box> {
            if (!reborrow() || !window->previous) return std::nullopt;
            return window->previous->goal_body;
        };
        const auto admissionResizeFallback = [&](config::Style kind) {
            std::optional<MotionKind> value;
            selected(kind,
                [&](IWindowEffectBackend &backend) { value = backend.translated_resize_motion(); });
            return value;
        };
        const auto admissionRetain = [&](Handle handle, MotionKind kind) {
            bool value = false;
            visit(handle, [&](IWindowEffectBackend &backend) {
                value = backend.retain_during_motion(handle, kind);
            });
            return value;
        };
        const auto admissionSelection = [&](config::Style kind, MotionKind motion_kind) {
            MappedMotionSelectionProbe probe;
            selected(kind, [&](IWindowEffectBackend &backend) {
                probe = backend.motion_selection(motion_kind, motion);
            });
            return probe;
        };
        const auto admissionHandoff =
            [&](Handle handle, MotionKind motion_kind, bool require_sample) {
                std::optional<bool> value;
                visit(handle, [&](IWindowEffectBackend &backend) {
                    value = backend.can_handoff_motion(handle, motion_kind, motion, require_sample);
                });
                return value;
            };
        const auto admissionSwitches = [&](Handle handle, MotionKind motion_kind) {
            bool value = false;
            visit(handle, [&](IWindowEffectBackend &backend) {
                value = backend.switches_motion_effect(handle, motion_kind);
            });
            return value;
        };
        const auto admissionBorrow = [&]() -> TrackedAdmissionState * {
            if (!reborrow() || window->handle != admission_expected) return nullptr;
            return &window->admission;
        };
        const auto admissionPhase = [&]() -> WindowAnimationCore::MappedPhase * {
            if (!reborrow() || !window->handle || *window->handle != admission_expected)
                return nullptr;
            auto *entry = mapped_record(*window->handle);
            return entry ? &entry->mapped() : nullptr;
        };
        const auto admissionCurrentHandle = [&]() -> std::optional<Handle> {
            return reborrow() ? window->handle : std::nullopt;
        };
        const auto admissionLifecycle = [&]() -> std::optional<bool> {
            if (!reborrow() || !window->handle || *window->handle != admission_expected)
                return std::nullopt;
            auto *entry = mapped_record(*window->handle);
            return entry ? std::optional{entry->window_lifecycle} : std::nullopt;
        };
        const auto admissionStillCurrent = [&] {
            if (!reborrow() || window->handle != admission_expected) return false;
            if (!window->handle) return true;
            const auto *entry = record(*window->handle);
            return entry != nullptr && entry->is_mapped();
        };
        const MappedAdmissionHooks admissionHooks{
            .public_mapped_only = admissionPublicOnly,
            .public_source_allowed = admissionPublicSource,
            .blur_required = blurRequired,
            .draws_mapped_under_blur = admissionDrawsUnderBlur,
            .supports_open_blur = admissionSupportsBlur,
            .can_begin_motion = admissionCanBegin,
            .exclusive_open = admissionExclusive,
            .base_moves = admissionBaseMoves,
            .independent_motion = admissionIndependent,
            .previous_goal = admissionPreviousGoal,
            .translated_resize_fallback = admissionResizeFallback,
            .retain_during_motion = admissionRetain,
            .motion_selection = admissionSelection,
            .can_handoff_motion = admissionHandoff,
            .switches_effect = admissionSwitches,
            .admission = admissionBorrow,
            .mapped_phase = admissionPhase,
            .current_handle = admissionCurrentHandle,
            .current_is_lifecycle = admissionLifecycle,
            .still_current = admissionStillCurrent,
        };
        auto plan = WindowMappedAdmission::prepare(admissionFacts, admissionHooks);
        bool handingOver = false;
        const auto windowId = window->id;
        const ScopeExit cancelHandoff{[&] {
            if (handingOver) m_port.finish_effect_handoff(windowId, std::nullopt);
        }};
        if (plan.aborted) return;
        const auto beforeOpenCheck = admission_expected;
        if (!reborrow() || window->handle != beforeOpenCheck) return;
        const auto *current = beforeOpenCheck ? record(*beforeOpenCheck) : nullptr;
        if (beforeOpenCheck && (!current || !current->is_mapped())) return;
        MappedAdmissionFacts current_facts = admissionFacts;
        current_facts.driven = window->driven;
        current_facts.current_handle = window->handle;
        current_facts.no_screen_share = observation.no_screen_share;
        admission_expected = window->handle;
        if (!WindowMappedAdmission::resolve_current(plan, current_facts, admissionHooks)) return;
        const bool openingValue = plan.opening;
        const auto openKind = plan.open_kind;
        const bool openOverride = plan.open_override;
        auto motion_style = plan.motion_style;
        active_motion = plan.active_motion;
        const bool eligibleMotion = plan.eligible_motion;
        const bool exclusiveOpen = plan.exclusive_open;
        current = window->handle ? record(*window->handle) : nullptr;
        if (window->handle && (!current || !current->is_mapped())) return;
        if (current) {
            const bool handoffValue = plan.handoff;
            const auto handle = current->IDENTITY_HANDLE;
            if (!reborrow() || window->handle != handle) return;
            current = record(handle);
            if (!current || !current->is_mapped()) return;
            if (plan.interrupt_current) {
#ifdef HYPRIMATE_DIAGNOSTICS
                if (plan.profile && observation.no_screen_share && window_evidence::enabled())
                    std::fprintf(stderr,
                        "[hyprimate] window-evidence denied window=%llu handle=%u:%u "
                        "reason=protected\n",
                        static_cast<unsigned long long>(window->id),
                        current->IDENTITY_HANDLE.index,
                        current->IDENTITY_HANDLE.generation);
#endif
                if (plan.cross_effect) {
                    m_port.stage_effect_handoff(windowId, current->IDENTITY_HANDLE);
                    handingOver = true;
                }
                // The compositor is already animating to its new goal; let the next effect
                // follow that from the box on screen instead of jumping to the end.
                if (plan.cross_effect && retargeted_motion(*window, observation))
                    window->driven = false;
                const bool reread = window->driven;
                end(current->IDENTITY_HANDLE, End::Interrupted);
                if (!reborrow()) return;
                if (reread) {
                    sample = m_port.observe(window_value);
                    if (!reborrow() || !usable_observation(*window, sample) || !reborrow()) return;
                }
            } else if (handoffValue) {
                const auto currentHandle = current->IDENTITY_HANDLE;
                bool accepted = false;
                std::uint64_t handoff_seed = 0;
                const InFlightDraw flight{*this, currentHandle};
                visit(currentHandle, [&](IWindowEffectBackend &backend) {
                    if (backend.supports_begin_motion()) {
                        handoff_seed = next_seed();
                        auto place = detail::place(
                            observation, m_port.neighbourhood(window_value), handoff_seed);
                        if (!reborrow() || window->handle != currentHandle ||
                            !mapped_record(currentHandle))
                            return;
                        if (window->driven &&
                            detail::same_box(observation.goal_body, window->last_warp)) {
                            place.goal_body = window->goal;
                            place.rest_capture = detail::rest_capture(observation, window->goal);
                        }
                        accepted = backend.begin_motion(currentHandle, place, *active_motion);
                    }
                });
                if (!reborrow() || window->handle != currentHandle) return;
                const auto *handoff = record(currentHandle);
                if (!handoff || !handoff->is_mapped()) return;
                if (!accepted) {
                    const bool rereadValue = window->driven;
                    end(currentHandle, End::Interrupted);
                    if (!reborrow() || window->handle) return;
                    if (rereadValue) {
                        sample = m_port.observe(window_value);
                        if (!reborrow() || !usable_observation(*window, sample) || !reborrow())
                            return;
                    }
                } else {
                    auto &continued = *record(currentHandle);
                    continued.continuation_event_seed = handoff_seed;
                    continued.mapped().mapped_motion = active_motion;
                    continued.mapped().pending_lifecycle_motion.reset();
                    window->admission.exclusive_open_goal.reset();
                }
            }
        }
        const auto kindValue = openOverride ? openKind : m_core.policy().style;
        const bool tryOpen = openingValue && m_core.policy().opening && m_core.policy().enabled &&
                             !m_core.policy().inert &&
                             (openOverride || (!motion_style && !m_core.policy().open_style &&
                                                  mappedAllowed(kindValue, nullptr)));
        if (!reborrow()) return;
        bool acquired = false;
        if (!window->handle && tryOpen) {
            acquired = acquire(*window, observation, next_seed(), kindValue).has_value();
            if (!reborrow()) return;
        }
        if (window->handle && tryOpen) {
            const auto currentHandleValue = *window->handle;
            Effects effects;
            bool accepted = false;
            bool strict_open = false;
            const auto initial = detail::place(
                observation, m_port.neighbourhood(window_value), acquired ? m_seed : next_seed());
            if (!reborrow() || window->handle != currentHandleValue ||
                !mapped_record(currentHandleValue))
                return;
            const InFlightDraw flight{*this, currentHandleValue};
            visit(currentHandleValue, [&](IWindowEffectBackend &backend) {
                const perf::CpuScope profile{
                    profile_key(backend.kind(), "open"), perf::Phase::Setup};
                accepted = backend.open(currentHandleValue, initial, effects);
                if (!reborrow() || window->handle != currentHandleValue ||
                    !mapped_record(currentHandleValue))
                    return;
                strict_open = openOverride && backend.strict_open_request(currentHandleValue);
                // Profile setup selects the event; Observe owns every action.
                if (accepted && backend.uses_window_lifecycle(currentHandleValue) &&
                    (effects.drive_body || effects.release_body || effects.snap_to_goal ||
                        effects.settle_native_open_alpha)) {
                    accepted = false;
                }
                if (accepted) {
                    auto *entry = record(currentHandleValue);
                    entry->window_lifecycle = backend.uses_window_lifecycle(currentHandleValue);
                    if (entry->window_lifecycle) entry->captured_scale = observation.scale;
                    if (const auto blurSafe = backend.mapped_blur_safe(currentHandleValue))
                        mapped_record(currentHandleValue)->mapped().allows_mapped_blur = *blurSafe;
                }
            });
            if (!reborrow() || window->handle != currentHandleValue ||
                !mapped_record(currentHandleValue))
                return;
            if ((!accepted && acquired) || (accepted && !apply(*window, observation, effects))) {
                if (const auto *entry = record(currentHandleValue);
                    entry != nullptr && entry->is_mapped()) {
                    interrupt_mapped(currentHandleValue);
                }
                if (!reborrow()) return;
                if (const auto *entry = record(currentHandleValue);
                    entry != nullptr && !entry->is_mapped())
                    return;
                if (strict_open && !(window->admission.native_open_goal &&
                                       independentMotion(*window->admission.native_open_goal)))
                    return;
            } else if (accepted) {
                if (!reborrow() || window->handle != currentHandleValue) return;
                if (auto *entry = record(currentHandleValue))
                    entry->continuation_event_seed = initial.seed;
                if (exclusiveOpen) {
                    window->admission.exclusive_open_goal = observation.goal_body;
                }
                window->admission.opening_edge = effects.opening_edge;
                sample = m_port.observe(window_value);
                if (!sample) return;
                return;
            }
        }
        if (!window->handle && motion_style) {
            if (window->admission.rejected_motion || !eligibleMotion ||
                !mappedAllowed(*motion_style, nullptr, active_motion)) {
                return;  // A selected but unavailable event presents natively.
            }
            if (!reborrow() || window->handle) return;
            if (const auto handle = acquire(*window, observation, next_seed(), *motion_style)) {
                if (!reborrow()) return;
                bool accepted = false;
                const InFlightDraw flight{*this, *handle};
                visit(*handle, [&](IWindowEffectBackend &backend) {
                    const auto motion = *active_motion;
                    const perf::CpuScope profile{
                        profile_key(
                            backend.kind(), motion == MotionKind::Resize ? "resize" : "move"),
                        perf::Phase::Setup};
                    if (backend.supports_begin_motion()) {
                        const auto place =
                            detail::place(observation, m_port.neighbourhood(window_value), m_seed);
                        if (!reborrow() || window->handle != handle || !mapped_record(*handle))
                            return;
                        accepted = backend.begin_motion(*handle, place, motion);
                        if (auto *entry = record(*handle);
                            accepted && entry && entry->is_mapped()) {
                            entry->continuation_event_seed = place.seed;
                            entry->mapped().mapped_motion = motion;
                            entry->window_lifecycle = backend.uses_window_lifecycle(*handle);
                            if (entry->window_lifecycle) entry->captured_scale = observation.scale;
                            if (const auto blurSafe = backend.mapped_blur_safe(*handle))
                                entry->mapped().allows_mapped_blur = *blurSafe;
                        }
                    }
                });
                if (!reborrow() || window->handle != handle || !mapped_record(*handle)) return;
                if (!accepted) {
                    window->admission.rejected_motion = active_motion;
                    end(*handle, End::Interrupted);
                } else if (std::exchange(handingOver, false)) {
                    m_port.finish_effect_handoff(windowId, *handle);
                }
            }
        } else if (!window->handle && !(m_core.policy().open_style && open_interpolation) &&
                   baseMoves() && mappedAllowed(m_core.policy().style, nullptr)) {
            // An overridden Open's interpolation is not base-style motion, even after
            // the Open instance ended early (e.g. an instance-only package fault).
            if (reborrow() && !window->handle)
                acquire(*window, observation, next_seed(), m_core.policy().style);
        }
    }
    void WindowAnimationRuntime::present_mapped(
        Tracked &window, Record &entry, const Observation &observation) {
        const auto native = m_tracked.borrow(window, callback_ticket());
        const auto currentHandle = entry.IDENTITY_HANDLE;
        const auto frame = entry.last_frame;
        const auto monitorValue = entry.monitor;
        const bool steppedValue = entry.stepped;
        const auto &window_value = native.reference();
        const auto currentWindow = [&] { return native.reborrow_owner(m_tracked, currentHandle); };
        const auto sameFrame = [&](const Record *recorded) {
            return recorded && recorded->is_mapped() && recorded->last_frame == frame &&
                   recorded->monitor == monitorValue && recorded->stepped == steppedValue;
        };
        // Effects may change body and capture; presentation and the next baseline use the reread.
        auto after = entry.window_lifecycle ? std::nullopt : m_port.observe(window_value);
        auto *current = currentWindow();
        if (!current) return;
        auto *recorded = record(currentHandle);
        if (!sameFrame(recorded)) return;
        if (after || recorded->window_lifecycle) current->previous = after ? *after : observation;
        const auto &presented = after ? *after : observation;
        const auto geometry =
            WindowMappedPresentation::geometry(presented, recorded->current.bounds);
        if (presented.workspace_visible) {
            current->tail_capture = geometry.capture;
            current->tail_capture_valid = true;
        }
        recorded->footprint = geometry.footprint;
        WindowMappedPresentation::present(geometry.footprint,
            {
                .current = [&]() -> const Record * {
                    if (!(current = currentWindow())) return nullptr;
                    const auto *fresh = record(currentHandle);
                    return sameFrame(fresh) ? fresh : nullptr;
                },
                .damage_footprint = [&](const Box &box,
                                        bool profile) { detail::damage_box(m_port, box, profile); },
                .retire =
                    [&](std::optional<MotionKind> rejected, End why) {
                        if (rejected) current->admission.rejected_motion = rejected;
                        end(currentHandle, why);
                    },
                .set_transformer =
                    [&](bool native_presentation) {
                        if (native_presentation)
                            detach_transformer(window_value, currentHandle);
                        else
                            m_port.ensure_transformer(window_value, currentHandle);
                    },
                .damage_window = [&] { m_port.damage_window(window_value); },
                .monitors_overlapping =
                    [&](const Box &box) { return m_port.monitors_overlapping(box); },
                .schedule = [&](MonitorId monitor) { m_port.schedule(monitor); },
            });
    }
    void WindowAnimationRuntime::frame_mapped(Tracked &initial_window, const FrameStamp &stamp) {
        auto *window = &initial_window;
        const auto native = m_tracked.borrow(initial_window, callback_ticket());
        const auto windowId = native.id();
        const auto incarnationValue = native.incarnation();
        const auto reborrow = [&] {
            window = native.reborrow(m_tracked);
            return window != nullptr;
        };
        auto observation = sample_window(*window, stamp);
        if (!observation || !reborrow()) {
            return;
        }
        if (window->handle) {
            auto *active = mapped_record(*window->handle);
            if (active && active->window_lifecycle) {
                const auto activeHandle = active->IDENTITY_HANDLE;
                const auto ref = window->window;
                const bool dynamicGeometry = supports_output_geometry_changes(activeHandle);
                if (!(window = native.reborrow_owner(m_tracked, activeHandle)) ||
                    !(active = mapped_record(activeHandle)))
                    return;
                const bool geometryChanged = observation->monitor != active->monitor ||
                                             observation->scale != active->captured_scale;
                const bool allowsBlur = active->mapped().allows_mapped_blur;
                const auto decision = WindowMappedLifecycle::decide(MappedPreRebindRequest{*active,
                    geometryChanged,
                    dynamicGeometry,
                    allowsBlur,
                    [&] { return public_mapped_source_allowed(*window, *observation); },
                    [&] { return detail::current_output_matches(m_port, *observation); },
                    [&] { return m_port.mapped_blur_required(ref); }});
                if (!reborrow() || window->handle != activeHandle) return;
                active = record(activeHandle);
                if (!active || !active->is_mapped()) return;
                if (decision == MappedLifecycleDecision::Interrupt) {
#ifdef HYPRIMATE_DIAGNOSTICS
                    if (observation->no_screen_share && window_evidence::enabled())
                        std::fprintf(stderr,
                            "[hyprimate] window-evidence denied window=%llu handle=%u:%u "
                            "reason=protected\n",
                            static_cast<unsigned long long>(window->id),
                            active->IDENTITY_HANDLE.index,
                            active->IDENTITY_HANDLE.generation);
#endif
                    const auto interruptedHandle = active->IDENTITY_HANDLE;
                    const auto windowValue = window->window;
                    if (active->mapped().mapped_motion)
                        window->admission.rejected_motion = active->mapped().mapped_motion;
                    if (observation->no_screen_share || !m_port.session_unlocked()) {
                        m_port.revoke_continuation(interruptedHandle);
                    }
                    auto *current = tracked(windowId);
                    if (current == nullptr || current->incarnation != incarnationValue ||
                        current->handle != interruptedHandle)
                        return;
                    interrupt_mapped(interruptedHandle);
                    current = tracked(windowId);
                    if (current == nullptr || current->incarnation != incarnationValue ||
                        current->handle)
                        return;
                    const auto restored = m_port.observe(windowValue);
                    current = tracked(windowId);
                    if (current != nullptr && current->incarnation == incarnationValue &&
                        !current->handle)
                        current->previous = restored;
                    return;
                }
                if (decision == MappedLifecycleDecision::Rebind) {
                    const auto handle = active->IDENTITY_HANDLE;
                    const auto reboundStep =
                        WindowMappedLifecycle::rebind_step(window->id, *observation, stamp.frame);
                    bool rebound = false;
                    visit(handle, [&](IWindowEffectBackend &backend) {
                        rebound = backend.rebind_window_lifecycle(handle, reboundStep);
                    });
                    if (!reborrow()) return;
                    active = record(handle);
                    if (!active || !active->is_mapped() || window->handle != handle) return;
                    if (!rebound) {
                        end(handle, End::Interrupted);
                        if (reborrow()) {
                            window->previous = *observation;
                            window->previous_sample = stamp.now;
                            window->workspace_movement =
                                m_core.policy().workspace_movement && !observation->pinned;
                        }
                        return;
                    }
                    const auto rebind = WindowMappedLifecycle::apply_rebind(*active, *observation);
                    m_port.release_mapped_image(handle);
                    if (is_usable(rebind.old_footprint))
                        detail::damage_box(m_port, rebind.old_footprint, true);
                    m_port.schedule(rebind.old_monitor);
                    m_port.schedule(observation->monitor);
                    m_port.recheck_scanout(rebind.old_monitor);
                    m_port.recheck_scanout(observation->monitor);
                    if (!reborrow() || !mapped_record(handle)) return;
                }
            }
        }
        const bool workspaceBypass =
            !m_core.policy().during_workspace_switch && m_port.workspace_switch(stamp.monitor);
        if (!reborrow()) return;
        std::optional<Observation> bypass_sample;
        if (workspaceBypass && window->driven && window->handle) {
            const auto *entry = record(*window->handle);
            if (entry && entry->window_lifecycle) bypass_sample = observation;
        }
        if (workspaceBypass && window->driven) {
            release_drive(*window);
            if (!reborrow()) return;
            if (window->handle) {
                const auto *entry = record(*window->handle);
                if (entry != nullptr && !entry->is_mapped()) return;
            }
            const auto ref = window->window;
            observation = m_port.observe(ref);
            if (!reborrow()) return;
            if (!observation) {
                if (window->handle) {
                    const auto *entry = record(*window->handle);
                    if (entry && entry->window_lifecycle)
                        end(entry->IDENTITY_HANDLE, End::Interrupted);
                }
                return;
            }
            if (!bypass_sample) window->previous = *observation;
        }
        std::optional<Motion> motion;
        const bool workspaceMovement = m_core.policy().workspace_movement && !observation->pinned;
        if (window->previous) {
            bool sweep = false;
            if (m_core.policy().movement && m_port.has_continuation() &&
                m_port.continuation_host()) {
                const auto &sample = bypass_sample ? *bypass_sample : *observation;
                const auto kind =
                    WindowMappedLifecycle::sampled_motion_kind(sample, window->previous->body);
                const auto style =
                    kind == MotionKind::Move
                        ? m_core.policy().move_style.value_or(m_core.policy().style)
                        : m_core.policy().resize_style.value_or(m_core.policy().style);
                if (m_core.policy().allows(kind))
                    selected(style, [&](IWindowEffectBackend &backend) {
                        sweep = backend.requests_large_sweep(kind);
                    });
            }
            motion = observe_motion(*window->previous,
                bypass_sample ? *bypass_sample : *observation,
                window->workspace_movement,
                workspaceMovement,
                sweep);
            if (motion && window->previous_sample != Clock::time_point{}) {
                motion->sample_seconds =
                    std::chrono::duration<double>(stamp.now - window->previous_sample).count();
            }
        }
        const auto &classified = bypass_sample ? *bypass_sample : *observation;
        auto active_motion = motion_kind(*window, classified, motion);
        // Classified before begin_mapped clears the opening goals for this sample.
        const bool openInterpolation = !active_motion && motion && !classified.held &&
                                       !classified.resize_held &&
                                       open_interpolation(*window, classified, *motion);
        auto requested_motion = motion;
        const auto retargeted = observation->held || observation->resize_held || bypass_sample
                                    ? std::nullopt
                                    : retargeted_motion(*window, *observation);
        if (retargeted) {
            const bool translated = observation->goal_body.x != window->goal.x ||
                                    observation->goal_body.y != window->goal.y;
            auto target = *retargeted;
            if (target == MotionKind::Resize && !m_core.policy().resize_style && translated)
                selected(m_core.policy().style, [&](IWindowEffectBackend &backend) {
                    target = backend.translated_resize_motion().value_or(target);
                });
            // The effect that drives the window follows a new goal itself.
            bool switches = false;
            if (window->handle)
                visit(*window->handle, [&](IWindowEffectBackend &backend) {
                    switches = backend.switches_motion_effect(*window->handle, target);
                });
            if (switches) {
                // The size on screen is the driving effect's, so only the goals tell a move
                // from a resize.
                active_motion = retargeted;
                if (!requested_motion)
                    requested_motion = Motion{.from_body = observation->body,
                        .from_capture = observation->capture,
                        .body = observation->body,
                        .capture = observation->capture};
                requested_motion->translated = translated;
                requested_motion->resized = retargeted == MotionKind::Resize;
            }
        }
        if (active_motion && !m_core.policy().allows(*active_motion)) {
            active_motion.reset();
            requested_motion.reset();
            const auto *entry = window->handle ? mapped_record(*window->handle) : nullptr;
            if (entry && entry->mapped().mapped_motion) {
                interrupt_mapped(entry->IDENTITY_HANDLE);
                if (!reborrow()) return;
            }
        }
        std::optional<config::Style> motion_style_override;
        if (active_motion == MotionKind::Resize && !m_core.policy().resize_style &&
            requested_motion && requested_motion->translated) {
            selected(m_core.policy().style, [&](IWindowEffectBackend &backend) {
                if (const auto fallback = backend.translated_resize_motion()) {
                    active_motion = fallback;
                    motion_style_override = m_core.policy().style;
                }
            });
        }
        if (active_motion == MotionKind::Resize && !m_core.policy().resize_style &&
            window->handle) {
            const auto *entry = mapped_record(*window->handle);
            const auto latchedMotion =
                entry && entry->window_lifecycle ? entry->mapped().mapped_motion : std::nullopt;
            if (latchedMotion && latchedMotion != MotionKind::Resize) {
                bool retain = false;
                visit(entry->IDENTITY_HANDLE, [&](IWindowEffectBackend &backend) {
                    retain = backend.retain_move_during_resize(entry->IDENTITY_HANDLE);
                });
                if (retain) active_motion = latchedMotion;
            }
        }
        window->previous_sample = stamp.now;
        window->workspace_movement = workspaceMovement;
        begin_mapped(*window,
            observation,
            requested_motion,
            active_motion,
            motion_style_override,
            openInterpolation);
        if (!observation || !reborrow()) {
            return;
        }
        auto *entry = window->handle ? record(*window->handle) : nullptr;
        const auto previousBody =
            entry && entry->is_mapped() && entry->mapped().mapped_motion && window->previous
                ? std::optional{detail::presented_body(*window->previous)}
                : std::nullopt;
        if (!entry || !entry->window_lifecycle) window->previous = *observation;
        if (!entry || !entry->is_mapped()) return;
        const auto currentHandle = entry->IDENTITY_HANDLE;
        const auto ownerOutputAllowed = [&](const Observation &observed) {
            const auto output = m_port.monitor_facts(observed.monitor);
            return output && output->monitor == observed.monitor &&
                   output->scale == observed.scale &&
                   detail::same_box(output->screen, observed.screen);
        };
        const auto ref = window->window;
        const bool allowsBlurValue = entry->mapped().allows_mapped_blur;
        const bool denied = entry->window_lifecycle &&
                            WindowMappedLifecycle::decide(MappedPostBeginRequest{*entry,
                                observation->monitor != entry->monitor ||
                                    observation->scale != entry->captured_scale,
                                allowsBlurValue,
                                [&] { return ownerOutputAllowed(*observation); },
                                [&] { return reborrow(); },
                                [&] { return public_mapped_source_allowed(*window, *observation); },
                                [&] { return m_port.mapped_blur_required(ref); }}) ==
                                MappedLifecycleDecision::Interrupt;
        if (!reborrow() || window->handle != currentHandle) return;
        entry = record(currentHandle);
        if (!entry || !entry->is_mapped()) return;
        if (denied) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (observation->no_screen_share && window_evidence::enabled())
                std::fprintf(stderr,
                    "[hyprimate] window-evidence denied window=%llu handle=%u:%u "
                    "reason=protected\n",
                    static_cast<unsigned long long>(window->id),
                    currentHandle.index,
                    currentHandle.generation);
#endif
            if (observation->no_screen_share || !m_port.session_unlocked()) {
                m_port.revoke_continuation(currentHandle);
            }
            end(currentHandle, End::Interrupted);
            return;
        }
        const auto elapsedValue = detail::step_clock(entry->stepped,
            entry->last_step,
            entry->last_frame,
            entry->stall_count,
            entry->stalls,
            stamp);
        if (!elapsedValue) {
            end(currentHandle, End::Interrupted);
            return;
        }
        // Hyprland's warp replaces the native goal with the last presented box.
        // Keep the layout target until the compositor supplies a different goal.
        const auto &goal_value =
            window->driven && detail::same_box(observation->goal_body, window->last_warp)
                ? window->goal
                : observation->goal_body;
        const MappedStepFacts facts = MappedStepFacts{goal_value,
            motion,
            *elapsedValue,
            window->id,
            m_core.policy().movement,
            m_core.policy().opening,
            workspaceBypass,
            stamp.frame,
            entry->continuation_event_seed};
        Step step = WindowMappedLifecycle::prepare_step(*observation, facts);
        if (entry->mapped().mapped_motion) {
            const auto currentBody = detail::presented_body(*observation);
            const bool activeValue = entry->mapped().mapped_motion == active_motion;
            const auto interval = motion ? motion->sample_seconds : 0;
            step.motion_geometry = MotionGeometry{currentBody,
                previousBody.value_or(currentBody),
                interval > 0 && interval <= STALL_SECONDS ? interval : 0,
                activeValue};
        }
        ContinuationAdvance continuation{};
        if (m_port.has_continuation()) {
            continuation = {m_port.continuation_host(), currentHandle, stamp};
            step.continuation = &continuation;
        }
        Effects effects;
        const bool lifecycle = entry->window_lifecycle;
        const auto &window_value = native.reference();
        auto *current_window = window;
        const auto ticket = callback_ticket();
        const auto configureRevision = m_core.configure_revision();
        const auto continuationRevision = m_continuation_revision;
        // Mapped callbacks may retire/rebind the owner or advance the same frame again.
        const auto refreshFrame = [&] {
            if (!ticket.valid() ||
                (lifecycle && (m_core.configure_revision() != configureRevision ||
                                  m_continuation_revision != continuationRevision)))
                return false;
            current_window = native.reborrow_owner(m_tracked, currentHandle);
            if (!current_window) return false;
            entry = record(currentHandle);
            return entry != nullptr && entry->is_mapped() &&
                   (!lifecycle ||
                       (!entry->mapped().mapped_failed && entry->stepped &&
                           entry->monitor == stamp.monitor && entry->last_frame == stamp.frame));
        };
        const bool hadTail = entry->current.tail;
        if (is_usable(entry->footprint)) {
            const auto footprintValue = entry->footprint;
            detail::damage_box(m_port, footprintValue, lifecycle);
            if (!refreshFrame()) return;
        }
        const auto captureAllowed = [&](const Box &capture, double scale) {
            bool allowed = false;
            visit(currentHandle, [&](IWindowEffectBackend &backend) {
                allowed = backend.accepts_mapped_capture(capture, scale).value_or(false);
            });
            return allowed && detail::raster_safe(capture, scale);
        };
        const auto retire = [&](const Box &attempted) {
            if (!refreshFrame()) return;
            if (entry->mapped().mapped_motion)
                current_window->admission.rejected_motion = entry->mapped().mapped_motion;
            if (detail::raster_safe(attempted, step.scale)) {
                detail::damage_box(m_port, attempted, true);
                if (!refreshFrame()) return;
            }
            interrupt_mapped(currentHandle);
            if (!ticket.alive()) return;
            auto *current = tracked(windowId);
            if (current == nullptr || current->incarnation != incarnationValue || current->handle)
                return;
            const auto restored = m_port.observe(window_value);
            if (ticket.alive() && restored) {
                const auto capture = detail::mapped_capture(*restored);
                if (detail::raster_safe(capture, restored->scale))
                    detail::damage_box(m_port, capture, true);
                if (!ticket.alive()) return;
                current = tracked(windowId);
                if (current != nullptr && current->incarnation == incarnationValue &&
                    !current->handle)
                    current->previous = *restored;
            }
        };
        if (lifecycle &&
            (!detail::finite_box(step.body) || !detail::finite_box(step.goal_body) ||
                !detail::finite_box(step.rest_capture) || !detail::finite_box(step.screen) ||
                !detail::finite_box(step.work_area) ||
                !detail::raster_safe(detail::mapped_capture(*observation), step.scale) ||
                !captureAllowed(step.capture, step.scale))) {
            retire(detail::mapped_capture(*observation));
            return;
        }
        bool settle_open_alpha_value = false;
        if (!workspaceBypass && !entry->mapped().mapped_motion && observation->animating_in &&
            !entry->mapped().open_alpha_settled) {
            const InFlightDraw flight{*this, currentHandle};
            visit(currentHandle, [&](IWindowEffectBackend &backend) {
                settle_open_alpha_value = backend.settles_open_alpha(currentHandle);
            });
        }
        if (!refreshFrame()) return;
        Frame next;
        {
            const InFlightDraw flight{*this, currentHandle};
            visit(currentHandle, [&](IWindowEffectBackend &backend) {
                if (step.movement_enabled && m_port.has_visible_outputs() &&
                    backend.needs_visible_outputs()) {
                    const Vec2 offset{
                        observation->workspace_offset.x + observation->floating_offset.x,
                        observation->workspace_offset.y + observation->floating_offset.y};
                    step.visible_output_owner =
                        detail::translated(step.screen, {-offset.x, -offset.y});
                    step.visible_outputs = m_port.visible_outputs(offset);
                    if (!refreshFrame()) return;
                }
                const perf::CpuScope profile{profile_key(backend.kind()), perf::Phase::Update};
                if (perf::enabled()) {
                    perf::resource_sample(profile_key(backend.kind()), backend.state_bytes(), 0);
                }
                next = backend.advance(currentHandle, step, effects);
            });
        }
        if (!refreshFrame()) return;
        entry->current = next;
        // Observe and Project are independent phases. Preserve an explicit
        // observation request when a later projection replaces the Frame.
        const bool observationRequested = entry->current.publish_continuation_observation;
        const bool observationNativeInterval = entry->current.native_presentation;
#ifdef HYPRIMATE_DIAGNOSTICS
        if (lifecycle && window_evidence::enabled() &&
            (workspaceBypass || observationNativeInterval)) {
            std::fprintf(stderr,
                "[hyprimate] window-evidence bypass window=%llu handle=%u:%u frame=%llu\n",
                static_cast<unsigned long long>(windowId),
                currentHandle.index,
                currentHandle.generation,
                static_cast<unsigned long long>(stamp.frame));
        }
#endif
        if (hadTail && !entry->current.tail) {
            m_port.release_mapped_image(currentHandle);
            if (!refreshFrame()) return;
        }
        if (lifecycle) {
            const Box before = detail::mapped_capture(*observation);
            if ((!entry->current.running || entry->current.native_presentation) &&
                current_window->driven && !effects.drive_body) {
                effects.release_body = true;
            }
            Box predicted = observation->capture;
            if (effects.drive_body) {
                predicted.x += effects.drive_body->x - observation->body.x;
                predicted.y += effects.drive_body->y - observation->body.y;
                predicted.w += effects.drive_body->w - observation->body.w;
                predicted.h += effects.drive_body->h - observation->body.h;
            } else if (effects.release_body && current_window->driven) {
                predicted = step.rest_capture;
            }
            const auto attemptedValue = detail::translated(predicted,
                {observation->workspace_offset.x + observation->floating_offset.x,
                    observation->workspace_offset.y + observation->floating_offset.y});
            const bool invalidAction =
                effects.snap_to_goal || effects.settle_native_open_alpha ||
                (effects.release_body && effects.drive_body) ||
                (effects.drive_body &&
                    (entry->mapped().mapped_motion || !entry->current.running ||
                        (entry->current.native_presentation && !workspaceBypass) ||
                        !detail::mapped_drive_allowed(
                            detail::translated(*effects.drive_body,
                                {observation->workspace_offset.x + observation->floating_offset.x,
                                    observation->workspace_offset.y +
                                        observation->floating_offset.y}),
                            step)));
            if (entry->current.interrupted || invalidAction ||
                !detail::raster_safe(attemptedValue, step.scale) ||
                !captureAllowed(predicted, step.scale)) {
                retire({});
                return;
            }
            // A bypass still advances the guest, but never grants placement.
            if (workspaceBypass) effects.drive_body.reset();
            const bool applied = apply(*current_window, *observation, effects);
            if (!refreshFrame()) return;
            if (!applied) {
                retire({});
                return;
            }
            const auto actualOwnerAllowed = [&](const Observation &observed) {
                const bool allowsBlur = entry->mapped().allows_mapped_blur;
                return observed.monitor == entry->monitor &&
                       observed.scale == entry->captured_scale && ownerOutputAllowed(observed) &&
                       refreshFrame() && public_mapped_source_allowed(*current_window, observed) &&
                       (allowsBlur ||
                           (refreshFrame() && !m_port.mapped_blur_required(window_value)));
            };
            auto actual = m_port.observe(window_value);
            if (!refreshFrame()) return;
            const bool actualAllowed =
                actual && actual->window == windowId && actual->mapped && !actual->hidden &&
                !actual->fullscreen && detail::finite_box(actual->body) &&
                detail::finite_box(actual->goal_body) && detail::finite_box(actual->screen) &&
                detail::finite_box(actual->work_area) &&
                detail::raster_safe(detail::mapped_capture(*actual), actual->scale) &&
                actualOwnerAllowed(*actual) && refreshFrame() &&
                captureAllowed(actual->capture, actual->scale);
            if (!refreshFrame()) return;
            if (!actualAllowed) {
                retire(attemptedValue);
                return;
            }
            detail::damage_box(m_port, before, true);
            if (!ticket.alive()) return;
            detail::damage_box(m_port, attemptedValue, true);
            if (!ticket.alive()) return;
            detail::damage_box(m_port, detail::mapped_capture(*actual), true);
            if (!refreshFrame()) return;
            bool projected_value = false;
            if (entry->current.running && !entry->current.native_presentation && !workspaceBypass) {
                Step projected = step;
                projected.elapsed = 0;
                projected.body = actual->body;
                projected.capture = actual->capture;
                projected.goal_body = current_window->driven && detail::same_box(actual->goal_body,
                                                                    current_window->last_warp)
                                          ? current_window->goal
                                          : actual->goal_body;
                projected.rest_capture = detail::rest_capture(*actual, projected.goal_body);
                projected.screen = actual->screen;
                projected.work_area = actual->work_area;
                projected.monitor = actual->monitor;
                projected.workspace = actual->workspace;
                projected.workspace_visible = actual->workspace_visible;
                projected.workspace_moving = actual->workspace_moving;
                projected.pinned = actual->pinned;
                projected.scale = actual->scale;
                projected.fullscreen = actual->fullscreen;
                projected.presentation_offset = {
                    actual->workspace_offset.x + actual->floating_offset.x,
                    actual->workspace_offset.y + actual->floating_offset.y};
                if (projected.motion_geometry) {
                    projected.motion_geometry->current = detail::presented_body(*actual);
                }
                std::optional<Frame> projection;
                {
                    const InFlightDraw flight{*this, currentHandle};
                    visit(currentHandle, [&](IWindowEffectBackend &backend) {
                        projection = backend.project_mapped(currentHandle, projected);
                    });
                }
                if (!refreshFrame()) return;
                if (projection) entry->current = *projection;
                const bool projectedOk =
                    projection && projection->running && !projection->interrupted;
                const bool completed =
                    projection && !projection->running && !projection->interrupted;
                if (completed && !observationRequested) {
                    present_mapped(*current_window, *entry, *actual);
                    return;
                }
                if (!completed) {
                    if (entry->current.owner_pending &&
                        (!m_core.policy().close_available ||
                            !entry->current.publish_projected_work)) {
                        // Without the close snapshot hook an early Close could
                        // reveal an already-owned transparent Open as a flat fadeout.
                        retire(attemptedValue);
                        return;
                    }
                    const auto bounds = entry->current.bounds;
                    // Admit a canvas near the actual capture even if native bypass is disabled.
                    Box domain = bounds;
                    if (detail::finite_box(bounds)) {
                        const double left = std::min(bounds.x, 0.0);
                        const double top = std::min(bounds.y, 0.0);
                        const double right = std::max(bounds.x + bounds.w, actual->capture.w);
                        const double bottom = std::max(bounds.y + bounds.h, actual->capture.h);
                        domain = {left, top, right - left, bottom - top};
                    }
                    // AnimationTransformer expands by one device pixel per side before rounding.
                    const double pad = 2.0 / actual->scale;
                    const Box canvas{
                        domain.x - pad, domain.y - pad, domain.w + 2 * pad, domain.h + 2 * pad};
                    const auto origin = detail::mapped_capture(*actual);
                    const auto placed = detail::translated(canvas, {origin.x, origin.y});
                    const bool projectionAllowed = projectedOk &&
                                                   detail::finite_box(projected.rest_capture) &&
                                                   detail::raster_safe(placed, actual->scale) &&
                                                   captureAllowed(canvas, actual->scale);
                    if (!refreshFrame()) return;
                    if (!projectionAllowed) {
                        retire(attemptedValue);
                        return;
                    }
                    if (entry->current.publish_projected_work) {
                        bool authorized = false;
                        {
                            const InFlightDraw flight{*this, currentHandle};
                            visit(currentHandle, [&](IWindowEffectBackend &backend) {
                                authorized = backend.authorize_projected_mapped(currentHandle,
                                    ProjectedMappedFacts{
                                        detail::source_device(*actual), projected});
                            });
                        }
                        if (!refreshFrame()) return;
                        if (!authorized) {
                            retire(attemptedValue);
                            return;
                        }
                    }
                    if (entry->current.owner_pending) entry->mapped().claim_open();
                    projected_value = !entry->current.native_presentation;
                }
            } else if (workspaceBypass && entry->current.running) {
                entry->current.native_presentation = true;
            }
            const auto approveObservation = [&](const Observation &approved) {
                bool observe_requested =
                    observationRequested || entry->current.publish_continuation_observation;
                const bool ownerRequested = entry->current.running &&
                                            (entry->current.publish_projected_work ||
                                                entry->current.publish_continuation_owner) &&
                                            !entry->current.native_presentation;
                if ((!observe_requested && !ownerRequested) || workspaceBypass ||
                    (!entry->current.running && !observationRequested) ||
                    entry->current.interrupted ||
                    (entry->current.native_presentation && !observationNativeInterval) ||
                    step.workspace_moving || approved.workspace_moving)
                    return true;
                const bool publicSource = m_port.session_unlocked() && refreshFrame() &&
                                          public_mapped_source_allowed(*current_window, approved);
                if (!refreshFrame()) return false;
                if (!publicSource) return true;
                const auto *current = entry;
                const auto boundsUnion = [](const Box &a, const Box &b) {
                    const double x = std::min(a.x, b.x), y = std::min(a.y, b.y);
                    return Box{x,
                        y,
                        std::max(a.x + a.w, b.x + b.w) - x,
                        std::max(a.y + a.h, b.y + b.h) - y};
                };
                Box footprint;
                if (current->mapped().mapped_motion) {
                    const bool validMotion = step.motion && !step.motion->workspace_shifted &&
                                             (step.motion->translated || step.motion->resized) &&
                                             detail::finite_box(step.motion->from_capture) &&
                                             detail::finite_box(step.motion->capture);
                    if (!validMotion) {
                        observe_requested = false;
                        if (!ownerRequested || !detail::finite_box(step.capture)) return true;
                        footprint = step.capture;
                    } else {
                        footprint = boundsUnion(step.motion->from_capture, step.motion->capture);
                    }
                    if (step.open_enabled && approved.animating_in) {
                        if (!detail::finite_box(step.capture) ||
                            !detail::finite_box(step.rest_capture))
                            return true;
                        footprint =
                            boundsUnion(footprint, boundsUnion(step.capture, step.rest_capture));
                    }
                } else {
                    // Observation ingress describes pre-Project geometry and must
                    // match the settled capture. Owner-draw ingress describes the
                    // actual Project followed by its separate native draw receipt.
                    if (settle_open_alpha_value &&
                        !detail::same_box(step.rest_capture, approved.capture))
                        observe_requested = false;
                    if (observe_requested) {
                        if (!detail::finite_box(step.capture) ||
                            !detail::finite_box(step.rest_capture))
                            return true;
                        footprint = boundsUnion(step.capture, step.rest_capture);
                    } else if (ownerRequested) {
                        footprint = approved.capture;
                    } else {
                        return true;
                    }
                }
                const Vec2 offset{approved.workspace_offset.x + approved.floating_offset.x,
                    approved.workspace_offset.y + approved.floating_offset.y};
                footprint = detail::translated(footprint, offset);
                if (!detail::finite_box(footprint)) return true;
                const bool hasMotion = current->mapped().mapped_motion && step.motion &&
                                       !step.motion->workspace_shifted &&
                                       (step.motion->translated || step.motion->resized) &&
                                       detail::finite_box(step.motion->from_capture) &&
                                       detail::finite_box(step.motion->capture);
                const ContinuationObservationGeometry geometry{.footprint = footprint,
                    .presentation_offset = offset,
                    .body =
                        detail::translated(observe_requested ? step.body : approved.body, offset),
                    .capture = detail::translated(
                        observe_requested ? step.capture : approved.capture, offset),
                    .from_capture =
                        hasMotion ? detail::translated(step.motion->from_capture, offset) : Box{},
                    .event_seed = current->continuation_event_seed,
                    .has_motion = hasMotion,
                    .observation_requested = observe_requested,
                    .owner_requested = ownerRequested,
                    .completed = !current->current.running};
                if (!detail::finite_box(geometry.body) || !detail::finite_box(geometry.capture) ||
                    (hasMotion && !detail::finite_box(geometry.from_capture)))
                    return true;
                if (m_port.has_continuation_observation_approval()) {
                    m_port.approve_continuation_observation(
                        currentHandle, approved, stamp, geometry);
                    if (!refreshFrame()) return false;
                    const auto fresh = m_port.observe(window_value);
                    if (!refreshFrame()) return false;
                    const bool allowed =
                        fresh && detail::same_observation(*fresh, approved) &&
                        m_port.session_unlocked() && ownerOutputAllowed(*fresh) && refreshFrame() &&
                        public_mapped_source_allowed(*current_window, *fresh) && refreshFrame() &&
                        (m_core.policy().during_workspace_switch ||
                            !m_port.workspace_switch(fresh->monitor));
                    return refreshFrame() && allowed;
                }
                return true;
            };
            if (settle_open_alpha_value && projected_value) {
                entry->mapped().open_alpha_settled = true;
                m_port.settle_open_alpha(window_value);
                if (!refreshFrame()) return;
                const auto fresh = m_port.observe(window_value);
                if (!refreshFrame()) return;
                const bool settled = fresh && detail::same_observation(*fresh, *actual) &&
                                     (m_core.policy().during_workspace_switch ||
                                         !m_port.workspace_switch(fresh->monitor)) &&
                                     refreshFrame() && actualOwnerAllowed(*fresh);
                if (!refreshFrame()) return;
                if (!settled) {
                    end(currentHandle, End::Interrupted);
                    return;
                }
                actual = fresh;
            }
            if (!approveObservation(*actual)) return;
            if (projected_value && entry->current.publish_projected_work) {
                bool ok = true;
                {
                    const InFlightDraw flight{*this, currentHandle};
                    visit(currentHandle, [&](IWindowEffectBackend &backend) {
                        ok = backend.stage_approved_mapped(currentHandle, step);
                    });
                }
                if (!refreshFrame()) return;
                if (!ok) {
                    retire(attemptedValue);
                    return;
                }
            }
            present_mapped(*current_window, *entry, *actual);
            return;
        }
        entry = record(currentHandle);
        current_window = tracked(windowId);
        if (entry == nullptr || current_window == nullptr ||
            current_window->incarnation != incarnationValue ||
            current_window->handle != currentHandle || !entry->is_mapped()) {
            return;
        }
        if (!apply(*current_window, *observation, effects)) {
            if (const auto *remaining = record(currentHandle);
                remaining != nullptr && remaining->is_mapped()) {
                end(currentHandle, End::Interrupted);
            }
            return;
        }
        entry = record(currentHandle);
        current_window = tracked(windowId);
        if (entry == nullptr || current_window == nullptr ||
            current_window->incarnation != incarnationValue ||
            current_window->handle != currentHandle || !entry->is_mapped()) {
            return;
        }
        present_mapped(*current_window, *entry, *observation);
    }
}  // namespace hyprimate::animation
