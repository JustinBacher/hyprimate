#include <cmath>
#include <exception>
#include <utility>
#include <vector>

#include "WindowAnimationRuntime.hpp"
#ifdef HYPRIMATE_DIAGNOSTICS
#include <cstdio>
#include <cstdlib>
#include <cstring>
#endif

#include "Profiling.hpp"
#include "WindowAnimationGeometry.hpp"
#include "diagnostics/SmokeEvidence.hpp"
#include "perf/Diagnostics.hpp"

namespace hyprimate::animation {
    namespace detail {
        bool finite_box(const Box &box) noexcept {
            return is_usable(box) && std::isfinite(box.x + box.w) && std::isfinite(box.y + box.h);
        }

        bool current_output_matches(IWindowPort &port, const Observation &observation) {
            const auto facts = port.monitor_facts(observation.monitor);
            return facts && facts->monitor == observation.monitor &&
                   facts->scale == observation.scale && same_box(facts->screen, observation.screen);
        }
    }  // namespace detail

#ifdef HYPRIMATE_DIAGNOSTICS
    namespace {
        bool liquid_timing_trace_enabled() {
            static const bool enabled = std::getenv("HYPRIMATE_LIQUID_TIMING_TRACE") != nullptr;
            return enabled;
        }
    }  // namespace
#endif

    bool WindowAnimationRuntime::visit(
        Handle handle, std::function_ref<void(IWindowEffectBackend &)> function) {
        for (auto *backend : m_backends) {
            if (backend->kind() != handle.style) continue;
            if (!backend->contains(handle)) return false;
            function(*backend);
            return true;
        }
        return false;
    }

    bool WindowAnimationRuntime::visit(
        Handle handle, std::function_ref<void(const IWindowEffectBackend &)> function) const {
        for (auto *backend : m_backends) {
            if (backend->kind() != handle.style) continue;
            if (!backend->contains(handle)) return false;
            function(*backend);
            return true;
        }
        return false;
    }

    bool WindowAnimationRuntime::selected(
        config::Style kind, std::function_ref<void(IWindowEffectBackend &)> function) {
        for (auto *backend : m_backends) {
            if (backend->kind() == kind) {
                function(*backend);
                return true;
            }
        }
        return false;
    }

    bool WindowAnimationRuntime::supports_output_geometry_changes(Handle handle) const {
        bool result = false;
        visit(handle, [&](const IWindowEffectBackend &backend) {
            result = backend.traits().supports_output_geometry_changes;
        });
        return result;
    }

    auto WindowAnimationRuntime::tracked(WindowId window_id) -> Tracked * {
        return m_tracked.find(window_id);
    }

    auto WindowAnimationRuntime::tracked(WindowId window_id) const -> const Tracked * {
        return m_tracked.find(window_id);
    }

    void WindowAnimationRuntime::abort_capture(Handle handle) {
        if (const auto *entry = record(handle); entry && entry->is_pending())
            end(handle, End::Interrupted);
    }

    void WindowAnimationRuntime::track(NativeWindowRef window) {
        const auto ticket = callback_ticket();
        const auto WINDOW_ID = m_port.identity(window);
        if (!ticket.valid()) return;
        m_tracked.admit(Tracked{.window = std::move(window),
            .id = WINDOW_ID,
            .previous = std::nullopt,
            .handle = std::nullopt});
    }

