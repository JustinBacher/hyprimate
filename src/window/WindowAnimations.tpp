#pragma once

#include <algorithm>
#include <exception>
#include <cmath>
#include <utility>

#include "Profiling.hpp"
#include "WindowAnimationClock.hpp"
#include "WindowAnimationGeometry.hpp"
#include "WindowMappedLifecycle.hpp"
#include "WindowStylePreparation.hpp"
#include "WindowTracker.hpp"
#include "diagnostics/SmokeEvidence.hpp"
#include "perf/Diagnostics.hpp"

namespace hyprimate::animation {
    namespace detail {
        inline bool finite_box(const Box &box) noexcept {
            return is_usable(box) && std::isfinite(box.x + box.w) && std::isfinite(box.y + box.h);
        }

        template <class Port>
        bool current_output_matches(Port &port, const Observation &observation) {
            const auto facts = port.monitor_facts(observation.monitor);
            return facts && facts->monitor == observation.monitor &&
                   facts->scale == observation.scale && same_box(facts->screen, observation.screen);
        }
#ifdef HYPRIMATE_DIAGNOSTICS
        inline bool liquid_timing_trace_enabled() {
            static const bool enabled = std::getenv("HYPRIMATE_LIQUID_TIMING_TRACE") != nullptr;
            return enabled;
        }
#endif
    }  // namespace detail

    template <class Port, class... Styles>
    template <class Function>
    bool CWindowAnimations<Port, StyleList<Styles...>>::visit(Handle handle, Function &&function) {
        bool found = false;
        (
            [&] {
                if (handle.style != Styles::KIND) {
                    return;
                }
                auto &resources = m_resources.template get<Styles>();
                auto *slot = resources.animations.get({handle.index, handle.generation});
                if (slot != nullptr) {
                    std::forward<Function>(function).template operator()<Styles>(*slot, resources);
                    found = true;
                }
            }(),
            ...);
        return found;
    }

