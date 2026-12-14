#pragma once

#include <algorithm>
#include <cmath>
#include <utility>

#include "WindowTracker.hpp"
#include "Profiling.hpp"
#include "perf/Diagnostics.hpp"
#include "WindowAnimationClock.hpp"
#include "WindowAnimationGeometry.hpp"
#include "diagnostics/SmokeEvidence.hpp"

namespace hyprimate::animation {
    namespace detail {
        inline bool same_box(const Box &lhs, const Box &rhs) {
            return lhs.x == rhs.x && lhs.y == rhs.y && lhs.w == rhs.w && lhs.h == rhs.h;
        }
        inline bool finite_box(const Box &box) noexcept {
            return is_usable(box) && std::isfinite(box.x + box.w) && std::isfinite(box.y + box.h);
        }

        inline bool same_observation(const Observation &lhs, const Observation &rhs) noexcept {
            return lhs.window == rhs.window && lhs.monitor == rhs.monitor && lhs.workspace == rhs.workspace &&
                same_box(lhs.body, rhs.body) && same_box(lhs.capture, rhs.capture) &&
                same_box(lhs.goal_body, rhs.goal_body) && same_box(lhs.screen, rhs.screen) &&
                same_box(lhs.work_area, rhs.work_area) &&
                lhs.workspace_offset.x == rhs.workspace_offset.x &&
                lhs.workspace_offset.y == rhs.workspace_offset.y &&
                lhs.floating_offset.x == rhs.floating_offset.x &&
                lhs.floating_offset.y == rhs.floating_offset.y && lhs.scale == rhs.scale &&
                lhs.mapped == rhs.mapped && lhs.fullscreen == rhs.fullscreen &&
                lhs.hidden == rhs.hidden && lhs.floating == rhs.floating &&
                lhs.animating_in == rhs.animating_in && lhs.layout_animated == rhs.layout_animated &&
                lhs.held == rhs.held && lhs.workspace_visible == rhs.workspace_visible &&
                lhs.workspace_moving == rhs.workspace_moving && lhs.pinned == rhs.pinned &&
                lhs.no_screen_share == rhs.no_screen_share && lhs.resize_held == rhs.resize_held;
        }

        inline Box translated(Box box, Vec2 offset) {
            box.x += offset.x;
            box.y += offset.y;
            return box;
        }

