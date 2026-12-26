#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <optional>
#include <utility>

#include "Profiling.hpp"
#include "StyleContract.hpp"
#include "WindowAnimationClock.hpp"
#include "WindowAnimationGeometry.hpp"
#include "WindowAnimationRuntime.hpp"
#include "WindowCloseAdmission.hpp"
#include "WindowCloseBind.hpp"
#include "WindowDyingFrame.hpp"
#include "diagnostics/WindowEvidence.hpp"
#include "perf/Diagnostics.hpp"
#include "shared/ScopeExit.hpp"

namespace hyprimate::animation {
    void WindowAnimationRuntime::close(WindowId window_id, Clock::time_point now) {
        auto *window = tracked(window_id);
#ifdef HYPRIMATE_DIAGNOSTICS
        if (hyprimate::window_evidence::enabled())
            std::fprintf(stderr,
                "[hyprimate] close request window=%llu tracked=%d\n",
                static_cast<unsigned long long>(window_id),
                window != nullptr);
#endif
        if (window == nullptr) {
            return;
        }
        const auto native = m_tracked.borrow(*window, callback_ticket());
        const auto &ticket = native.ticket();
        const auto &window_value = native.reference();
        const auto kindValue = m_core.policy().close_style.value_or(m_core.policy().style);
        bool paper_close_request = true;
        selected(kindValue, [&](IWindowEffectBackend &backend) {
            paper_close_request = backend.requests_drawn_open_close();
        });
        window = native.reborrow(m_tracked);
        if (!window) return;
        if (!window->handle && window->interrupted_drawn_open == kindValue && paper_close_request)
            return;
        const auto abandonEnding = [&] {
            if (!window->handle) return;
            const auto *pending = record_including_ending(*window->handle);
            if (pending && pending->ending) {
                window->handle.reset();
                window->admission.clear_exclusive();
            }
        };
        abandonEnding();
        const auto originalHandle = window->handle;
        if (window->handle) {
            const auto *existing = record(*window->handle);
            if (existing != nullptr && !existing->is_mapped()) {
                return;
            }
        }
        const auto originalOwner = [&] {
            window = native.reborrow_owner(m_tracked, originalHandle);
            return window && (!originalHandle || mapped_record(*originalHandle));
        };
        auto observation = m_port.observe(window_value);
        if (!originalOwner()) return;
        bool drawn_open = false, cross_effect = false;
        if (originalHandle) {
            const bool drawnClose = m_port.supports_drawn_worker_close();
            if (!originalOwner()) return;
            visit(*originalHandle, [&](IWindowEffectBackend &backend) {
                drawn_open = drawnClose && backend.uses_drawn_open_close(*originalHandle);
                cross_effect = originalHandle->style == kindValue &&
                               backend.switches_close_effect(*originalHandle);
            });
        }
        if (!originalOwner()) return;
        const bool drawnHandoff = drawn_open && window->handle &&
                                  window->handle->style == kindValue && paper_close_request &&
                                  !cross_effect;
        CloseAdmissionFacts admission_facts;
        admission_facts.policy = m_core.policy();
        admission_facts.window = window_id;
        admission_facts.handle = originalHandle;
        admission_facts.observation = observation;
        admission_facts.previous = window->previous;
        admission_facts.drawn_open = drawn_open;
        admission_facts.drawn_handoff = drawnHandoff;
        admission_facts.original_style_matches_kind =
            window->handle && window->handle->style == kindValue;
        admission_facts.cross_effect = cross_effect;
        const auto stillMappedHandle = [&](Handle handle) {
            window = native.reborrow_owner(m_tracked, handle);
            return window && mapped_record(handle);
        };
        const auto detach = [&](Handle handle) { detach_transformer(window_value, handle); };
        bool handingOver = false;
        const ScopeExit cancelHandoff{[&] {
            if (handingOver) m_port.finish_effect_handoff(window_id, std::nullopt);
        }};
        const auto finish = [&](Handle handle, End why) {
            if (cross_effect && handle == originalHandle) {
                m_port.stage_effect_handoff(window_id, handle);
                handingOver = true;
            }
            end(handle, why);
        };
        auto admitted = WindowCloseAdmission::admit_pre_style(m_core,
            ticket,
            admission_facts,
            {
                .still_current = [&] { return originalOwner(); },
                .still_mapped_handle = stillMappedHandle,
                .observe = [&] { return m_port.observe(window_value); },
                .previous = [&]() -> std::optional<Observation> {
                    const auto *live = native.reborrow_owner(m_tracked, originalHandle);
                    return live ? live->previous : std::nullopt;
                },
                .public_source_allowed =
                    [&](const Observation &candidate) {
                        const auto *live = native.reborrow_owner(m_tracked, originalHandle);
                        return live && public_mapped_source_allowed(*live, candidate);
                    },
                .mapped_blur_required = [&] { return m_port.mapped_blur_required(window_value); },
                .workspace_switch =
                    [&](MonitorId monitor) { return m_port.workspace_switch(monitor); },
                .session_unlocked = [&] { return m_port.session_unlocked(); },
                .identity_matches = [&] { return m_port.identity(window_value) == window_id; },
                .monitor_facts = [&](MonitorId monitor) { return m_port.monitor_facts(monitor); },
                .select_worker_serial =
                    [&] {
                        std::uint64_t serial = 0;
                        if (originalHandle)
                            visit(*originalHandle, [&](IWindowEffectBackend &backend) {
                                serial = backend.select_mapped_worker_continuation(*originalHandle);
                            });
                        return serial;
                    },
                .prepare_drawn_close =
                    [&](std::uint64_t serial) {
                        bool prepared = false;
                        if (originalHandle)
                            visit(*originalHandle, [&](IWindowEffectBackend &backend) {
                                prepared =
                                    backend.prepare_drawn_mapped_close(*originalHandle, serial);
                            });
                        return prepared;
                    },
                .prepare_mapped_close_or_revoke =
                    [&] {
                        if (originalHandle)
                            visit(*originalHandle, [&](IWindowEffectBackend &backend) {
                                if (backend.supports_prepare_mapped_close())
                                    backend.prepare_mapped_close(*originalHandle);
                                else
                                    backend.revoke_mapped_worker(*originalHandle);
                            });
                    },
                .revoke_worker =
                    [&] {
                        if (originalHandle)
                            visit(*originalHandle, [&](IWindowEffectBackend &backend) {
                                backend.revoke_mapped_worker(*originalHandle);
                            });
                    },
                .release_drive =
                    [&] {
                        if (auto *live = native.reborrow_owner(m_tracked, originalHandle))
                            release_drive(*live);
                    },
                .can_retain =
                    [&] {
                        bool retain = true;
                        if (originalHandle)
                            visit(*originalHandle, [&](IWindowEffectBackend &backend) {
                                retain = backend.can_retain_close(*originalHandle);
                            });
                        return retain;
                    },
                .acquire = [&](const Observation &candidate) -> std::optional<Handle> {
                    auto *live = native.reborrow_owner(m_tracked, std::nullopt);
                    if (!live) return std::nullopt;
                    return acquire(*live, candidate, 0, kindValue);
                },
                .neighbourhood = [&] { return m_port.neighbourhood(window_value); },
                .next_seed = [&] { return next_seed(); },
                .abandon_ending =
                    [&] {
                        window = native.reborrow(m_tracked);
                        if (window) abandonEnding();
                    },
                .tracked_without_handle =
                    [&] {
                        window = native.reborrow_owner(m_tracked, std::nullopt);
                        return window != nullptr;
                    },
                .report_rejected =
                    [&]([[maybe_unused]] const CloseRejectionFacts &rejected) {
#ifdef HYPRIMATE_DIAGNOSTICS
                        if (hyprimate::window_evidence::enabled())
                            std::fprintf(stderr,
                                "[hyprimate] close admission rejected enabled=%d inert=%d "
                                "closing=%d available=%d observation=%d mapped=%d fullscreen=%d "
                                "capture=%d body=%d scale=%.6f\n",
                                rejected.enabled,
                                rejected.inert,
                                rejected.closing,
                                rejected.available,
                                rejected.observation.has_value(),
                                rejected.observation && rejected.observation->mapped,
                                rejected.observation && rejected.observation->fullscreen,
                                rejected.observation && is_usable(rejected.observation->capture),
                                rejected.observation && is_usable(rejected.observation->body),
                                rejected.observation ? rejected.observation->scale : 0.0);
#endif
                    },
                .detach_transformer = detach,
                .end = finish,
            },
            now);
        if (admitted.outcome != CloseAdmissionOutcome::StandardReady || !admitted.ready) return;
        const auto handle = admitted.ready->handle;
        observation = admitted.ready->observation;
        auto event_place = std::move(admitted.ready->place);
        const auto drawnWorkerClose = admitted.ready->drawn_worker_close;
        const auto currentOwner = [&] { return stillMappedHandle(handle); };
        if (!currentOwner()) return;
        event_place.opening_edge = window->admission.opening_edge;
        if (window->driven) {
            if (!m_warps.active() && is_usable(observation->goal_body) &&
                !detail::same_box(observation->goal_body, window->last_warp))
                window->goal = observation->goal_body;
            event_place.goal_body = window->goal;
            event_place.rest_capture = detail::rest_capture(*observation, window->goal);
        }
        CloseStart result = CloseStart::Declined;
        CloseStyleCapabilities caps;
        {
            const InFlightDraw flight{*this, handle};
            visit(handle, [&](IWindowEffectBackend &backend) {
                caps.public_only = backend.traits().public_close_only;
                if (caps.public_only &&
                    (observation->no_screen_share || !m_port.session_unlocked() ||
                        observation->window != window_id ||
                        m_port.identity(window_value) != window_id))
                    return;
                const perf::CpuScope profile{
                    profile_key(backend.kind(), "close"), perf::Phase::Setup};
#ifdef HYPRIMATE_DIAGNOSTICS
                if (hyprimate::window_evidence::enabled()) {
                    if (const auto duration = backend.close_duration())
                        std::fprintf(stderr,
                            "[hyprimate] close effective duration seconds=%.6f\n",
                            *duration);
                }
#endif
                if (!currentOwner()) return;
                result = backend.close(handle, event_place);
                if (!currentOwner()) return;
                caps.window_lifecycle = backend.uses_window_lifecycle(handle);
                caps.recenter = caps.window_lifecycle && backend.recenter_close(handle);
                caps.retained_recenter = backend.retained_close_recenter(handle);
                caps.retained_recenter_available =
                    backend.retained_close_recenter_available(handle);
                caps.allows_blur = backend.traits().draws_under_blur;
                caps.allows_pre_blur = backend.close_blur_safe(handle);
                caps.requires_posed_blur = backend.requires_posed_close_blur(handle);
                caps.native_close_blur = backend.close_uses_native_blur(handle);
            });
        }
#ifdef HYPRIMATE_DIAGNOSTICS
        if (hyprimate::window_evidence::enabled())
            std::fprintf(stderr,
                "[hyprimate] smoke close admission result=%u public=%d lifecycle=%d\n",
                static_cast<unsigned>(result),
                caps.public_only,
                caps.window_lifecycle);
#endif
#ifdef HYPRIMATE_DIAGNOSTICS
        if (hyprimate::window_evidence::lifecycle_enabled() && result == CloseStart::Declined)
            std::fprintf(stderr,
                "[hyprimate] window-lifecycle admission branch=style-declined window=%llu "
                "handle=%u:%u monitor=%llu fadeout=0\n",
                static_cast<unsigned long long>(window_id),
                handle.index,
                handle.generation,
                static_cast<unsigned long long>(observation->monitor));
#endif
        if (!currentOwner()) return;
        const auto outcome = WindowCloseAdmission::publish_standard(m_core,
            ticket,
            handle,
            *observation,
            std::move(event_place),
            caps,
            result,
            drawnWorkerClose,
            now,
            {.still_current = stillMappedHandle, .detach_transformer = detach, .end = finish});
        if (outcome == CloseAdmissionOutcome::StandardCapture && handingOver) {
            handingOver = false;
            m_port.finish_effect_handoff(window_id, handle);
        }
    }
    void WindowAnimationRuntime::bind_fadeout(
        WindowId window_id, const FadeoutFacts &fadeout, OwnedWindowImage image) {
        auto *window = tracked(window_id);
#ifdef HYPRIMATE_DIAGNOSTICS
        if (hyprimate::window_evidence::enabled())
            std::fprintf(stderr,
                "[hyprimate] close bind request window=%llu fadeout=%llu tracked=%d handle=%d\n",
                static_cast<unsigned long long>(window_id),
                static_cast<unsigned long long>(fadeout.fadeout),
                window != nullptr,
                window && window->handle.has_value());
#endif
        if (window == nullptr || !window->handle) {
            return;
        }
        const auto currentHandle = *window->handle;
        const auto native = m_tracked.borrow(*window, callback_ticket());
        const auto incarnationValue = native.incarnation();
        const auto &callback = native.ticket();
        auto *entry = record(currentHandle);
#ifdef HYPRIMATE_DIAGNOSTICS
        if (hyprimate::window_evidence::enabled())
            std::fprintf(stderr,
                "[hyprimate] smoke close bind pending=%d\n",
                entry != nullptr && entry->is_pending());
#endif
        if (entry == nullptr || !entry->is_pending()) {
            return;
        }
        const auto &window_value = native.reference();
        const auto stillPending = [&] {
            window = native.reborrow_owner(m_tracked, currentHandle);
            if (!window) return false;
            entry = record(currentHandle);
            return entry && entry->is_pending();
        };
        auto observation = m_port.observe(window_value);
        if (!stillPending()) return;
        const auto countValue = m_core.dying_count();
        const bool alreadyBound = m_core.reserves_fadeout(fadeout.fadeout);
        const bool blurAllowed = WindowAnimationCore::close_blur_allowed(*entry, fadeout);
        const bool initializeClose =
            entry->pending().close.public_close_only && entry->pending().owns();
        const bool initializeStyle = initializeClose && !entry->pending().blank_open();
        PendingCloseBindFacts bind_facts{.fadeout = fadeout,
            .observation = observation,
            .origin = entry->ORIGIN,
            .handle = currentHandle,
            .monitor = entry->monitor,
            .workspace = entry->workspace,
            .output_transform = entry->closing().place.output_transform,
            .since = entry->pending().since,
            .source_device = entry->source_device,
            .captured_scale = entry->captured_scale,
            .dying_count = countValue,
            .public_close_only = entry->closing().public_close_only,
            .no_screen_share = entry->no_screen_share,
            .requires_posed_blur = entry->closing().requires_posed_close_blur,
            .drawn_worker_close = entry->pending().drawn_worker_close,
            .centered_close_supported = entry->pending().centered_close_supported,
            .lifecycle = entry->window_lifecycle,
            .recenter_close = entry->closing().recenter_close,
            .blur_allowed = blurAllowed,
            .already_bound = alreadyBound,
            .initialize_close = initializeClose,
            .initialize_style = initializeStyle,
            .recenter = entry->pending().retained_close_recenter};
        const auto reportBlurDenied = [&] { m_port.report_required_close_blur_denied(); };
        const auto publicIdentityAllowed = [&] {
            return m_port.identity(window_value) == window_id && m_port.session_unlocked();
        };
        const auto currentOutputMatches = [&] {
            return detail::current_output_matches(m_port, *observation);
        };
        const auto acceptsPartialSource = [&] {
            bool partial_source = false;
            visit(currentHandle, [&](IWindowEffectBackend &backend) {
                partial_source = backend.accepts_partial_close_source(currentHandle);
            });
            return partial_source;
        };
        const auto bindContinuationRevision = m_continuation_revision;
        const auto factsStillCurrent = [&] {
            if (!callback.valid() || m_continuation_revision != bindContinuationRevision)
                return false;
            auto *current = record(currentHandle);
            const auto *current_window = tracked(window_id);
            return current && current->is_pending() && current->IDENTITY_HANDLE == currentHandle &&
                   current->IDENTITY_HANDLE.generation == bind_facts.handle.generation &&
                   current->phase.index() == 1 && current->pending().since == bind_facts.since &&
                   current->ORIGIN == bind_facts.origin && current_window &&
                   current_window->incarnation == incarnationValue &&
                   current_window->handle == currentHandle;
        };
        const PendingCloseBindHooks bindHooks{stillPending,
            factsStillCurrent,
            reportBlurDenied,
            publicIdentityAllowed,
            currentOutputMatches,
            acceptsPartialSource};
        const auto bindPlan = WindowCloseBind::validate(bind_facts, bindHooks);
        if (!bindPlan.proceed) {
            if (bindPlan.reason == PendingCloseBindPlan::Reason::Stale) return;
#ifdef HYPRIMATE_DIAGNOSTICS
            if (hyprimate::window_evidence::enabled()) {
                if (bindPlan.reason == PendingCloseBindPlan::Reason::Facts)
                    std::fprintf(stderr,
                        "[hyprimate] smoke close bind rejected facts: observation=%d "
                        "monitor=%d scale=%d age=%.6f fadeout=%d alive=%d image=%d alpha=%.6f "
                        "blur_allowed=%d already_bound=%d count=%zu\n",
                        bind_facts.observation.has_value(),
                        bind_facts.observation &&
                            bind_facts.observation->monitor == bind_facts.monitor &&
                            bind_facts.fadeout.monitor == bind_facts.monitor,
                        bind_facts.observation &&
                            bind_facts.observation->scale == bind_facts.captured_scale &&
                            bind_facts.fadeout.scale == bind_facts.captured_scale,
                        std::chrono::duration<double>(bind_facts.fadeout.now - bind_facts.since)
                            .count(),
                        bind_facts.fadeout.fadeout != 0,
                        bind_facts.fadeout.alive,
                        bind_facts.fadeout.image_available,
                        bind_facts.fadeout.alpha,
                        bind_facts.blur_allowed,
                        bind_facts.already_bound,
                        bind_facts.dying_count);
                else if (bindPlan.reason == PendingCloseBindPlan::Reason::LifecycleCrop)
                    std::fprintf(stderr,
                        "[hyprimate] smoke close bind rejected crop: source=(%.3f,%.3f %.3fx%.3f) "
                        "image=%.3fx%.3f proof=%d\n",
                        bind_facts.source_device.x,
                        bind_facts.source_device.y,
                        bind_facts.source_device.w,
                        bind_facts.source_device.h,
                        bind_facts.fadeout.image_size.x,
                        bind_facts.fadeout.image_size.y,
                        bind_facts.fadeout.snapshot_paint.has_value());
                else if (bindPlan.reason == PendingCloseBindPlan::Reason::RecenterExterior)
                    std::fputs("[hyprimate] close bind rejected uncertified exterior\n", stderr);
            }
#endif
            abort_capture(currentHandle);
            return;
        }
        const bool centeredClose = bindPlan.centered_close;
        const bool closeInteriorOnly = bindPlan.close_interior_only;
        bool retained = false;
        try {
            retained = m_port.bind_fadeout(currentHandle, fadeout.fadeout, image);
        } catch (...) {
            if (callback.valid()) abort_capture(currentHandle);
            throw;
        }
        if (!stillPending()) return;
        if (!retained) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (hyprimate::window_evidence::enabled())
                std::fputs("[hyprimate] smoke close bind rejected retained image\n", stderr);
#endif
            abort_capture(currentHandle);
            return;
        }
#ifdef HYPRIMATE_DIAGNOSTICS
        const auto lifecycle_bind_terminal = [&](const char *branch) {
            const auto *current = record(currentHandle);
            if (!hyprimate::window_evidence::lifecycle_enabled() || !current ||
                !current->window_lifecycle)
                return;
            std::fprintf(stderr,
                "[hyprimate] window-lifecycle terminal branch=%s window=%llu handle=%u:%u "
                "monitor=%llu fadeout=%llu frame=0\n",
                branch,
                static_cast<unsigned long long>(current->ORIGIN),
                currentHandle.index,
                currentHandle.generation,
                static_cast<unsigned long long>(current->monitor),
                static_cast<unsigned long long>(fadeout.fadeout));
        };
#endif
        if (initializeStyle) {
            const InFlightDraw flight{*this, currentHandle};
            entry->last_step = fadeout.now;
            entry->last_frame = 0;
            entry->stall_count = 0;
            auto step = detail::dying_step(entry->closing().place,
                entry->source_device,
                entry->captured_scale,
                initializeClose,
                entry->monitor,
                0);
            ContinuationAdvance continuation{};
            if (m_port.has_continuation() && m_port.has_continuation_stamp()) {
                const auto stamp = m_port.continuation_stamp(entry->monitor);
                continuation = {m_port.continuation_host(),
                    currentHandle,
                    stamp.value_or(FrameStamp{}),
                    fadeout.fadeout,
                    true};
                if (!stillPending()) return;
                step.continuation = &continuation;
                step.model_frame = stamp ? stamp->frame : 0;
                step.window = entry->ORIGIN;
                step.event_seed = entry->continuation_event_seed;
            }
            visit(currentHandle, [&](IWindowEffectBackend &backend) {
                if (entry->window_lifecycle && entry->closing().recenter_close) {
                    bool bound = false;
                    if (closeInteriorOnly) {
                        bound = backend.bind_interior_close_source(
                            currentHandle, entry->source_device, fadeout.image_size, image);
                    } else if (backend.supports_recentered_close_source()) {
                        bound = backend.bind_recentered_close_source(currentHandle,
                            entry->source_device,
                            fadeout.snapshot_paint->bounds_device,
                            fadeout.image_size,
                            image);
                    }
                    const bool unlocked = m_port.session_unlocked();
                    if (!stillPending()) return;
                    if (!unlocked || !bound) {
                        entry->current = {.interrupted = true};
                        return;
                    }
                } else if (backend.supports_close_source()) {
                    const bool unlocked = m_port.session_unlocked();
                    if (!stillPending()) return;
                    const bool bound = unlocked && backend.bind_close_source(
                                                       currentHandle, entry->source_device, image);
                    if (!stillPending()) return;
                    if (!bound) {
                        entry->current = {.interrupted = true};
                        return;
                    }
                } else if (entry->window_lifecycle) {
                    entry->current = {.interrupted = true};
                    return;
                }
                if (backend.traits().public_close_only) {
                    const perf::CpuScope profile{
                        profile_key(backend.kind(), "close"), perf::Phase::Update};
                    const auto initial = backend.initial_close_frame(currentHandle, step);
                    if (!stillPending()) return;
                    entry->current = initial;
                }
                if (entry->current.running && entry->current.publish_projected_work) {
                    const bool authorized = backend.authorize_projected_mapped(
                        currentHandle, ProjectedMappedFacts{entry->source_device, step});
                    if (!stillPending()) return;
                    if (!authorized) entry->current = {.interrupted = true};
                }
            });
            if (!stillPending()) return;
            if (entry->current.interrupted) {
#ifdef HYPRIMATE_DIAGNOSTICS
                if (hyprimate::window_evidence::enabled())
                    std::fputs("[hyprimate] smoke close bind rejected initial frame\n", stderr);
#endif
#ifdef HYPRIMATE_DIAGNOSTICS
                lifecycle_bind_terminal("initial-frame-interrupted");
#endif
                abort_capture(currentHandle);
                return;
            }
        }
        entry->no_screen_share |= observation->no_screen_share || fadeout.no_screen_share;
        auto pending = std::move(entry->pending());
        auto dying = WindowCloseBind::plan_dying(
            pending, fadeout, centeredClose, closeInteriorOnly, entry->window_lifecycle);
#ifdef HYPRIMATE_DIAGNOSTICS
        if (hyprimate::window_evidence::enabled())
            std::fprintf(stderr,
                "[hyprimate] smoke close bound initialized=%d running=%d\n",
                initializeStyle,
                entry->current.running);
#endif
        if (pending.owns()) {
            entry->bind_owned({.state = std::move(dying),
                .captured_alpha = fadeout.alpha,
                .blank_open = pending.blank_open()});
        } else {
            entry->bind_native({.state = std::move(dying)});
        }
        const auto boundRecord = [&]() -> Record * {
            if (!callback.valid()) return nullptr;
            auto *current = record(currentHandle);
            return current && current->is_dying() && current->fadeout() == fadeout.fadeout
                       ? current
                       : nullptr;
        };
        const auto initialView = initializeClose ? std::optional{dying_view(*entry)} : std::nullopt;
        const auto bindGeometry = WindowCloseBind::rollback_if_geometry_rejected(m_core,
            currentHandle,
            callback,
            fadeout.fadeout,
            initialView,
            std::move(pending),
            [&](const Record &bound, const DyingView &view) {
                return lifecycle_close_geometry_allowed(bound, view);
            });
        if (bindGeometry == WindowCloseBind::GeometryRollback::Stale) return;
        if (bindGeometry == WindowCloseBind::GeometryRollback::RolledBack) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (hyprimate::window_evidence::enabled())
                std::fputs("[hyprimate] close bind rejected lifecycle geometry\n", stderr);
            lifecycle_bind_terminal("initial-geometry-rejected");
#endif
            abort_capture(currentHandle);
            return;
        }
        entry = boundRecord();
        if (!entry) return;
        if (entry->is_owned()) {
            entry->owned().defer_native_suppression = entry->window_lifecycle &&
                                                      entry->current.owner_pending &&
                                                      !entry->dying().centered_close;
        }
        if (entry->is_owned() && !entry->dying().centered_close &&
            !entry->owned().defer_native_suppression) {
            try {
                m_port.suppress_native(fadeout.fadeout, true);
            } catch (...) {
                if (initializeClose) {
#ifdef HYPRIMATE_DIAGNOSTICS
                    lifecycle_bind_terminal("suppress-native-exception");
#endif
                    end(currentHandle, End::Interrupted);
                }
                throw;
            }
        }
        if (!boundRecord()) return;
        window = tracked(window_id);
        if (window != nullptr && window->incarnation == incarnationValue &&
            window->handle == currentHandle) {
            release_drive(*window);
        }
        if (!callback.alive()) return;
        window = tracked(window_id);
        if (window != nullptr && window->incarnation == incarnationValue &&
            window->handle == currentHandle) {
            window->handle.reset();
            m_port.forget_window_reference(window_id);
            if (!callback.alive()) return;
            m_tracked.forget(window_id, incarnationValue);
        }
        entry = boundRecord();
        if (entry == nullptr) return;
        if (initializeClose) {
            if (!entry->current.running) {
                if (entry->dying().centered_close) {
                    end(currentHandle, End::Interrupted);
                    return;
                }
                // An intentionally empty close still owns this fadeout; native must not flash.
                const auto monitorValue = entry->monitor;
#ifdef HYPRIMATE_DIAGNOSTICS
                lifecycle_bind_terminal("initial-frame-completed");
#endif
                end(currentHandle, End::Completed);
                m_port.schedule(monitorValue);
                return;
            }
            entry->dying().awaiting_close_presentation = !entry->current.owner_pending;
            if (entry->dying().centered_close) {
                const auto original = detail::dying_footprint(
                    entry->source_device, entry->closing().place.screen, entry->captured_scale);
                if (is_usable(original)) detail::damage_box(m_port, original, true);
                entry = boundRecord();
                if (!entry) return;
            }
            const auto footprintValue = entry->footprint;
            if (is_usable(footprintValue))
                detail::damage_box(m_port, footprintValue, entry->window_lifecycle);
            entry = boundRecord();
            if (entry == nullptr) return;
            if (!entry->current.owner_pending) {
                damage_dying(*entry, *initialView);
                entry = boundRecord();
                if (!entry) return;
            }
        }
        if (entry->closing().native_close_blur) damage_native_close_blur(*entry, &fadeout);
        entry = boundRecord();
        if (entry != nullptr) m_port.schedule(entry->monitor);
    }
    std::optional<FadeoutFacts> WindowAnimationRuntime::continuation_close_facts(
        std::uint64_t fadeout) const {
        if (const auto *found = m_core.find_dying(fadeout)) {
            const auto &entry = *found;
            auto facts = entry.dying().fadeout_info;
            facts.continuation_owner = entry.dying().continuation_close_owner;
            facts.alive =
                entry.window_lifecycle && entry.is_owned() &&
                entry.dying().continuation_close_owner && !entry.no_screen_share &&
                WindowAnimationCore::close_blur_allowed(entry, entry.dying().fadeout_info);
#ifdef HYPRIMATE_DIAGNOSTICS
            if (!facts.alive)
                std::fprintf(stderr,
                    "[hyprimate] owned close facts dead lifecycle=%u life=%u owned=%u owner=%u "
                    "protected=%u blur=%u\n",
                    unsigned(entry.window_lifecycle),
                    unsigned(entry.phase.index()),
                    unsigned(entry.is_owned()),
                    unsigned(bool(entry.dying().continuation_close_owner)),
                    unsigned(entry.no_screen_share),
                    unsigned(WindowAnimationCore::close_blur_allowed(
                        entry, entry.dying().fadeout_info)));
#endif
            facts.no_screen_share = entry.no_screen_share;
            const auto handle = entry.IDENTITY_HANDLE;
            const auto ticket = callback_ticket();
            if (const auto available = m_port.fadeout_image_available(handle)) {
                facts.image_available = *available;
                if (!ticket.valid() || !record(handle)) return std::nullopt;
            }
            return facts;
        }
        return std::nullopt;
    }

    bool WindowAnimationRuntime::lifecycle_close_geometry_allowed(
        const Record &entry, const DyingView &view) const {
        const auto canvas = WindowAnimationCore::lifecycle_close_canvas(entry, view);
        if (!canvas) return false;
        bool allowed = false;
        visit(entry.IDENTITY_HANDLE, [&](const IWindowEffectBackend &backend) {
            allowed = backend.accepts_mapped_capture(*canvas, 1.0).value_or(false);
        });
        return allowed;
    }
    void WindowAnimationRuntime::damage_dying(Record &entry, const DyingView &view) {
        const auto &bounds = view.bounds_device;
        const auto &screen = entry.closing().place.screen;
        entry.footprint = detail::dying_footprint(bounds, screen, entry.captured_scale);
        if (entry.window_lifecycle ? detail::raster_safe(entry.footprint, entry.captured_scale)
                                   : is_usable(entry.footprint)) {
            detail::damage_box(m_port, entry.footprint, entry.window_lifecycle);
        }
    }
    void WindowAnimationRuntime::damage_native_close_blur(
        Record &entry, const FadeoutFacts *fadeout) {
        const Box previous = entry.dying().native_blur_footprint;
        entry.dying().native_blur_footprint = {};
        if (fadeout && fadeout->alive && fadeout->pre_blur && fadeout->pre_blur_info) {
            const auto visible =
                detail::clip_output_bounds(fadeout->pre_blur_info->box, fadeout->image_size);
            if (is_usable(visible))
                entry.dying().native_blur_footprint = detail::dying_footprint(
                    visible, entry.closing().place.screen, entry.captured_scale);
        }
        const auto footprint = entry.dying().native_blur_footprint;
        if (is_usable(previous) && !detail::same_box(previous, footprint))
            detail::damage_box(m_port, previous, true);
        if (is_usable(footprint)) detail::damage_box(m_port, footprint, true);
    }
    bool WindowAnimationRuntime::public_close_revoked(Record &entry) {
        return WindowDyingFrame::revoked(m_core,
            entry.IDENTITY_HANDLE,
            callback_ticket(),
            {[&](WindowId origin) -> std::optional<OwnerPrivacy> {
                 return m_port.owner_privacy(origin);
             },
                [&](std::uint64_t fadeout) { return m_port.fadeout_facts(fadeout); },
                [&] { return m_port.session_unlocked(); }});
    }
    void WindowAnimationRuntime::frame_dying(Record &entry, const FrameStamp &stamp) {
        if (entry.is_mapped() || entry.monitor != stamp.monitor) {
            return;
        }
        const auto currentHandle = entry.IDENTITY_HANDLE;
        const auto frameTicket = callback_ticket();
        const auto stillCurrent = [&] {
            const auto *current = frameTicket.valid() ? record(currentHandle) : nullptr;
            return current && current->is_dying();
        };
#ifdef HYPRIMATE_DIAGNOSTICS
        const auto lifecycle_terminal = [&](const char *branch) {
            const auto *current = record(currentHandle);
            if (!window_evidence::lifecycle_enabled() || !current || !current->window_lifecycle)
                return;
            std::fprintf(stderr,
                "[hyprimate] window-lifecycle terminal branch=%s window=%llu handle=%u:%u "
                "monitor=%llu fadeout=%llu frame=%llu\n",
                branch,
                static_cast<unsigned long long>(current->ORIGIN),
                currentHandle.index,
                currentHandle.generation,
                static_cast<unsigned long long>(current->monitor),
                static_cast<unsigned long long>(current->fadeout()),
                static_cast<unsigned long long>(stamp.frame));
        };
#endif
        const auto pendingPhase =
            WindowDyingFrame::pending_phase(m_core, currentHandle, frameTicket, stamp.now);
        if (pendingPhase == DyingPendingPhase::PendingTimeout) {
#ifdef HYPRIMATE_DIAGNOSTICS
            lifecycle_terminal("pending-capture-timeout");
#endif
            abort_capture(currentHandle);
            return;
        }
        if (pendingPhase == DyingPendingPhase::Pending || pendingPhase == DyingPendingPhase::Stale)
            return;
        if (pendingPhase == DyingPendingPhase::NotPending && entry.stepped &&
            entry.last_frame == stamp.frame) {
            return;
        }
        const auto fadeout = entry.fadeout() ? m_port.fadeout_facts(entry.fadeout()) : std::nullopt;
        if (!stillCurrent()) return;
        const bool refreshed = m_core.refresh_fadeout(
            currentHandle,
            fadeout,
            frameTicket,
            [&](MonitorId monitor) { return m_port.monitor_facts(monitor); },
            [&](std::uint64_t id, bool suppress) { m_port.suppress_native(id, suppress); });
        if (!stillCurrent()) return;
        if (!refreshed) {
#ifdef HYPRIMATE_DIAGNOSTICS
            lifecycle_terminal("refresh-fadeout-failed");
#endif
            if (entry.no_screen_share || (fadeout && fadeout->no_screen_share) ||
                !m_port.session_unlocked()) {
                m_port.revoke_continuation(currentHandle);
            }
            if (entry.window_lifecycle || entry.dying().centered_close)
                interrupt_public_close(currentHandle);
            else
                end(currentHandle, End::Completed);
            return;
        }
        if (m_port.has_owner_privacy() && entry.dying().continuation_close_owner) {
            const auto privacy = m_port.owner_privacy(entry.ORIGIN);
            if (!stillCurrent()) return;
            if (!privacy || privacy->state == OwnerPrivacyState::Unknown ||
                privacy->protected_owner)
                entry.no_screen_share = true;
        }
        if (entry.closing().public_close_only &&
            (entry.no_screen_share || !m_port.session_unlocked() ||
                (fadeout && !WindowAnimationCore::close_blur_allowed(entry, *fadeout)))) {
#ifdef HYPRIMATE_DIAGNOSTICS
            lifecycle_terminal("public-close-rejected");
#endif
            if (entry.no_screen_share || (fadeout && fadeout->no_screen_share) ||
                !m_port.session_unlocked()) {
                m_port.revoke_continuation(currentHandle);
            }
            if (entry.is_owned()) {
                interrupt_public_close(currentHandle);
            } else {
                end(currentHandle, End::Interrupted);
            }
            return;
        }
        if (entry.closing().native_close_blur) {
            damage_native_close_blur(
                entry, fadeout && fadeout->alive ? &entry.dying().fadeout_info : nullptr);
            if (!stillCurrent()) return;
        }
        const auto awaitingPhase = WindowDyingFrame::awaiting_phase(
            m_core, currentHandle, frameTicket, stamp, [&](MonitorId monitor) {
                return !m_core.policy().during_workspace_switch && m_port.workspace_switch(monitor);
            });
        if (awaitingPhase == DyingAwaitingPhase::PresentationTimeout) {
#ifdef HYPRIMATE_DIAGNOSTICS
            lifecycle_terminal("presentation-timeout");
#endif
            interrupt_public_close(currentHandle);
            return;
        }
        if (awaitingPhase == DyingAwaitingPhase::Stale) return;
        if (awaitingPhase == DyingAwaitingPhase::Awaiting) {
            if (m_port.has_continuation_close_observation_approval()) {
                const DyingFirstCloseFacts firstFacts{stamp,
                    entry.fadeout(),
                    m_core.policy().during_workspace_switch,
#ifdef HYPRIMATE_DIAGNOSTICS
                    true
#else
                    false
#endif
                };
                const auto firstClose = WindowDyingFrame::first_close_approval(m_core,
                    currentHandle,
                    frameTicket,
                    firstFacts,
                    {[&](std::uint64_t id) -> std::optional<FadeoutFacts> {
                         return m_port.has_continuation_close_facts()
                                    ? m_port.continuation_close_facts(id)
                                    : fadeout;
                     },
                        [&] { return m_port.session_unlocked(); },
                        [&](MonitorId monitor) { return m_port.workspace_switch(monitor); },
                        [&](const Record &fresh, const DyingView &view) {
                            return lifecycle_close_geometry_allowed(fresh, view);
                        },
                        [&](Handle current,
                            const FadeoutFacts &facts,
                            const FrameStamp &frame,
                            const ContinuationObservationGeometry &geometry) {
                            m_port.approve_continuation_close_observation(
                                current, facts, frame, geometry);
                        },
                        [&] {
                            return DyingFrameGeneration{callback_ticket(),
                                m_core.configure_revision(),
                                m_continuation_revision};
                        },
                        [&](const DyingFrameGeneration &generation) {
                            return generation.ticket.valid() &&
                                   generation.configure_revision == m_core.configure_revision() &&
                                   generation.continuation_revision == m_continuation_revision;
                        }});
                if (firstClose.outcome == DyingFirstCloseOutcome::Stale) return;
#ifdef HYPRIMATE_DIAGNOSTICS
                if (!stillCurrent()) return;
                if (firstClose.outcome == DyingFirstCloseOutcome::Rejected &&
                    firstClose.publish_requested) {
                    static constexpr const char *reasons[] = {"",
                        "no_facts",
                        "dead",
                        "no_image",
                        "protected",
                        "no_close_owner",
                        "owner",
                        "monitor",
                        "scale",
                        "box",
                        "locked",
                        "geometry_or_switch"};
                    std::fprintf(stderr,
                        "[hyprimate] close first approval guard reason=%s\n",
                        reasons[static_cast<std::size_t>(firstClose.reason)]);
                }
#endif
            }
            // render.pre precedes pass execution. Neither a frame stamp nor a scratch draw
            // proves that the frozen pose actually reached the owner output.
            entry.last_frame = stamp.frame;
            if (is_usable(entry.footprint)) {
                detail::damage_box(m_port, entry.footprint, entry.window_lifecycle);
            }
            m_port.schedule(stamp.monitor);
            return;
        }
#ifdef HYPRIMATE_DIAGNOSTICS
        const bool lifecycle_clock_log =
            window_evidence::lifecycle_enabled() && entry.window_lifecycle;
        const double clock_elapsed =
            lifecycle_clock_log && entry.stepped
                ? std::chrono::duration<double>(stamp.now - entry.last_step).count()
                : 0;
#endif
        const auto elapsed = detail::step_clock(entry.stepped,
            entry.last_step,
            entry.last_frame,
            entry.stall_count,
            entry.stalls,
            stamp);
        if (!elapsed) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (lifecycle_clock_log) {
                const char *reason = !std::isfinite(clock_elapsed) || clock_elapsed < 0
                                         ? "invalid-or-negative"
                                     : clock_elapsed > STALL_WINDOW_SECONDS ? "long-gap"
                                                                            : "stall-limit";
                std::fprintf(stderr,
                    "[hyprimate] window-lifecycle clock branch=%s window=%llu handle=%u:%u "
                    "monitor=%llu fadeout=%llu frame=%llu elapsed_s=%.17g stall_count=%zu "
                    "stalls_age_s=[",
                    reason,
                    static_cast<unsigned long long>(entry.ORIGIN),
                    currentHandle.index,
                    currentHandle.generation,
                    static_cast<unsigned long long>(entry.monitor),
                    static_cast<unsigned long long>(entry.fadeout()),
                    static_cast<unsigned long long>(stamp.frame),
                    clock_elapsed,
                    entry.stall_count);
                for (std::size_t i = 0; i < entry.stall_count; ++i)
                    std::fprintf(stderr,
                        "%s%.17g",
                        i ? "," : "",
                        std::chrono::duration<double>(stamp.now - entry.stalls[i]).count());
                std::fprintf(stderr, "]\n");
            }
            lifecycle_terminal("step-clock-nullopt");
#endif
            if (entry.window_lifecycle || entry.dying().centered_close)
                interrupt_public_close(currentHandle);
            else
                end(currentHandle, End::Interrupted);
            return;
        }
        auto step = detail::dying_step(entry.closing().place,
            entry.source_device,
            entry.captured_scale,
            entry.closing().public_close_only && entry.is_owned(),
            entry.monitor,
            *elapsed);
        step.model_frame = stamp.frame;
        step.window = entry.ORIGIN;
        ContinuationAdvance continuation{};
        if (m_port.has_continuation()) {
            const auto fadeoutId = entry.fadeout();
            continuation = {m_port.continuation_host(), currentHandle, stamp, fadeoutId, false};
            if (!stillCurrent()) return;
            step.continuation = &continuation;
        }
        step.event_seed = entry.continuation_event_seed;
        if (is_usable(entry.footprint)) {
            detail::damage_box(m_port, entry.footprint, entry.window_lifecycle);
            if (!stillCurrent()) return;
        }
        Effects effects;
        const auto source = entry.source_device;
        const auto advanceTicket = callback_ticket();
        const auto advanceConfigureRevision = m_core.configure_revision();
        const auto advanceContinuationRevision = m_continuation_revision;
        const auto stillAdvancing = [&] {
            return advanceTicket.valid() &&
                   m_core.configure_revision() == advanceConfigureRevision &&
                   m_continuation_revision == advanceContinuationRevision && record(currentHandle);
        };
        Frame next;
        {
            // Keep the style state and visuals alive if a callback retires this handle.
            const InFlightDraw flight{*this, currentHandle};
            visit(currentHandle, [&](IWindowEffectBackend &backend) {
                const perf::CpuScope profile{
                    profile_key(backend.kind(), "close"), perf::Phase::Update};
                if (perf::enabled()) {
                    perf::resource_sample(
                        profile_key(backend.kind(), "close"), backend.state_bytes(), 0);
                }
                next = backend.advance(currentHandle, step, effects);
                if (!stillAdvancing()) return;
                if (next.running && next.publish_projected_work) {
                    const bool authorized = backend.authorize_projected_mapped(
                        currentHandle, ProjectedMappedFacts{source, step});
                    if (!authorized) next = {.interrupted = true};
                }
            });
        }
        if (!stillAdvancing()) return;
        const DyingFrameGeneration postGeneration{
            advanceTicket, advanceConfigureRevision, advanceContinuationRevision};
        const DyingPostAdvanceFacts postFacts{next, stamp.now, postGeneration};
        const auto post = WindowDyingFrame::post_advance(m_core,
            currentHandle,
            postFacts,
            {[&](std::uint64_t configure, std::uint64_t continuation) {
                 return configure == m_core.configure_revision() &&
                        continuation == m_continuation_revision && stillAdvancing();
             },
                [&](const Record &fresh, const DyingView &view) {
                    return lifecycle_close_geometry_allowed(fresh, view);
                },
                [&](Record &fresh, const DyingView &view) { damage_dying(fresh, view); }});
        if (post.kind == DyingPostAdvanceResult::Kind::Stale) return;
        if (post.kind == DyingPostAdvanceResult::Kind::PendingGeometryRejected ||
            post.kind == DyingPostAdvanceResult::Kind::GeometryRejected) {
#ifdef HYPRIMATE_DIAGNOSTICS
            lifecycle_terminal(post.kind == DyingPostAdvanceResult::Kind::PendingGeometryRejected
                                   ? "pending-geometry-rejected"
                                   : "geometry-rejected");
#endif
            interrupt_public_close(currentHandle);
            return;
        }
        const auto terminalValue = WindowDyingFrame::terminal_phase(post.terminal);
        const bool terminalObservation = post.terminal.terminal_observation;
        if (terminalValue.kind == DyingTerminalPhaseResult::Kind::EndFrame) {
#ifdef HYPRIMATE_DIAGNOSTICS
            lifecycle_terminal(
                terminalValue.facts.interrupted ? "advance-interrupted" : "advance-completed");
#endif
            if (terminalValue.facts.window_lifecycle && terminalValue.facts.interrupted) {
                interrupt_public_close(currentHandle);
            } else {
                end(currentHandle,
                    terminalValue.facts.interrupted ? End::Interrupted : End::Completed);
            }
            return;
        }
        const bool observationRequested = terminalValue.facts.observation_requested;
        const auto fadeoutIdValue = terminalValue.facts.fadeout;
        const auto revision = terminalValue.facts.close_revision;
        const auto continuationRevision = m_continuation_revision;
        const auto configureRevision = m_core.configure_revision();
        const auto ticketValue = callback_ticket();
        m_port.schedule(stamp.monitor);
        const DyingFrameGeneration terminalGeneration{
            ticketValue, configureRevision, continuationRevision};
        if (WindowDyingFrame::terminal_availability(observationRequested,
                terminalGeneration,
                [&](const DyingFrameGeneration &generation) {
                    return generation.continuation_revision == m_continuation_revision &&
                           generation.configure_revision == m_core.configure_revision();
                }) == DyingTerminalAvailability::Unavailable) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (terminalObservation && ticketValue.valid() && record(currentHandle))
                lifecycle_terminal("terminal-observation-unavailable");
