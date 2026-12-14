#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>

#include "diagnostics/SmokeEvidence.hpp"

namespace hyprimate::animation {
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::close(
        WindowId window_id, Clock::time_point now) {
        auto *window = tracked(window_id);
#ifdef HYPRIMATE_DIAGNOSTICS
        if (hyprimate::smoke_evidence::enabled())
            std::fprintf(stderr, "[hyprimate] close request window=%llu tracked=%d\n",
                static_cast<unsigned long long>(window_id), window != nullptr);
#endif
        if (window == nullptr) {
            return;
        }
        const auto ticket = callback_ticket();
        const auto INCARNATION = window->incarnation;
        const auto WINDOW = window->window;
        const auto KIND = m_policy.close_style.value_or(m_policy.style);
        bool paper_close_request = true;
        selected(KIND, [&]<class Style>(auto &resources) {
            if constexpr (requires { Style::requests_drawn_open_close(resources); })
                paper_close_request = Style::requests_drawn_open_close(resources);
        });
        if (!ticket.valid()) return;
        window = tracked(window_id);
        if (!window || window->incarnation != INCARNATION) return;
        if (!window->handle && window->interrupted_drawn_open == KIND && paper_close_request) return;
        const auto abandon_ending = [&] {
            if (!window->handle) return;
            const auto *pending = record_including_ending(*window->handle);
            if (pending && pending->ending) {
                window->handle.reset();
                window->exclusive_open_goal.reset();
            }
        };
        abandon_ending();
        const auto ORIGINAL_HANDLE = window->handle;
        if (window->handle) {
            const auto *existing = record(*window->handle);
            if (existing != nullptr && !existing->is_mapped()) {
                return;
            }
        }
        const auto original_owner = [&] {
            if (!ticket.valid()) return false;
            window = tracked(window_id);
            return window && window->incarnation == INCARNATION && window->handle == ORIGINAL_HANDLE &&
                (!ORIGINAL_HANDLE || mapped_record(*ORIGINAL_HANDLE));
        };
        auto observation = m_port.observe(WINDOW);
        if (!original_owner()) return;
        bool drawn_open = false;
        bool drawn_worker_close = false;
        if constexpr (requires { m_port.supports_drawn_worker_close(); }) {
            if (m_port.supports_drawn_worker_close() && original_owner() && ORIGINAL_HANDLE) {
                visit(*ORIGINAL_HANDLE, [&]<class Style>(auto &slot, auto &) {
                    if constexpr (requires { Style::uses_drawn_open_close(slot.state); })
                        drawn_open = Style::uses_drawn_open_close(slot.state);
                });
            }
        }
        if (!original_owner()) return;
        const bool drawn_handoff = drawn_open && window->handle &&
            window->handle->style == KIND && paper_close_request;
        const auto *mapped = window->handle ? record(*window->handle) : nullptr;
        const bool blank_open = drawn_open && mapped && !mapped->mapped().mapped_failed &&
            mapped->mapped().open_presentation == OpenPresentation::Pending;
        // Even a blank Open must not take over a protected or blurred snapshot.
        const bool INVALID_DRAWN_CLOSE = (drawn_handoff || blank_open) && (!m_policy.enabled || m_policy.inert ||
                !m_policy.close_available || !observation || !window->previous ||
                !public_mapped_source_allowed(*window, *observation) ||
                m_port.mapped_blur_required(WINDOW) ||
                m_port.workspace_switch(observation->monitor) || observation->workspace_moving);
        if (!original_owner()) return;
        if (INVALID_DRAWN_CLOSE) {
            end(*ORIGINAL_HANDLE, End::Interrupted);
            return;
        }
        // A transparent Open has already replaced the client. Cancel its
        // worker before snapshot capture, then own only a verified blank
        // fadeout; never start a fresh native flat-sheet close.
        if (window->handle) {
            auto *entry = mapped_record(*window->handle);
            if (entry && entry->mapped().open_presentation == OpenPresentation::Pending && !entry->mapped().mapped_failed &&
                observation && observation->mapped && !observation->fullscreen &&
                is_usable(observation->capture) && is_usable(observation->body) &&
                std::isfinite(observation->scale) && observation->scale > 0 &&
                m_policy.enabled && !m_policy.inert && !observation->no_screen_share &&
                m_port.session_unlocked() && m_port.identity(WINDOW) == window_id) {
                if (!original_owner()) return;
                const auto EXPECTED_HANDLE = *ORIGINAL_HANDLE;
                visit(EXPECTED_HANDLE, []<class Style>(auto &slot, auto &resources) {
                    if constexpr (requires { Style::revoke_mapped_worker(slot.state, resources); })
                        Style::revoke_mapped_worker(slot.state, resources);
                });
                if (!original_owner()) return;
                release_drive(*window);
                if (!original_owner()) return;
                observation = m_port.observe(WINDOW);
                if (!original_owner()) return;
                entry = mapped_record(EXPECTED_HANDLE);
                if (!entry || entry->mapped().open_presentation != OpenPresentation::Pending ||
                    entry->mapped().mapped_failed) return;
                const bool invalid = !observation || !observation->mapped || observation->fullscreen ||
                    !is_usable(observation->capture) || !is_usable(observation->body) ||
                    (drawn_open && (!public_mapped_source_allowed(*window, *observation) ||
                        m_port.mapped_blur_required(WINDOW)));
                if (!original_owner()) return;
                if (invalid) {
                    end(EXPECTED_HANDLE, End::Interrupted);
                    return;
                }
                entry = mapped_record(EXPECTED_HANDLE);
                auto place = detail::place(*observation, {}, next_seed());
                entry->monitor = observation->monitor;
                entry->workspace = observation->workspace;
                entry->continuation_event_seed = place.seed;
                entry->no_screen_share = observation->no_screen_share;
                entry->window_lifecycle = false;
                entry->captured_scale = observation->scale;
                entry->source_device = detail::source_device(*observation);
                entry->current = {};
                entry->begin_capture({.close = {.place = std::move(place), .public_close_only = true},
                    .since = now, .target = CaptureTarget::BlankOpen, .drawn_worker_close = drawn_open});
                detach_transformer(window->window, *window->handle);
                return;
            }
            if (entry && drawn_handoff) {
                if (!m_policy.closing) {
                    end(*window->handle, End::Interrupted);
                    return;
                }
                const auto saved = entry->mapped().drawn_worker_place;
                const auto output = observation ? m_port.monitor_facts(observation->monitor) : std::nullopt;
                if (!original_owner()) return;
                entry = mapped_record(*ORIGINAL_HANDLE);
                const auto same_place = [&](const Observation &a, const Observation &b) {
                    return a.window == b.window && a.monitor == b.monitor && a.workspace == b.workspace &&
                        a.scale == b.scale && a.output_transform == b.output_transform &&
                        a.pinned == b.pinned && detail::same_box(a.body, b.body) &&
                        detail::same_box(a.capture, b.capture) && detail::same_box(a.screen, b.screen) &&
                        detail::same_box(detail::source_device(a), detail::source_device(b));
                };

                bool prepared = false;
                std::uint64_t selected_serial = 0;
                visit(*window->handle, [&]<class Style>(auto &slot, auto &) {
                    if constexpr (requires { Style::select_mapped_worker_continuation(slot.state); })
                        selected_serial = Style::select_mapped_worker_continuation(slot.state);
                });
                if (!original_owner()) return;
                entry = mapped_record(*ORIGINAL_HANDLE);
                if (!entry->mapped().mapped_failed && entry->current.running &&
                    !entry->current.owner_pending && !entry->current.native_presentation &&
                    observation && saved && window->previous &&
                    selected_serial && output && output->monitor == observation->monitor &&
                    output->scale == observation->scale && detail::same_box(output->screen, observation->screen) &&
                    same_place(*saved, *observation) && same_place(*saved, *window->previous) &&
                    m_port.identity(WINDOW) == window_id && original_owner() &&
                    public_mapped_source_allowed(*window, *observation) &&
                    !m_port.mapped_blur_required(WINDOW)) {
                    if (!original_owner()) return;
                    visit(*ORIGINAL_HANDLE, [&]<class Style>(auto &slot, auto &resources) {
                        if constexpr (requires { Style::prepare_drawn_mapped_close(
                                                  slot.state, resources, selected_serial); })
                            prepared = Style::prepare_drawn_mapped_close(
                                slot.state, resources, selected_serial);
                    });
                }
                if (!original_owner()) return;
                if (!prepared) {
                    end(*window->handle, End::Interrupted);
                    return;
                }
                drawn_worker_close = true;
            }
            // Immediate revocation is required even when a subsequent native
            // close is selected or an in-flight draw delays destruction.
            if (!original_owner()) return;
            entry = mapped_record(*ORIGINAL_HANDLE);
            if (entry && entry->window_lifecycle && !drawn_handoff) {
                visit(*window->handle, []<class Style>(auto &slot, auto &resources) {
                    if constexpr (requires { Style::prepare_mapped_close(slot.state, resources); })
                        Style::prepare_mapped_close(slot.state, resources);
                    else if constexpr (requires { Style::revoke_mapped_worker(slot.state, resources); })
                        Style::revoke_mapped_worker(slot.state, resources);
                });
            }
        }
        if (!original_owner()) return;
        if (!m_policy.enabled || m_policy.inert || !m_policy.closing || !m_policy.close_available ||
            !observation || !observation->mapped || observation->fullscreen ||
            !is_usable(observation->capture) || !is_usable(observation->body) ||
            !std::isfinite(observation->scale) || observation->scale <= 0) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (hyprimate::smoke_evidence::enabled())
                std::fprintf(stderr, "[hyprimate] close admission rejected enabled=%d inert=%d closing=%d available=%d observation=%d mapped=%d fullscreen=%d capture=%d body=%d scale=%.6f\n",
                    m_policy.enabled, m_policy.inert, m_policy.closing, m_policy.close_available,
                    observation.has_value(), observation && observation->mapped,
                    observation && observation->fullscreen, observation && is_usable(observation->capture),
                    observation && is_usable(observation->body), observation ? observation->scale : 0.0);
#endif
            if (window->handle) {
                end(*window->handle, End::Interrupted);
            }
            return;
        }
        bool retain = !window->handle || window->handle->style == KIND;
        if (drawn_open && !drawn_handoff) retain = false;
        if (window->handle) {
            const auto *existing = record(*window->handle);
            if (existing && existing->window_lifecycle && existing->mapped().mapped_failed) retain = false;
        }
        if (retain && window->handle) {
            visit(*window->handle, [&]<class Style>(auto &slot, auto &resources) {
                if constexpr (requires { Style::can_retain_close(slot.state, resources); }) {
                    static_assert(noexcept(Style::can_retain_close(slot.state, resources)));
                    retain = Style::can_retain_close(slot.state, resources);
                }
            });
        }
        if (!original_owner()) return;
        if (drawn_handoff && !retain) {
            end(*window->handle, End::Interrupted);
            return;
        }
        if (!retain && window->handle) {
            end(*window->handle, End::Interrupted);
            window = tracked(window_id);
            if (window != nullptr && window->incarnation == INCARNATION) abandon_ending();
            if (window == nullptr || window->incarnation != INCARNATION || window->handle) return;
            observation = m_port.observe(WINDOW);
            window = tracked(window_id);
            if (window == nullptr || window->incarnation != INCARNATION || window->handle) return;
            if (!observation || !observation->mapped || observation->fullscreen ||
                !is_usable(observation->capture) || !is_usable(observation->body) ||
                !std::isfinite(observation->scale) || observation->scale <= 0) {
                return;
            }
        }
        auto handle = window->handle;
        if (!handle) handle = acquire(*window, *observation, 0, KIND);
        if (!handle) return;
        const auto current_owner = [&] {
            if (!ticket.valid()) return false;
            window = tracked(window_id);
            return window && window->incarnation == INCARNATION && window->handle == handle &&
                mapped_record(*handle);
        };
        if (!current_owner()) return;
        auto event_place = detail::place(*observation, m_port.neighbourhood(WINDOW), next_seed());
        if (!current_owner()) return;
        event_place.opening_edge = window->opening_edge;
        if (window->driven) {
            if (m_warps == nullptr && is_usable(observation->goal_body) &&
                !detail::same_box(observation->goal_body, window->last_warp)) {
                window->goal = observation->goal_body;
            }
            event_place.goal_body = window->goal;
            event_place.rest_capture = detail::rest_capture(*observation, window->goal);
        }
        CloseStart result = CloseStart::Declined;
        bool public_only = false;
        bool allows_blur = false;
        bool allows_pre_blur = true;
        bool requires_posed_blur = false;
        bool native_close_blur = false;
        bool window_lifecycle = false;
        bool recenter = false;
        auto retained_recenter = RetainedCloseRecenter::None;
        bool retained_recenter_available = true;
        {
            InFlightDraw flight{*this, *handle};
            visit(*handle, [&]<class Style>(auto &slot, auto &resources) {
                if constexpr (requires { Style::PUBLIC_CLOSE_ONLY; }) {
                    public_only = Style::PUBLIC_CLOSE_ONLY;
                    if (public_only && (observation->no_screen_share || !m_port.session_unlocked() ||
                        observation->window != window_id || m_port.identity(WINDOW) != window_id)) {
                        return;
                    }
                }
                const perf::CpuScope PROFILE{profile_key(Style::KIND, "close"), perf::Phase::Setup};
#ifdef HYPRIMATE_DIAGNOSTICS
                if constexpr (requires { resources.prepared.close_duration; }) {
                    if (hyprimate::smoke_evidence::enabled())
                        std::fprintf(stderr, "[hyprimate] close effective duration seconds=%.6f\n",
                            static_cast<double>(resources.prepared.close_duration));
                }
#endif
                if (!current_owner()) return;
                result = Style::close(slot.state, event_place, resources);
                if (!current_owner()) return;
                if constexpr (requires { m_port.continuation_host();
                                      Style::prepare_continuation(slot.state, m_port.continuation_host(), *handle); }) {
                    if (result == CloseStart::Owned)
                        Style::prepare_continuation(slot.state, m_port.continuation_host(), *handle);
                    if (!current_owner()) return;
                }
                if constexpr (requires { Style::uses_window_lifecycle(slot.state); }) {
                    static_assert(noexcept(Style::uses_window_lifecycle(slot.state)));
                    window_lifecycle = Style::uses_window_lifecycle(slot.state);
                }
                if constexpr (requires { Style::recenter_close(slot.state); }) {
                    static_assert(noexcept(Style::recenter_close(slot.state)));
                    recenter = window_lifecycle && Style::recenter_close(slot.state);
                }
                if constexpr (requires { Style::retained_close_recenter(slot.state); }) {
                    static_assert(noexcept(Style::retained_close_recenter(slot.state)));
                    retained_recenter = Style::retained_close_recenter(slot.state);
                }
                if constexpr (requires { Style::retained_close_recenter_available(slot.state); }) {
                    static_assert(noexcept(Style::retained_close_recenter_available(slot.state)));
                    retained_recenter_available = Style::retained_close_recenter_available(slot.state);
                }
                allows_blur = Style::DRAWS_UNDER_BLUR;
                if constexpr (requires { Style::close_blur_safe(slot.state); }) {
                    allows_pre_blur = Style::close_blur_safe(slot.state);
                }
                if constexpr (requires { Style::requires_posed_close_blur(slot.state); }) {
                    static_assert(noexcept(Style::requires_posed_close_blur(slot.state)));
                    requires_posed_blur = Style::requires_posed_close_blur(slot.state);
                }
                if constexpr (requires { Style::close_uses_native_blur(slot.state); }) {
                    static_assert(noexcept(Style::close_uses_native_blur(slot.state)));
                    native_close_blur = Style::close_uses_native_blur(slot.state);
                }
            });
        }
#ifdef HYPRIMATE_DIAGNOSTICS
        if (hyprimate::smoke_evidence::enabled())
            std::fprintf(stderr, "[hyprimate] smoke close admission result=%u public=%d lifecycle=%d\n",
                static_cast<unsigned>(result), public_only, window_lifecycle);
#endif
#ifdef HYPRIMATE_DIAGNOSTICS
        if (hyprimate::smoke_evidence::lifecycle_enabled() && result == CloseStart::Declined)
            std::fprintf(stderr, "[hyprimate] smoke-lifecycle admission branch=style-declined window=%llu handle=%u:%u monitor=%llu fadeout=0\n",
                static_cast<unsigned long long>(window_id), handle->index, handle->generation,
                static_cast<unsigned long long>(observation->monitor));
#endif
        if (!current_owner()) return;
        if (result == CloseStart::Declined) {
            end(*handle, End::Interrupted);
            return;
        }
        auto *entry = record(*handle);
        if (entry->monitor != observation->monitor) {
            entry->stall_count = 0;
        }
        entry->monitor = observation->monitor;
        entry->workspace = observation->workspace;
        entry->last_step = now;
        entry->stepped = true;
        entry->continuation_event_seed = event_place.seed;
        event_place.near = {};
        entry->no_screen_share = observation->no_screen_share;
        entry->window_lifecycle = window_lifecycle;
        entry->captured_scale = observation->scale;
        entry->source_device = detail::source_device(*observation);
        entry->begin_capture({.close = {.place = std::move(event_place),
                                 .public_close_only = public_only,
                                 .allows_close_blur = allows_blur,
                                 .allows_close_pre_blur = allows_pre_blur,
                                 .requires_posed_close_blur = requires_posed_blur,
                                 .native_close_blur = native_close_blur,
                                 .recenter_close = recenter},
            .since = now,
            .target = result == CloseStart::Owned ? CaptureTarget::Owned : CaptureTarget::Native,
            .retained_close_recenter = retained_recenter,
            .centered_close_supported = retained_recenter_available,
            .drawn_worker_close = drawn_worker_close});
        detach_transformer(window->window, *handle);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::bind_fadeout(
        WindowId window_id, const FadeoutFacts &fadeout, Port::RetainedImage image) {
        auto *window = tracked(window_id);
#ifdef HYPRIMATE_DIAGNOSTICS
        if (hyprimate::smoke_evidence::enabled())
            std::fprintf(stderr, "[hyprimate] close bind request window=%llu fadeout=%llu tracked=%d handle=%d\n",
                static_cast<unsigned long long>(window_id), static_cast<unsigned long long>(fadeout.fadeout),
                window != nullptr, window && window->handle.has_value());
#endif
        if (window == nullptr || !window->handle) {
            return;
        }
        const auto CURRENT_HANDLE = *window->handle;
        const auto INCARNATION = window->incarnation;
        const auto CALLBACK = callback_ticket();
        auto *entry = record(CURRENT_HANDLE);
#ifdef HYPRIMATE_DIAGNOSTICS
        if (hyprimate::smoke_evidence::enabled())
            std::fprintf(stderr, "[hyprimate] smoke close bind pending=%d\n",
                entry != nullptr && entry->is_pending());
#endif
        if (entry == nullptr || !entry->is_pending()) {
            return;
        }
        const auto WINDOW = window->window;
        const auto still_pending = [&] {
            if (!CALLBACK.valid()) return false;
            window = tracked(window_id);
            entry = record(CURRENT_HANDLE);
            return window && window->incarnation == INCARNATION && window->handle == CURRENT_HANDLE &&
                entry && entry->is_pending();
        };
        auto observation = m_port.observe(WINDOW);
        if (!still_pending()) return;
        const auto COUNT = std::ranges::count_if(entries(), [](const auto &item) { return item.is_dying(); });
        const bool ALREADY_BOUND =
            std::ranges::any_of(entries(),
                [&](const auto &item) {
                    return item.fadeout() != 0 && item.fadeout() == fadeout.fadeout;
                }) ||
            std::ranges::find(m_tombstones, fadeout.fadeout, &FadeoutTombstone::fadeout) != m_tombstones.end();
        bool centered_close = false;
        bool close_interior_only = false;
        if (entry->pending().drawn_worker_close &&
            (!observation || observation->no_screen_share || fadeout.no_screen_share ||
                observation->output_transform != entry->closing().place.output_transform ||
                observation->workspace != entry->workspace || fadeout.blurred || fadeout.pre_blur)) {
            abort_capture(CURRENT_HANDLE);
            return;
        }
        const bool BLUR_ALLOWED = close_blur_allowed(*entry, fadeout);
        if constexpr (requires { m_port.report_required_close_blur_denied(); }) {
            if (!BLUR_ALLOWED && entry->closing().requires_posed_close_blur)
                m_port.report_required_close_blur_denied();
        }
        if (!still_pending()) return;
        bool public_source_valid = true;
        if (entry->closing().public_close_only && observation &&
            observation->monitor == entry->monitor && fadeout.monitor == entry->monitor) {
            public_source_valid = !entry->no_screen_share && !observation->no_screen_share && !fadeout.no_screen_share &&
                observation->window == entry->origin && m_port.identity(WINDOW) == window_id && m_port.session_unlocked();
            if (!still_pending()) return;
        }
        if (!observation || observation->monitor != entry->monitor ||
            fadeout.monitor != entry->monitor ||
            (entry->closing().public_close_only &&
                (!public_source_valid || !is_usable(entry->source_device) ||
                    (fadeout.workspace_bound && fadeout.workspace != entry->workspace))) ||
            observation->scale != entry->captured_scale ||
            fadeout.scale != entry->captured_scale || !std::isfinite(fadeout.scale) ||
            fadeout.scale <= 0 || fadeout.now < entry->pending().since ||
            std::chrono::duration<double>(fadeout.now - entry->pending().since).count() > 1.0 ||
            fadeout.fadeout == 0 || !fadeout.alive || !fadeout.image_available ||
            fadeout.alpha <= 0 || !std::isfinite(fadeout.alpha) || !is_usable(fadeout.native_box) ||
            !std::isfinite(fadeout.image_size.x) || !std::isfinite(fadeout.image_size.y) ||
            fadeout.image_size.x <= 0 || fadeout.image_size.y <= 0 ||
            !BLUR_ALLOWED || ALREADY_BOUND || COUNT >= 16) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (hyprimate::smoke_evidence::enabled())
                std::fprintf(stderr, "[hyprimate] smoke close bind rejected facts: observation=%d "
                    "monitor=%d scale=%d age=%.6f fadeout=%d alive=%d image=%d alpha=%.6f "
                    "blur_allowed=%d already_bound=%d count=%zu\n",
                    observation.has_value(), observation && observation->monitor == entry->monitor &&
                        fadeout.monitor == entry->monitor,
                    observation && observation->scale == entry->captured_scale &&
                        fadeout.scale == entry->captured_scale,
                    std::chrono::duration<double>(fadeout.now - entry->pending().since).count(),
                    fadeout.fadeout != 0, fadeout.alive, fadeout.image_available, fadeout.alpha,
                    BLUR_ALLOWED, ALREADY_BOUND, static_cast<std::size_t>(COUNT));
#endif
            abort_capture(CURRENT_HANDLE);
            return;
        }
        if (entry->pending().retained_close_recenter != RetainedCloseRecenter::None) {
            const auto &source = entry->source_device;
            const bool available = entry->pending().centered_close_supported && !entry->closing().recenter_close && !entry->pending().drawn_worker_close &&
                !fadeout.blurred && !fadeout.pre_blur && is_usable(source) &&
                std::floor(source.x) >= 0 && std::floor(source.y) >= 0 &&
                std::ceil(source.x + source.w) <= fadeout.image_size.x &&
                std::ceil(source.y + source.h) <= fadeout.image_size.y &&
                detail::current_output_matches(m_port, *observation);
            if (!still_pending()) return;
            if (!available && (entry->pending().retained_close_recenter == RetainedCloseRecenter::Required ||
                    entry->closing().recenter_close)) {
                abort_capture(CURRENT_HANDLE);
                return;
            }
            centered_close = available;
        }
        if (entry->window_lifecycle) {
            const auto &proof = fadeout.snapshot_paint;
            const auto source = entry->source_device;
            const Box CROP{std::floor(source.x), std::floor(source.y),
                std::ceil(source.x + source.w) - std::floor(source.x),
                std::ceil(source.y + source.h) - std::floor(source.y)};
            const auto encloses = [](const Box &outer, const Box &inner) {
                return is_usable(outer) && is_usable(inner) &&
                    std::isfinite(outer.x + outer.w) && std::isfinite(outer.y + outer.h) &&
                    std::isfinite(inner.x + inner.w) && std::isfinite(inner.y + inner.h) &&
                    outer.x <= inner.x && outer.y <= inner.y &&
                    outer.x + outer.w >= inner.x + inner.w &&
                    outer.y + outer.h >= inner.y + inner.h;
            };
            bool partial_source = false;
            visit(CURRENT_HANDLE, [&]<class Style>(auto &slot, auto &) {
                if constexpr (requires { Style::accepts_partial_close_source(slot.state); })
                    partial_source = Style::accepts_partial_close_source(slot.state);
            });
            if (!still_pending()) return;
            const Box backing{0, 0, fadeout.image_size.x, fadeout.image_size.y};
            const bool overlaps = is_usable(CROP) && is_usable(backing) &&
                CROP.x < backing.w && CROP.y < backing.h &&
                CROP.x + CROP.w > 0 && CROP.y + CROP.h > 0;
            if ((!encloses(backing, CROP) && !(partial_source && overlaps)) ||
                !close_blur_allowed(*entry, fadeout) ||
                (proof && (!detail::same_box(proof->source_device, source) ||
                    !encloses(CROP, proof->bounds_device)))) {
#ifdef HYPRIMATE_DIAGNOSTICS
                if (hyprimate::smoke_evidence::enabled())
                    std::fprintf(stderr, "[hyprimate] smoke close bind rejected crop: "
                        "source=(%.3f,%.3f %.3fx%.3f) image=%.3fx%.3f proof=%d\n",
                        source.x, source.y, source.w, source.h, fadeout.image_size.x,
                        fadeout.image_size.y, proof.has_value());
#endif
                abort_capture(CURRENT_HANDLE);
                return;
            }
            if (entry->closing().recenter_close && !proof) {
                Box presentation = source;
                presentation.x = fadeout.native_box.x + (fadeout.native_box.w - source.w) / 2;
                presentation.y = fadeout.native_box.y + (fadeout.native_box.h - source.h) / 2;
                if (!close_sampling_interior(source, presentation)) {
#ifdef HYPRIMATE_DIAGNOSTICS
                    if (hyprimate::smoke_evidence::enabled())
                        std::fputs("[hyprimate] close bind rejected uncertified exterior\n", stderr);
#endif
                    abort_capture(CURRENT_HANDLE);
                    return;
                }
                close_interior_only = true;
            }
        }
        const bool INITIALIZE_CLOSE = entry->pending().close.public_close_only && entry->pending().owns();
        const bool INITIALIZE_STYLE = INITIALIZE_CLOSE && !entry->pending().blank_open();
        if (INITIALIZE_STYLE) {
            bool source_allowed = true;
            visit(CURRENT_HANDLE, [&]<class Style>(auto &slot, auto &) {
                const auto &source = entry->source_device;
                const auto SCALE = entry->captured_scale;
                if constexpr (requires { Style::accepts_close_crop(slot.state, Box{}, Box{}, 1.0); }) {
                    const double LEFT = std::clamp(-source.x, 0.0, source.w);
                    const double TOP = std::clamp(-source.y, 0.0, source.h);
                    const double RIGHT = std::clamp(fadeout.image_size.x - source.x, LEFT, source.w);
                    const double BOTTOM = std::clamp(fadeout.image_size.y - source.y, TOP, source.h);
                    const Box CROP{LEFT / SCALE, TOP / SCALE, (RIGHT - LEFT) / SCALE, (BOTTOM - TOP) / SCALE};
                    static_assert(noexcept(Style::accepts_close_crop(slot.state, CROP, source, SCALE)));
                    source_allowed = Style::accepts_close_crop(slot.state, CROP, source, SCALE);
                }
            });
            if (!still_pending()) return;
            if (!source_allowed) {
#ifdef HYPRIMATE_DIAGNOSTICS
                if (hyprimate::smoke_evidence::enabled())
                    std::fputs("[hyprimate] smoke close bind rejected style crop\n", stderr);
#endif
                abort_capture(CURRENT_HANDLE);
                return;
            }
        }
        bool retained = false;
        try {
            retained = m_port.bind_fadeout(CURRENT_HANDLE, fadeout.fadeout, image);
        } catch (...) {
            if (CALLBACK.valid()) abort_capture(CURRENT_HANDLE);
            throw;
        }
        if (!still_pending()) return;
        if (!retained) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (hyprimate::smoke_evidence::enabled())
                std::fputs("[hyprimate] smoke close bind rejected retained image\n", stderr);
#endif
            abort_capture(CURRENT_HANDLE);
            return;
        }