        template <class Port>
        bool current_output_matches(Port &port, const Observation &observation) {
            const auto facts = port.monitor_facts(observation.monitor);
            return facts && facts->monitor == observation.monitor && facts->scale == observation.scale &&
                same_box(facts->screen, observation.screen);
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
    bool CWindowAnimations<Port, StyleList<Styles...>>::selected(config::Style kind, Function &&function) {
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
    bool CWindowAnimations<Port, StyleList<Styles...>>::supports_output_geometry_changes(Handle handle) const {
        bool result = false;
        visit(handle, [&]<class Style>(const auto &, const auto &) {
            if constexpr (requires { Style::SUPPORTS_OUTPUT_GEOMETRY_CHANGES; })
                result = Style::SUPPORTS_OUTPUT_GEOMETRY_CHANGES;
        });
        return result;
    }
    template <class Port, class... Styles>
    auto CWindowAnimations<Port, StyleList<Styles...>>::tracked(WindowId window_id) -> Tracked * {
        const auto ITER = std::find_if(m_tracked.begin(),
            m_tracked.end(),
            [window_id](const auto &item) { return item.id == window_id; });
        return ITER == m_tracked.end() ? nullptr : &*ITER;
    }
    template <class Port, class... Styles>
    auto CWindowAnimations<Port, StyleList<Styles...>>::tracked(WindowId window_id) const
        -> const Tracked * {
        const auto ITER = std::find_if(m_tracked.begin(),
            m_tracked.end(),
            [window_id](const auto &item) { return item.id == window_id; });
        return ITER == m_tracked.end() ? nullptr : &*ITER;
    }
    template <class Port, class... Styles>
    auto CWindowAnimations<Port, StyleList<Styles...>>::record_including_ending(Handle handle) const
        -> const Record * {
        const auto item = std::ranges::find(m_entry_order, handle, &OrderedRecord::handle);
        return item == m_entry_order.end() ? nullptr : m_records.get(item->slot);
    }
    template <class Port, class... Styles>
    auto CWindowAnimations<Port, StyleList<Styles...>>::record(Handle handle) const
        -> const Record * {
        const auto *entry = record_including_ending(handle);
        return entry && !entry->ending ? entry : nullptr;
    }
    template <class Port, class... Styles>
    auto CWindowAnimations<Port, StyleList<Styles...>>::record(Handle handle) -> Record * {
        return const_cast<Record *>(std::as_const(*this).record(handle));
    }
    template <class Port, class... Styles>
    template <class Function>
    void CWindowAnimations<Port, StyleList<Styles...>>::for_each_entry_reverse(Function &&function) {
        const auto ticket = callback_ticket();
        std::size_t index = m_entry_order.size();
        while (index != 0) {
            const auto [serial, handle, slot] = m_entry_order[index - 1];
            auto &entry = *m_records.get(slot);
            if (!entry.ending) {
                function(entry);
                if (!ticket.alive()) return;
            }
            if (index <= m_entry_order.size() && m_entry_order[index - 1].serial == serial) {
                --index;
            } else {
                index = static_cast<std::size_t>(
                    std::ranges::lower_bound(m_entry_order, serial, {}, &OrderedRecord::serial) -
                    m_entry_order.begin());
            }
        }
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::track(Port::WindowRef window) {
        const auto WINDOW_ID = m_port.identity(window);
        if (WINDOW_ID == 0 || tracked(WINDOW_ID) != nullptr) {
            return;
        }
        m_tracked.push_back(Tracked{.window = std::move(window),
            .id = WINDOW_ID,
            .incarnation = ++m_next_incarnation,
            .previous = std::nullopt,
            .handle = std::nullopt,
            .opening_edge = std::nullopt});
    }
    template <class Port, class... Styles>
    std::optional<Handle> CWindowAnimations<Port, StyleList<Styles...>>::acquire(
        Tracked &tracked_window, const Observation &observation, std::uint64_t seed, config::Style kind) {
        const auto origin = tracked_window.id;
        const auto incarnation = tracked_window.incarnation;
        const auto ticket = callback_ticket();
        std::optional<Handle> result;
        selected(kind, [&]<class Style>(auto &resources) {
            const perf::CpuScope PROFILE{profile_key(Style::KIND), perf::Phase::Setup};
            const auto POOL_HANDLE = resources.animations.emplace(
                std::in_place, [&] { return Style::start(resources, seed); });
            const Handle ENTRY_HANDLE{Style::KIND, POOL_HANDLE.index, POOL_HANDLE.generation};
            const auto release = [&] {
                m_port.release_visuals(ENTRY_HANDLE);
                auto *slot = resources.animations.get(POOL_HANDLE);
                Style::end(slot->state, resources, End::Interrupted);
                resources.animations.erase(POOL_HANDLE);
            };
            Tracked *owner = nullptr;
            try {
                m_port.acquire_visuals(ENTRY_HANDLE);
                owner = ticket.valid() ? tracked(origin) : nullptr;
            } catch (...) {
                release();
                throw;
            }
            if (!owner || owner->incarnation != incarnation || owner->handle) {
                release();
                return;
            }
            try {
                const auto required = m_tombstones.size() + m_entry_order.size() + 1;
                if (required > m_tombstones.capacity()) {
                    m_tombstones.reserve(std::max(required, m_tombstones.capacity() * 2));
                }
                constexpr bool TRACKS_PUBLICATION = requires(typename Style::State &state) {
                    Style::invalidate_mapped_publication(state, resources);
                };
                constexpr bool PUBLIC_MAPPED_ONLY = [] {
                    if constexpr (requires { Style::PUBLIC_MAPPED_ONLY; }) {
                        return Style::PUBLIC_MAPPED_ONLY;
                    }
                    return false;
                }();
                constexpr bool ALLOWS_MAPPED_BLUR = [] {
                    if constexpr (requires { Style::DRAWS_MAPPED_UNDER_BLUR; }) {
                        return Style::DRAWS_MAPPED_UNDER_BLUR;
                    }
                    return true;
                }();
                constexpr bool PRESERVE_ON_RELOAD = [] {
                    if constexpr (requires { Style::PRESERVE_ON_RELOAD; }) {
                        return Style::PRESERVE_ON_RELOAD;
                    }
                    return false;
                }();
                const auto slot = m_records.emplace(Record{.origin = origin,
                    .monitor = observation.monitor,
                    .workspace = observation.workspace,
                    .last_step = {},
                    .pending_since = {},
                    .continuation_event_seed = seed,
                    .handle = ENTRY_HANDLE,
                    .tracks_mapped_publication = TRACKS_PUBLICATION,
                    .public_mapped_only = PUBLIC_MAPPED_ONLY,
                    .allows_mapped_blur = ALLOWS_MAPPED_BLUR,
                    .preserve_on_reload = PRESERVE_ON_RELOAD});
                try {
                    m_entry_order.push_back({++m_next_record, ENTRY_HANDLE, slot});
                } catch (...) {
                    m_records.erase(slot);
                    throw;
                }
            } catch (...) {
                release();
                throw;
            }
            owner->handle = ENTRY_HANDLE;
            owner->interrupted_drawn_open.reset();
            result = ENTRY_HANDLE;
        });
        return result;
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::end(Handle handle, End why) {
        auto *entry = record(handle);
        if (entry == nullptr) {
            return;
        }
        if (entry->life == Life::Mapped && m_warps != nullptr) {
            // Native animation callbacks share a manager across windows. Defer all
            // physical retirement, not only the window whose position is being written.
            entry->ending = true;
            entry->warp_end = why;
            return;
        }
        // Hide the handle before calling out; callbacks may end it again.
        entry->ending = true;
        const auto &ITEM = *entry;
        const auto ORIGIN = ITEM.origin;
        const auto MONITOR = ITEM.monitor;
        const auto FADEOUT = ITEM.fadeout;
        const auto OWNERSHIP = ITEM.ownership;
        const auto LIFE = ITEM.life;
        const bool PUBLIC_OWNED = ITEM.public_close_only && LIFE == Life::DyingOwned;
        const perf::OutsideOutputScope RETIRE{MONITOR, "retire"};
        if (why == End::Interrupted) {
            if constexpr (requires { m_port.interrupt_continuation(handle); })
                m_port.interrupt_continuation(handle);
        }
#ifdef HYPRIMATE_DIAGNOSTICS
        if (smoke_evidence::enabled() && ITEM.window_lifecycle) {
            std::fprintf(stderr, "[hyprimate] smoke-evidence end window=%llu handle=%u:%u monitor=%llu fadeout=%llu life=%u ownership=%u why=%u\n",
                static_cast<unsigned long long>(ORIGIN), handle.index, handle.generation,
                static_cast<unsigned long long>(MONITOR), static_cast<unsigned long long>(FADEOUT),
                static_cast<unsigned>(LIFE), static_cast<unsigned>(OWNERSHIP), static_cast<unsigned>(why));
        }
#endif
        const bool BLANK_OPEN = ITEM.blank_pending_close;
        if (is_usable(ITEM.footprint)) {
            detail::damage_box(m_port, ITEM.footprint, ITEM.window_lifecycle);
        }
        if (is_usable(ITEM.native_blur_footprint)) {
            detail::damage_box(m_port, ITEM.native_blur_footprint, ITEM.window_lifecycle);
        }
        if (PUBLIC_OWNED && (why == End::Interrupted || !is_usable(ITEM.footprint))) {
            const auto &screen = ITEM.close_place.screen;
            const auto &source = ITEM.source_device;
            const auto SCALE = ITEM.captured_scale;
            const Box NATIVE{screen.x + source.x / SCALE,
                screen.y + source.y / SCALE,
                source.w / SCALE,
                source.h / SCALE};
            if (is_usable(NATIVE)) {
                detail::damage_box(m_port, NATIVE, ITEM.window_lifecycle);
            }
        }
        if (auto *window = tracked(ORIGIN); window != nullptr && window->handle == handle) {
            if constexpr (requires { m_port.supports_drawn_worker_close(); }) {
                if (LIFE == Life::Mapped && m_port.supports_drawn_worker_close()) {
                    visit(handle, [&]<class Style>(auto &slot, auto &) {
                        if constexpr (requires { Style::uses_drawn_open_close(slot.state); }) {
                            if (Style::uses_drawn_open_close(slot.state))
                                window->interrupted_drawn_open = why == End::Interrupted
                                    ? std::optional{handle.style} : std::nullopt;
                        }
                    });
                }
            }
            const auto WINDOW = window->window;
            const auto INCARNATION = window->incarnation;
            window->handle.reset();
            window->exclusive_open_goal.reset();
            release_drive(*window);
            // A nested callback may have installed a new generation.
            window = tracked(ORIGIN);
            if (window == nullptr || (window->incarnation == INCARNATION && !window->handle)) {
                detach_transformer(WINDOW, handle);
            }
        }
        InFlightDraw *deferred = nullptr;
        for (auto *flight = m_draws; flight != nullptr; flight = flight->previous) {
            if (flight->handle == handle) {
                deferred = flight;
            }
        }
        if (deferred != nullptr) {
            deferred->deferred = why;
        } else {
            visit(handle, [&]<class Style>(auto &slot, auto &resources) {
                Style::end(slot.state, resources, why);
                resources.animations.erase({handle.index, handle.generation});
            });
        }
        if (LIFE == Life::DyingOwned && why == End::Completed && FADEOUT != 0 &&
            OWNERSHIP == CloseStart::Owned && !ITEM.defer_native_suppression) {
            auto facts = m_port.fadeout_facts(FADEOUT);
            if (facts && facts->alive &&
                (!PUBLIC_OWNED || (!facts->no_screen_share && m_port.session_unlocked()))) {
                m_tombstones.push_back({FADEOUT, BLANK_OPEN});
            } else {
                m_port.suppress_native(FADEOUT, false);
            }
        } else if (FADEOUT != 0 && OWNERSHIP == CloseStart::Owned) {
            m_port.suppress_native(FADEOUT, false);
        }
        if (deferred == nullptr) {
            m_port.release_visuals(handle);
        }
        m_port.recheck_scanout(MONITOR);
        const auto retired = std::ranges::find(m_entry_order, handle, &OrderedRecord::handle);
        m_records.erase(retired->slot);
        m_entry_order.erase(retired);
#ifdef HYPRIMATE_DIAGNOSTICS
        if (detail::liquid_timing_trace_enabled()) {
            const auto MONOTONIC_NS = std::chrono::duration_cast<std::chrono::nanoseconds>(
                Clock::now().time_since_epoch()).count();
            std::fprintf(stderr,
                "liquid-bench-end style=%u monitor=%llu handle=%u:%u phase=%s monotonic_ns=%lld\n",
                static_cast<unsigned>(handle.style), static_cast<unsigned long long>(MONITOR), handle.index,
                handle.generation, LIFE == Life::Mapped ? "mapped" : "close",
                static_cast<long long>(MONOTONIC_NS));
        }
#endif
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::finish_draw(InFlightDraw &flight) {
        m_draws = flight.previous;
        if (!flight.deferred) {
            return;
        }
        visit(flight.handle, [&]<class Style>(auto &slot, auto &resources) {
            Style::end(slot.state, resources, *flight.deferred);
            resources.animations.erase({flight.handle.index, flight.handle.generation});
        });
        m_port.release_visuals(flight.handle);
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
        // Port calls can synchronously configure again and mutate the frame list.
        // Capture the affected Bubble outputs before making any such calls.
        std::vector<MonitorId> bubble_outputs;
        if (!policy.enabled || policy.inert ||
            !(policy.opening || policy.movement || policy.closing)) {
            (
                [&] {
                    if constexpr (Styles::KIND == config::Style::Bubble &&
                                  requires(const Styles::Resources &resources, MonitorId monitor) {
                                      Styles::Screen::needs_frame(resources, monitor);
                                  }) {
                        const auto &resources = m_resources.template get<Styles>();
                        for (const auto &[monitor, frame] : m_screen_frames) {
                            (void)frame;
                            if (Styles::Screen::needs_frame(resources, monitor)) {
                                bubble_outputs.push_back(monitor);
                            }
                        }
                    }
                }(),
                ...);
        }
        const bool SELECTION_CHANGED = m_policy.style != policy.style;
        const bool STOP_CAPTURE = !policy.enabled || policy.inert || !policy.close_available;
        const bool STOP_CLOSES = STOP_CAPTURE || !policy.closing;
        // End callbacks may remove entries or admit new ones. Only the original
        // selected handles belong to this cleanup, regardless of registry changes.
        std::vector<Handle> ending;
        for (auto it = m_entry_order.rbegin(); it != m_entry_order.rend(); ++it) {
            const auto &item = *m_records.get(it->slot);
            if (item.ending) continue;
            if ((item.life == Life::Mapped &&
                    ((SELECTION_CHANGED && !item.preserve_on_reload) ||
                        !policy.enabled || policy.inert ||
                        (item.mapped_motion && !policy.movement) ||
                        (item.preserve_on_reload && !item.mapped_motion && !policy.opening))) ||
                (item.life != Life::Mapped && (item.blank_pending_close ? STOP_CAPTURE : STOP_CLOSES))) {
                ending.push_back(item.handle);
            }
        }
        m_policy = policy;
        for (const auto ENDING_HANDLE : ending) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (const auto *entry = record(ENDING_HANDLE);
                smoke_evidence::lifecycle_enabled() && entry && entry->window_lifecycle && entry->life != Life::Mapped)
                std::fprintf(stderr, "[hyprimate] smoke-lifecycle terminal branch=policy-reconfigure window=%llu handle=%u:%u monitor=%llu fadeout=%llu frame=0\n",
                    static_cast<unsigned long long>(entry->origin), ENDING_HANDLE.index, ENDING_HANDLE.generation,
                    static_cast<unsigned long long>(entry->monitor), static_cast<unsigned long long>(entry->fadeout));
#endif
            end(ENDING_HANDLE, End::Interrupted);
        }
        if (m_configure_revision != REVISION) return;
        if (STOP_CLOSES) {
            for (std::size_t index = m_tombstones.size(); index > 0; --index) {
                const auto tombstone = m_tombstones[index - 1];
                // This native image was never presented after a transparent Open.
                // A Close policy change must not reveal it partway through its fade.
                if (tombstone.blank_open) continue;
                m_tombstones.erase(m_tombstones.begin() + (index - 1));
                m_port.suppress_native(tombstone.fadeout, false);
                if (m_configure_revision != REVISION) return;
            }
        }
        (
            [&] {
                if (m_configure_revision != REVISION) return;
                if constexpr (requires(Styles::Resources &resources, const ScreenFacts &facts) {
                                  Styles::Screen::tick(resources, facts);
                              }) {
                    const bool RETAINED =
                        std::ranges::any_of(entries(), [](const auto &entry) {
                            return !entry.ending && entry.handle.style == Styles::KIND && entry.life != Life::Mapped;
                        });
                    auto &resources = m_resources.template get<Styles>();
                    const bool SCREEN_ACTIVE = std::any_of(
                        m_screen_frames.begin(), m_screen_frames.end(), [&](const auto &item) {
                            return Styles::Screen::needs_frame(resources, item.first);
                        });
                    ScreenFacts facts{};
                    facts.enabled = policy.enabled && !policy.inert &&
                                    (policy.opening || policy.movement || policy.closing) &&
                                    (policy.style == Styles::KIND || RETAINED || SCREEN_ACTIVE);
                    if constexpr (Styles::KIND == config::Style::Bubble) {
                        if (!facts.enabled) {
                            for (const auto MONITOR : bubble_outputs) {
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
                    }
                    const perf::CpuScope PROFILE{profile_key(Styles::KIND), perf::Phase::Update};
                    Styles::Screen::tick(resources, facts);
                    if constexpr (Styles::KIND == config::Style::Bubble) {
                        if (!facts.enabled) {
                            for (const auto MONITOR : bubble_outputs) {
                                // Scanout is recalculated from current state even if a
                                // callback reconfigures; every cleared output still needs it.
                                m_port.recheck_scanout(MONITOR);
                            }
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
        if (window == nullptr) {
            return;
        }
        if (window->handle) {
            const auto *entry = record(*window->handle);
            if (entry != nullptr && entry->life == Life::Mapped) {
                end(entry->handle, End::Interrupted);
            }
        }
        window = tracked(window_id);
        if (m_warps != nullptr && window != nullptr && window->handle &&
            record(*window->handle) == nullptr) window->expired = true;
        if (window == nullptr || window->handle) {
            return;
        }
        m_port.forget_window_reference(window_id);
        std::erase_if(m_tracked, [window_id](const auto &item) { return item.id == window_id; });
        }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::destroyed(WindowId window_id) {
        unmap(window_id);
    }

    template <class Port, class... Styles>
    template <class Style>
    void CWindowAnimations<Port, StyleList<Styles...>>::tick_screen(
        ScreenFacts &facts, MonitorId monitor) {
        if constexpr (requires(Style::Resources &resources, const ScreenFacts &screen) {
                          Style::Screen::tick(resources, screen);
                      }) {
            const bool RETAINED =
                std::ranges::any_of(entries(), [](const auto &entry) {
                    return !entry.ending && entry.handle.style == Style::KIND && entry.life != Life::Mapped;
                });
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
        const auto CLOCK = std::find_if(m_screen_frames.begin(),
            m_screen_frames.end(),
            [&](const auto &item) { return item.first == stamp.monitor; });
        if (CLOCK != m_screen_frames.end() && CLOCK->second == stamp.frame) {
            return;
        }
        if (CLOCK == m_screen_frames.end()) {
            m_screen_frames.emplace_back(stamp.monitor, stamp.frame);
        } else {
            CLOCK->second = stamp.frame;
        }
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
                if (auto *entry = record(*window->handle);
                    entry != nullptr && entry->life == Life::Mapped) {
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
            hidden_tail = entry != nullptr && entry->life == Life::Mapped && entry->current.tail;
        }
        if (!observation || !observation->mapped || observation->fullscreen ||
            (observation->hidden && !hidden_tail) || !is_usable(observation->body) ||
            !is_usable(observation->capture)) {
            const auto ID = window->id;
            const auto INCARNATION = window->incarnation;
            if (window->handle) {
                const auto *entry = record(*window->handle);
                if (entry != nullptr && entry->life == Life::Mapped) {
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
        const auto ID = window->id;
        const auto INCARNATION = window->incarnation;
        const auto WINDOW = window->window;
        const auto ticket = callback_ticket();
        const auto expected_handle = window->handle;
        const auto reborrow = [&] {
            if (!ticket.valid()) return false;
            window = tracked(ID);
            return window && window->incarnation == INCARNATION;
        };
        auto observation = m_port.observe(WINDOW);
        if (!reborrow() || window->handle != expected_handle) return std::nullopt;
        auto *entry = window->handle ? record(*window->handle) : nullptr;
        if (entry && entry->life == Life::Mapped && entry->window_lifecycle) {
            if (!observation) {
                if (entry->monitor == stamp.monitor) {
                    if (entry->mapped_motion) window->rejected_motion = entry->mapped_motion;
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
        if (!reborrow() || !usable_observation(*window, observation) || !observation ||
            !reborrow()) return std::nullopt;
        if (observation->monitor != stamp.monitor || window->handle != expected_handle) return std::nullopt;
        entry = expected_handle ? record(*expected_handle) : nullptr;
        if (expected_handle && !entry) return std::nullopt;
        if (entry) {
            if (entry->life != Life::Mapped) return std::nullopt;
            if (entry->monitor != stamp.monitor && !entry->window_lifecycle) {
                entry->monitor = stamp.monitor;
                entry->stepped = false;
                entry->stall_count = 0;
                window->previous = *observation;
            }
            if (entry->monitor == stamp.monitor && entry->stepped && entry->last_frame == stamp.frame)
                return std::nullopt;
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
        const Box *open_goal = window.exclusive_open_goal ? &*window.exclusive_open_goal :
            window.native_open_goal && (observation.animating_in || window.opening_seen)
                ? &*window.native_open_goal : nullptr;
        return open_goal && !motion.workspace_shifted &&
            detail::same_box(observation.goal_body, *open_goal) &&
            (observation.layout_animated || (window.previous && window.previous->layout_animated));
    }
    template <class Port, class... Styles>
    std::optional<MotionKind> CWindowAnimations<Port, StyleList<Styles...>>::motion_kind(
        const Tracked &window, const Observation &observation, const std::optional<Motion> &motion) const {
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
        if (m_warps != nullptr) return;
        tick_screens(stamp);
        // Visit only the generations present at entry. A callback may erase or
        // append windows, but must not skip an unrelated original generation.
        const auto LIMIT = m_next_incarnation;
        std::size_t index = 0;
        while (index < m_tracked.size() && m_tracked[index].incarnation <= LIMIT) {
            const auto SERIAL = m_tracked[index].incarnation;
            frame_mapped(m_tracked[index], stamp);
            if (index < m_tracked.size() && m_tracked[index].incarnation == SERIAL) {
                ++index;
            } else {
                index = static_cast<std::size_t>(std::upper_bound(m_tracked.begin(), m_tracked.end(),
                    SERIAL, [](std::uint64_t serial, const auto &window) {
                        return serial < window.incarnation;
                    }) - m_tracked.begin());
            }
        }
        for_each_entry_reverse([&](Record &entry) { frame_dying(entry, stamp); });
        for (;;) {
            const auto expired = std::find_if(m_tracked.begin(), m_tracked.end(),
                [](const auto &window) { return window.expired && !window.handle; });
            if (expired == m_tracked.end()) break;
            const auto ID = expired->id;
            m_tracked.erase(expired);
            m_port.forget_window_reference(ID);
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
    std::optional<Frame> CWindowAnimations<Port, StyleList<Styles...>>::mapped_view(Handle handle) const {
        const auto *entry = record(handle);
        return entry != nullptr && entry->life == Life::Mapped ? view(handle) : std::nullopt;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::needs_frame(MonitorId monitor) const {
        if (std::ranges::any_of(entries(), [monitor](const auto &entry) {
                return !entry.ending && entry.monitor == monitor && entry.life != Life::PendingCapture;
            })) {
            return true;
        }
        bool needed = false;
        (
            [&] {
                if constexpr (requires(const Styles::Resources &resources) {
                                  Styles::Screen::needs_frame(resources, monitor);
                              }) {
                    needed = needed || Styles::Screen::needs_frame(
                                           m_resources.template get<Styles>(), monitor);
                }
            }(),
            ...);
        return needed;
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
            if (entry.monitor == monitor && entry.life != Life::Mapped) {
#ifdef HYPRIMATE_DIAGNOSTICS
                if (smoke_evidence::lifecycle_enabled() && entry.window_lifecycle)
                    std::fprintf(stderr, "[hyprimate] smoke-lifecycle terminal branch=monitor-changed window=%llu handle=%u:%u monitor=%llu fadeout=%llu frame=0\n",
                        static_cast<unsigned long long>(entry.origin), entry.handle.index, entry.handle.generation,
                        static_cast<unsigned long long>(entry.monitor), static_cast<unsigned long long>(entry.fadeout));
#endif
                end(entry.handle, End::Interrupted);
            }
        });
        (
            [&] {
                if constexpr (requires(Styles::Resources &resources) {
                                  Styles::Screen::clear(resources, std::optional<MonitorId>{});
                              }) {
                    Styles::Screen::clear(
                        m_resources.template get<Styles>(), std::optional<MonitorId>{monitor});
                }
            }(),
            ...);
        std::erase_if(
            m_screen_frames, [monitor](const auto &item) { return item.first == monitor; });
        m_port.recheck_scanout(monitor);
    }

    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::monitor_removed(MonitorId monitor) {
        monitor_changed(monitor);
        for_each_entry_reverse([&](const Record &entry) {
            if (entry.life != Life::Mapped || entry.monitor != monitor ||
                !supports_output_geometry_changes(entry.handle)) return;
            const auto handle = entry.handle;
            const auto id = entry.origin;
            const auto footprint = entry.footprint;
            const auto *window = tracked(id);
            if (!window) { end(handle, End::Interrupted); return; }
            const auto incarnation = window->incarnation;
            const auto observation = m_port.observe(window->window);
            window = tracked(id);
            if (!window || window->incarnation != incarnation || window->handle != handle || !record(handle))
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
        const auto LIMIT = m_next_incarnation;
        std::size_t index = 0;
        while (index < m_tracked.size() && m_tracked[index].incarnation <= LIMIT) {
            const auto SERIAL = m_tracked[index].incarnation;
            if (m_tracked[index].handle) {
                const auto WINDOW = m_tracked[index].window;
                detach_transformer(WINDOW, *m_tracked[index].handle);
            }
            if (index < m_tracked.size() && m_tracked[index].incarnation == SERIAL) {
                ++index;
            } else {
                index = static_cast<std::size_t>(std::upper_bound(m_tracked.begin(), m_tracked.end(),
                    SERIAL, [](std::uint64_t serial, const auto &window) {
                        return serial < window.incarnation;
                    }) - m_tracked.begin());
            }
        }
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::end_all() {
        reset(false);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::reset(bool preserve_pinned) {
        ++m_continuation_revision;
        const bool HAS_PINNED = preserve_pinned &&
            std::ranges::any_of(entries(), [](const auto &entry) { return !entry.ending && entry.preserve_on_reload; });
        if (!HAS_PINNED) {
            m_callbacks.invalidate();
        }
        const auto ticket = callback_ticket();
        for (std::size_t index = 0; index < m_screen_frames.size(); ++index) {
            const auto monitor = m_screen_frames[index].first;
            if (!needs_frame(monitor)) continue;
            if (const auto facts = m_port.monitor_facts(monitor)) {
                if (!ticket.alive()) return;
                m_port.damage(facts->screen);
            }
            if (!ticket.alive()) return;
            m_port.schedule(monitor);
            if (!ticket.alive()) return;
        }
        for_each_entry_reverse([&](const Record &entry) {
            if (!preserve_pinned || !entry.preserve_on_reload) {
#ifdef HYPRIMATE_DIAGNOSTICS
                if (smoke_evidence::lifecycle_enabled() && entry.window_lifecycle && entry.life != Life::Mapped)
                    std::fprintf(stderr, "[hyprimate] smoke-lifecycle terminal branch=stop-cleanup window=%llu handle=%u:%u monitor=%llu fadeout=%llu frame=0\n",
                        static_cast<unsigned long long>(entry.origin), entry.handle.index, entry.handle.generation,
                        static_cast<unsigned long long>(entry.monitor), static_cast<unsigned long long>(entry.fadeout));
#endif
                end(entry.handle, End::Interrupted);
            }
        });
        if (!ticket.alive()) return;
        // Completed owned closes still hide the native fade. A config reload
        // cannot resurrect one; only native completion or an explicit stop can.
        if (!preserve_pinned) {
            while (!m_tombstones.empty()) {
                const auto fadeout = m_tombstones.front().fadeout;
                m_tombstones.erase(m_tombstones.begin());
                m_port.suppress_native(fadeout, false);
                if (!ticket.alive()) return;
            }
        }
        (
            [&] {
                if constexpr (requires(Styles::Resources &resources) {
                                  Styles::Screen::clear(resources, std::optional<MonitorId>{});
                              }) {
                    Styles::Screen::clear(m_resources.template get<Styles>(), std::nullopt);
                }
            }(),
            ...);
        m_screen_frames.clear();
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::reload() {
        std::vector<MonitorId> bubble_outputs;
        (
            [&] {
                if constexpr (Styles::KIND == config::Style::Bubble &&
                              requires(const Styles::Resources &resources, MonitorId monitor) {
                                  Styles::Screen::needs_frame(resources, monitor);
                              }) {
                    const auto &resources = m_resources.template get<Styles>();
                    for (const auto &[monitor, frame] : m_screen_frames) {
                        (void)frame;
                        if (Styles::Screen::needs_frame(resources, monitor)) {
                            bubble_outputs.push_back(monitor);
                        }
                    }
                }
            }(),
            ...);
        reset(true);
        for (const auto MONITOR : bubble_outputs) {
            m_port.recheck_scanout(MONITOR);
        }
        for (auto &window : m_tracked) {
            if (window.handle) {
                continue;
            }
            window.previous = m_port.observe(window.window);
            window.previous_sample = {};
            window.opening_seen = window.previous && window.previous->animating_in;
            window.native_open_goal = window.opening_seen ? std::optional{window.previous->goal_body} : std::nullopt;
            window.rejected_motion.reset();
            window.workspace_movement =
                m_policy.workspace_movement && window.previous && !window.previous->pinned;
        }
    }
}  // namespace hyprimate::animation