#endif
            if (terminalObservation && ticketValue.valid() && record(currentHandle))
                end(currentHandle, End::Completed);
            return;
        }
        if (m_port.has_continuation_close_observation_approval()) {
            const DyingTerminalApprovalFacts approvalFacts{stamp,
                fadeoutIdValue,
                revision,
                terminalObservation,
                m_core.policy().during_workspace_switch,
#ifdef HYPRIMATE_DIAGNOSTICS
                true,
#else
                false,
#endif
                step.capture,
                step.body,
                step.event_seed,
                terminalGeneration};
            [[maybe_unused]] const auto approval = WindowDyingFrame::terminal_approval(m_core,
                currentHandle,
                approvalFacts,
                {[&](std::uint64_t id) { return m_port.continuation_close_facts(id); },
                    [&] { return m_port.session_unlocked(); },
                    [&](MonitorId monitor) { return m_port.workspace_switch(monitor); },
                    [&](const Record &fresh, const DyingView &view) {
                        return lifecycle_close_geometry_allowed(fresh, view);
                    },
                    [&](Handle current,
                        const FadeoutFacts &facts,
                        const FrameStamp &frame,
                        const ContinuationObservationGeometry &geometry) {
                        m_port.approve_continuation_close_observation(
                            current, facts, frame, geometry);
                    },
                    [&](const DyingFrameGeneration &generation) {
                        return generation.configure_revision == m_core.configure_revision() &&
                               generation.continuation_revision == m_continuation_revision;
                    }});
#ifdef HYPRIMATE_DIAGNOSTICS
            if (approval.outcome == DyingTerminalApprovalOutcome::Rejected) {
                static constexpr const char *reasons[] = {"none",
                    "record",
                    "lifecycle",
                    "life",
                    "fadeout_id",
                    "revision",
                    "last_frame",
                    "interrupted",
                    "not_running",
                    "owner_pending",
                    "no_facts",
                    "dead",
                    "no_image",
                    "protected",
                    "no_close_owner",
                    "no_fadeout_owner",
                    "owner_mismatch",
                    "invalid_owner",
                    "locked",
                    "monitor",
                    "scale",
                    "blur",
                    "workspace_switch",
                    "geometry"};
                std::fprintf(stderr,
                    "[hyprimate] close approval guard reason=%s\n",
                    reasons[static_cast<std::size_t>(approval.reason)]);
            }
#endif
        }