#ifdef HYPRIMATE_DIAGNOSTICS
        const auto lifecycle_bind_terminal = [&](const char *branch) {
            const auto *current = record(CURRENT_HANDLE);
            if (!hyprimate::smoke_evidence::lifecycle_enabled() || !current || !current->window_lifecycle) return;
            std::fprintf(stderr, "[hyprimate] smoke-lifecycle terminal branch=%s window=%llu handle=%u:%u monitor=%llu fadeout=%llu frame=0\n",
                branch, static_cast<unsigned long long>(current->origin),
                CURRENT_HANDLE.index, CURRENT_HANDLE.generation,
                static_cast<unsigned long long>(current->monitor),
                static_cast<unsigned long long>(fadeout.fadeout));
        };
#endif
        if (INITIALIZE_STYLE) {
            InFlightDraw flight{*this, CURRENT_HANDLE};
            entry->last_step = fadeout.now;
            entry->last_frame = 0;
            entry->stall_count = 0;
            auto STEP = detail::dying_step(entry->closing().place, entry->source_device,
                entry->captured_scale,
                INITIALIZE_CLOSE,
                entry->monitor, 0);
            ContinuationAdvance continuation{};
            if constexpr (requires { m_port.continuation_host(); m_port.continuation_stamp(entry->monitor); }) {
                const auto stamp = m_port.continuation_stamp(entry->monitor);
                continuation = {m_port.continuation_host(), CURRENT_HANDLE, stamp.value_or(FrameStamp{}),
                    fadeout.fadeout, true};
                if (!still_pending()) return;
                STEP.continuation = &continuation;
                STEP.model_frame = stamp ? stamp->frame : 0;
                STEP.window = entry->origin;
                STEP.event_seed = entry->continuation_event_seed;
            }
            visit(CURRENT_HANDLE, [&]<class Style>(auto &slot, auto &resources) {
                if (entry->window_lifecycle && entry->closing().recenter_close) {
                    bool bound = false;
                    if (close_interior_only) {
                        if constexpr (requires {
                                          Style::bind_interior_close_source(
                                              slot.state, entry->source_device, fadeout.image_size, image);
                                      }) {
                            static_assert(noexcept(Style::bind_interior_close_source(
                                slot.state, entry->source_device, fadeout.image_size, image)));
                            bound = Style::bind_interior_close_source(
                                slot.state, entry->source_device, fadeout.image_size, image);
                        }
                    } else if constexpr (requires {
                                             Style::bind_recentered_close_source(slot.state, entry->source_device,
                                                 fadeout.snapshot_paint->bounds_device, fadeout.image_size, image);
                                         }) {
                        static_assert(noexcept(Style::bind_recentered_close_source(slot.state,
                            entry->source_device, fadeout.snapshot_paint->bounds_device, fadeout.image_size, image)));
                        bound = Style::bind_recentered_close_source(slot.state, entry->source_device,
                            fadeout.snapshot_paint->bounds_device, fadeout.image_size, image);
                    }
                    const bool unlocked = m_port.session_unlocked();
                    if (!still_pending()) return;
                    if (!unlocked || !bound) {
                        entry->current = {.interrupted = true};
                        return;
                    }
                } else if constexpr (requires { Style::bind_close_source(slot.state, entry->source_device, image); }) {
                    static_assert(noexcept(Style::bind_close_source(slot.state, entry->source_device, image)));
                    const bool unlocked = m_port.session_unlocked();
                    if (!still_pending()) return;
                    const bool bound = unlocked && Style::bind_close_source(slot.state, entry->source_device, image);
                    if (!still_pending()) return;
                    if (!bound) {
                        entry->current = {.interrupted = true};
                        return;
                    }
                } else {
                    if (entry->window_lifecycle) {
                        entry->current = {.interrupted = true};
                        return;
                    }
                }
                if constexpr (requires { Style::PUBLIC_CLOSE_ONLY; }) {
                    if constexpr (Style::PUBLIC_CLOSE_ONLY) {
                        static_assert(noexcept(Style::initial_close_frame(slot.state, STEP, resources)));
                        const perf::CpuScope PROFILE{
                            profile_key(Style::KIND, "close"), perf::Phase::Update};
                        const auto initial = Style::initial_close_frame(slot.state, STEP, resources);
                        if (!still_pending()) return;
                        entry->current = initial;
                    }
                }
                if (entry->current.running && entry->current.publish_projected_work) {
                    bool authorized = false;
                    if constexpr (requires { Style::authorize_projected_mapped(slot.state, resources, entry->source_device, STEP); })
                        authorized = Style::authorize_projected_mapped(slot.state, resources, entry->source_device, STEP);
                    else if constexpr (requires { Style::authorize_projected_mapped(slot.state, resources, entry->source_device); })
                        authorized = Style::authorize_projected_mapped(slot.state, resources, entry->source_device);
                    if (!still_pending()) return;
                    if (!authorized) entry->current = {.interrupted = true};
                }
            });
            if (!still_pending()) return;
            if (entry->current.interrupted) {
#ifdef HYPRIMATE_DIAGNOSTICS
                if (hyprimate::smoke_evidence::enabled())
                    std::fputs("[hyprimate] smoke close bind rejected initial frame\n", stderr);
#endif
#ifdef HYPRIMATE_DIAGNOSTICS
                lifecycle_bind_terminal("initial-frame-interrupted");
#endif
                abort_capture(CURRENT_HANDLE);
                return;
            }
        }
        entry->no_screen_share |= observation->no_screen_share || fadeout.no_screen_share;
        auto pending = std::move(entry->pending());
        const auto posed_blur = entry->window_lifecycle && !pending.close.native_close_blur && fadeout.pre_blur
            ? fadeout.pre_blur_info : std::nullopt;
        DyingState dying{.close = std::move(pending.close),
            .fadeout = fadeout.fadeout,
            .fadeout_info = fadeout,
            .close_blur_source = posed_blur,
            .continuation_close_owner = fadeout.continuation_owner,
            .close_revision = entry->window_lifecycle ? std::uint64_t{1} : std::uint64_t{0},
            .centered_close = centered_close,
            .close_interior_only = close_interior_only};
