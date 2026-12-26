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
#include "diagnostics/WindowEvidence.hpp"
#include "perf/Diagnostics.hpp"

namespace hyprimate::animation {
    namespace detail {
        bool finite_box(const Box &box) noexcept {
            return is_usable(box) && std::isfinite(box.x + box.w) && std::isfinite(box.y + box.h);
        }

        bool current_output_matches(const IWindowPort &port, const Observation &observation) {
            const auto facts = port.monitor_facts(observation.monitor);
            return facts && facts->monitor == observation.monitor &&
                   facts->scale == observation.scale && same_box(facts->screen, observation.screen);
        }
    }  // namespace detail

#ifdef HYPRIMATE_DIAGNOSTICS
    namespace {
        bool window_timing_trace_enabled() {
            static const bool ENABLED = std::getenv("HYPRIMATE_WINDOW_TIMING_TRACE") != nullptr;
            return ENABLED;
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
        for (const auto *backend : m_backends) {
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
        const auto windowId = m_port.identity(window);
        if (!ticket.valid()) return;
        m_tracked.admit(Tracked{.window = std::move(window),
            .id = windowId,
            .previous = std::nullopt,
            .handle = std::nullopt});
    }

    std::optional<Handle> WindowAnimationRuntime::acquire(Tracked &tracked_window,
        const Observation &observation,
        std::uint64_t seed,
        config::Style kind) {
        const auto originValue = tracked_window.id;
        const auto incarnationValue = tracked_window.incarnation;
        const auto monitorValue = observation.monitor;
        const auto workspaceValue = observation.workspace;
        const auto revision = m_core.configure_revision();
        const auto ticketValue = callback_ticket();
        const auto availableOwner = [&]() -> Tracked * {
            if (!ticketValue.valid() || m_core.configure_revision() != revision) return nullptr;
            auto *owner = m_tracked.find(originValue, incarnationValue);
            return owner && !owner->handle ? owner : nullptr;
        };
        std::optional<Handle> result;
        selected(kind, [&](IWindowEffectBackend &backend) {
            const perf::CpuScope profile{profile_key(backend.kind()), perf::Phase::Setup};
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
                Preparation(IWindowPort &port,
                    IWindowEffectBackend &backend,
                    const CallbackLifetime::Ticket &ticket,
                    std::uint64_t seed)
                    : port(port), backend(backend), ticket(ticket), handle(backend.start(seed)) {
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
            Preparation prepared{m_port, backend, ticketValue, seed};
            if (!availableOwner()) return;
            prepared.acquire_visuals();
            auto *owner = availableOwner();
            if (!owner) return;
            const auto traitsValue = backend.traits();
            const auto handleValue = prepared.handle;
            m_core.admit(Record{.ORIGIN = originValue,
                .monitor = monitorValue,
                .workspace = workspaceValue,
                .continuation_event_seed = seed,
                .IDENTITY_HANDLE = handleValue,
                .phase = MappedPhase{.public_mapped_only = traitsValue.public_mapped_only,
                    .allows_mapped_blur = traitsValue.draws_mapped_under_blur.value_or(true)},
                .preserve_on_reload = traitsValue.preserve_on_reload,
                .fixed_close_placement = traitsValue.fixed_close_placement});
            owner->handle = handleValue;
            owner->interrupted_drawn_open.reset();
            prepared.publish();
            result = handleValue;
        });
        return result;
    }

    void WindowAnimationRuntime::end(Handle handle, End why) {
        m_core.retire(handle, why, m_warps.active(), [&](const Record &item, End reason) {
            finish_retirement(item, reason);
        });
    }

    void WindowAnimationRuntime::finish_retirement(const Record &item, End why) {
        const auto handleValue = item.IDENTITY_HANDLE;
        const auto originValue = item.ORIGIN;
        const auto monitorValue = item.monitor;
        const auto fadeoutValue = item.fadeout();
        const bool mapped = item.is_mapped();
        const bool ownedValue = item.is_owned();
        const bool publicOwned = ownedValue && item.closing().public_close_only;
        const bool unboundOwned = item.is_pending() && item.pending().owns();
        const perf::OutsideOutputScope retire{monitorValue, "retire"};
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
        if (why == End::Interrupted) attempt([&] { m_port.interrupt_continuation(handleValue); });
#ifdef HYPRIMATE_DIAGNOSTICS
        if (window_evidence::enabled() && item.window_lifecycle) {
            std::fprintf(stderr,
                "[hyprimate] window-evidence end window=%llu handle=%u:%u monitor=%llu "
                "fadeout=%llu "
                "life=%u ownership=%u why=%u\n",
                static_cast<unsigned long long>(originValue),
                handleValue.index,
                handleValue.generation,
                static_cast<unsigned long long>(monitorValue),
                static_cast<unsigned long long>(fadeoutValue),
                static_cast<unsigned>(item.phase.index()),
                static_cast<unsigned>(mapped                       ? CloseStart::Declined
                                      : ownedValue || unboundOwned ? CloseStart::Owned
                                                                   : CloseStart::Native),
                static_cast<unsigned>(why));
        }
#endif
        const bool blankOpen = item.blank_open();
        if (is_usable(item.footprint)) {
            attempt([&] { detail::damage_box(m_port, item.footprint, item.window_lifecycle); });
        }
        if (item.is_dying() && is_usable(item.dying().native_blur_footprint)) {
            attempt([&] {
                detail::damage_box(
                    m_port, item.dying().native_blur_footprint, item.window_lifecycle);
            });
        }
        if (publicOwned && (why == End::Interrupted || !is_usable(item.footprint))) {
            const auto &screen = item.closing().place.screen;
            const auto &source = item.source_device;
            const auto scale = item.captured_scale;
            const Box native{screen.x + source.x / scale,
                screen.y + source.y / scale,
                source.w / scale,
                source.h / scale};
            if (is_usable(native)) {
                attempt([&] { detail::damage_box(m_port, native, item.window_lifecycle); });
            }
        }
        if (const auto *window = tracked(originValue);
            window != nullptr && window->handle == handleValue) {
            const auto native = m_tracked.borrow(*window, callback_ticket());
            bool drawn_open = false;
            attempt([&] {
                if (mapped && m_port.supports_drawn_worker_close() &&
                    native.reborrow_for_cleanup(m_tracked, handleValue)) {
                    visit(handleValue, [&](IWindowEffectBackend &backend) {
                        // Another effect's Close does not continue this Open.
                        drawn_open = backend.uses_drawn_open_close(handleValue) &&
                                     !backend.switches_close_effect(handleValue);
                    });
                }
            });
            if (auto *owner = native.reborrow_for_cleanup(m_tracked, handleValue)) {
                if (drawn_open)
                    owner->interrupted_drawn_open =
                        why == End::Interrupted ? std::optional{handleValue.style} : std::nullopt;
                owner->handle.reset();
                owner->admission.clear_exclusive();
                attempt([&] { release_drive(*owner); });
                if (!native.ticket().alive()) return;
                // A nested callback may have installed a new generation.
                const auto *current = tracked(originValue);
                if (!current || (current->incarnation == native.incarnation() && !current->handle))
                    attempt([&] { detach_transformer(native.reference(), handleValue); });
            }
        }
        const bool deferred = m_core.defer_draw_retirement(handleValue, why);
        if (!deferred) attempt([&] { end_style(handleValue, why); });
        attempt([&] {
            if (ownedValue && why == End::Completed && fadeoutValue != 0 &&
                !item.owned().defer_native_suppression) {
                auto facts = m_port.fadeout_facts(fadeoutValue);
                if (facts && facts->alive &&
                    (!publicOwned || (!facts->no_screen_share && m_port.session_unlocked()))) {
                    m_core.add_tombstone(fadeoutValue, blankOpen);
                } else {
                    m_port.suppress_native(fadeoutValue, false);
                }
            } else if (fadeoutValue != 0 && (ownedValue || unboundOwned)) {
                m_port.suppress_native(fadeoutValue, false);
            }
        });
        if (!deferred) {
            attempt([&] { m_port.release_visuals(handleValue); });
        }
        attempt([&] { m_port.recheck_scanout(monitorValue); });
#ifdef HYPRIMATE_DIAGNOSTICS
        if (window_timing_trace_enabled()) {
            const auto monotonicNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                Clock::now().time_since_epoch())
                                         .count();
            std::fprintf(stderr,
                "window-timing-end style=%u monitor=%llu handle=%u:%u phase=%s monotonic_ns=%lld\n",
                static_cast<unsigned>(handleValue.style),
                static_cast<unsigned long long>(monitorValue),
                handleValue.index,
                handleValue.generation,
                mapped ? "mapped" : "close",
                static_cast<long long>(monotonicNs));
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
            for (const auto *backend : m_backends) {
                if (policy.style == backend->kind() && backend->traits().default_mapped_move)
                    policy.move_style = policy.style;
            }
        }
        const auto monitorFacts = [this](
                                      MonitorId monitor) { return m_port.monitor_facts(monitor); };
        const auto damageValue = [this](const Box &box) { m_port.damage(box); };
        const auto scheduleValue = [this](MonitorId monitor) { m_port.schedule(monitor); };
        const auto recheckScanout = [this](MonitorId monitor) { m_port.recheck_scanout(monitor); };
        const auto suppressNative = [this](std::uint64_t fadeout, bool blank_open) {
            m_port.suppress_native(fadeout, blank_open);
        };
        const auto retire = [this](Handle handle) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (const auto *entry = record(handle); window_evidence::lifecycle_enabled() && entry &&
                                                    entry->window_lifecycle && !entry->is_mapped())
                std::fprintf(stderr,
                    "[hyprimate] window-lifecycle terminal branch=policy-reconfigure window=%llu "
                    "handle=%u:%u monitor=%llu fadeout=%llu frame=0\n",
                    static_cast<unsigned long long>(entry->ORIGIN),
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
                    const perf::CpuScope profile{profile_key(backend->kind()), perf::Phase::Update};
                    backend->screen_tick(facts);
                }
            };
            NeedsFrame needs_frame;
            Tick tick;
        };
        std::size_t screen_count = 0;
        for (const auto *backend : m_backends) {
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
                monitorFacts, damageValue, scheduleValue, recheckScanout, suppressNative},
            WindowAnimationCore::ConfigureBackend{screen_list, retire});
    }

    void WindowAnimationRuntime::unmap(WindowId window_id) {
        auto *window = tracked(window_id);
        if (!window) return;
        const auto ticket = callback_ticket();
        const auto incarnationValue = window->incarnation;
        if (window->handle) {
            const auto *entry = record(*window->handle);
            if (entry != nullptr && entry->is_mapped()) {
                end(entry->IDENTITY_HANDLE, End::Interrupted);
            }
        }
        if (!ticket.valid()) return;
        window = m_tracked.find(window_id, incarnationValue);
        if (!window) return;
        if (m_warps.active() && window->handle && !record(*window->handle)) window->expired = true;
        if (window->handle) return;
        m_port.forget_window_reference(window_id);
        if (!ticket.valid()) return;
        m_tracked.forget(window_id, incarnationValue);
    }

    void WindowAnimationRuntime::destroyed(WindowId window_id) {
        unmap(window_id);
    }

    void WindowAnimationRuntime::tick_screen(
        IWindowEffectBackend &backend, ScreenFacts &facts, MonitorId monitor) {
        const bool retained = m_core.has_retained_style(backend.kind());
        const bool neededBefore = backend.screen_needs_frame(monitor);
        facts.enabled =
            m_core.policy().enabled && !m_core.policy().inert &&
            (m_core.policy().opening || m_core.policy().movement || m_core.policy().closing) &&
            (m_core.policy().style == backend.kind() || retained || neededBefore);
        const perf::CpuScope profile{profile_key(backend.kind()), perf::Phase::Update};
        backend.screen_tick(facts);
        const bool neededAfter = backend.screen_needs_frame(monitor);
        if (neededBefore || neededAfter) {
            m_port.damage(facts.screen);
        }
        if (neededBefore != neededAfter) {
            m_port.recheck_scanout(monitor);
        }
        if (neededAfter) {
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
            const auto idValue = window->id;
            const auto incarnationValue = window->incarnation;
            const auto ref = window->window;
            const auto ticket = callback_ticket();
            const bool expiredValue = !m_port.window_alive(ref);
            if (!ticket.valid()) return false;
            window = tracked(idValue);
            if (!window || window->incarnation != incarnationValue) return false;
            window->expired = expiredValue;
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
            const auto idValue = window->id;
            const auto incarnationValue = window->incarnation;
            if (window->handle) {
                const auto *entry = record(*window->handle);
                if (entry != nullptr && entry->is_mapped()) {
                    end(entry->IDENTITY_HANDLE, End::Interrupted);
                }
            }
            if (auto *current = tracked(idValue);
                current != nullptr && current->incarnation == incarnationValue) {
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
        const auto &native_window = native.reference();
        const auto expectedHandle = window->handle;
        const auto reborrowValue = [&] {
            window = native.reborrow(m_tracked);
            return window != nullptr;
        };
        auto observation = m_port.observe(native_window);
        if (!reborrowValue() || window->handle != expectedHandle) return std::nullopt;
        auto *entry = window->handle ? record(*window->handle) : nullptr;
        if (entry && entry->is_mapped() && entry->window_lifecycle) {
            if (!observation) {
                if (entry->monitor == stamp.monitor) {
                    if (entry->mapped().mapped_motion)
                        window->admission.reject(entry->mapped().mapped_motion);
                    end(entry->IDENTITY_HANDLE, End::Interrupted);
                    if (reborrowValue()) (void)usable_observation(*window, observation);
                }
                return std::nullopt;
            }
            if (observation->monitor != stamp.monitor) {
                if (entry->monitor == stamp.monitor) {
                    if (supports_output_geometry_changes(entry->IDENTITY_HANDLE)) {
                        const auto handleValue = entry->IDENTITY_HANDLE;
                        const auto footprintValue = entry->footprint;
                        const auto oldMonitor = entry->monitor;
                        if (public_mapped_source_allowed(*window, *observation) &&
                            detail::current_output_matches(m_port, *observation)) {
                            if (is_usable(footprintValue))
                                detail::damage_box(m_port, footprintValue, true);
                            m_port.schedule(oldMonitor);
                            m_port.schedule(observation->monitor);
                            m_port.recheck_scanout(oldMonitor);
                            m_port.recheck_scanout(observation->monitor);
                        } else {
                            end(handleValue, End::Interrupted);
                        }
                    } else if (entry->current.publish_projected_work) {
                        fail_mapped_lifecycle(entry->IDENTITY_HANDLE, entry->monitor);
                    }
                }
                return std::nullopt;
            }
        }
        if (!reborrowValue() || !usable_observation(*window, observation) || !observation ||
            !reborrowValue())
            return std::nullopt;
        if (observation->monitor != stamp.monitor || window->handle != expectedHandle)
            return std::nullopt;
        entry = expectedHandle ? record(*expectedHandle) : nullptr;
        if (expectedHandle) {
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

    std::optional<MotionKind> WindowAnimationRuntime::retargeted_motion(
        const Tracked &window, const Observation &observation) noexcept {
        const auto &goal = observation.goal_body;
        if (!window.driven || detail::same_box(goal, window.last_warp) ||
            detail::same_box(goal, window.goal))
            return std::nullopt;
        return goal.w != window.goal.w || goal.h != window.goal.h ? MotionKind::Resize
                                                                  : MotionKind::Move;
    }

    void WindowAnimationRuntime::frame(const FrameStamp &stamp) {
        const auto ticket = callback_ticket();
        const auto warpActive = [this] { return m_warps.active(); };
        const auto takeExpired = [this] { return m_tracked.take_expired(); };
        const auto forget = [this](
                                WindowId window_id) { m_port.forget_window_reference(window_id); };
        const auto tickScreensOp = [this, &stamp] { tick_screens(stamp); };
        const auto stepMapped = [this, &stamp](const CallbackLifetime::Ticket &step_ticket) {
            m_tracked.for_each_existing(
                step_ticket, [&](Tracked &window) { frame_mapped(window, stamp); });
        };
        const auto stepDying = [this, &stamp](Record &entry) { frame_dying(entry, stamp); };
        m_core.frame(ticket,
            WindowAnimationCore::FramePort{warpActive, takeExpired, forget},
            WindowAnimationCore::FrameBackend{tickScreensOp, stepMapped, stepDying});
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
        for (const auto *backend : m_backends) {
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
                if (window_evidence::lifecycle_enabled() && entry.window_lifecycle)
                    std::fprintf(stderr,
                        "[hyprimate] window-lifecycle terminal branch=monitor-changed window=%llu "
                        "handle=%u:%u monitor=%llu fadeout=%llu frame=0\n",
                        static_cast<unsigned long long>(entry.ORIGIN),
                        entry.IDENTITY_HANDLE.index,
                        entry.IDENTITY_HANDLE.generation,
                        static_cast<unsigned long long>(entry.monitor),
                        static_cast<unsigned long long>(entry.fadeout()));
#endif
                end(entry.IDENTITY_HANDLE, End::Interrupted);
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
                !supports_output_geometry_changes(entry.IDENTITY_HANDLE))
                return;
            const auto handleValue = entry.IDENTITY_HANDLE;
            const auto id = entry.ORIGIN;
            const auto footprintValue = entry.footprint;
            const auto *window = tracked(id);
            if (!window) {
                end(handleValue, End::Interrupted);
                return;
            }
            const auto incarnationValue = window->incarnation;
            const auto observation = m_port.observe(window->window);
            window = tracked(id);
            if (!window || window->incarnation != incarnationValue ||
                window->handle != handleValue || !mapped_record(handleValue))
                return;
            if (observation && observation->monitor != monitor &&
                public_mapped_source_allowed(*window, *observation) &&
                detail::current_output_matches(m_port, *observation)) {
                if (is_usable(footprintValue)) detail::damage_box(m_port, footprintValue, true);
                m_port.schedule(monitor);
                m_port.schedule(observation->monitor);
                m_port.recheck_scanout(monitor);
                m_port.recheck_scanout(observation->monitor);
            } else {
                end(handleValue, End::Interrupted);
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
        const auto monitorFacts = [this](
                                      MonitorId monitor) { return m_port.monitor_facts(monitor); };
        const auto damageValue = [this](const Box &box) { m_port.damage(box); };
        const auto scheduleValue = [this](MonitorId monitor) { m_port.schedule(monitor); };
        const auto suppressNative = [this](std::uint64_t fadeout, bool blank_open) {
            m_port.suppress_native(fadeout, blank_open);
        };
        const auto needsFrameOp = [this](MonitorId monitor) { return needs_frame(monitor); };
        const auto retire = [this](const Record &entry) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (window_evidence::lifecycle_enabled() && entry.window_lifecycle &&
                !entry.is_mapped())
                std::fprintf(stderr,
                    "[hyprimate] window-lifecycle terminal branch=stop-cleanup window=%llu "
                    "handle=%u:%u monitor=%llu fadeout=%llu frame=0\n",
                    static_cast<unsigned long long>(entry.ORIGIN),
                    entry.IDENTITY_HANDLE.index,
                    entry.IDENTITY_HANDLE.generation,
                    static_cast<unsigned long long>(entry.monitor),
                    static_cast<unsigned long long>(entry.fadeout()));
#endif
            end(entry.IDENTITY_HANDLE, End::Interrupted);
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
        for (const auto *backend : m_backends) {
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
            WindowAnimationCore::ResetPort{
                monitorFacts, damageValue, scheduleValue, suppressNative},
            WindowAnimationCore::ResetBackend{needsFrameOp, retire, clear_screens});
    }

    void WindowAnimationRuntime::reload() {
        std::vector<MonitorId> outputs;
        for (std::size_t index = 0; index < m_core.screen_frame_count(); ++index) {
            const auto monitor = m_core.screen_monitor_at(index);
            if (screen_needs_frame(monitor)) outputs.push_back(monitor);
        }
        reset(true);
        const auto ticket = callback_ticket();
        for (const auto monitor : outputs) {
            m_port.recheck_scanout(monitor);
            if (!ticket.valid()) return;
        }
        m_tracked.for_each_existing(ticket, [&](const Tracked &window) {
            if (window.handle) return;
            const auto idValue = window.id;
            const auto incarnationValue = window.incarnation;
            const auto ref = window.window;
            auto previous = m_port.observe(ref);
            if (!ticket.valid()) return;
            auto *current = m_tracked.find(idValue, incarnationValue);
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