    template <class Port, class... Styles>
    template <class Function>
    bool CWindowAnimations<Port, StyleList<Styles...>>::visit(
        Handle handle, Function &&function) const {
        bool found = false;
        (
            [&] {
                if (handle.style != Styles::KIND) {
                    return;
                }
                const auto &resources = m_resources.template get<Styles>();
                const auto *slot = resources.animations.get({handle.index, handle.generation});
                if (slot != nullptr) {
                    std::forward<Function>(function).template operator()<Styles>(*slot, resources);
                    found = true;
                }
            }(),
            ...);
        return found;
    }
    template <class Port, class... Styles>
    template <class Function>
    bool CWindowAnimations<Port, StyleList<Styles...>>::selected(
        config::Style kind, Function &&function) {
        bool found = false;
        (
            [&] {
                if (kind == Styles::KIND) {
                    std::forward<Function>(function).template operator()<Styles>(
                        m_resources.template get<Styles>());
                    found = true;
                }
            }(),
            ...);
        return found;
    }

    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::supports_output_geometry_changes(
        Handle handle) const {
        bool result = false;
        visit(handle, [&]<class Style>(const auto &, const auto &) {
            if constexpr (requires { Style::SUPPORTS_OUTPUT_GEOMETRY_CHANGES; })
                result = Style::SUPPORTS_OUTPUT_GEOMETRY_CHANGES;
        });
        return result;
    }
    template <class Port, class... Styles>
    auto CWindowAnimations<Port, StyleList<Styles...>>::tracked(WindowId window_id) -> Tracked * {
        return m_tracked.find(window_id);
    }
    template <class Port, class... Styles>
    auto CWindowAnimations<Port, StyleList<Styles...>>::tracked(WindowId window_id) const
        -> const Tracked * {
        return m_tracked.find(window_id);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::abort_capture(Handle handle) {
        if (const auto *entry = record(handle); entry && entry->is_pending())
            end(handle, End::Interrupted);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::track(Port::WindowRef window) {
        const auto ticket = callback_ticket();
        const auto WINDOW_ID = m_port.identity(window);
        if (!ticket.valid()) return;
        m_tracked.admit(Tracked{.window = std::move(window),
            .id = WINDOW_ID,
            .previous = std::nullopt,
            .handle = std::nullopt});
    }
    template <class Port, class... Styles>
    std::optional<Handle> CWindowAnimations<Port, StyleList<Styles...>>::acquire(
        Tracked &tracked_window,
        const Observation &observation,
        std::uint64_t seed,
        config::Style kind) {
        const auto origin = tracked_window.id;
        const auto incarnation = tracked_window.incarnation;
        const auto monitor = observation.monitor;
        const auto workspace = observation.workspace;
        const auto revision = m_configure_revision;
        const auto ticket = callback_ticket();
        const auto available_owner = [&]() -> Tracked * {
            if (!ticket.valid() || m_configure_revision != revision) return nullptr;
            auto *owner = m_tracked.find(origin, incarnation);
            return owner && !owner->handle ? owner : nullptr;
        };
        std::optional<Handle> result;
        selected(kind, [&]<class Style>(auto &resources) {
            const perf::CpuScope PROFILE{profile_key(Style::KIND), perf::Phase::Setup};
            WindowStylePreparation<Style, Port, std::remove_reference_t<decltype(resources)>>
                prepared{m_port, resources, ticket, seed};
            if (!available_owner()) return;
            prepared.acquire_visuals();
            auto *owner = available_owner();
            if (!owner) return;
            constexpr bool TRACKS_PUBLICATION = requires(typename Style::State &state) {
                Style::invalidate_mapped_publication(state, resources);
            };
            constexpr bool PUBLIC_MAPPED_ONLY = [] {
                if constexpr (requires { Style::PUBLIC_MAPPED_ONLY; }) return Style::PUBLIC_MAPPED_ONLY;
                return false;
            }();
            constexpr bool ALLOWS_MAPPED_BLUR = [] {
                if constexpr (requires { Style::DRAWS_MAPPED_UNDER_BLUR; })
                    return Style::DRAWS_MAPPED_UNDER_BLUR;
                return true;
            }();
            constexpr bool PRESERVE_ON_RELOAD = [] {
                if constexpr (requires { Style::PRESERVE_ON_RELOAD; }) return Style::PRESERVE_ON_RELOAD;
                return false;
            }();
            const auto handle = prepared.handle();
            m_core.admit(Record{.origin = origin,
                .monitor = monitor, .workspace = workspace,
                .continuation_event_seed = seed, .handle = handle,
                .phase = MappedPhase{.tracks_mapped_publication = TRACKS_PUBLICATION,
                    .public_mapped_only = PUBLIC_MAPPED_ONLY,
                    .allows_mapped_blur = ALLOWS_MAPPED_BLUR},
                .preserve_on_reload = PRESERVE_ON_RELOAD,
                .fixed_close_placement = static_cast<bool>(Style::FIXED_CLOSE_PLACEMENT)});
            owner->handle = handle;
            owner->interrupted_drawn_open.reset();
            prepared.publish();
            result = handle;
        });
        return result;
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::end(Handle handle, End why) {
        m_core.retire(handle, why, m_warps.active(), [&](const Record &item, End reason) {
            finish_retirement(item, reason);
        });
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::finish_retirement(
        const Record &ITEM, End why) {
        const auto handle = ITEM.handle;
        const auto ORIGIN = ITEM.origin;
        const auto MONITOR = ITEM.monitor;
        const auto FADEOUT = ITEM.fadeout();
        const bool MAPPED = ITEM.is_mapped();
        const bool OWNED = ITEM.is_owned();
        const bool PUBLIC_OWNED = OWNED && ITEM.closing().public_close_only;
        const bool UNBOUND_OWNED = ITEM.is_pending() && ITEM.pending().owns();
        const perf::OutsideOutputScope RETIRE{MONITOR, "retire"};
        // Remember the first cleanup failure and keep retiring this record:
        // a throwing port/style step must not skip the remaining steps
        // (end_style, suppression, visual release) for it.
        std::exception_ptr retirement_failure;
        const auto attempt = [&](auto &&operation) {
            try {
                operation();
            } catch (...) {
                if (!retirement_failure) retirement_failure = std::current_exception();
            }
        };
        if (why == End::Interrupted) {
            if constexpr (InterruptsContinuation<Port, Handle>)
                attempt([&] { m_port.interrupt_continuation(handle); });
        }
#ifdef HYPRIMATE_DIAGNOSTICS
        if (smoke_evidence::enabled() && ITEM.window_lifecycle) {
            std::fprintf(stderr,
                "[hyprimate] smoke-evidence end window=%llu handle=%u:%u monitor=%llu fadeout=%llu "
                "life=%u ownership=%u why=%u\n",
                static_cast<unsigned long long>(ORIGIN),
                handle.index,
                handle.generation,
                static_cast<unsigned long long>(MONITOR),
                static_cast<unsigned long long>(FADEOUT),
                static_cast<unsigned>(ITEM.phase.index()),
                static_cast<unsigned>(MAPPED                   ? CloseStart::Declined
                                      : OWNED || UNBOUND_OWNED ? CloseStart::Owned
                                                               : CloseStart::Native),
                static_cast<unsigned>(why));
        }
#endif
        const bool BLANK_OPEN = ITEM.blank_open();
        if (is_usable(ITEM.footprint)) {
            attempt([&] { detail::damage_box(m_port, ITEM.footprint, ITEM.window_lifecycle); });
        }
        if (ITEM.is_dying() && is_usable(ITEM.dying().native_blur_footprint)) {
            attempt([&] {
                detail::damage_box(m_port, ITEM.dying().native_blur_footprint, ITEM.window_lifecycle);
            });
        }
        if (PUBLIC_OWNED && (why == End::Interrupted || !is_usable(ITEM.footprint))) {
            const auto &screen = ITEM.closing().place.screen;
            const auto &source = ITEM.source_device;
            const auto SCALE = ITEM.captured_scale;
            const Box NATIVE{screen.x + source.x / SCALE,
                screen.y + source.y / SCALE,
                source.w / SCALE,
                source.h / SCALE};
            if (is_usable(NATIVE)) {
                attempt([&] { detail::damage_box(m_port, NATIVE, ITEM.window_lifecycle); });
            }
        }
        if (auto *window = tracked(ORIGIN); window != nullptr && window->handle == handle) {
            const auto native = m_tracked.borrow(*window, callback_ticket());
            bool drawn_open = false;
            if constexpr (SupportsDrawnWorkerClose<Port>) {
                attempt([&] {
                    if (MAPPED && m_port.supports_drawn_worker_close() &&
                        native.reborrow_for_cleanup(m_tracked, handle)) {
                        visit(handle, [&]<class Style>(auto &slot, auto &) {
                            if constexpr (requires { Style::uses_drawn_open_close(slot.state); })
                                drawn_open = Style::uses_drawn_open_close(slot.state);
                        });
                    }
                });
            }
            if (auto *owner = native.reborrow_for_cleanup(m_tracked, handle)) {
                if (drawn_open)
                    owner->interrupted_drawn_open = why == End::Interrupted
                        ? std::optional{handle.style} : std::nullopt;
                owner->handle.reset();
                owner->admission.clear_exclusive();
                attempt([&] { release_drive(*owner); });
                if (!native.ticket().alive()) return;
                // A nested callback may have installed a new generation.
                const auto *current = tracked(ORIGIN);
                if (!current || (current->incarnation == native.incarnation() && !current->handle))
                    attempt([&] { detach_transformer(native.reference(), handle); });
            }
        }
        const bool deferred = m_core.defer_draw_retirement(handle, why);
        if (!deferred) attempt([&] { end_style(handle, why); });
        attempt([&] {
            if (OWNED && why == End::Completed && FADEOUT != 0 &&
                !ITEM.owned().defer_native_suppression) {
                auto facts = m_port.fadeout_facts(FADEOUT);
                if (facts && facts->alive &&
                    (!PUBLIC_OWNED || (!facts->no_screen_share && m_port.session_unlocked()))) {
                    m_core.add_tombstone(FADEOUT, BLANK_OPEN);
                } else {
                    m_port.suppress_native(FADEOUT, false);
                }
            } else if (FADEOUT != 0 && (OWNED || UNBOUND_OWNED)) {
                m_port.suppress_native(FADEOUT, false);
            }
        });
        if (!deferred) {
            attempt([&] { m_port.release_visuals(handle); });
        }
        attempt([&] { m_port.recheck_scanout(MONITOR); });
#ifdef HYPRIMATE_DIAGNOSTICS
        if (detail::liquid_timing_trace_enabled()) {
            const auto MONOTONIC_NS = std::chrono::duration_cast<std::chrono::nanoseconds>(
                Clock::now().time_since_epoch())
                                          .count();
            std::fprintf(stderr,
                "liquid-bench-end style=%u monitor=%llu handle=%u:%u phase=%s monotonic_ns=%lld\n",
                static_cast<unsigned>(handle.style),
                static_cast<unsigned long long>(MONITOR),
                handle.index,
                handle.generation,
                MAPPED ? "mapped" : "close",
                static_cast<long long>(MONOTONIC_NS));
        }
#endif
        if (retirement_failure) std::rethrow_exception(retirement_failure);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::end_style(Handle handle, End why) {
        visit(handle, [&]<class Style>(auto &slot, auto &resources) {
            Style::end(slot.state, resources, why);
            resources.animations.erase({handle.index, handle.generation});
        });
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::configure(const Policy &requested) {
        Policy policy = requested;
        if (policy.movement && !policy.move_style) {
            // Selected styles may opt their default Move event into this policy.
            (
                [&] {
                    if constexpr (requires { Styles::DEFAULT_MAPPED_MOVE; }) {
                        if (policy.style == Styles::KIND && Styles::DEFAULT_MAPPED_MOVE)
                            policy.move_style = policy.style;
                    }
                }(),
                ...);
        }
        const auto REVISION = ++m_configure_revision;
        // Snapshot each screen capability before port callbacks can mutate the frame list.
        const bool STOP_SCREENS = !policy.enabled || policy.inert ||
                                  !(policy.opening || policy.movement || policy.closing);
        const std::array<std::vector<MonitorId>, sizeof...(Styles)> screen_outputs{
            (STOP_SCREENS ? active_screen_outputs<Styles>() : std::vector<MonitorId>{})...};
        const bool STOP_CAPTURE = !policy.enabled || policy.inert || !policy.close_available;
        const bool STOP_CLOSES = STOP_CAPTURE || !policy.closing;
        const auto ending = m_core.reconfigure_handles(m_policy, policy);
        m_policy = policy;
        for (const auto ENDING_HANDLE : ending) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (const auto *entry = record(ENDING_HANDLE); smoke_evidence::lifecycle_enabled() &&
                                                           entry && entry->window_lifecycle &&
                                                           !entry->is_mapped())
                std::fprintf(stderr,
                    "[hyprimate] smoke-lifecycle terminal branch=policy-reconfigure window=%llu "
                    "handle=%u:%u monitor=%llu fadeout=%llu frame=0\n",
                    static_cast<unsigned long long>(entry->origin),
                    ENDING_HANDLE.index,
                    ENDING_HANDLE.generation,
                    static_cast<unsigned long long>(entry->monitor),
                    static_cast<unsigned long long>(entry->fadeout()));
#endif
            end(ENDING_HANDLE, End::Interrupted);
        }
        if (m_configure_revision != REVISION) return;
        if (STOP_CLOSES) {
            m_core.clear_tombstones(true, [&](std::uint64_t fadeout) {
                m_port.suppress_native(fadeout, false);
                return m_configure_revision == REVISION;
            });
            if (m_configure_revision != REVISION) return;
        }
        std::size_t screen_index = 0;
        (
            [&] {
                const auto &outputs = screen_outputs[screen_index++];
                if (m_configure_revision != REVISION) return;
                if constexpr (ScreenTicks<Styles, typename Styles::Resources>) {
                    const bool RETAINED = m_core.has_retained_style(Styles::KIND);
                    auto &resources = m_resources.template get<Styles>();
                    const bool SCREEN_ACTIVE = m_core.screen_active([&](MonitorId output) {
                        return Styles::Screen::needs_frame(resources, output);
                    });
                    ScreenFacts facts{};
                    facts.enabled = policy.enabled && !policy.inert &&
                                    (policy.opening || policy.movement || policy.closing) &&
                                    (policy.style == Styles::KIND || RETAINED || SCREEN_ACTIVE);
                    if (!facts.enabled) {
                        for (const auto MONITOR : outputs) {
                            const auto monitor_facts = m_port.monitor_facts(MONITOR);
                            if (m_configure_revision != REVISION) return;
                            if (monitor_facts) {
                                m_port.damage(monitor_facts->screen);
                                if (m_configure_revision != REVISION) return;
                            }
                            m_port.schedule(MONITOR);
                            if (m_configure_revision != REVISION) return;
                        }
                    }
                    const perf::CpuScope PROFILE{profile_key(Styles::KIND), perf::Phase::Update};
                    Styles::Screen::tick(resources, facts);
                    if (!facts.enabled) {
                        for (const auto MONITOR : outputs) {
                            // Reconcile every cleared output even if scanout reconfigures.
                            m_port.recheck_scanout(MONITOR);
                        }
                    }
                }
            }(),
            ...);
    }
    template <class Port, class... Styles>
    template <class Style>
    void CWindowAnimations<Port, StyleList<Styles...>>::update_settings(
        const Style::Settings &settings) {
        const perf::CpuScope PROFILE{profile_key(Style::KIND), perf::Phase::Setup};
        m_resources.template get<Style>().update(settings, Style::prepare_settings);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::unmap(WindowId window_id) {
        auto *window = tracked(window_id);
        if (!window) return;
        const auto ticket = callback_ticket();
        const auto incarnation = window->incarnation;
        if (window->handle) {
            const auto *entry = record(*window->handle);
            if (entry != nullptr && entry->is_mapped()) {
                end(entry->handle, End::Interrupted);
            }
        }
        if (!ticket.valid()) return;
        window = m_tracked.find(window_id, incarnation);
        if (!window) return;
        if (m_warps.active() && window->handle && !record(*window->handle))
            window->expired = true;
        if (window->handle) return;
        m_port.forget_window_reference(window_id);
        if (!ticket.valid()) return;
        m_tracked.forget(window_id, incarnation);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::destroyed(WindowId window_id) {
        unmap(window_id);
    }

    template <class Port, class... Styles>
    template <class Style>
    void CWindowAnimations<Port, StyleList<Styles...>>::tick_screen(
        ScreenFacts &facts, MonitorId monitor) {
        if constexpr (ScreenTicks<Style, typename Style::Resources>) {
            const bool RETAINED = m_core.has_retained_style(Style::KIND);
            auto &resources = m_resources.template get<Style>();
            const bool NEEDED_BEFORE = Style::Screen::needs_frame(resources, monitor);
            facts.enabled = m_policy.enabled && !m_policy.inert &&
                            (m_policy.opening || m_policy.movement || m_policy.closing) &&
                            (m_policy.style == Style::KIND || RETAINED || NEEDED_BEFORE);
            const perf::CpuScope PROFILE{profile_key(Style::KIND), perf::Phase::Update};
            Style::Screen::tick(resources, facts);
            const bool NEEDED_AFTER = Style::Screen::needs_frame(resources, monitor);
            if (NEEDED_BEFORE || NEEDED_AFTER) {
                m_port.damage(facts.screen);
            }
            if (NEEDED_BEFORE != NEEDED_AFTER) {
                m_port.recheck_scanout(monitor);
            }
            if (NEEDED_AFTER) {
                m_port.schedule(monitor);
            }
        }
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::tick_screens(const FrameStamp &stamp) {
        if (m_core.screen_frame_seen(stamp.monitor, stamp.frame)) return;
        if (auto facts = m_port.monitor_facts(stamp.monitor)) {
            facts->now = stamp.now;
            facts->frame = stamp.frame;
            (tick_screen<Styles>(*facts, stamp.monitor), ...);
        }
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::usable_observation(
        Tracked &initial_window, const std::optional<Observation> &observation) {
        auto *window = &initial_window;
        if (!observation) {
            const auto id = window->id;
            const auto incarnation = window->incarnation;
            const auto ref = window->window;
            const auto ticket = callback_ticket();
            const bool expired = !m_port.window_alive(ref);
            if (!ticket.valid()) return false;
            window = tracked(id);
            if (!window || window->incarnation != incarnation) return false;
            window->expired = expired;
        } else {
            window->expired = false;
        }
        if (!observation && !window->expired) {
            if (window->handle) {
                if (auto *entry = record(*window->handle); entry != nullptr && entry->is_mapped()) {
                    entry->stepped = false;
                    entry->stall_count = 0;
                }
            }
            window->previous.reset();
            return false;
        }
        bool hidden_tail = false;
        if (observation && observation->hidden && !observation->workspace_visible &&
            m_policy.workspace_movement && !observation->pinned && window->handle) {
            const auto *entry = record(*window->handle);
            hidden_tail = entry != nullptr && entry->is_mapped() && entry->current.tail;
        }
        if (!observation || !observation->mapped || observation->fullscreen ||
            (observation->hidden && !hidden_tail) || !is_usable(observation->body) ||
            !is_usable(observation->capture)) {
            const auto ID = window->id;
            const auto INCARNATION = window->incarnation;
            if (window->handle) {
                const auto *entry = record(*window->handle);
                if (entry != nullptr && entry->is_mapped()) {
                    end(entry->handle, End::Interrupted);
                }
            }
            if (auto *current = tracked(ID);
                current != nullptr && current->incarnation == INCARNATION) {
                current->previous.reset();
            }
            return false;
        }
        return true;
    }
    template <class Port, class... Styles>
    std::optional<Observation> CWindowAnimations<Port, StyleList<Styles...>>::sample_window(
        Tracked &initial_window, const FrameStamp &stamp) {
        auto *window = &initial_window;
        const auto native = m_tracked.borrow(initial_window, callback_ticket());
        const auto &WINDOW = native.reference();
        const auto expected_handle = window->handle;
        const auto reborrow = [&] {
            window = native.reborrow(m_tracked);
            return window != nullptr;
        };
        auto observation = m_port.observe(WINDOW);
        if (!reborrow() || window->handle != expected_handle) return std::nullopt;
        auto *entry = window->handle ? record(*window->handle) : nullptr;
        if (entry && entry->is_mapped() && entry->window_lifecycle) {
            if (!observation) {
                if (entry->monitor == stamp.monitor) {
                    if (entry->mapped().mapped_motion)
                        window->admission.reject(entry->mapped().mapped_motion);
                    end(entry->handle, End::Interrupted);
                    if (reborrow()) (void)usable_observation(*window, observation);
                }
                return std::nullopt;
            }
            if (observation->monitor != stamp.monitor) {
                if (entry->monitor == stamp.monitor) {
                    if (supports_output_geometry_changes(entry->handle)) {
                        const auto handle = entry->handle;
                        const auto footprint = entry->footprint;
                        const auto old_monitor = entry->monitor;
                        if (public_mapped_source_allowed(*window, *observation) &&
                            detail::current_output_matches(m_port, *observation)) {
                            if (is_usable(footprint)) detail::damage_box(m_port, footprint, true);
                            m_port.schedule(old_monitor);
                            m_port.schedule(observation->monitor);
                            m_port.recheck_scanout(old_monitor);
                            m_port.recheck_scanout(observation->monitor);
                        } else {
                            end(handle, End::Interrupted);
                        }
                    } else if (entry->current.publish_projected_work) {
                        fail_mapped_lifecycle(entry->handle, entry->monitor);
                    }
                }
                return std::nullopt;
            }
        }
        if (!reborrow() || !usable_observation(*window, observation) || !observation || !reborrow())
            return std::nullopt;
        if (observation->monitor != stamp.monitor || window->handle != expected_handle)
            return std::nullopt;
        entry = expected_handle ? record(*expected_handle) : nullptr;
        if (expected_handle) {
            if (!entry) return std::nullopt;
            switch (m_core.sample_mapped(*entry, stamp)) {
                case WindowAnimationCore::MappedSample::Skip:
                    return std::nullopt;
                case WindowAnimationCore::MappedSample::Migrated:
                    window->previous = *observation;
                    break;
                case WindowAnimationCore::MappedSample::Ready:
                    break;
            }
        }
        return observation;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::public_mapped_source_allowed(
        const Tracked &window, const Observation &observation) const {
        return observation.window == window.id && observation.mapped && !observation.hidden &&
               observation.workspace_visible && !observation.no_screen_share &&
               m_port.tail_source_allowed(window.window, window.id, true);
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::open_interpolation(
        const Tracked &window, const Observation &observation, const Motion &motion) const {
        // Native open interpolation is not a move/resize request. A grab,
        // workspace shift, or retarget can still take over in this very sample.
        return WindowMappedAdmission::open_interpolation(window.admission.exclusive_open_goal, window.admission.native_open_goal, observation.animating_in, window.admission.opening_seen, observation.goal_body, observation.layout_animated, window.previous.has_value(), window.previous && window.previous->layout_animated, motion.workspace_shifted);
    }
    template <class Port, class... Styles>
    std::optional<MotionKind> CWindowAnimations<Port, StyleList<Styles...>>::motion_kind(
        const Tracked &window,
        const Observation &observation,
        const std::optional<Motion> &motion) const {
        if (!m_policy.enabled || m_policy.inert || !m_policy.movement) return std::nullopt;
        if (observation.resize_held) return MotionKind::Resize;
        if (observation.held) return MotionKind::Move;
        if (!motion || open_interpolation(window, observation, *motion)) return std::nullopt;
        if (motion->resized) return MotionKind::Resize;
        if (motion->translated) return MotionKind::Move;
        return std::nullopt;
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::frame(const FrameStamp &stamp) {
        // A render callback reached from a native geometry update must not
        // drive another window while the native animation manager is in use.
        if (m_warps.active()) return;
        const auto ticket = callback_ticket();
        tick_screens(stamp);
        if (!ticket.valid()) return;
        m_tracked.for_each_existing(ticket, [&](Tracked &window) { frame_mapped(window, stamp); });
        if (!ticket.valid()) return;
        for_each_entry_reverse([&](Record &entry) { frame_dying(entry, stamp); });
        while (ticket.valid()) {
            const auto expired = m_tracked.take_expired();
            if (!expired) break;
            m_port.forget_window_reference(*expired);
        }
    }

    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::active(Handle handle) const {
        return record(handle) != nullptr &&
               visit(handle, []<class Style>(const auto &, const auto &) {});
    }
    template <class Port, class... Styles>
    std::optional<Frame> CWindowAnimations<Port, StyleList<Styles...>>::view(Handle handle) const {
        const auto *entry = record(handle);
        if (entry == nullptr || !active(handle)) {
            return std::nullopt;
        }
        return entry->current;
    }
    template <class Port, class... Styles>
    std::optional<Frame> CWindowAnimations<Port, StyleList<Styles...>>::mapped_view(
        Handle handle) const {
        const auto *entry = record(handle);
        return entry != nullptr && entry->is_mapped() ? view(handle) : std::nullopt;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::needs_frame(MonitorId monitor) const {
        if (m_core.needs_frame(monitor)) return true;
        return (screen_needs_frame<Styles>(monitor) || ...);
    }
    template <class Port, class... Styles>
    template <class Style>
    bool CWindowAnimations<Port, StyleList<Styles...>>::screen_needs_frame(
        MonitorId monitor) const {
        if constexpr (ScreenNeedsFrame<Style, typename Style::Resources>) {
            return Style::Screen::needs_frame(m_resources.template get<Style>(), monitor);
        }
        return false;
    }
    template <class Port, class... Styles>
    template <class Style>
    std::vector<MonitorId> CWindowAnimations<Port, StyleList<Styles...>>::active_screen_outputs()
        const {
        std::vector<MonitorId> outputs;
        if constexpr (ScreenNeedsFrame<Style, typename Style::Resources>) {
            for (std::size_t index = 0; index < m_core.screen_frame_count(); ++index) {
                const auto monitor = m_core.screen_monitor_at(index);
                if (screen_needs_frame<Style>(monitor)) outputs.push_back(monitor);
            }
        }
        return outputs;
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::monitor_changed(MonitorId monitor) {
        ++m_continuation_revision;
        if (needs_frame(monitor)) {
            if (const auto facts = m_port.monitor_facts(monitor)) {
                m_port.damage(facts->screen);
            }
            m_port.schedule(monitor);
        }
        for_each_entry_reverse([&](const Record &entry) {
            if (entry.monitor == monitor && !entry.is_mapped()) {
#ifdef HYPRIMATE_DIAGNOSTICS
                if (smoke_evidence::lifecycle_enabled() && entry.window_lifecycle)
                    std::fprintf(stderr,
                        "[hyprimate] smoke-lifecycle terminal branch=monitor-changed window=%llu "
                        "handle=%u:%u monitor=%llu fadeout=%llu frame=0\n",
                        static_cast<unsigned long long>(entry.origin),
                        entry.handle.index,
                        entry.handle.generation,
                        static_cast<unsigned long long>(entry.monitor),
                        static_cast<unsigned long long>(entry.fadeout()));
#endif
                end(entry.handle, End::Interrupted);
            }
        });
        (
            [&] {
                if constexpr (ScreenClears<Styles, typename Styles::Resources>) {
                    Styles::Screen::clear(
                        m_resources.template get<Styles>(), std::optional<MonitorId>{monitor});
                }
            }(),
            ...);
        m_core.clear_screen_frame(monitor);
        m_port.recheck_scanout(monitor);
    }

    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::monitor_removed(MonitorId monitor) {
        monitor_changed(monitor);
        for_each_entry_reverse([&](const Record &entry) {
            if (!entry.is_mapped() || entry.monitor != monitor ||
                !supports_output_geometry_changes(entry.handle))
                return;
            const auto handle = entry.handle;
            const auto id = entry.origin;
            const auto footprint = entry.footprint;
            const auto *window = tracked(id);
            if (!window) {
                end(handle, End::Interrupted);
                return;
            }
            const auto incarnation = window->incarnation;
            const auto observation = m_port.observe(window->window);
            window = tracked(id);
            if (!window || window->incarnation != incarnation || window->handle != handle ||
                !mapped_record(handle))
                return;
            if (observation && observation->monitor != monitor &&
                public_mapped_source_allowed(*window, *observation) &&
                detail::current_output_matches(m_port, *observation)) {
                if (is_usable(footprint)) detail::damage_box(m_port, footprint, true);
                m_port.schedule(monitor);
                m_port.schedule(observation->monitor);
                m_port.recheck_scanout(monitor);
                m_port.recheck_scanout(observation->monitor);
            } else {
                end(handle, End::Interrupted);
            }
        });
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::detach_transformers() {
        std::exception_ptr first_failure;
        m_tracked.for_each_existing(callback_ticket(), [&](const Tracked &window) {
            if (window.handle) {
                const auto ref = window.window;
                try {
                    detach_transformer(ref, *window.handle);
                } catch (...) {
                    if (!first_failure) first_failure = std::current_exception();
                }
            }
        });
        if (first_failure) std::rethrow_exception(first_failure);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::end_all() {
        reset(false);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::reset(bool preserve_pinned) {
        ++m_continuation_revision;
        const bool HAS_PINNED = preserve_pinned && m_core.has_pinned_record();
        if (!HAS_PINNED) {
            m_callbacks.invalidate();
        }
        const auto ticket = callback_ticket();
        // Attempt every monitor/record/clear step below even if an earlier
        // port/style step throws; the first failure is rethrown at the end.
        // (A dead ticket means this owner is being destroyed mid-callback:
        // touching members after that would be unsafe, so those checks stay.)
        std::exception_ptr first_failure;
        const auto attempt = [&](auto &&operation) {
            try {
                operation();
            } catch (...) {
                if (!first_failure) first_failure = std::current_exception();
            }
        };
        for (std::size_t index = 0; index < m_core.screen_frame_count(); ++index) {
            if (index >= m_core.screen_frame_count()) break;
            const auto monitor = m_core.screen_monitor_at(index);
            if (!needs_frame(monitor)) continue;
            attempt([&] {
                if (const auto facts = m_port.monitor_facts(monitor)) {
                    if (!ticket.alive()) return;
                    m_port.damage(facts->screen);
                }
                if (!ticket.alive()) return;
                m_port.schedule(monitor);
            });
            if (!ticket.alive()) return;
        }
        for_each_entry_reverse([&](const Record &entry) {
            if (!preserve_pinned || !entry.preserve_on_reload) {
#ifdef HYPRIMATE_DIAGNOSTICS
                if (smoke_evidence::lifecycle_enabled() && entry.window_lifecycle &&
                    !entry.is_mapped())
                    std::fprintf(stderr,
                        "[hyprimate] smoke-lifecycle terminal branch=stop-cleanup window=%llu "
                        "handle=%u:%u monitor=%llu fadeout=%llu frame=0\n",
                        static_cast<unsigned long long>(entry.origin),
                        entry.handle.index,
                        entry.handle.generation,
                        static_cast<unsigned long long>(entry.monitor),
                        static_cast<unsigned long long>(entry.fadeout()));
#endif
                attempt([&] { end(entry.handle, End::Interrupted); });
            }
        });
        if (!ticket.alive()) return;
        // Completed owned closes still hide the native fade. A config reload
        // cannot resurrect one; only native completion or an explicit stop can.
        if (!preserve_pinned) {
            attempt([&] {
                m_core.clear_tombstones(false, [&](std::uint64_t fadeout) {
                    m_port.suppress_native(fadeout, false);
                    return ticket.alive();
                });
            });
            if (!ticket.alive()) return;
        }
        (
            [&] {
                if constexpr (ScreenClears<Styles, typename Styles::Resources>) {
                    attempt([&] {
                        Styles::Screen::clear(m_resources.template get<Styles>(), std::nullopt);
                    });
                }
            }(),
            ...);
        m_core.clear_screen_frames();
        if (first_failure) std::rethrow_exception(first_failure);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::reload() {
        std::vector<MonitorId> outputs;
        for (std::size_t index = 0; index < m_core.screen_frame_count(); ++index) {
            const auto monitor = m_core.screen_monitor_at(index);
            if ((screen_needs_frame<Styles>(monitor) || ...)) outputs.push_back(monitor);
        }
        reset(true);
        const auto ticket = callback_ticket();
        for (const auto MONITOR : outputs) {
            m_port.recheck_scanout(MONITOR);
            if (!ticket.valid()) return;
        }
        m_tracked.for_each_existing(ticket, [&](const Tracked &window) {
            if (window.handle) return;
            const auto id = window.id;
            const auto incarnation = window.incarnation;
            const auto ref = window.window;
            auto previous = m_port.observe(ref);
            if (!ticket.valid()) return;
            auto *current = m_tracked.find(id, incarnation);
            if (!current || current->handle) return;
            current->previous = std::move(previous);
            current->previous_sample = {};
            current->admission.reset_for_reload(current->previous);
            current->workspace_movement = m_policy.workspace_movement && current->previous &&
                                          !current->previous->pinned;
        });
    }
}  // namespace hyprimate::animation