#ifdef HYPRIMATE_DIAGNOSTICS
        if (hyprimate::smoke_evidence::enabled())
            std::fprintf(stderr, "[hyprimate] smoke close bound initialized=%d running=%d\n",
                INITIALIZE_STYLE, entry->current.running);
#endif
        if (pending.owns()) {
            entry->bind_owned({.state = std::move(dying), .captured_alpha = fadeout.alpha,
                .blank_open = pending.blank_open()});
        } else {
            entry->bind_native({.state = std::move(dying)});
        }
        const auto bound_record = [&]() -> Record * {
            if (!CALLBACK.valid()) return nullptr;
            auto *current = record(CURRENT_HANDLE);
            return current && current->is_dying() && current->fadeout() == fadeout.fadeout ? current : nullptr;
        };
        const auto initial_view = INITIALIZE_CLOSE ? std::optional{dying_view(*entry)} : std::nullopt;
        entry = bound_record();
        if (!entry) return;
        const bool rejected_geometry = entry->window_lifecycle && entry->current.running &&
            !entry->current.owner_pending && (!initial_view || !lifecycle_close_geometry_allowed(*entry, *initial_view));
        entry = bound_record();
        if (!entry) return;
        if (rejected_geometry) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (hyprimate::smoke_evidence::enabled())
                std::fputs("[hyprimate] close bind rejected lifecycle geometry\n", stderr);