    std::optional<Handle> WindowAnimationRuntime::acquire(Tracked &tracked_window,
        const Observation &observation,
        std::uint64_t seed,
        config::Style kind) {
        const auto origin = tracked_window.id;
        const auto incarnation = tracked_window.incarnation;
        const auto monitor = observation.monitor;
        const auto workspace = observation.workspace;
        const auto revision = m_core.configure_revision();
        const auto ticket = callback_ticket();
        const auto available_owner = [&]() -> Tracked * {
            if (!ticket.valid() || m_core.configure_revision() != revision) return nullptr;
            auto *owner = m_tracked.find(origin, incarnation);
            return owner && !owner->handle ? owner : nullptr;
        };
        std::optional<Handle> result;
        selected(kind, [&](IWindowEffectBackend &backend) {
            const perf::CpuScope PROFILE{profile_key(backend.kind()), perf::Phase::Setup};
            // Portable scoped rollback for the unpublished slot: until
            // publish(), only this scope owns it. Rollback releases a started
            // visual acquisition (ticket still alive) and ends/erases the
            // exact pool generation, in the former pool/end order.
            struct Preparation {
                IWindowPort &port;
                IWindowEffectBackend &backend;
                CallbackLifetime::Ticket ticket;
                Handle handle{};
                bool visuals_started = false;
                bool published = false;
                Preparation(IWindowPort &port_,
                    IWindowEffectBackend &backend_,
                    const CallbackLifetime::Ticket &ticket_,
                    std::uint64_t seed)
                    : port(port_),
                      backend(backend_),
                      ticket(ticket_),
                      handle(backend_.start(seed)) {
                }
                ~Preparation() {
                    if (published) return;
                    if (visuals_started && ticket.alive()) port.release_visuals(handle);
                    if (backend.contains(handle)) backend.end(handle, End::Interrupted);
                }
                Preparation(const Preparation &) = delete;
                Preparation &operator=(const Preparation &) = delete;
                void acquire_visuals() {
                    visuals_started = true;
                    port.acquire_visuals(handle);
                }
                void publish() noexcept {
                    published = true;
                }
            };
            Preparation prepared{m_port, backend, ticket, seed};
            if (!available_owner()) return;
            prepared.acquire_visuals();
            auto *owner = available_owner();
            if (!owner) return;
            const auto traits = backend.traits();
            const auto handle = prepared.handle;
            m_core.admit(Record{.origin = origin,
                .monitor = monitor,
                .workspace = workspace,
                .continuation_event_seed = seed,
                .handle = handle,
                .phase = MappedPhase{.tracks_mapped_publication = traits.tracks_mapped_publication,
                    .public_mapped_only = traits.public_mapped_only,
                    .allows_mapped_blur = traits.draws_mapped_under_blur.value_or(true)},
                .preserve_on_reload = traits.preserve_on_reload,
                .fixed_close_placement = traits.fixed_close_placement});
            owner->handle = handle;
            owner->interrupted_drawn_open.reset();
            prepared.publish();
            result = handle;
        });
        return result;
    }

    void WindowAnimationRuntime::end(Handle handle, End why) {
        m_core.retire(handle, why, m_warps.active(), [&](const Record &item, End reason) {
            finish_retirement(item, reason);
        });
    }