#ifdef HYPRIMATE_DIAGNOSTICS
        if (terminalObservation && ticketValue.valid() && record(currentHandle))
            lifecycle_terminal("terminal-observation-completed");
#endif
        if (terminalObservation && ticketValue.valid() && record(currentHandle))
            end(currentHandle, End::Completed);
    }
    std::optional<Handle> WindowAnimationRuntime::pending_for(WindowId window_id) const {
        const auto *window = tracked(window_id);
        if (window == nullptr || !window->handle) return std::nullopt;
        const auto *entry = m_core.find_pending(window_id);
        return entry && entry->IDENTITY_HANDLE == *window->handle ? window->handle : std::nullopt;
    }
    std::optional<PendingPublicClose> WindowAnimationRuntime::pending_public_close(
        Handle handle) const {
        return m_core.pending_public_close(handle);
    }
    void WindowAnimationRuntime::interrupt_public_close(Handle handle) {
        const auto *entry = record(handle);
        if (!entry || entry->is_mapped() || !entry->closing().public_close_only) return;
        if (entry->is_pending()) {
            if (entry->pending().owns()) abort_capture(handle);
            return;
        }
        if (!entry->is_owned()) return;
        const auto monitorValue = entry->monitor;
        Box native_damage{};
        if (entry->window_lifecycle) {
            const auto scale = entry->captured_scale;
            const auto screen = entry->closing().place.screen;
            if (const auto facts = m_port.fadeout_facts(entry->fadeout());
                facts && facts->alive && is_usable(facts->native_box) &&
                facts->monitor == monitorValue && facts->scale == scale) {
                native_damage = detail::dying_footprint(facts->native_box, screen, scale);
            }
        }
        end(handle, End::Interrupted);
        if (is_usable(native_damage)) detail::damage_box(m_port, native_damage, true);
        m_port.schedule(monitorValue);
    }
    void WindowAnimationRuntime::confirm_public_close_presented(
        Handle handle, Clock::time_point now, bool submitted) {
        m_core.confirm_public_close_presented(
            handle, now, submitted, [&](Handle current) { interrupt_public_close(current); });
    }
    bool WindowAnimationRuntime::close_bridge_receipt_valid(
        Handle handle, std::uint64_t fadeout, const CloseBridgeReceipt &bridge) {
        return m_core.close_bridge_receipt_valid(handle,
            fadeout,
            bridge,
            callback_ticket(),
            WindowAnimationCore::RetainedCloseReceiptHooks{
                .revoked = [&](Record &entry) { return public_close_revoked(entry); },
                .allowed_workspace =
                    [&](MonitorId monitor) {
                        return m_core.policy().during_workspace_switch ||
                               !m_port.workspace_switch(monitor);
                    },
                .geometry_supported =
                    [&](const Record &entry, const DyingView &view) {
                        return lifecycle_close_geometry_allowed(entry, view);
                    },
                .read_fadeout = [&](std::uint64_t id) { return m_port.fadeout_facts(id); }});
    }
    bool WindowAnimationRuntime::confirm_close_bridge_presented(
        Handle handle, std::uint64_t fadeout, const CloseBridgeReceipt &bridge) {
        if (!close_bridge_receipt_valid(handle, fadeout, bridge)) return false;
        return m_core.confirm_close_bridge_presented(
            handle, fadeout, bridge.frame, [&](std::uint64_t id, bool suppressed) {
                m_port.suppress_native(id, suppressed);
            });
    }
    bool WindowAnimationRuntime::lifecycle_close_receipt_valid(
        Handle handle, std::uint64_t fadeout, const ClosePoseReceipt &pose, bool owner) {
        return m_core.lifecycle_close_receipt_valid(handle,
            fadeout,
            pose,
            owner,
            callback_ticket(),
            WindowAnimationCore::RetainedCloseReceiptHooks{
                .revoked = [&](Record &entry) { return public_close_revoked(entry); },
                .allowed_workspace =
                    [&](MonitorId monitor) {
                        return m_core.policy().during_workspace_switch ||
                               !m_port.workspace_switch(monitor);
                    },
                .geometry_supported =
                    [&](const Record &entry, const DyingView &view) {
                        return lifecycle_close_geometry_allowed(entry, view);
                    },
                .read_fadeout = [&](std::uint64_t id) { return m_port.fadeout_facts(id); }});
    }
    bool WindowAnimationRuntime::confirm_lifecycle_close_presented(
        Handle handle, std::uint64_t fadeout, std::uint64_t revision, Clock::time_point now) {
        return m_core.confirm_lifecycle_close_presented(handle,
            fadeout,
            revision,
            now,
            {.revoked = [&](Record &entry) { return public_close_revoked(entry); },
                .suppress_native = [&](std::uint64_t id,
                                       bool suppressed) { m_port.suppress_native(id, suppressed); },
                .release_bridge =
                    [&](Handle current) {
                        visit(current, [&](IWindowEffectBackend &backend) {
                            backend.release_close_bridge(current);
                        });
                    }});
    }
    bool WindowAnimationRuntime::suppresses(std::uint64_t fadeout) const {
        return m_core.suppresses(fadeout);
    }
    void WindowAnimationRuntime::native_finished(std::uint64_t fadeout) {
        m_core.forget_tombstones(fadeout);
        m_port.suppress_native(fadeout, false);
        for_each_entry_reverse([&](const Record &entry) {
            if (entry.fadeout() == fadeout && entry.is_native()) {
                end(entry.IDENTITY_HANDLE, End::Completed);
            }
        });
    }
    std::optional<DyingView> WindowAnimationRuntime::dying_view_for(std::uint64_t fadeout) const {
        return m_core.dying_view_for(fadeout);
    }
}  // namespace hyprimate::animation