#endif
            entry->rollback_capture(std::move(pending));
#ifdef HYPRIMATE_DIAGNOSTICS
            lifecycle_bind_terminal("initial-geometry-rejected");
#endif
            abort_capture(CURRENT_HANDLE);
            return;
        }
        if (entry->is_owned()) {
            entry->owned().defer_native_suppression =
                entry->window_lifecycle && entry->current.owner_pending && !entry->dying().centered_close;
        }
        if (entry->is_owned() && !entry->dying().centered_close && !entry->owned().defer_native_suppression) {
            try {
                m_port.suppress_native(fadeout.fadeout, true);
            } catch (...) {
                if (INITIALIZE_CLOSE) {
#ifdef HYPRIMATE_DIAGNOSTICS
                    lifecycle_bind_terminal("suppress-native-exception");
#endif
                    end(CURRENT_HANDLE, End::Interrupted);
                }
                throw;
            }
        }
        if (!bound_record()) return;
        window = tracked(window_id);
        if (window != nullptr && window->incarnation == INCARNATION &&
            window->handle == CURRENT_HANDLE) {
            release_drive(*window);
        }
        if (!CALLBACK.alive()) return;
        window = tracked(window_id);
        if (window != nullptr && window->incarnation == INCARNATION &&
            window->handle == CURRENT_HANDLE) {
            window->handle.reset();
            m_port.forget_window_reference(window_id);
            if (!CALLBACK.alive()) return;
            std::erase_if(m_tracked, [window_id, INCARNATION](const auto &item) {
                return item.id == window_id && item.incarnation == INCARNATION && !item.handle;
            });
        }
        entry = bound_record();
        if (entry == nullptr) return;
        if (INITIALIZE_CLOSE) {
            if (!entry->current.running) {
                if (entry->dying().centered_close) {
                    end(CURRENT_HANDLE, End::Interrupted);
                    return;
                }
                // An intentionally empty close still owns this fadeout; native must not flash.
                const auto MONITOR = entry->monitor;
#ifdef HYPRIMATE_DIAGNOSTICS
                lifecycle_bind_terminal("initial-frame-completed");
#endif
                end(CURRENT_HANDLE, End::Completed);
                m_port.schedule(MONITOR);
                return;
            }
            entry->dying().awaiting_close_presentation = !entry->current.owner_pending;
            if (entry->dying().centered_close) {
                const auto original = detail::dying_footprint(entry->source_device,
                    entry->closing().place.screen, entry->captured_scale);
                if (is_usable(original)) detail::damage_box(m_port, original, true);
                entry = bound_record();
                if (!entry) return;
            }
            const auto FOOTPRINT = entry->footprint;
            if (is_usable(FOOTPRINT)) detail::damage_box(m_port, FOOTPRINT, entry->window_lifecycle);
            entry = bound_record();
            if (entry == nullptr) return;
            if (!entry->current.owner_pending) {
                damage_dying(*entry, *initial_view);
                entry = bound_record();
                if (!entry) return;
            }
        }
        if (entry->closing().native_close_blur) damage_native_close_blur(*entry, &fadeout);
        entry = bound_record();
        if (entry != nullptr) m_port.schedule(entry->monitor);
    }
    template <class Port, class... Styles>
    std::optional<FadeoutFacts> CWindowAnimations<Port, StyleList<Styles...>>::continuation_close_facts(
        std::uint64_t fadeout) const {
        for (const auto &entry : entries()) {
            if (entry.ending || !entry.is_dying() || entry.fadeout() != fadeout) continue;
            auto facts = entry.dying().fadeout_info;
            facts.continuation_owner = entry.dying().continuation_close_owner;
            facts.alive = entry.window_lifecycle && entry.is_owned() &&
                entry.dying().continuation_close_owner &&
                !entry.no_screen_share && close_blur_allowed(entry, entry.dying().fadeout_info);
#ifdef HYPRIMATE_DIAGNOSTICS
            if (!facts.alive)
                std::fprintf(stderr, "[hyprimate] owned close facts dead lifecycle=%u life=%u owned=%u owner=%u protected=%u blur=%u\n",
                    unsigned(entry.window_lifecycle), unsigned(entry.phase.index()), unsigned(entry.is_owned()),
                    unsigned(bool(entry.dying().continuation_close_owner)), unsigned(entry.no_screen_share),
                    unsigned(close_blur_allowed(entry, entry.dying().fadeout_info)));
#endif
            facts.no_screen_share = entry.no_screen_share;
            if constexpr (requires { m_port.fadeout_image(entry.handle); }) {
                const auto handle = entry.handle;
                const auto ticket = callback_ticket();
                facts.image_available = bool(m_port.fadeout_image(handle));
                if (!ticket.valid() || !record(handle)) return std::nullopt;
            }
            return facts;
        }
        return std::nullopt;
    }

    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::refresh_fadeout(
        Record &entry, const std::optional<FadeoutFacts> &fadeout) {
        // The restriction belongs to the retained pixels, not the lifetime of the native fadeout.
        if (fadeout && fadeout->no_screen_share) {
            entry.no_screen_share = true;
        }
        if (entry.dying().centered_close) {
            const auto handle = entry.handle;
            const auto ticket = callback_ticket();
            const auto output = m_port.monitor_facts(entry.monitor);
            if (!ticket.valid() || !record(handle)) return false;
            if (!output || output->scale != entry.captured_scale ||
                !detail::same_box(output->screen, entry.closing().place.screen)) return false;
            // Native fadeout expiry is not revocation of the retained snapshot.
            // Recheck mutable native facts while that producer still exists.
            if (fadeout && (fadeout->no_screen_share || (fadeout->alive &&
                (!fadeout->image_available || fadeout->fadeout != entry.fadeout() ||
                    fadeout->monitor != entry.monitor || fadeout->scale != entry.captured_scale ||
                    fadeout->blurred || fadeout->pre_blur ||
                    fadeout->workspace_bound != entry.dying().fadeout_info.workspace_bound ||
                    (fadeout->workspace_bound && fadeout->workspace != entry.workspace) ||
                    fadeout->image_size.x != entry.dying().fadeout_info.image_size.x ||
                    fadeout->image_size.y != entry.dying().fadeout_info.image_size.y)))) return false;
        }
        if (fadeout && fadeout->alive) {
            auto refreshed = *fadeout;
            refreshed.window_rounding = entry.dying().fadeout_info.window_rounding;
            refreshed.window_rounding_power = entry.dying().fadeout_info.window_rounding_power;
            if (entry.window_lifecycle) {
                const auto &old_proof = entry.dying().fadeout_info.snapshot_paint;
                const auto &new_proof = fadeout->snapshot_paint;
                if (fadeout->fadeout != entry.fadeout() || fadeout->monitor != entry.monitor ||
                    fadeout->scale != entry.captured_scale ||
                    fadeout->workspace_bound != entry.dying().fadeout_info.workspace_bound ||
                    (fadeout->workspace_bound && fadeout->workspace != entry.workspace) ||
                    fadeout->image_size.x != entry.dying().fadeout_info.image_size.x ||
                    fadeout->image_size.y != entry.dying().fadeout_info.image_size.y ||
                    !fadeout->image_available || !is_usable(fadeout->native_box) ||
                    (entry.current.owner_pending && entry.current.close_bridge_serial &&
                        (bool(old_proof) != bool(new_proof) ||
                            (old_proof && (!detail::same_box(old_proof->source_device, new_proof->source_device) ||
                                !detail::same_box(old_proof->bounds_device, new_proof->bounds_device))))) ||
                    !close_blur_allowed(entry, *fadeout) || fadeout->no_screen_share) {
                    return false;
                }
                if (!entry.dying().awaiting_close_presentation) {
                    entry.dying().fadeout_info = refreshed;
                } else {
                    // Track only the pre-blur facts while awaiting the first presentation:
                    // the native rectangle is read live, and a posed source stays frozen
                    // via close_blur_source (close_pose_blur still selects live xray and
                    // honours a pre-blur disable), while snapshot/presentation stay frozen.
                    entry.dying().fadeout_info.pre_blur = refreshed.pre_blur;
                    entry.dying().fadeout_info.pre_blur_info = refreshed.pre_blur_info;
                }
            } else if (!entry.closing().public_close_only || !entry.is_owned()) {
                entry.dying().fadeout_info = refreshed;
            }
        } else if (entry.is_native() || entry.closing().requires_posed_close_blur) {
            return false;
        } else {
            m_port.suppress_native(entry.fadeout(), false);
        }
        return true;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::lifecycle_close_geometry_allowed(
        const Record &entry, const DyingView &view) const {
        if (!view.staged && !view.bridge) return false;
        const auto &pose_bounds =
            view.bridge ? view.bridge->bounds_device : view.staged->bounds_device;
        const auto visible = detail::clip_output_bounds(pose_bounds, view.image_size);
        const bool VISIBLE = is_usable(visible) &&
            std::round(visible.x + visible.w) > std::round(visible.x) &&
            std::round(visible.y + visible.h) > std::round(visible.y);
        // Only a pose that follows a physically presented commit may use the
        // empty/subpixel excuse: a disappearing close that has left the
        // capture entirely. Born-empty first poses keep the interrupt
        // below; the raster/style checks below still gate the pose.
        if (!VISIBLE && !entry.dying().committed_close) {
            return false;
        }
        const auto &bounds = view.bounds_device;
        const Box canvas{bounds.x - 1, bounds.y - 1, bounds.w + 2, bounds.h + 2};
        const auto footprint = detail::dying_footprint(canvas, entry.closing().place.screen, entry.captured_scale);
        if (!detail::raster_safe(bounds, 1) || !detail::raster_safe(view.render_box, 1) ||
            !detail::raster_safe(canvas, 1) || !detail::raster_safe(footprint, entry.captured_scale)) {
            return false;
        }
        bool allowed = false;
        visit(entry.handle, [&]<class Style>(const auto &, const auto &) {
            if constexpr (requires { Style::accepts_mapped_capture(canvas, 1.0); }) {
                allowed = Style::accepts_mapped_capture(canvas, 1.0);
            }
        });
        return allowed;
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::damage_dying(Record &entry, const DyingView &view) {
        const auto &BOUNDS = view.bounds_device;
        const auto &screen = entry.closing().place.screen;
        entry.footprint = detail::dying_footprint(BOUNDS, screen, entry.captured_scale);
        if (entry.window_lifecycle ? detail::raster_safe(entry.footprint, entry.captured_scale)
                                   : is_usable(entry.footprint)) {
            detail::damage_box(m_port, entry.footprint, entry.window_lifecycle);
        }
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::damage_native_close_blur(
        Record &entry, const FadeoutFacts *fadeout) {
        const Box previous = entry.dying().native_blur_footprint;
        entry.dying().native_blur_footprint = {};
        if (fadeout && fadeout->alive && fadeout->pre_blur && fadeout->pre_blur_info) {
            const auto visible = detail::clip_output_bounds(fadeout->pre_blur_info->box, fadeout->image_size);
            if (is_usable(visible))
                entry.dying().native_blur_footprint = detail::dying_footprint(
                    visible, entry.closing().place.screen, entry.captured_scale);
        }
        const auto footprint = entry.dying().native_blur_footprint;
        if (is_usable(previous) && !detail::same_box(previous, footprint))
            detail::damage_box(m_port, previous, true);
        if (is_usable(footprint))
            detail::damage_box(m_port, footprint, true);
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::close_blur_allowed(
        const Record &entry, const FadeoutFacts &fadeout) {
        if (entry.is_dying() && entry.dying().centered_close && (fadeout.blurred || fadeout.pre_blur)) return false;
        if (entry.closing().requires_posed_close_blur && (!fadeout.alive || !fadeout.pre_blur ||
                !fadeout.pre_blur_info || fadeout.pre_blur_info->alpha <= 0)) return false;
        return (!fadeout.blurred || entry.closing().allows_close_blur) &&
               (!fadeout.pre_blur || (entry.closing().allows_close_pre_blur &&
                    ((!entry.closing().public_close_only || !entry.window_lifecycle) || (fadeout.pre_blur_info &&
                        (!entry.is_dying() || entry.closing().native_close_blur || entry.dying().close_blur_source) &&
                        detail::raster_safe(fadeout.pre_blur_info->box, 1) &&
                        fadeout.pre_blur_info->round.valid() &&
                        std::isfinite(fadeout.pre_blur_info->rounding_power) &&
                        fadeout.pre_blur_info->rounding_power >= 1 &&
                        std::isfinite(fadeout.pre_blur_info->alpha) && fadeout.pre_blur_info->alpha >= 0))));
    }
    template <class Port, class... Styles>
    std::optional<ClosePreBlur> CWindowAnimations<Port, StyleList<Styles...>>::close_pose_blur(
        const Record &entry, const FadeoutFacts &fadeout) {
        if (!fadeout.pre_blur || !fadeout.pre_blur_info) return std::nullopt;
        auto blur = entry.closing().native_close_blur ? fadeout.pre_blur_info : entry.dying().close_blur_source;
        if (blur && !entry.closing().native_close_blur) blur->xray = fadeout.pre_blur_info->xray;
        return blur;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::public_close_revoked(Record &entry) {
        const auto handle = entry.handle;
        const auto ticket = callback_ticket();
        const auto still_current = [&] {
            const auto *current = ticket.valid() ? record(handle) : nullptr;
            return current && current->is_owned();
        };
        if constexpr (requires { m_port.owner_privacy(entry.origin); }) {
            if (entry.dying().continuation_close_owner) {
                const auto privacy = m_port.owner_privacy(entry.origin);
                if (!still_current()) return true;
                if (privacy.state == OwnerPrivacyState::Unknown || privacy.protected_owner)
                    entry.no_screen_share = true;
            }
        }
        const auto facts = m_port.fadeout_facts(entry.fadeout());
        if (!still_current()) return true;
        if (facts) {
            entry.no_screen_share |= facts->no_screen_share;
            if (!close_blur_allowed(entry, *facts)) return true;
        } else if (entry.closing().requires_posed_close_blur) {
            return true;
        }
        return entry.no_screen_share || !m_port.session_unlocked() || !still_current();
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::frame_dying(
        Record &entry, const FrameStamp &stamp) {
        if (entry.is_mapped() || entry.monitor != stamp.monitor) {
            return;
        }
        const auto CURRENT_HANDLE = entry.handle;
        const auto frame_ticket = callback_ticket();
        const auto still_current = [&] {
            const auto *current = frame_ticket.valid() ? record(CURRENT_HANDLE) : nullptr;
            return current && current->is_dying();
        };
#ifdef HYPRIMATE_DIAGNOSTICS
        const auto lifecycle_terminal = [&](const char *branch) {
            const auto *current = record(CURRENT_HANDLE);
            if (!smoke_evidence::lifecycle_enabled() || !current || !current->window_lifecycle) return;
            std::fprintf(stderr, "[hyprimate] smoke-lifecycle terminal branch=%s window=%llu handle=%u:%u monitor=%llu fadeout=%llu frame=%llu\n",
                branch, static_cast<unsigned long long>(current->origin),
                CURRENT_HANDLE.index, CURRENT_HANDLE.generation,
                static_cast<unsigned long long>(current->monitor),
                static_cast<unsigned long long>(current->fadeout()),
                static_cast<unsigned long long>(stamp.frame));
        };
#endif
        if (entry.is_pending()) {
            if (std::chrono::duration<double>(stamp.now - entry.pending().since).count() > 1.0) {
#ifdef HYPRIMATE_DIAGNOSTICS
                lifecycle_terminal("pending-capture-timeout");
#endif
                abort_capture(CURRENT_HANDLE);
            }
            return;
        }
        if (entry.stepped && entry.last_frame == stamp.frame) {
            return;
        }
        const auto fadeout = entry.fadeout() ? m_port.fadeout_facts(entry.fadeout()) : std::nullopt;
        if (!still_current()) return;
        const bool refreshed = refresh_fadeout(entry, fadeout);
        if (!still_current()) return;
        if (!refreshed) {
#ifdef HYPRIMATE_DIAGNOSTICS
            lifecycle_terminal("refresh-fadeout-failed");
#endif
            if (entry.no_screen_share || (fadeout && fadeout->no_screen_share) || !m_port.session_unlocked()) {
                if constexpr (requires { m_port.revoke_continuation(CURRENT_HANDLE); })
                    m_port.revoke_continuation(CURRENT_HANDLE);
            }
            if (entry.window_lifecycle || entry.dying().centered_close) interrupt_public_close(CURRENT_HANDLE);
            else end(CURRENT_HANDLE, End::Completed);
            return;
        }
        if constexpr (requires { m_port.owner_privacy(entry.origin); }) {
            if (entry.dying().continuation_close_owner) {
                const auto privacy = m_port.owner_privacy(entry.origin);
                if (!still_current()) return;
                if (privacy.state == OwnerPrivacyState::Unknown || privacy.protected_owner)
                    entry.no_screen_share = true;
            }
        }
        if (entry.closing().public_close_only && (entry.no_screen_share || !m_port.session_unlocked() ||
            (fadeout && !close_blur_allowed(entry, *fadeout)))) {
#ifdef HYPRIMATE_DIAGNOSTICS
            lifecycle_terminal("public-close-rejected");
#endif
            if (entry.no_screen_share || (fadeout && fadeout->no_screen_share) || !m_port.session_unlocked()) {
                if constexpr (requires { m_port.revoke_continuation(CURRENT_HANDLE); })
                    m_port.revoke_continuation(CURRENT_HANDLE);
            }
            if (entry.is_owned()) {
                interrupt_public_close(CURRENT_HANDLE);
            } else {
                end(CURRENT_HANDLE, End::Interrupted);
            }
            return;
        }
        if (entry.closing().native_close_blur) {
            damage_native_close_blur(entry, fadeout && fadeout->alive ? &entry.dying().fadeout_info : nullptr);
            if (!still_current()) return;
        }
        if (entry.dying().awaiting_close_presentation) {
            const bool workspace_switch = !m_policy.during_workspace_switch && m_port.workspace_switch(stamp.monitor);
            if (!still_current()) return;
            if (workspace_switch) {
                // The physical close plane is deliberately absent during the switch.
                // Preserve the first-frame receipt deadline until it can be displayed.
                entry.last_step = stamp.now;
            }
            if (std::chrono::duration<double>(stamp.now - entry.last_step).count() >
                STALL_WINDOW_SECONDS) {
#ifdef HYPRIMATE_DIAGNOSTICS
                lifecycle_terminal("presentation-timeout");
#endif
                interrupt_public_close(CURRENT_HANDLE);
                return;
            }
            if constexpr (requires {
                              m_port.approve_continuation_close_observation(
                                  CURRENT_HANDLE, FadeoutFacts{}, stamp, ContinuationObservationGeometry{});
                          }) {
                const auto close_facts = [&] {
                    if constexpr (requires { m_port.continuation_close_facts(entry.fadeout()); })
                        return m_port.continuation_close_facts(entry.fadeout());
                    else return fadeout;
                }();
                if (!still_current()) return;
                if (entry.current.publish_continuation_observation && close_facts && close_facts->alive &&
                    close_facts->image_available && !close_facts->no_screen_share && entry.dying().continuation_close_owner &&
                    close_facts->continuation_owner == entry.dying().continuation_close_owner &&
                    close_facts->monitor == entry.monitor && close_facts->scale == entry.captured_scale &&
                    close_facts->workspace_bound == entry.dying().fadeout_info.workspace_bound &&
                    (!close_facts->workspace_bound || close_facts->workspace == entry.workspace) &&
                    detail::same_box(close_facts->native_box, entry.dying().fadeout_info.native_box) &&
                    close_facts->image_size.x == entry.dying().fadeout_info.image_size.x &&
                    close_facts->image_size.y == entry.dying().fadeout_info.image_size.y && m_port.session_unlocked() &&
                    (m_policy.during_workspace_switch || !m_port.workspace_switch(stamp.monitor)) &&
                    lifecycle_close_geometry_allowed(entry, dying_view(entry))) {
                    const auto first = detail::dying_step(entry.closing().place, entry.source_device,
                        entry.captured_scale, true, entry.monitor, 0);
                    if (detail::finite_box(first.capture) && detail::finite_box(first.body)) {
                        const auto ticket = callback_ticket();
                        const auto configure_revision = m_configure_revision;
                        const auto continuation_revision = m_continuation_revision;
                        const auto seed = entry.continuation_event_seed;
                        entry.current.publish_continuation_observation = false;
                        m_port.approve_continuation_close_observation(CURRENT_HANDLE, *close_facts, stamp,
                            {.footprint = first.capture, .body = first.body, .capture = first.capture,
                                .event_seed = seed, .observation_requested = true});
                        if (!ticket.valid() || m_configure_revision != configure_revision ||
                            m_continuation_revision != continuation_revision || !record(CURRENT_HANDLE)) return;
                    }
                }
#ifdef HYPRIMATE_DIAGNOSTICS
                else if (entry.current.publish_continuation_observation) {
                    std::fprintf(stderr, "[hyprimate] close first approval guard reason=%s\n",
                        !close_facts ? "no_facts" : !close_facts->alive ? "dead" : !close_facts->image_available ? "no_image" :
                        close_facts->no_screen_share ? "protected" : !entry.dying().continuation_close_owner ? "no_close_owner" :
                        close_facts->continuation_owner != entry.dying().continuation_close_owner ? "owner" :
                        close_facts->monitor != entry.monitor ? "monitor" : close_facts->scale != entry.captured_scale ? "scale" :
                        !detail::same_box(close_facts->native_box, entry.dying().fadeout_info.native_box) ? "box" :
                        !m_port.session_unlocked() ? "locked" : "geometry_or_switch");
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
        const bool lifecycle_clock_log = smoke_evidence::lifecycle_enabled() && entry.window_lifecycle;
        const double clock_elapsed = lifecycle_clock_log && entry.stepped
            ? std::chrono::duration<double>(stamp.now - entry.last_step).count() : 0;
#endif
        const auto ELAPSED = detail::step_clock(entry.stepped, entry.last_step,
            entry.last_frame, entry.stall_count, entry.stalls, stamp);
        if (!ELAPSED) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (lifecycle_clock_log) {
                const char *reason = !std::isfinite(clock_elapsed) || clock_elapsed < 0
                    ? "invalid-or-negative" : clock_elapsed > STALL_WINDOW_SECONDS
                    ? "long-gap" : "stall-limit";
                std::fprintf(stderr, "[hyprimate] smoke-lifecycle clock branch=%s window=%llu handle=%u:%u monitor=%llu fadeout=%llu frame=%llu elapsed_s=%.17g stall_count=%zu stalls_age_s=[",
                    reason, static_cast<unsigned long long>(entry.origin),
                    CURRENT_HANDLE.index, CURRENT_HANDLE.generation,
                    static_cast<unsigned long long>(entry.monitor),
                    static_cast<unsigned long long>(entry.fadeout()),
                    static_cast<unsigned long long>(stamp.frame), clock_elapsed, entry.stall_count);
                for (std::size_t i = 0; i < entry.stall_count; ++i)
                    std::fprintf(stderr, "%s%.17g", i ? "," : "",
                        std::chrono::duration<double>(stamp.now - entry.stalls[i]).count());
                std::fprintf(stderr, "]\n");
            }
            lifecycle_terminal("step-clock-nullopt");
#endif
            if (entry.window_lifecycle || entry.dying().centered_close) interrupt_public_close(CURRENT_HANDLE);
            else end(CURRENT_HANDLE, End::Interrupted);
            return;
        }
        auto STEP = detail::dying_step(entry.closing().place, entry.source_device,
            entry.captured_scale,
            entry.closing().public_close_only && entry.is_owned(),
            entry.monitor, *ELAPSED);
        STEP.model_frame = stamp.frame;
        STEP.window = entry.origin;
        ContinuationAdvance continuation{};
        if constexpr (requires { m_port.continuation_host(); }) {
            const auto fadeout_id = entry.fadeout();
            continuation = {m_port.continuation_host(), CURRENT_HANDLE, stamp, fadeout_id, false};
            if (!still_current()) return;
            STEP.continuation = &continuation;
        }
        STEP.event_seed = entry.continuation_event_seed;
        if (is_usable(entry.footprint)) {
            detail::damage_box(m_port, entry.footprint, entry.window_lifecycle);
            if (!still_current()) return;
        }
        Effects effects;
        const auto SOURCE = entry.source_device;
        const auto ADVANCE_TICKET = callback_ticket();
        const auto ADVANCE_CONFIGURE_REVISION = m_configure_revision;
        const auto ADVANCE_CONTINUATION_REVISION = m_continuation_revision;
        const auto still_advancing = [&] {
            return ADVANCE_TICKET.valid() && m_configure_revision == ADVANCE_CONFIGURE_REVISION &&
                m_continuation_revision == ADVANCE_CONTINUATION_REVISION && record(CURRENT_HANDLE);
        };
        Frame next;
        {
            // Keep the style state and visuals alive if a callback retires this handle.
            InFlightDraw flight{*this, CURRENT_HANDLE};
            visit(CURRENT_HANDLE, [&]<class Style>(auto &slot, auto &resources) {
                const perf::CpuScope PROFILE{profile_key(Style::KIND, "close"), perf::Phase::Update};
                if (perf::enabled()) {
                    perf::resource_sample(profile_key(Style::KIND, "close"), sizeof(slot.state), 0);
                }
                next = Style::advance(slot.state, STEP, resources, effects);
                if (!still_advancing()) return;
                if (next.running && next.publish_projected_work) {
                    bool authorized = false;
                    if constexpr (requires { Style::authorize_projected_mapped(slot.state, resources, SOURCE, STEP); })
                        authorized = Style::authorize_projected_mapped(slot.state, resources, SOURCE, STEP);
                    else if constexpr (requires { Style::authorize_projected_mapped(slot.state, resources, SOURCE); })
                        authorized = Style::authorize_projected_mapped(slot.state, resources, SOURCE);
                    if (!authorized) next = {.interrupted = true};
                }
            });
        }
        if (!still_advancing()) return;
        auto &current = *record(CURRENT_HANDLE);
        current.current = next;
        const auto VIEW = dying_view(current);
        if (current.window_lifecycle && current.current.running && current.current.owner_pending && VIEW.bridge &&
            !lifecycle_close_geometry_allowed(current, VIEW)) {
#ifdef HYPRIMATE_DIAGNOSTICS
            lifecycle_terminal("pending-geometry-rejected");
#endif
            interrupt_public_close(CURRENT_HANDLE);
            return;
        }
        if (current.window_lifecycle && current.current.running && !current.current.owner_pending) {
            if (!lifecycle_close_geometry_allowed(current, VIEW)) {
#ifdef HYPRIMATE_DIAGNOSTICS
                lifecycle_terminal("geometry-rejected");
#endif
                interrupt_public_close(CURRENT_HANDLE);
                return;
            }
            ++current.dying().close_revision;
            if (!current.dying().committed_close && !current.dying().awaiting_close_presentation) {
                current.dying().awaiting_close_presentation = true;
                current.last_step = stamp.now;
            }
        }
        if (current.current.running && (!current.current.owner_pending || VIEW.bridge)) {
            damage_dying(current, VIEW);
            if (!still_advancing()) return;
        }
        const bool TERMINAL_OBSERVATION = !current.current.running && !current.current.interrupted &&
            current.current.publish_continuation_observation;
        if (!current.current.running && !TERMINAL_OBSERVATION) {
#ifdef HYPRIMATE_DIAGNOSTICS
            lifecycle_terminal(current.current.interrupted ? "advance-interrupted" : "advance-completed");
#endif
            if (current.window_lifecycle && current.current.interrupted) {
                interrupt_public_close(CURRENT_HANDLE);
            } else {
                end(CURRENT_HANDLE, current.current.interrupted ? End::Interrupted : End::Completed);
            }
            return;
        }
        const bool OBSERVATION_REQUESTED = current.current.publish_continuation_observation;
        const auto FADEOUT_ID = current.fadeout();
        const auto REVISION = current.dying().close_revision;
        const auto CONTINUATION_REVISION = m_continuation_revision;
        const auto CONFIGURE_REVISION = m_configure_revision;
        const auto TICKET = callback_ticket();
        m_port.schedule(stamp.monitor);
        if (!OBSERVATION_REQUESTED || !TICKET.valid() ||
            m_continuation_revision != CONTINUATION_REVISION ||
            m_configure_revision != CONFIGURE_REVISION) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (TERMINAL_OBSERVATION && TICKET.valid() && record(CURRENT_HANDLE))
                lifecycle_terminal("terminal-observation-unavailable");
#endif
            if (TERMINAL_OBSERVATION && TICKET.valid() && record(CURRENT_HANDLE))
                end(CURRENT_HANDLE, End::Completed);
            return;
        }
        const auto approve = [&] {
        if constexpr (requires {
                          m_port.approve_continuation_close_observation(
                              CURRENT_HANDLE, FadeoutFacts{}, stamp, ContinuationObservationGeometry{});
                      }) {
            const auto facts = [&] {
                if constexpr (requires { m_port.continuation_close_facts(FADEOUT_ID); })
                    return m_port.continuation_close_facts(FADEOUT_ID);
                else return m_port.fadeout_facts(FADEOUT_ID);
            }();
            if (!TICKET.valid() || m_continuation_revision != CONTINUATION_REVISION ||
                m_configure_revision != CONFIGURE_REVISION) return;
            auto *fresh = record(CURRENT_HANDLE);
            const auto valid_owner = [&](const ContinuationCloseIdentity &owner) {
                if (!owner.unambiguous || owner.window != fresh->origin ||
                    (!owner.producer.incarnation) != (!owner.producer.prepared_generation) ||
                    owner.producer.handle_index != CURRENT_HANDLE.index ||
                    owner.producer.handle_generation != CURRENT_HANDLE.generation) return false;
                if (owner.scope.kind == ScopeKind::Pinned)
                    return fresh->closing().place.pinned && owner.scope.workspace == 0;
                return !fresh->closing().place.pinned && owner.scope.workspace != 0 &&
                    (owner.scope.kind == ScopeKind::Regular || owner.scope.kind == ScopeKind::Special);
            };
            if (!fresh || !fresh->window_lifecycle || !fresh->is_owned() ||
                fresh->fadeout() != FADEOUT_ID ||
                fresh->dying().close_revision != REVISION || fresh->last_frame != stamp.frame ||
                fresh->current.interrupted || (!fresh->current.running && !TERMINAL_OBSERVATION) || fresh->current.owner_pending ||
                !facts || !facts->alive || !facts->image_available || facts->no_screen_share ||
                !fresh->dying().continuation_close_owner || !facts->continuation_owner ||
                *fresh->dying().continuation_close_owner != *facts->continuation_owner ||
                !valid_owner(*facts->continuation_owner) ||
                !m_port.session_unlocked() || facts->monitor != fresh->monitor ||
                facts->scale != fresh->captured_scale ||
                facts->workspace_bound != fresh->dying().fadeout_info.workspace_bound ||
                (facts->workspace_bound && facts->workspace != fresh->workspace) ||
                !detail::same_box(facts->native_box, fresh->dying().fadeout_info.native_box) ||
                facts->image_size.x != fresh->dying().fadeout_info.image_size.x ||
                facts->image_size.y != fresh->dying().fadeout_info.image_size.y ||
                !close_blur_allowed(*fresh, *facts) ||
                (!m_policy.during_workspace_switch && m_port.workspace_switch(stamp.monitor)) ||
                (!lifecycle_close_geometry_allowed(*fresh, dying_view(*fresh)) &&
                    !(TERMINAL_OBSERVATION && fresh->dying().committed_close))) {
#ifdef HYPRIMATE_DIAGNOSTICS
                const char *why = !fresh ? "record" : !fresh->window_lifecycle ? "lifecycle" :
                    !fresh->is_owned() ? "life" :
                    fresh->fadeout() != FADEOUT_ID ? "fadeout_id" : fresh->dying().close_revision != REVISION ? "revision" :
                    fresh->last_frame != stamp.frame ? "last_frame" : fresh->current.interrupted ? "interrupted" :
                    (!fresh->current.running && !TERMINAL_OBSERVATION) ? "not_running" :
                    fresh->current.owner_pending ? "owner_pending" : !facts ? "no_facts" : !facts->alive ? "dead" :
                    !facts->image_available ? "no_image" : facts->no_screen_share ? "protected" :
                    !fresh->dying().continuation_close_owner ? "no_close_owner" : !facts->continuation_owner ? "no_fadeout_owner" :
                    *fresh->dying().continuation_close_owner != *facts->continuation_owner ? "owner_mismatch" :
                    !valid_owner(*facts->continuation_owner) ? "invalid_owner" : !m_port.session_unlocked() ? "locked" :
                    facts->monitor != fresh->monitor ? "monitor" : facts->scale != fresh->captured_scale ? "scale" :
                    !close_blur_allowed(*fresh, *facts) ? "blur" :
                    (!m_policy.during_workspace_switch && m_port.workspace_switch(stamp.monitor)) ? "workspace_switch" :
                    "geometry";
                std::fprintf(stderr, "[hyprimate] close approval guard reason=%s\n", why);
#endif
                return;
            }
            if (!is_usable(STEP.capture) || !std::isfinite(STEP.capture.x + STEP.capture.w) ||
                !std::isfinite(STEP.capture.y + STEP.capture.h) || !is_usable(STEP.body) ||
                !std::isfinite(STEP.body.x + STEP.body.w) || !std::isfinite(STEP.body.y + STEP.body.h)) return;
            m_port.approve_continuation_close_observation(CURRENT_HANDLE, *facts, stamp,
                ContinuationObservationGeometry{.footprint = STEP.capture, .body = STEP.body, .capture = STEP.capture,
                    .event_seed = STEP.event_seed, .observation_requested = true, .completed = TERMINAL_OBSERVATION});
        }
        };
        approve();
#ifdef HYPRIMATE_DIAGNOSTICS
        if (TERMINAL_OBSERVATION && TICKET.valid() && record(CURRENT_HANDLE))
            lifecycle_terminal("terminal-observation-completed");
#endif
        if (TERMINAL_OBSERVATION && TICKET.valid() && record(CURRENT_HANDLE)) end(CURRENT_HANDLE, End::Completed);
    }
    template <class Port, class... Styles>
    std::optional<Handle> CWindowAnimations<Port, StyleList<Styles...>>::pending_for(
        WindowId window_id) const {
        const auto *window = tracked(window_id);
        if (window == nullptr || !window->handle) return std::nullopt;
        const auto *entry = record(*window->handle);
        return entry != nullptr && entry->origin == window_id && entry->is_pending()
                   ? window->handle : std::nullopt;
    }
    template <class Port, class... Styles>
    std::optional<PendingPublicClose> CWindowAnimations<Port, StyleList<Styles...>>::pending_public_close(
        Handle handle) const {
        const auto *entry = record(handle);
        if (entry == nullptr || !entry->is_pending() || !entry->closing().public_close_only ||
            !entry->pending().owns()) {
            return std::nullopt;
        }
        return PendingPublicClose{entry->closing().place, entry->source_device, entry->captured_scale,
            entry->window_lifecycle, entry->closing().recenter_close, entry->pending().drawn_worker_close};
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::interrupt_public_close(Handle handle) {
        const auto *entry = record(handle);
        if (!entry || entry->is_mapped() || !entry->closing().public_close_only) return;
        if (entry->is_pending()) {
            if (entry->pending().owns()) abort_capture(handle);
            return;
        }
        if (!entry->is_owned()) return;
        const auto MONITOR = entry->monitor;
        Box native_damage{};
        if (entry->window_lifecycle) {
            const auto scale = entry->captured_scale;
            const auto screen = entry->closing().place.screen;
            if (const auto facts = m_port.fadeout_facts(entry->fadeout());
                facts && facts->alive && is_usable(facts->native_box) &&
                facts->monitor == MONITOR && facts->scale == scale) {
                native_damage = detail::dying_footprint(facts->native_box, screen, scale);
            }
        }
        end(handle, End::Interrupted);
        if (is_usable(native_damage)) detail::damage_box(m_port, native_damage, true);
        m_port.schedule(MONITOR);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::confirm_public_close_presented(
        Handle handle, Clock::time_point now, bool submitted) {
        auto *entry = record(handle);
        if (!entry || !entry->is_owned() || entry->window_lifecycle ||
            !entry->dying().awaiting_close_presentation || now < entry->last_step) {
            return;
        }
        if (!submitted) {
            interrupt_public_close(handle);
            return;
        }
        if (entry->dying().centered_close && !entry->dying().centered_close_presented) {
            entry->dying().centered_close_presented = true;
        }
        entry->dying().awaiting_close_presentation = false;
        entry->last_step = now;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::close_bridge_receipt_valid(
        Handle handle, std::uint64_t fadeout, const CloseBridgeReceipt &bridge) {
        auto *entry = record(handle);
        if (!entry || !entry->window_lifecycle || !entry->is_owned() ||
            entry->fadeout() != fadeout ||
            !entry->current.running || !entry->current.owner_pending || public_close_revoked(*entry) ||
            (!m_policy.during_workspace_switch && m_port.workspace_switch(entry->monitor))) return false;
        entry = record(handle);
        if (!entry) return false;
        const auto view = dying_view(*entry);
        if (!view.bridge || !bridge.serial || !bridge.frame ||
            view.bridge->serial != bridge.serial || view.bridge->frame != bridge.frame ||
            !detail::same_box(view.bridge->presentation, bridge.presentation) ||
            !detail::same_box(view.bridge->bounds_device, bridge.bounds_device) ||
            !lifecycle_close_geometry_allowed(*entry, view) ||
            (entry->dying().close_interior_only && !close_sampling_interior(entry->source_device, bridge.presentation)))
            return false;
        const auto facts = m_port.fadeout_facts(fadeout);
        entry = record(handle);
        if (!entry || !facts || !facts->alive || !facts->image_available || facts->fadeout != fadeout ||
            facts->no_screen_share || facts->blurred || facts->pre_blur ||
            facts->monitor != entry->monitor || facts->scale != entry->captured_scale ||
            facts->workspace_bound != entry->dying().fadeout_info.workspace_bound ||
            (facts->workspace_bound && facts->workspace != entry->workspace) ||
            facts->image_size.x != entry->dying().fadeout_info.image_size.x ||
            facts->image_size.y != entry->dying().fadeout_info.image_size.y ||
            !detail::same_box(facts->native_box, entry->dying().fadeout_info.native_box) ||
            !close_blur_allowed(*entry, *facts)) return false;
        const auto &old_proof = entry->dying().fadeout_info.snapshot_paint;
        const auto &new_proof = facts->snapshot_paint;
        return bool(old_proof) == bool(new_proof) &&
            (!old_proof || (detail::same_box(old_proof->source_device, new_proof->source_device) &&
                detail::same_box(old_proof->bounds_device, new_proof->bounds_device)));
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::confirm_close_bridge_presented(
        Handle handle, std::uint64_t fadeout, const CloseBridgeReceipt &bridge) {
        if (!close_bridge_receipt_valid(handle, fadeout, bridge)) return false;
        auto *entry = record(handle);
        if (!entry || entry->owned().close_bridge_presented_frame == bridge.frame) return false;
        if (entry->owned().defer_native_suppression) {
            m_port.suppress_native(fadeout, true);
            entry = record(handle);
            if (!entry) return false;
            entry->owned().defer_native_suppression = false;
        }
        entry->owned().close_bridge_presented_frame = bridge.frame;
        return true;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::lifecycle_close_receipt_valid(
        Handle handle, std::uint64_t fadeout, const ClosePoseReceipt &pose, bool owner) {
        auto *entry = record(handle);
        if (entry == nullptr || !entry->window_lifecycle || !entry->is_owned() ||
            entry->fadeout() != fadeout || public_close_revoked(*entry)) {
            return false;
        }
        const auto view = dying_view(*entry);
        const auto &expected = owner ? view.staged : view.committed;
        if (!expected || expected->revision != pose.revision ||
            !detail::same_box(expected->presentation, pose.presentation) ||
            !detail::same_box(expected->bounds_device, pose.bounds_device) ||
            expected->pre_blur != pose.pre_blur ||
            (entry->dying().close_interior_only && !close_sampling_interior(entry->source_device, pose.presentation))) {
            return false;
        }
        const auto facts = m_port.fadeout_facts(fadeout);
        entry = record(handle);
        if (!entry) return false;
        if (facts && facts->alive) {
            if (facts->fadeout != fadeout || facts->monitor != entry->monitor ||
                facts->scale != entry->captured_scale ||
                facts->workspace_bound != entry->dying().fadeout_info.workspace_bound ||
                (facts->workspace_bound && facts->workspace != entry->workspace) ||
                facts->image_size.x != entry->dying().fadeout_info.image_size.x ||
                facts->image_size.y != entry->dying().fadeout_info.image_size.y ||
                !facts->image_available || !is_usable(facts->native_box) ||
                !close_blur_allowed(*entry, *facts) || facts->no_screen_share ||
                pose.pre_blur != close_pose_blur(*entry, *facts)) {
                return false;
            }
            if (owner && entry->closing().recenter_close && !entry->dying().awaiting_close_presentation) {
                Box latest = entry->source_device;
                latest.x = facts->native_box.x + (facts->native_box.w - latest.w) / 2;
                latest.y = facts->native_box.y + (facts->native_box.h - latest.h) / 2;
                if (!detail::same_box(latest, pose.presentation)) return false;
            }
        }
        return true;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::confirm_lifecycle_close_presented(
        Handle handle, std::uint64_t fadeout, std::uint64_t revision, Clock::time_point now) {
        auto *entry = record(handle);
        if (entry == nullptr || !entry->window_lifecycle || !entry->is_owned() ||
            entry->fadeout() != fadeout || revision == 0 || revision != entry->dying().close_revision ||
            now < entry->last_step || public_close_revoked(*entry)) {
            return false;
        }
        const auto view = dying_view(*entry);
        if (!view.staged || view.staged->revision != revision) {
            return false;
        }
        if (entry->owned().defer_native_suppression) {
            m_port.suppress_native(fadeout, true);
            entry = record(handle);
            if (!entry) return false;
            entry->owned().defer_native_suppression = false;
        }
        if (!entry->dying().committed_close) {
            visit(handle, []<class Style>(auto &slot, auto &) {
                if constexpr (requires { Style::release_close_bridge(slot.state); }) {
                    static_assert(noexcept(Style::release_close_bridge(slot.state)));
                    Style::release_close_bridge(slot.state);
                }
            });
        }
        entry->dying().committed_close = view.staged;
        if (entry->dying().centered_close && !entry->dying().centered_close_presented) {
            entry->dying().centered_close_presented = true;
        }
        if (entry->dying().awaiting_close_presentation) {
            entry->dying().awaiting_close_presentation = false;
            entry->last_step = now;
        }
        return true;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::suppresses(std::uint64_t fadeout) const {
        if (fadeout == 0) {
            return false;
        }
        if (std::ranges::find(m_tombstones, fadeout, &FadeoutTombstone::fadeout) != m_tombstones.end()) {
            return true;
        }
        return std::ranges::any_of(entries(), [fadeout](const auto &entry) {
            return !entry.ending && entry.fadeout() == fadeout && entry.is_owned() &&
                   !entry.owned().defer_native_suppression &&
                   (!entry.dying().centered_close || entry.dying().centered_close_presented);
        });
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::native_finished(std::uint64_t fadeout) {
        std::erase_if(m_tombstones, [fadeout](const auto &item) { return item.fadeout == fadeout; });
        m_port.suppress_native(fadeout, false);
        for_each_entry_reverse([&](const Record &entry) {
            if (entry.fadeout() == fadeout && entry.is_native()) {
                end(entry.handle, End::Completed);
            }
        });
    }
    template <class Port, class... Styles>
    DyingView CWindowAnimations<Port, StyleList<Styles...>>::dying_view(const Record &entry) const {
        const auto &facts = entry.dying().fadeout_info;
        Box render = facts.native_box;
        bool fixed = false;
        visit(entry.handle,
            [&]<class Style>(const auto &, const auto &) { fixed = Style::FIXED_CLOSE_PLACEMENT; });
        if (entry.window_lifecycle) {
            fixed = !entry.closing().recenter_close;
        }
        if (entry.is_owned()) {
            render = entry.source_device;
            if (entry.dying().centered_close) {
                render.x = (facts.image_size.x - render.w) / 2;
                render.y = (facts.image_size.y - render.h) / 2;
            } else if (!fixed) {
                render.x = facts.native_box.x + ((facts.native_box.w - render.w) / 2);
                render.y = facts.native_box.y + ((facts.native_box.h - render.h) / 2);
            }
        }
        const auto BOUNDS = entry.current.bounds;
        const Box staged_bounds{render.x + (BOUNDS.x * facts.scale),
            render.y + (BOUNDS.y * facts.scale),
            BOUNDS.w * facts.scale,
            BOUNDS.h * facts.scale};
        Box planned = staged_bounds;
        if (entry.window_lifecycle && entry.dying().committed_close &&
            is_usable(entry.dying().committed_close->bounds_device) && is_usable(planned)) {
            const auto &committed = entry.dying().committed_close->bounds_device;
            const double LEFT = std::min(planned.x, committed.x);
            const double TOP = std::min(planned.y, committed.y);
            const double RIGHT = std::max(planned.x + planned.w, committed.x + committed.w);
            const double BOTTOM = std::max(planned.y + planned.h, committed.y + committed.h);
            planned = {LEFT, TOP, RIGHT - LEFT, BOTTOM - TOP};
        }
        const auto pre_blur = close_pose_blur(entry, facts);
        return {entry.handle,
            entry.monitor,
            entry.workspace,
            entry.fadeout(),
            entry.is_owned() ? CloseStart::Owned : CloseStart::Native,
            entry.source_device,
            render,
            planned,
            facts.image_size,
            facts.scale,
            facts.window_rounding,
            facts.window_rounding_power,
            entry.is_owned() ? entry.owned().captured_alpha : facts.alpha,
            facts.workspace_bound,
            entry.no_screen_share,
            entry.closing().public_close_only,
            entry.window_lifecycle && entry.current.running && !entry.current.owner_pending
                ? std::optional{ClosePoseReceipt{entry.dying().close_revision, render, staged_bounds,
                    pre_blur}}
                : std::nullopt,
            entry.dying().committed_close,
            entry.dying().close_interior_only,
            entry.current.owner_pending,
            entry.closing().native_close_blur,
            entry.window_lifecycle && entry.is_owned() && entry.current.running &&
                    entry.current.owner_pending && entry.current.close_bridge_serial && entry.last_frame &&
                    is_usable(BOUNDS) && !facts.blurred && !facts.pre_blur
                ? std::optional{CloseBridgeReceipt{entry.current.close_bridge_serial, entry.last_frame,
                    render, staged_bounds}}
                : std::nullopt,
            entry.dying().centered_close, entry.dying().centered_close_presented};
    }
    template <class Port, class... Styles>
    template <class Function>
    void CWindowAnimations<Port, StyleList<Styles...>>::for_each_dying_view(
        Function &&function) const {
        const auto last_serial = m_next_record;
        const auto ticket = callback_ticket();
        std::size_t index = 0;
        while (index < m_entry_order.size()) {
            const auto serial = m_entry_order[index].serial;
            const auto &entry = *m_records.get(m_entry_order[index].slot);
            if (serial > last_serial) break;
            if (!entry.ending &&
                entry.is_dying()) {
                function(dying_view(entry));
                if (!ticket.alive()) return;
            }
            if (index < m_entry_order.size() && m_entry_order[index].serial == serial) {
                ++index;
            } else {
                index = static_cast<std::size_t>(
                    std::ranges::upper_bound(m_entry_order, serial, {}, &OrderedRecord::serial) -
                    m_entry_order.begin());
            }
        }
    }
    template <class Port, class... Styles>
    std::optional<DyingView> CWindowAnimations<Port, StyleList<Styles...>>::dying_view_for(
        std::uint64_t fadeout) const {
        if (fadeout == 0) {
            return std::nullopt;
        }
        for (const auto &entry : entries()) {
            if (!entry.ending && entry.fadeout() == fadeout &&
                entry.is_dying()) {
                return dying_view(entry);
            }
        }
        return std::nullopt;
    }
}  // namespace hyprimate::animation