    void WindowAnimationRuntime::finish_retirement(const Record &ITEM, End why) {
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
        if (why == End::Interrupted) attempt([&] { m_port.interrupt_continuation(handle); });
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
                detail::damage_box(
                    m_port, ITEM.dying().native_blur_footprint, ITEM.window_lifecycle);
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
            attempt([&] {
                if (MAPPED && m_port.supports_drawn_worker_close() &&
                    native.reborrow_for_cleanup(m_tracked, handle)) {
                    visit(handle, [&](IWindowEffectBackend &backend) {
                        drawn_open = backend.uses_drawn_open_close(handle);
                    });
                }
            });
            if (auto *owner = native.reborrow_for_cleanup(m_tracked, handle)) {
                if (drawn_open)
                    owner->interrupted_drawn_open =
                        why == End::Interrupted ? std::optional{handle.style} : std::nullopt;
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
        if (liquid_timing_trace_enabled()) {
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

    void WindowAnimationRuntime::end_style(Handle handle, End why) {
        visit(handle, [&](IWindowEffectBackend &backend) { backend.end(handle, why); });
    }

    void WindowAnimationRuntime::configure(const Policy &requested) {
        Policy policy = requested;
        if (policy.movement && !policy.move_style) {
            // Selected styles may opt their default Move event into this policy.
            for (auto *backend : m_backends) {
                if (policy.style == backend->kind() && backend->traits().default_mapped_move)
                    policy.move_style = policy.style;
            }
        }
        const auto monitor_facts = [this](
                                       MonitorId monitor) { return m_port.monitor_facts(monitor); };
        const auto damage = [this](const Box &box) { m_port.damage(box); };
        const auto schedule = [this](MonitorId monitor) { m_port.schedule(monitor); };
        const auto recheck_scanout = [this](MonitorId monitor) { m_port.recheck_scanout(monitor); };
        const auto suppress_native = [this](std::uint64_t fadeout, bool blank_open) {
            m_port.suppress_native(fadeout, blank_open);
        };
        const auto retire = [this](Handle handle) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (const auto *entry = record(handle); smoke_evidence::lifecycle_enabled() && entry &&
                                                    entry->window_lifecycle && !entry->is_mapped())
                std::fprintf(stderr,
                    "[hyprimate] smoke-lifecycle terminal branch=policy-reconfigure window=%llu "
                    "handle=%u:%u monitor=%llu fadeout=%llu frame=0\n",
                    static_cast<unsigned long long>(entry->origin),
                    handle.index,
                    handle.generation,
                    static_cast<unsigned long long>(entry->monitor),
                    static_cast<unsigned long long>(entry->fadeout()));
#endif
            end(handle, End::Interrupted);
        };
        // Screen bindings iterate the actual backends in registration order.
        // No heap storage is touched when no backend is screen-capable; when
        // screens are active, lexical locals keep the borrowed callbacks
        // stable for the synchronous core configure call.
        struct ScreenBinding {
            IWindowEffectBackend *backend;
            struct NeedsFrame {
                IWindowEffectBackend *backend;
                bool operator()(MonitorId monitor) const {
                    return backend->screen_needs_frame(monitor);
                }
            };
            struct Tick {
                IWindowEffectBackend *backend;
                void operator()(ScreenFacts &facts) const {
                    const perf::CpuScope PROFILE{profile_key(backend->kind()), perf::Phase::Update};
                    backend->screen_tick(facts);
                }
            };
            NeedsFrame needs_frame;
            Tick tick;
        };
        std::size_t screen_count = 0;
        for (auto *backend : m_backends) {
            if (backend->supports_screen()) ++screen_count;
        }
        std::vector<ScreenBinding> bindings;
        std::vector<WindowAnimationCore::ConfigureScreen> screens;
        std::span<const WindowAnimationCore::ConfigureScreen> screen_list{};
        if (screen_count != 0) {
            bindings.reserve(screen_count);
            for (auto *backend : m_backends) {
                if (!backend->supports_screen()) continue;
                bindings.push_back(ScreenBinding{backend, {backend}, {backend}});
            }
            screens.reserve(bindings.size());
            for (auto &binding : bindings) {
                screens.push_back(WindowAnimationCore::ConfigureScreen{binding.backend->kind(),
                    std::function_ref<bool(MonitorId)>{binding.needs_frame},
                    std::function_ref<void(ScreenFacts &)>{binding.tick}});
            }
            screen_list = {screens.data(), screens.size()};
        }
        m_core.configure(policy,
            WindowAnimationCore::ConfigurePort{
                monitor_facts, damage, schedule, recheck_scanout, suppress_native},
            WindowAnimationCore::ConfigureBackend{screen_list, retire});
    }

    void WindowAnimationRuntime::unmap(WindowId window_id) {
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
        if (m_warps.active() && window->handle && !record(*window->handle)) window->expired = true;
        if (window->handle) return;
        m_port.forget_window_reference(window_id);
        if (!ticket.valid()) return;
        m_tracked.forget(window_id, incarnation);
    }

    void WindowAnimationRuntime::destroyed(WindowId window_id) {
        unmap(window_id);
    }

    void WindowAnimationRuntime::tick_screen(
        IWindowEffectBackend &backend, ScreenFacts &facts, MonitorId monitor) {
        const bool RETAINED = m_core.has_retained_style(backend.kind());
        const bool NEEDED_BEFORE = backend.screen_needs_frame(monitor);
        facts.enabled =
            m_core.policy().enabled && !m_core.policy().inert &&
            (m_core.policy().opening || m_core.policy().movement || m_core.policy().closing) &&
            (m_core.policy().style == backend.kind() || RETAINED || NEEDED_BEFORE);
        const perf::CpuScope PROFILE{profile_key(backend.kind()), perf::Phase::Update};
        backend.screen_tick(facts);
        const bool NEEDED_AFTER = backend.screen_needs_frame(monitor);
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

    void WindowAnimationRuntime::tick_screens(const FrameStamp &stamp) {
        if (m_core.screen_frame_seen(stamp.monitor, stamp.frame)) return;
        if (auto facts = m_port.monitor_facts(stamp.monitor)) {
            facts->now = stamp.now;
            facts->frame = stamp.frame;
            for (auto *backend : m_backends) {
                if (backend->supports_screen()) tick_screen(*backend, *facts, stamp.monitor);
            }
        }
    }

    bool WindowAnimationRuntime::usable_observation(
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
            m_core.policy().workspace_movement && !observation->pinned && window->handle) {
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

    std::optional<Observation> WindowAnimationRuntime::sample_window(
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

    bool WindowAnimationRuntime::public_mapped_source_allowed(
        const Tracked &window, const Observation &observation) const {
        return observation.window == window.id && observation.mapped && !observation.hidden &&
               observation.workspace_visible && !observation.no_screen_share &&
               m_port.tail_source_allowed(window.window, window.id, true);
    }

    bool WindowAnimationRuntime::open_interpolation(
        const Tracked &window, const Observation &observation, const Motion &motion) const {
        // Native open interpolation is not a move/resize request. A grab,
        // workspace shift, or retarget can still take over in this very sample.
        return WindowMappedAdmission::open_interpolation(window.admission.exclusive_open_goal,
            window.admission.native_open_goal,
            observation.animating_in,
            window.admission.opening_seen,
            observation.goal_body,
            observation.layout_animated,
            window.previous.has_value(),
            window.previous && window.previous->layout_animated,
            motion.workspace_shifted);
    }

    std::optional<MotionKind> WindowAnimationRuntime::motion_kind(const Tracked &window,
        const Observation &observation,
        const std::optional<Motion> &motion) const {
        if (!m_core.policy().enabled || m_core.policy().inert || !m_core.policy().movement)
            return std::nullopt;
        if (observation.resize_held) return MotionKind::Resize;
        if (observation.held) return MotionKind::Move;
        if (!motion || open_interpolation(window, observation, *motion)) return std::nullopt;
        if (motion->resized) return MotionKind::Resize;
        if (motion->translated) return MotionKind::Move;
        return std::nullopt;
    }

    void WindowAnimationRuntime::frame(const FrameStamp &stamp) {
        const auto ticket = callback_ticket();
        const auto warp_active = [this] { return m_warps.active(); };
        const auto take_expired = [this] { return m_tracked.take_expired(); };
        const auto forget = [this](
                                WindowId window_id) { m_port.forget_window_reference(window_id); };
        const auto tick_screens_op = [this, &stamp] { tick_screens(stamp); };
        const auto step_mapped = [this, &stamp](const CallbackLifetime::Ticket &step_ticket) {
            m_tracked.for_each_existing(
                step_ticket, [&](Tracked &window) { frame_mapped(window, stamp); });
        };
        const auto step_dying = [this, &stamp](Record &entry) { frame_dying(entry, stamp); };
        m_core.frame(ticket,
            WindowAnimationCore::FramePort{warp_active, take_expired, forget},
            WindowAnimationCore::FrameBackend{tick_screens_op, step_mapped, step_dying});
    }

    bool WindowAnimationRuntime::active(Handle handle) const {
        return record(handle) != nullptr && visit(handle, [](const IWindowEffectBackend &) {});
    }

    std::optional<Frame> WindowAnimationRuntime::view(Handle handle) const {
        const auto *entry = record(handle);
        if (entry == nullptr || !active(handle)) {
            return std::nullopt;
        }
        return entry->current;
    }

    std::optional<Frame> WindowAnimationRuntime::mapped_view(Handle handle) const {
        const auto *entry = record(handle);
        return entry != nullptr && entry->is_mapped() ? view(handle) : std::nullopt;
    }

    bool WindowAnimationRuntime::needs_frame(MonitorId monitor) const {
        if (m_core.needs_frame(monitor)) return true;
        return screen_needs_frame(monitor);
    }

    bool WindowAnimationRuntime::screen_needs_frame(MonitorId monitor) const {
        for (auto *backend : m_backends) {
            if (backend->screen_needs_frame(monitor)) return true;
        }
        return false;
    }

    void WindowAnimationRuntime::monitor_changed(MonitorId monitor) {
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
        for (auto *backend : m_backends) backend->screen_clear(monitor);
        m_core.clear_screen_frame(monitor);
        m_port.recheck_scanout(monitor);
    }

    void WindowAnimationRuntime::monitor_removed(MonitorId monitor) {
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

    void WindowAnimationRuntime::detach_transformers() {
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

    void WindowAnimationRuntime::end_all() {
        reset(false);
    }

    void WindowAnimationRuntime::reset(bool preserve_pinned) {
        ++m_continuation_revision;
        const auto monitor_facts = [this](
                                       MonitorId monitor) { return m_port.monitor_facts(monitor); };
        const auto damage = [this](const Box &box) { m_port.damage(box); };
        const auto schedule = [this](MonitorId monitor) { m_port.schedule(monitor); };
        const auto suppress_native = [this](std::uint64_t fadeout, bool blank_open) {
            m_port.suppress_native(fadeout, blank_open);
        };
        const auto needs_frame_op = [this](MonitorId monitor) { return needs_frame(monitor); };
        const auto retire = [this](const Record &entry) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (smoke_evidence::lifecycle_enabled() && entry.window_lifecycle && !entry.is_mapped())
                std::fprintf(stderr,
                    "[hyprimate] smoke-lifecycle terminal branch=stop-cleanup window=%llu "
                    "handle=%u:%u monitor=%llu fadeout=%llu frame=0\n",
                    static_cast<unsigned long long>(entry.origin),
                    entry.handle.index,
                    entry.handle.generation,
                    static_cast<unsigned long long>(entry.monitor),
                    static_cast<unsigned long long>(entry.fadeout()));
#endif
            end(entry.handle, End::Interrupted);
        };
        // Clear bindings iterate the actual backends; no heap storage when no
        // backend is screen-capable, lexical stable storage when screens act.
        struct ClearScreen {
            IWindowEffectBackend *backend;
            void operator()() const {
                backend->screen_clear(std::nullopt);
            }
        };
        std::size_t screen_count = 0;
        for (auto *backend : m_backends) {
            if (backend->supports_screen_clear()) ++screen_count;
        }
        std::vector<ClearScreen> clear_ops;
        std::vector<std::function_ref<void()>> clear_refs;
        std::span<const std::function_ref<void()>> clear_screens{};
        if (screen_count != 0) {
            clear_ops.reserve(screen_count);
            for (auto *backend : m_backends) {
                if (!backend->supports_screen_clear()) continue;
                clear_ops.push_back(ClearScreen{backend});
            }
            clear_refs.reserve(clear_ops.size());
            for (auto &op : clear_ops) clear_refs.emplace_back(op);
            clear_screens = {clear_refs.data(), clear_refs.size()};
        }
        m_core.reset(preserve_pinned,
            m_callbacks,
            WindowAnimationCore::ResetPort{monitor_facts, damage, schedule, suppress_native},
            WindowAnimationCore::ResetBackend{needs_frame_op, retire, clear_screens});
    }

    void WindowAnimationRuntime::reload() {
        std::vector<MonitorId> outputs;
        for (std::size_t index = 0; index < m_core.screen_frame_count(); ++index) {
            const auto monitor = m_core.screen_monitor_at(index);
            if (screen_needs_frame(monitor)) outputs.push_back(monitor);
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
            current->workspace_movement = m_core.policy().workspace_movement && current->previous &&
                                          !current->previous->pinned;
        });
    }
    void WindowAnimationRuntime::for_each_dying_view(
        std::function_ref<void(DyingView)> function) const {
        m_core.for_each_dying_view(callback_ticket(), function);
    }

    std::uint64_t WindowAnimationRuntime::next_seed() noexcept {
#ifdef HYPRIMATE_DIAGNOSTICS
        static const bool FIXED = [] {
            const auto *value = std::getenv("HYPRIMATE_BENCHMARK_FIXED_SEED");
            return value && std::strcmp(value, "1") == 0;
        }();
        if (FIXED) return m_seed = 0x1177ULL;
#endif
        return ++m_seed;
    }
}  // namespace hyprimate::animation
