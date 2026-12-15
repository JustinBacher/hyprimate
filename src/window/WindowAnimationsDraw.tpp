#pragma once

#include <cmath>
#include <optional>
#include <utility>

namespace hyprimate::animation {
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::mapped_blur_safe(Handle handle) const {
        bool safe = false;
        visit(handle, [&]<class Style>(const auto &slot, const auto &) {
            if constexpr (requires { Style::mapped_blur_safe(slot.state); })
                safe = Style::mapped_blur_safe(slot.state);
        });
        return safe;
    }
    template <class Port, class... Styles>
    Box CWindowAnimations<Port, StyleList<Styles...>>::extents(
        Handle handle, const Box &capture) const {
        const auto STATE = view(handle);
        if (!STATE || !STATE->running) {
            return {};
        }
        return detail::translated(STATE->bounds, {capture.x, capture.y});
    }
    template <class Port, class... Styles>
    Box CWindowAnimations<Port, StyleList<Styles...>>::planned_extents(
        Handle handle, const Box &capture) const {
        auto bounds = extents(handle, capture);
        if (!m_policy.during_workspace_switch) {
            // Planning has no render context. Include native input even when a
            // later workspace pass bypasses the animation transformer.
            const double left = std::min(bounds.x, capture.x);
            const double top = std::min(bounds.y, capture.y);
            const double right = std::max(bounds.x + bounds.w, capture.x + capture.w);
            const double bottom = std::max(bounds.y + bounds.h, capture.y + capture.h);
            bounds = {.x = left, .y = top, .w = right - left, .h = bottom - top};
        }
        return bounds;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::tail_allowed(
        Handle handle, const Canvas &canvas, bool retained_no_screen_share) const {
        const auto *entry = record(handle);
        if (!allows_draw(canvas) || !m_policy.enabled || m_policy.inert || entry == nullptr ||
            !entry->is_mapped() || !entry->current.running || !entry->current.tail) {
            return false;
        }
        const auto ticket = callback_ticket();
        const auto *window = tracked(entry->origin);
        if (!window || window->handle != handle) return false;
        const auto WINDOW = window->window;
        const bool capture = canvas.captures_pixels();
        if (!m_port.tail_source_allowed(WINDOW, entry->origin, capture) || !ticket.valid())
            return false;
        entry = mapped_record(handle);
        return entry && entry->current.running && entry->current.tail &&
               (!capture ||
                   (!entry->mapped().retained_no_screen_share && !retained_no_screen_share));
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::draw_tail(
        Handle handle, const Draw<Canvas> &draw_info, bool retained_no_screen_share) {
        if (draw_info.canvas == nullptr ||
            !tail_allowed(handle, *draw_info.canvas, retained_no_screen_share)) {
            return false;
        }
        const auto retained = m_port.retained_mapped_image(handle);
        if (!retained || retained->image == nullptr || draw_info.image == nullptr ||
            !Canvas::same_image(*retained->image, *draw_info.image)) {
            return false;
        }
        return draw(handle, draw_info);
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::display_tail(Handle handle,
        const Draw<Canvas> &draw_info,
        bool retained_no_screen_share,
        std::function_ref<void()> display) {
        if (!draw_tail(handle, draw_info, retained_no_screen_share)) {
            return false;
        }
        const auto retained = m_port.retained_mapped_image(handle);
        if (!retained || retained->image == nullptr ||
            !Canvas::same_image(*retained->image, *draw_info.image) ||
            !tail_allowed(handle, *draw_info.canvas, retained_no_screen_share)) {
            return false;
        }
        display();
        return true;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::draw(
        Handle handle, const Draw<Canvas> &draw_info) {
        const auto CALLBACK = callback_ticket();
        const bool ALLOWED = draw_info.canvas && allows_draw(*draw_info.canvas);
        if (!CALLBACK.valid()) return false;
        auto *entry = record(handle);
#ifdef HYPRIMATE_DIAGNOSTICS
        // The transformer opens this scope only for a live, non-capture shader pass.
        const auto refuse = [&](const char *reason,
                                const Observation *actual = nullptr,
                                const Observation *previous = nullptr) {
            if (!smoke_evidence::current || !smoke_evidence::enabled()) return;
            const Box actual_source = actual ? detail::source_device(*actual) : Box{};
            const Box previous_source = previous ? detail::source_device(*previous) : Box{};
            const Box bounds = entry ? entry->current.bounds : Box{};
            std::fprintf(stderr,
                "[hyprimate] smoke-evidence draw-refused reason=%s handle=%u:%u window=%llu "
                "draw_window=%llu monitor=%llu owner_monitor=%llu frame=%llu owner_frame=%llu "
                "scale=%.17g owner_scale=%.17g lifecycle=%d publication=%d owner_pending=%d "
                "real_pass=%d desktop_pixels=%d actual=%d previous=%d "
                "actual_monitor=%llu previous_monitor=%llu actual_scale=%.17g previous_scale=%.17g "
                "actual_workspace=%llu previous_workspace=%llu "
                "source=%.17g,%.17g,%.17g,%.17g actual_source=%.17g,%.17g,%.17g,%.17g "
                "previous_source=%.17g,%.17g,%.17g,%.17g bounds=%.17g,%.17g,%.17g,%.17g\n",
                reason,
                handle.index,
                handle.generation,
                static_cast<unsigned long long>(entry ? entry->origin : 0),
                static_cast<unsigned long long>(draw_info.window),
                static_cast<unsigned long long>(draw_info.monitor),
                static_cast<unsigned long long>(entry ? entry->monitor : 0),
                static_cast<unsigned long long>(draw_info.frame),
                static_cast<unsigned long long>(entry ? entry->last_frame : 0),
                draw_info.scale,
                entry ? entry->captured_scale : 0.0,
                entry && entry->window_lifecycle,
                entry && entry->current.publish_projected_work,
                entry && entry->current.owner_pending,
                draw_info.real_pass,
                draw_info.includes_desktop_pixels,
                actual != nullptr,
                previous != nullptr,
                static_cast<unsigned long long>(actual ? actual->monitor : 0),
                static_cast<unsigned long long>(previous ? previous->monitor : 0),
                actual ? actual->scale : 0.0,
                previous ? previous->scale : 0.0,
                static_cast<unsigned long long>(actual ? actual->workspace : 0),
                static_cast<unsigned long long>(previous ? previous->workspace : 0),
                draw_info.source.x,
                draw_info.source.y,
                draw_info.source.w,
                draw_info.source.h,
                actual_source.x,
                actual_source.y,
                actual_source.w,
                actual_source.h,
                previous_source.x,
                previous_source.y,
                previous_source.w,
                previous_source.h,
                bounds.x,
                bounds.y,
                bounds.w,
                bounds.h);
        };
#endif
        const bool MAPPED_FAILED = entry && entry->is_mapped() && entry->mapped().mapped_failed;
        if (!ALLOWED || entry == nullptr || !entry->current.running || MAPPED_FAILED ||
            (entry->is_mapped() && entry->current.native_presentation)) {
#ifdef HYPRIMATE_DIAGNOSTICS
            refuse(draw_info.canvas == nullptr ? "no-canvas"
                   : !ALLOWED                  ? "workspace-bypass"
                   : entry == nullptr          ? "no-record"
                   : !entry->current.running   ? "not-running"
                   : MAPPED_FAILED             ? "mapped-failed"
                                               : "native-presentation");
#endif
            return false;
        }
        if (entry->is_pending() && entry->pending().close.public_close_only) {
            return false;
        }
        const auto PHASE = entry->phase.index();
        const bool MAPPED = entry->is_mapped();
        const auto ORIGIN = entry->origin;
        const auto entry_current = [&] {
            if (!CALLBACK.valid()) return false;
            entry = record(handle);
            return entry && entry->phase.index() == PHASE;
        };
        const bool PUBLIC_OWNED = entry->is_owned() && entry->closing().public_close_only;
        const bool BRIDGE_REQUEST = PUBLIC_OWNED && entry->current.owner_pending;
        const auto bridge = BRIDGE_REQUEST ? dying_view(*entry).bridge : std::nullopt;
        if (BRIDGE_REQUEST) {
            // Replays and stale queued passes cannot revoke the physical owner.
            if (!bridge || !draw_info.close_bridge_serial ||
                draw_info.close_bridge_serial != bridge->serial ||
                draw_info.frame != bridge->frame || !draw_info.real_pass ||
                draw_info.canvas->pass() != PassKind::Live || draw_info.canvas->captures_pixels() ||
                draw_info.includes_desktop_pixels || draw_info.monitor == 0 ||
                draw_info.monitor != entry->monitor)
                return false;
            if constexpr (requires { draw_info.canvas->blur_mask(); })
                if (draw_info.canvas->blur_mask()) return false;
            if (!detail::same_box(draw_info.source, bridge->presentation) ||
                !close_bridge_receipt_valid(handle, entry->fadeout(), *bridge)) {
                interrupt_public_close(handle);
                return false;
            }
        } else if (draw_info.close_bridge_serial) {
            return false;
        }
        const auto qualifies_real_pass = [&] {
            return draw_info.real_pass && draw_info.canvas->pass() == PassKind::Live &&
                   (!PUBLIC_OWNED || !draw_info.canvas->captures_pixels());
        };
        const bool REAL_PASS = qualifies_real_pass();
        if (PUBLIC_OWNED && public_close_revoked(*entry)) {
            if (REAL_PASS) {
                interrupt_public_close(handle);
            }
            return false;
        }
        if (!entry_current()) return false;
        const bool PUBLIC_MAPPED = entry->is_mapped() && entry->mapped().public_mapped_only;
        std::optional<Observation> capture_observation;
        const auto mapped_source_allowed = [&] {
            capture_observation.reset();
            const auto *window = tracked(ORIGIN);
            if (!window || window->handle != handle) return false;
            const auto INCARNATION = window->incarnation;
            const auto WINDOW = window->window;
            const auto reborrow_window = [&] {
                if (!entry_current()) return false;
                window = tracked(ORIGIN);
                return window && window->incarnation == INCARNATION && window->handle == handle;
            };
            const auto observation = m_port.observe(WINDOW);
            if (!reborrow_window()) return false;
            const bool allowed_source =
                observation && public_mapped_source_allowed(*window, *observation);
            if (!reborrow_window()) return false;
            if (!allowed_source) {
#ifdef HYPRIMATE_DIAGNOSTICS
                refuse(!observation ? "no-observation" : "source-admission");
#endif
                return false;
            }
            const bool needs_blur =
                !entry->mapped().allows_mapped_blur && m_port.mapped_blur_required(WINDOW);
            if (!reborrow_window()) return false;
            if (needs_blur) {
#ifdef HYPRIMATE_DIAGNOSTICS
                refuse("blur-required",
                    &*observation,
                    window->previous ? &*window->previous : nullptr);
#endif
                return false;
            }
            // A read-only replay may not use a worker pose from another owner,
            // but it also must not revoke the live lease.
            if (entry->window_lifecycle && entry->current.publish_projected_work &&
                (observation->monitor != entry->monitor || !window->previous ||
                    observation->workspace != window->previous->workspace)) {
#ifdef HYPRIMATE_DIAGNOSTICS
                refuse("projected-owner-mismatch",
                    &*observation,
                    window->previous ? &*window->previous : nullptr);
#endif
                return false;
            }
            const bool PROFILE_OWNER =
                entry->window_lifecycle && REAL_PASS && !draw_info.canvas->captures_pixels() &&
                draw_info.monitor != 0 && draw_info.monitor == entry->monitor;
            // The compositor freezes its source box when queuing the window pass.
            // Decorations can update their cached extents while that pass executes.
            // A pass-bound observation proves the old box belonged to this same
            // window; it does not authorize a changed body, output, or privacy state.
            const auto queued_source_matches = [&] {
                if (!draw_info.queued_source || !window->previous) return false;
                const auto &queued = *draw_info.queued_source;
                auto current = *observation;
                current.capture = queued.capture;
                return detail::same_observation(queued, *window->previous) &&
                       detail::same_observation(queued, current) &&
                       queued.output_transform == observation->output_transform &&
                       queued.output_transform == window->previous->output_transform &&
                       detail::same_box(draw_info.source, detail::source_device(queued));
            };
            const bool allowed =
                !PROFILE_OWNER ||
                (observation->monitor == entry->monitor &&
                    observation->scale == entry->captured_scale && window->previous &&
                    (detail::same_box(draw_info.source, detail::source_device(*observation)) ||
                        queued_source_matches()) &&
                    detail::same_box(draw_info.source, detail::source_device(*window->previous)));
#ifdef HYPRIMATE_DIAGNOSTICS
            if (!allowed)
                refuse("owner-source-mismatch",
                    &*observation,
                    window->previous ? &*window->previous : nullptr);
#endif
            if (allowed && draw_info.canvas->pass() == PassKind::WorkspaceSource &&
                draw_info.canvas->captures_pixels() && !draw_info.includes_desktop_pixels &&
                window->previous && observation->monitor == entry->monitor &&
                observation->scale == entry->captured_scale &&
                (!draw_info.window || draw_info.window == entry->origin) &&
                draw_info.monitor == observation->monitor &&
                draw_info.scale == observation->scale &&
                draw_info.output_transform == observation->output_transform &&
                window->previous->output_transform == observation->output_transform &&
                detail::same_observation(*observation, *window->previous) &&
                detail::same_box(draw_info.source, detail::source_device(*observation))) {
                const auto output = m_port.monitor_facts(observation->monitor);
                if (!reborrow_window()) return false;
                if (output && output->monitor == observation->monitor &&
                    output->scale == observation->scale &&
                    detail::same_box(output->screen, observation->screen))
                    capture_observation = *observation;
            }
            return allowed;
        };
        if (PUBLIC_MAPPED && !mapped_source_allowed()) {
            if (entry_current() && entry->window_lifecycle && REAL_PASS &&
                !draw_info.canvas->captures_pixels() && draw_info.monitor != 0 &&
                draw_info.monitor == entry->monitor) {
                fail_mapped_lifecycle(handle, entry->monitor);
            }
            return false;
        }
        if (!entry_current()) return false;
        auto isolated_draw = draw_info;
        if (entry->is_mapped() && draw_info.canvas->pass() == PassKind::WorkspaceSource &&
            draw_info.canvas->captures_pixels()) {
            // The compositor's queued observation is not a capture authorization.
            // Only expose the actual observation proved against this physical source.
            isolated_draw.queued_source = capture_observation ? &*capture_observation : nullptr;
        }
        if (isolated_draw.monitor == 0) {
            isolated_draw.monitor = entry->monitor;
        }
        isolated_draw.window = entry->origin;
        if (isolated_draw.frame == 0) {
            isolated_draw.frame = entry->last_frame;
        }
        const bool MAPPED_OWNER =
            entry->is_mapped() &&
            (entry->window_lifecycle || entry->mapped().tracks_mapped_publication) && REAL_PASS &&
            !draw_info.canvas->captures_pixels() && isolated_draw.monitor == entry->monitor &&
            (!entry->window_lifecycle || draw_info.monitor != 0);
        bool capture_pending = false;
        if (entry->current.owner_pending && capture_observation) {
            visit(handle, [&]<class Style>(auto &slot, auto &resources) {
                if constexpr (requires { Style::supports_mapped_capture(slot.state, resources); })
                    capture_pending = Style::supports_mapped_capture(slot.state, resources);
            });
        }
        if (entry->current.owner_pending && !BRIDGE_REQUEST && !capture_pending) {
            if (!MAPPED_OWNER || draw_info.includes_desktop_pixels) {
#ifdef HYPRIMATE_DIAGNOSTICS
                refuse(!MAPPED_OWNER ? "pending-not-owner" : "pending-desktop-pixels");
#endif
                return false;
            }
            if constexpr (requires { draw_info.canvas->blur_mask(); })
                if (draw_info.canvas->blur_mask()) {
#ifdef HYPRIMATE_DIAGNOSTICS
                    refuse("pending-blur-mask");
#endif
                    return false;
                }
            entry->mapped().claim_open();
            return true;  // Transformer clears an independent work buffer.
        }
        // Style code and render hooks may retire the instance while still using its visuals.
        InFlightDraw flight{*this, handle};
        isolated_draw.backdrop =
            entry->current.backdrop ? m_port.backdrop(handle, draw_info.canvas->pass()) : nullptr;
        if (!entry_current()) return false;
        if (MAPPED && entry->current.tail && REAL_PASS && !draw_info.canvas->captures_pixels() &&
            draw_info.image && m_port.session_unlocked()) {
            if (!entry_current()) return false;
            if (const auto *window = tracked(ORIGIN); window && window->handle == handle) {
                const auto WINDOW = window->window;
                const auto observation = m_port.observe(WINDOW);
                if (!entry_current()) return false;
                if (observation && observation->window == ORIGIN &&
                    observation->workspace_visible && observation->mapped &&
                    m_port.identity(WINDOW) == ORIGIN) {
                    if (!entry_current()) return false;
                    const Vec2 OFFSET{
                        observation->workspace_offset.x + observation->floating_offset.x,
                        observation->workspace_offset.y + observation->floating_offset.y};
                    const bool retained = bool(m_port.retained_mapped_image(handle));
                    if (!entry_current()) return false;
                    if (!retained) entry->mapped().retained_no_screen_share = false;
                    // Retained framebuffers are shared, not immutable pixel copies.
                    // A later private draw can update storage retained by an earlier frame.
                    entry->mapped().retained_no_screen_share |=
                        observation->no_screen_share || draw_info.includes_desktop_pixels;
                    m_port.retain_mapped_image(handle,
                        *draw_info.image,
                        draw_info.image_origin,
                        detail::translated(observation->capture, OFFSET),
                        isolated_draw.frame);
                }
            }
        }
        if (!entry_current()) return false;
        if (!is_usable(entry->current.bounds)) {
#ifdef HYPRIMATE_DIAGNOSTICS
            refuse("unusable-bounds");
#endif
            return true;
        }
        isolated_draw.real_pass =
            REAL_PASS &&
            (!PUBLIC_MAPPED || (!draw_info.canvas->captures_pixels() &&
                                   isolated_draw.monitor == entry->monitor)) &&
            (!entry->window_lifecycle || !entry->is_mapped() || MAPPED_OWNER);
        bool drawn = false;
        visit(handle, [&]<class Style>(auto &slot, auto &resources) {
            const auto PROFILE_KEY =
                profile_key(Style::KIND, entry->is_mapped() ? "shared" : "close");
            const perf::CpuScope PROFILE{PROFILE_KEY, perf::Phase::Draw};
            if constexpr (requires { Style::warm(resources); }) {
                Style::warm(resources);
            }
            if (!entry_current()) {
                return;
            }
            if constexpr (requires {
                              Style::invalidate_mapped_publication(slot.state, resources);
                          }) {
                if (MAPPED_OWNER) {
                    Style::invalidate_mapped_publication(slot.state, resources);
                }
            }
            if constexpr (SelfDrawn<Style, Canvas>) {
                drawn = Style::draw(slot.state, isolated_draw, resources);
            } else if constexpr (MeshWindowPort<Port>) {
                auto &cache = m_port.visual_cache(handle);
                if (!entry_current()) return;
                auto &buffers = draw_info.canvas->pass() == PassKind::Live ? cache.buffers
                                                                           : cache.scratch_buffers;
                if (perf::enabled()) {
                    // These vectors belong to this handle's visual cache, not the native image.
                    perf::resource_sample(PROFILE_KEY,
                        sizeof(slot.state) + (buffers.window.capacity() + buffers.under.capacity() +
                                                 buffers.shade.capacity()) *
                                                 sizeof(typename Canvas::Vertex),
                        0);
                }
                bool indexed = false;
                if constexpr (requires { Canvas::indexed_meshes(); }) {
                    indexed = Canvas::indexed_meshes();
                }
                const MeshTarget<typename Canvas::Vertex> TARGET{draw_info.source,
                    draw_info.output,
                    draw_info.image_origin,
                    draw_info.image_size,
                    draw_info.scale,
                    &buffers,
                    indexed};
                const auto MESH = [&] {
                    HYPRIMATE_CPU_SCOPE((perf::Key{perf::Domain::Window, "sheet", "mesh-fill"}));
                    return Style::mesh(slot.state, TARGET, resources);
                }();
                if (entry_current()) drawn = draw_info.canvas->submit_mesh(MESH, isolated_draw);
            } else {
                static_assert(
                    MeshWindowPort<Port>, "Mesh-drawn window styles require a mesh window port");
            }
        });
        // Stable storage preserves the address on append, not the instance on retirement.
        if (!entry_current()) return false;
        auto *current = record(handle);
        if (current->is_mapped() && current->current.native_presentation) {
#ifdef HYPRIMATE_DIAGNOSTICS
            entry = current;
            refuse("native-after-draw");
#endif
            return false;
        }
        if (PUBLIC_MAPPED) {
            const auto admitted_capture = capture_observation;
            entry = current;
            if (!mapped_source_allowed()) {
                if (entry_current() && MAPPED_OWNER && current->window_lifecycle) {
                    fail_mapped_lifecycle(handle, isolated_draw.monitor);
                }
                return false;
            }
            if (admitted_capture &&
                (!capture_observation ||
                    !detail::same_observation(*admitted_capture, *capture_observation) ||
                    admitted_capture->output_transform != capture_observation->output_transform))
                return false;
        }
        if (!entry_current()) return false;
        if (drawn && MAPPED_OWNER &&
            current->mapped().open_presentation == OpenPresentation::Pending)
            current->mapped().open_presentation = OpenPresentation::Visible;
        if (MAPPED_OWNER && current->window_lifecycle && !drawn) {
#ifdef HYPRIMATE_DIAGNOSTICS
            entry = current;
            refuse("style-draw-failed");
#endif
            fail_mapped_lifecycle(handle, isolated_draw.monitor);
            return false;
        }
        if (BRIDGE_REQUEST) {
            const auto latest = dying_view(*current).bridge;
            if (!latest || latest->serial != bridge->serial || latest->frame != bridge->frame)
                return false;
            if (!close_bridge_receipt_valid(handle, current->fadeout(), *bridge)) {
                interrupt_public_close(handle);
                return false;
            }
        }
        if (!entry_current()) return false;
        if (PUBLIC_OWNED) {
            const bool REVOKED = public_close_revoked(*current);
            if (REAL_PASS && (!drawn || REVOKED)) {
                interrupt_public_close(handle);
            }
            return drawn && !REVOKED;
        }
        if (!drawn && REAL_PASS && current->is_owned()) {
            end(handle, End::Interrupted);
        }
        return drawn;
    }
    template <class Port, class... Styles>
    std::optional<Observation> CWindowAnimations<Port, StyleList<Styles...>>::mapped_worker_source(
        Handle handle) const {
        const auto *entry = mapped_record(handle);
        if (!entry) return std::nullopt;
        const auto ORIGIN = entry->origin;
        const auto *window = tracked(ORIGIN);
        if (!window || window->handle != handle) return std::nullopt;
        const auto INCARNATION = window->incarnation;
        const auto WINDOW = window->window;
        const auto ticket = callback_ticket();
        const auto still_mapped = [&] {
            if (!ticket.valid() || !mapped_record(handle)) return false;
            window = tracked(ORIGIN);
            return window && window->incarnation == INCARNATION && window->handle == handle;
        };
        auto observation = m_port.observe(WINDOW);
        if (!observation || !still_mapped() || !window->previous ||
            !public_mapped_source_allowed(*window, *observation) || !still_mapped() ||
            m_port.mapped_blur_required(WINDOW) || !still_mapped())
            return std::nullopt;
        return observation;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::mapped_worker_draw_valid(
        Handle handle, const Draw<Canvas> &draw_info, Observation *validated) const {
        const auto *entry = record(handle);
        if (!entry || !entry->is_mapped() || !entry->window_lifecycle ||
            entry->mapped().mapped_failed || !entry->current.running ||
            entry->current.owner_pending || entry->current.native_presentation ||
            !draw_info.canvas || !draw_info.image || !draw_info.real_pass ||
            draw_info.canvas->pass() != PassKind::Live || draw_info.canvas->captures_pixels() ||
            !allows_draw(*draw_info.canvas) || draw_info.includes_desktop_pixels ||
            draw_info.close_bridge_serial || !draw_info.monitor ||
            draw_info.monitor != entry->monitor || !draw_info.frame ||
            draw_info.frame != entry->last_frame || !draw_info.window ||
            draw_info.window != entry->origin || !draw_info.worker_raster_serial)
            return false;
        if constexpr (requires { draw_info.canvas->blur_mask(); })
            if (draw_info.canvas->blur_mask()) return false;
        const auto observation = mapped_worker_source(handle);
        if (!observation) return false;
        entry = mapped_record(handle);
        const auto *window = entry ? tracked(entry->origin) : nullptr;
        if (!window || !window->previous || entry->mapped().mapped_failed ||
            !entry->current.running || entry->current.owner_pending ||
            entry->current.native_presentation || draw_info.monitor != entry->monitor ||
            draw_info.frame != entry->last_frame || observation->monitor != entry->monitor ||
            observation->scale != entry->captured_scale || observation->scale != draw_info.scale ||
            window->previous->scale != draw_info.scale ||
            observation->output_transform != draw_info.output_transform ||
            window->previous->output_transform != draw_info.output_transform ||
            observation->workspace != window->previous->workspace ||
            !detail::same_box(draw_info.source, detail::source_device(*observation)) ||
            !detail::same_box(draw_info.source, detail::source_device(*window->previous)))
            return false;
        if (validated) *validated = *observation;
        return true;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::confirm_mapped_worker_presented(
        Handle handle, const Draw<Canvas> &draw_info) {
        if (!mapped_worker_draw_valid(handle, draw_info)) return false;
        bool promoted = false;
        visit(handle, [&]<class Style>(auto &slot, auto &) {
            if constexpr (requires {
                              Style::confirm_mapped_worker_presented(slot.state, draw_info);
                          })
                promoted = Style::confirm_mapped_worker_presented(slot.state, draw_info);
        });
        return promoted;
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::confirm_mapped_worker_drawn(
        Handle handle, const Draw<Canvas> &draw_info) {
        if constexpr (!requires { m_port.supports_drawn_worker_close(); })
            return false;
        else {
            if (!m_port.supports_drawn_worker_close() || m_port.workspace_switch(draw_info.monitor))
                return false;
            Observation observation;
            if (!mapped_worker_draw_valid(handle, draw_info, &observation)) return false;
            const auto *window = tracked(observation.window);
            if (!window || !window->previous || observation.workspace_moving ||
                observation.monitor != window->previous->monitor ||
                observation.pinned != window->previous->pinned ||
                !detail::same_box(observation.body, window->previous->body) ||
                !detail::same_box(observation.capture, window->previous->capture) ||
                !detail::same_box(observation.screen, window->previous->screen))
                return false;
            bool eligible = false;
            visit(handle, [&]<class Style>(auto &slot, auto &) {
                if constexpr (requires {
                                  Style::confirm_mapped_worker_drawn(slot.state, draw_info);
                              })
                    eligible = Style::confirm_mapped_worker_drawn(slot.state, draw_info);
            });
            if (!eligible) return false;
            auto *entry = record(handle);
            if (!entry || !entry->is_mapped()) return false;
            entry->mapped().drawn_worker_place = observation;
            return true;
        }
    }
    template <class Port, class... Styles>
    bool CWindowAnimations<Port, StyleList<Styles...>>::confirm_mapped_worker_best_effort(
        Handle handle, std::uint64_t serial, MonitorId monitor, FrameId frame) {
        const auto *entry = record(handle);
        if (!entry || !entry->is_mapped() || entry->mapped().mapped_failed ||
            !entry->current.running || entry->current.owner_pending ||
            entry->current.native_presentation || entry->monitor != monitor || !serial || !frame ||
            !entry->mapped().drawn_worker_place || m_port.workspace_switch(monitor) ||
            !m_port.session_unlocked())
            return false;
        const auto observation = mapped_worker_source(handle);
        if (!observation) return false;
        entry = mapped_record(handle);
        if (!entry || entry->monitor != monitor || !entry->mapped().drawn_worker_place ||
            entry->mapped().mapped_failed || !entry->current.running ||
            entry->current.owner_pending || entry->current.native_presentation ||
            observation->monitor != monitor || observation->workspace_moving ||
            observation->workspace != entry->mapped().drawn_worker_place->workspace ||
            observation->scale != entry->mapped().drawn_worker_place->scale ||
            observation->output_transform != entry->mapped().drawn_worker_place->output_transform ||
            !detail::same_box(observation->body, entry->mapped().drawn_worker_place->body) ||
            !detail::same_box(observation->capture, entry->mapped().drawn_worker_place->capture))
            return false;
        bool confirmed = false;
        visit(handle, [&]<class Style>(auto &slot, auto &) {
            if constexpr (requires {
                              Style::confirm_mapped_worker_best_effort(
                                  slot.state, serial, monitor, frame);
                          })
                confirmed =
                    Style::confirm_mapped_worker_best_effort(slot.state, serial, monitor, frame);
        });
        return confirmed;
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::discard_mapped_worker_presentation(
        Handle handle, std::uint64_t serial, MonitorId monitor, FrameId frame) {
        visit(handle, [&]<class Style>(auto &slot, auto &) {
            if constexpr (requires {
                              Style::discard_mapped_worker_presentation(
                                  slot.state, serial, monitor, frame);
                          })
                Style::discard_mapped_worker_presentation(slot.state, serial, monitor, frame);
        });
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::fail_mapped_lifecycle(
        Handle handle, MonitorId owner_monitor) {
        auto *entry = record(handle);
        if (entry == nullptr || !entry->is_mapped() || !entry->window_lifecycle ||
            entry->monitor != owner_monitor || entry->mapped().mapped_failed) {
            return;
        }
        entry->mapped().mapped_failed = true;
        const auto ORIGIN = entry->origin;
        const auto FOOTPRINT = entry->footprint;
        // Revoke CPU work now, including when the transformer rejected the
        // source before entering draw(). Destruction stays on the next tick.
        visit(handle, []<class Style>(auto &slot, auto &resources) {
            if constexpr (requires { Style::revoke_mapped_worker(slot.state, resources); }) {
                Style::revoke_mapped_worker(slot.state, resources);
            }
        });
        Box native{};
        if (const auto *window = tracked(ORIGIN); window && window->previous) {
            // Source denial may mean even the capture's current location changed.
            // Damage the owning screen without asking the port for another observation.
            native = window->previous->screen;
        }
        if (is_usable(FOOTPRINT)) detail::damage_box(m_port, FOOTPRINT, true);
        if (is_usable(native)) detail::damage_box(m_port, native, true);
        m_port.schedule(owner_monitor);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::profile_transformed(
        Handle handle, MonitorId monitor) {
        if (!perf::enabled() || monitor == 0) return;
        auto *entry = record(handle);
        if (entry == nullptr || !entry->is_mapped() || !entry->current.running ||
            entry->current.native_presentation)
            return;
        entry->mapped().profile_monitor = monitor;
        entry->mapped().profile_generation = perf::generation();
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::profile_frame_presented(MonitorId monitor) {
        if (!perf::enabled() || monitor == 0) return;
        const auto SESSION = perf::generation();
        for (const auto &window : m_tracked) {
            if (!window.handle) continue;
            auto *entry = record(*window.handle);
            if (!entry || !entry->is_mapped() || entry->mapped().profile_monitor != monitor)
                continue;
            entry->mapped().profile_monitor = 0;
            if (entry->mapped().profile_generation != SESSION || !entry->current.running ||
                entry->current.native_presentation)
                continue;
            perf::touch(profile_key(window.handle->style), monitor);
        }
    }

    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::before_window(
        WindowId window_id, Canvas &canvas, MonitorId render_monitor, FrameId render_frame) {
        if (!allows_draw(canvas)) {
            return;
        }
        const auto ticket = callback_ticket();
        const auto *window = tracked(window_id);
        const auto INCARNATION = window ? window->incarnation : 0;
        const auto owner_handle = window ? window->handle : std::nullopt;
        const auto current_owner = [&] {
            if (!ticket.valid()) return false;
            window = tracked(window_id);
            return window && window->incarnation == INCARNATION && window->handle == owner_handle;
        };
        std::optional<Observation> observation;
        if (window) {
            const auto WINDOW = window->window;
            auto *entry = owner_handle ? mapped_record(*owner_handle) : nullptr;
            if (entry) {
                entry->mapped().profile_monitor = 0;
                if (!entry->current.native_presentation && canvas.pass() == PassKind::Live) {
                    m_port.ensure_transformer(WINDOW, *owner_handle);
                    if (!current_owner()) return;
                    entry = mapped_record(*owner_handle);
                }
                if (entry && !entry->current.native_presentation && entry->current.backdrop &&
                    canvas.pass() != PassKind::Inert) {
                    if constexpr (CapturesBackdropWithLifecycle<Port,
                                      Handle,
                                      typename Port::WindowRef,
                                      Canvas>) {
                        m_port.capture_backdrop(
                            *owner_handle, WINDOW, canvas, entry->window_lifecycle, render_frame);
                    } else {
                        m_port.capture_backdrop(*owner_handle, WINDOW, canvas);
                    }
                    if (!current_owner()) return;
                }
            }
            observation = m_port.observe(WINDOW);
            if (!current_owner()) return;
        }
        if (owner_handle && render_frame != 0) {
            auto *entry = mapped_record(*owner_handle);
            if (entry && entry->mapped().tracks_mapped_publication &&
                entry->monitor == render_monitor &&
                entry->mapped().publication_frame != render_frame &&
                canvas.pass() == PassKind::Live && !canvas.captures_pixels()) {
                // v0.57 emits this event for both main and popup passes; only open one
                // receipt opportunity per owner frame. A bypass leaves it unknown.
                entry->mapped().publication_frame = render_frame;
                InFlightDraw flight{*this, *owner_handle};
                visit(*owner_handle, [&]<class Style>(auto &slot, auto &resources) {
                    if constexpr (requires {
                                      Style::invalidate_mapped_publication(slot.state, resources);
                                  }) {
                        static_assert(
                            noexcept(Style::invalidate_mapped_publication(slot.state, resources)));
                        Style::invalidate_mapped_publication(slot.state, resources);
                        if (!current_owner() || !(entry = mapped_record(*owner_handle))) return;
                        if constexpr (requires {
                                          Style::mapped_native_publication(
                                              slot.state, Box{}, Box{}, Box{}, 1.0, resources);
                                      }) {
                            if (entry->current.native_presentation && observation &&
                                observation->mapped && observation->monitor == render_monitor &&
                                is_usable(observation->body) && is_usable(observation->capture) &&
                                std::isfinite(observation->scale) && observation->scale > 0) {
                                const auto SOURCE = detail::source_device(*observation);
                                if (is_usable(SOURCE)) {
                                    static_assert(
                                        noexcept(Style::mapped_native_publication(slot.state,
                                            observation->body,
                                            observation->capture,
                                            SOURCE,
                                            observation->scale,
                                            resources)));
                                    Style::mapped_native_publication(slot.state,
                                        observation->body,
                                        observation->capture,
                                        SOURCE,
                                        observation->scale,
                                        resources);
                                }
                            }
                        }
                    }
                });
            }
        }
        if (!observation || !ticket.valid()) return;
        auto facts = m_port.monitor_facts(observation->monitor);
        if (!facts) {
            return;
        }
        (
            [&] {
                if constexpr (ScreenUnderWindow<Styles,
                                  typename Styles::Resources,
                                  ScreenDraw<Canvas>>) {
                    const ScreenDraw<Canvas> INFO{
                        &canvas, *facts, window_id, canvas.pass() == PassKind::Live};
                    const perf::CpuScope PROFILE{profile_key(Styles::KIND), perf::Phase::Draw};
                    Styles::Screen::under_window(m_resources.template get<Styles>(), INFO);
                }
            }(),
            ...);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::before_windows(
        MonitorId monitor, Canvas &canvas) {
        if (!allows_draw(canvas) || canvas.pass() != PassKind::Live) {
            return;
        }
        auto facts = m_port.monitor_facts(monitor);
        if (!facts) {
            return;
        }
        (
            [&] {
                if constexpr (ScreenBeforeWindows<Styles,
                                  typename Styles::Resources,
                                  ScreenDraw<Canvas>>) {
                    const ScreenDraw<Canvas> INFO{&canvas, *facts, 0, true};
                    const perf::CpuScope PROFILE{profile_key(Styles::KIND), perf::Phase::Draw};
                    Styles::Screen::before_windows(m_resources.template get<Styles>(), INFO);
                }
            }(),
            ...);
    }
    template <class Port, class... Styles>
    void CWindowAnimations<Port, StyleList<Styles...>>::after_windows(
        MonitorId monitor, Canvas &canvas) {
        if (!allows_draw(canvas)) {
            return;
        }
        auto facts = m_port.monitor_facts(monitor);
        if (!facts) {
            return;
        }
        for (auto &window : m_tracked) {
            if (!window.handle || !window.previous || window.previous->monitor != monitor ||
                window.previous->workspace_visible) {
                continue;
            }
            const auto *entry = record(*window.handle);
            if (!entry || !entry->is_mapped() ||
                !tail_allowed(entry->handle, canvas, entry->mapped().retained_no_screen_share)) {
                continue;
            }
            auto retained = m_port.retained_mapped_image(entry->handle);
            if (!retained || retained->image == nullptr) {
                continue;
            }
            const auto &capture =
                window.tail_capture_valid ? window.tail_capture : retained->capture;
            const auto &bounds = entry->current.bounds;
            const Box OUTPUT{(capture.x + bounds.x - facts->screen.x) * facts->scale,
                (capture.y + bounds.y - facts->screen.y) * facts->scale,
                bounds.w * facts->scale,
                bounds.h * facts->scale};
            const Box SOURCE{(retained->capture.x - facts->screen.x) * facts->scale,
                (retained->capture.y - facts->screen.y) * facts->scale,
                retained->capture.w * facts->scale,
                retained->capture.h * facts->scale};
            const TailDraw INFO{SOURCE,
                OUTPUT,
                OUTPUT,
                retained->image_origin,
                retained->image_size,
                facts->scale,
                window.previous->window_rounding,
                window.previous->window_rounding_power,
                1,
                monitor,
                facts->frame,
                entry->mapped().retained_no_screen_share};
            if (is_usable(OUTPUT)) {
                m_port.queue_tail(entry->handle, canvas, *retained->image, INFO);
            }
        }
        (
            [&] {
                if constexpr (ScreenAfterWindows<Styles,
                                  typename Styles::Resources,
                                  ScreenDraw<Canvas>>) {
                    const ScreenDraw<Canvas> INFO{
                        &canvas, *facts, 0, canvas.pass() == PassKind::Live};
                    const perf::CpuScope PROFILE{profile_key(Styles::KIND), perf::Phase::Draw};
                    Styles::Screen::after_windows(m_resources.template get<Styles>(), INFO);
                }
            }(),
            ...);
    }
}  // namespace hyprimate::animation