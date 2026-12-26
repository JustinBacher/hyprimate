#include <algorithm>
#include <cmath>

#include "WindowAnimationRuntime.hpp"
#ifdef HYPRIMATE_DIAGNOSTICS
#include <cstdio>
#endif
#include <optional>
#include <utility>

#include "Profiling.hpp"
#include "WindowAnimationGeometry.hpp"
#include "WindowCloseDraw.hpp"
#include "WindowMappedDrawAdmission.hpp"
#include "WindowMappedPublication.hpp"
#include "diagnostics/WindowEvidence.hpp"

namespace hyprimate::animation {
    bool WindowAnimationRuntime::mapped_blur_safe(Handle handle) const {
        bool safe = false;
        visit(handle, [&](const IWindowEffectBackend &backend) {
            safe = backend.mapped_blur_safe(handle).value_or(false);
        });
        return safe;
    }
    Box WindowAnimationRuntime::extents(Handle handle, const Box &capture) const {
        const auto state = view(handle);
        if (!state || !state->running) {
            return {};
        }
        return detail::translated(state->bounds, {capture.x, capture.y});
    }
    Box WindowAnimationRuntime::planned_extents(Handle handle, const Box &capture) const {
        auto bounds = extents(handle, capture);
        if (!m_core.policy().during_workspace_switch) {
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
    bool WindowAnimationRuntime::tail_allowed(
        Handle handle, const Canvas &canvas, bool retained_no_screen_share) const {
        const auto ticket = callback_ticket();
        if (!allows_draw(canvas) || !ticket.valid()) return false;
        const auto *entry = record(handle);
        if (!m_core.policy().enabled || m_core.policy().inert || entry == nullptr ||
            !entry->is_mapped() || !entry->current.running || !entry->current.tail) {
            return false;
        }
        const auto origin = entry->ORIGIN;
        const auto *window = tracked(origin);
        if (!window || window->handle != handle) return false;
        const auto windowValue = window->window;
        const bool capture = canvas.captures_pixels();
        if (!ticket.valid() || !mapped_record(handle) ||
            !m_port.tail_source_allowed(windowValue, origin, capture) || !ticket.valid())
            return false;
        entry = mapped_record(handle);
        return entry && entry->current.running && entry->current.tail &&
               (!capture ||
                   (!entry->mapped().retained_no_screen_share && !retained_no_screen_share));
    }
    bool WindowAnimationRuntime::draw_tail(
        Handle handle, const Draw<Canvas> &draw_info, bool retained_no_screen_share) {
        if (draw_info.canvas == nullptr ||
            !tail_allowed(handle, *draw_info.canvas, retained_no_screen_share)) {
            return false;
        }
        const auto retained = m_port.retained_mapped_image(handle);
        if (!retained || !retained->image || draw_info.image == nullptr ||
            !draw_info.canvas->same_image(retained->image, *draw_info.image)) {
            return false;
        }
        return draw(handle, draw_info);
    }
    bool WindowAnimationRuntime::display_tail(Handle handle,
        const Draw<Canvas> &draw_info,
        bool retained_no_screen_share,
        std::function_ref<void()> display) {
        if (!draw_tail(handle, draw_info, retained_no_screen_share)) {
            return false;
        }
        const auto retained = m_port.retained_mapped_image(handle);
        if (!retained || !retained->image ||
            !draw_info.canvas->same_image(retained->image, *draw_info.image) ||
            !tail_allowed(handle, *draw_info.canvas, retained_no_screen_share)) {
            return false;
        }
        display();
        return true;
    }
    bool WindowAnimationRuntime::draw(Handle handle, const Draw<Canvas> &draw_info) {
        // A recursive draw cannot overwrite a mesh still borrowed by its caller.
        if (m_core.mesh_busy(handle)) return false;
        const auto callback = callback_ticket();
        const bool allowedValue = draw_info.canvas && allows_draw(*draw_info.canvas);
        if (!callback.valid()) return false;
        auto *entry = record(handle);
#ifdef HYPRIMATE_DIAGNOSTICS
        // The transformer opens this scope only for a live, non-capture shader pass.
        const auto refuse = [&](const char *reason,
                                const Observation *actual = nullptr,
                                const Observation *previous = nullptr) {
            if (!window_evidence::current || !window_evidence::enabled()) return;
            const Box actual_source = actual ? detail::source_device(*actual) : Box{};
            const Box previous_source = previous ? detail::source_device(*previous) : Box{};
            const Box bounds = entry ? entry->current.bounds : Box{};
            std::fprintf(stderr,
                "[hyprimate] window-evidence draw-refused reason=%s handle=%u:%u window=%llu "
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
                static_cast<unsigned long long>(entry ? entry->ORIGIN : 0),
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
        const bool mappedFailed = entry && entry->is_mapped() && entry->mapped().mapped_failed;
        if (!allowedValue || entry == nullptr || !entry->current.running || mappedFailed ||
            (entry->is_mapped() && entry->current.native_presentation)) {
#ifdef HYPRIMATE_DIAGNOSTICS
            refuse(draw_info.canvas == nullptr ? "no-canvas"
                   : !allowedValue             ? "workspace-bypass"
                   : entry == nullptr          ? "no-record"
                   : !entry->current.running   ? "not-running"
                   : mappedFailed              ? "mapped-failed"
                                               : "native-presentation");
#endif
            return false;
        }
        const auto phaseValue = entry->phase.index();
        const bool mappedValue = entry->is_mapped();
        const auto originValue = entry->ORIGIN;
        const auto entryCurrent = [&] {
            if (!callback.valid()) return false;
            entry = record(handle);
            return entry && entry->phase.index() == phaseValue;
        };
        const auto passKind = [&] { return draw_info.canvas->pass(); };
        const auto captures = [&] { return draw_info.canvas->captures_pixels(); };
        const auto blurMask = [&] { return draw_info.canvas->blur_mask(); };
        const auto validateBridge = [&](std::uint64_t fadeout, const CloseBridgeReceipt &bridge) {
            return close_bridge_receipt_valid(handle, fadeout, bridge);
        };
        const auto revoked = [&](Record &owner) { return public_close_revoked(owner); };
        const WindowCloseDraw::ReceiptHooks closeHooks{validateBridge, revoked};
        const WindowCloseDraw::Facts closeFacts{draw_info.source,
            draw_info.monitor,
            draw_info.frame,
            draw_info.close_bridge_serial,
            draw_info.real_pass,
            draw_info.includes_desktop_pixels};
        using CloseDrawResult = WindowCloseDraw::Result;
        std::optional<WindowCloseDraw> close_draw;
        bool real_pass_value = false;
        if (mappedValue) {
            if (draw_info.close_bridge_serial) return false;
            real_pass_value = draw_info.real_pass && passKind() == PassKind::Live;
        } else {
            close_draw.emplace(m_core, handle, callback);
            const auto admission =
                close_draw->admit(closeFacts, {passKind, captures, blurMask}, closeHooks);
            if (admission != CloseDrawResult::Allow) {
                if (admission == CloseDrawResult::InterruptPublic) interrupt_public_close(handle);
                return false;
            }
            real_pass_value = close_draw->real_pass();
        }
        if (!entryCurrent()) return false;
        const bool publicMapped = entry->is_mapped() && entry->mapped().public_mapped_only;
        std::optional<Observation> capture_observation;
        using MappedDenial = WindowMappedDrawAdmission::Denial;
        auto source_denial = MappedDenial::None;
        bool handoff_replay = false;
        const auto canInterruptSource = [&] {
            return source_denial != MappedDenial::StaleOwner &&
                   source_denial != MappedDenial::NoBorrow;
        };
        const auto mappedSourceAllowed = [&] {
            const Tracked *borrowed = nullptr;
            std::optional<NativeWindowRef> source_window;
            const auto borrow = [&]() -> std::optional<MappedWorkerSourceBorrow> {
                if (!entryCurrent()) return std::nullopt;
                borrowed = tracked(originValue);
                if (!borrowed || borrowed->handle != handle) return std::nullopt;
                source_window = borrowed->window;
                return MappedWorkerSourceBorrow{originValue, borrowed->incarnation};
            };
            const auto stillCurrent = [&](const MappedWorkerSourceBorrow &source) {
                if (!entryCurrent()) return false;
                borrowed = m_tracked.find(source.origin, source.incarnation);
                return borrowed && borrowed->handle == handle;
            };
            const auto observe = [&](const MappedWorkerSourceBorrow &) {
                return m_port.observe(*source_window);
            };
            const WindowMappedDrawAdmission::Facts facts{.source = draw_info.source,
                .monitor = draw_info.monitor,
                .window = draw_info.window,
                .scale = draw_info.scale,
                .output_transform = draw_info.output_transform,
                .includes_desktop_pixels = draw_info.includes_desktop_pixels,
                .real_pass = real_pass_value,
                .queued_source = draw_info.queued_source
                                     ? std::optional<Observation>{*draw_info.queued_source}
                                     : std::nullopt,
                .mapped_blur_pair = draw_info.mapped_blur_pair};
            WindowMappedDrawAdmission admission{m_core, handle, callback, phaseValue};
            auto admitted = admission.admit(facts,
                {borrow,
                    observe,
                    stillCurrent,
                    [&](const MappedWorkerSourceBorrow &, const Observation &candidate) {
                        return public_mapped_source_allowed(*borrowed, candidate);
                    },
                    [&](const MappedWorkerSourceBorrow &) {
                        return m_port.mapped_blur_required(*source_window);
                    },
                    [&](const MappedWorkerSourceBorrow &) -> std::optional<Observation> {
                        return borrowed->previous;
                    },
                    passKind,
                    captures,
                    [&](MonitorId monitor) { return m_port.monitor_facts(monitor); }});
            capture_observation = std::move(admitted.capture_observation);
            source_denial = admitted.denial;
            handoff_replay = admitted.handoff_replay;
            // If an old-output pass cannot safely replay while it waits for rebind, refuse it
            // without latching a failed drag.
            if ((source_denial == MappedDenial::OwnerSourceMismatch ||
                    source_denial == MappedDenial::ProjectedOwnerMismatch) &&
                admitted.previous && admitted.previous->monitor == draw_info.monitor &&
                admitted.observation && admitted.observation->monitor != draw_info.monitor &&
                supports_output_geometry_changes(handle))
                source_denial = MappedDenial::StaleOwner;
#ifdef HYPRIMATE_DIAGNOSTICS
            if (!admitted.allowed) {
                const char *reason = nullptr;
                switch (admitted.denial) {
                    case WindowMappedDrawAdmission::Denial::NoObservation:
                        reason = "no-observation";
                        break;
                    case WindowMappedDrawAdmission::Denial::SourceAdmission:
                        reason = "source-admission";
                        break;
                    case WindowMappedDrawAdmission::Denial::BlurRequired:
                        reason = "blur-required";
                        break;
                    case WindowMappedDrawAdmission::Denial::ProjectedOwnerMismatch:
                        reason = "projected-owner-mismatch";
                        break;
                    case WindowMappedDrawAdmission::Denial::OwnerSourceMismatch:
                        reason = "owner-source-mismatch";
                        break;
                    default:
                        break;
                }
                if (reason)
                    refuse(reason,
                        admitted.observation ? &*admitted.observation : nullptr,
                        admitted.previous ? &*admitted.previous : nullptr);
            }
#endif
            return admitted.allowed;
        };
        if (publicMapped && !mappedSourceAllowed()) {
            if (canInterruptSource() && entryCurrent() && entry->window_lifecycle &&
                real_pass_value && !captures() && entryCurrent() && draw_info.monitor != 0 &&
                draw_info.monitor == entry->monitor) {
                fail_mapped_lifecycle(handle, entry->monitor);
            }
            return false;
        }
        if (!entryCurrent()) return false;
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
        isolated_draw.window = entry->ORIGIN;
        if (isolated_draw.frame == 0) {
            isolated_draw.frame = entry->last_frame;
        }
        const bool mappedOwner = entry->is_mapped() && entry->window_lifecycle && real_pass_value &&
                                 !handoff_replay && !draw_info.canvas->captures_pixels() &&
                                 isolated_draw.monitor == entry->monitor &&
                                 (!entry->window_lifecycle || draw_info.monitor != 0);
        bool capture_pending = false;
        if (entry->current.owner_pending && capture_observation) {
            const InFlightDraw captureFlight{*this, handle};
            visit(handle, [&](IWindowEffectBackend &backend) {
                capture_pending = backend.supports_mapped_capture(handle);
            });
            if (!entryCurrent()) return false;
        }
        if (entry->current.owner_pending && !(close_draw && close_draw->has_bridge()) &&
            !capture_pending) {
            if (!mappedOwner || draw_info.includes_desktop_pixels) {
#ifdef HYPRIMATE_DIAGNOSTICS
                refuse(!mappedOwner ? "pending-not-owner" : "pending-desktop-pixels");
#endif
                return false;
            }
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
        const InFlightDraw flight{*this, handle};
        const auto backdrop = entry->current.backdrop
                                  ? m_port.backdrop(handle, draw_info.canvas->pass())
                                  : WindowBackdropView{};
        isolated_draw.backdrop = backdrop ? &backdrop : nullptr;
        if (!entryCurrent()) return false;
        if (mappedValue && entry->current.tail && real_pass_value && !handoff_replay &&
            !draw_info.canvas->captures_pixels() && draw_info.image && m_port.session_unlocked()) {
            if (!entryCurrent()) return false;
            if (const auto *window = tracked(originValue); window && window->handle == handle) {
                const auto windowValue = window->window;
                const auto observation = m_port.observe(windowValue);
                if (!entryCurrent()) return false;
                if (observation && observation->window == originValue &&
                    observation->workspace_visible && observation->mapped &&
                    m_port.identity(windowValue) == originValue) {
                    if (!entryCurrent()) return false;
                    const Vec2 offset{
                        observation->workspace_offset.x + observation->floating_offset.x,
                        observation->workspace_offset.y + observation->floating_offset.y};
                    const bool retained = bool(m_port.retained_mapped_image(handle));
                    if (!entryCurrent()) return false;
                    if (!retained) entry->mapped().retained_no_screen_share = false;
                    // Retained framebuffers are shared, not immutable pixel copies.
                    // A later private draw can update storage retained by an earlier frame.
                    entry->mapped().retained_no_screen_share |=
                        observation->no_screen_share || draw_info.includes_desktop_pixels;
                    m_port.retain_mapped_image(handle,
                        *draw_info.image,
                        draw_info.image_origin,
                        detail::translated(observation->capture, offset),
                        isolated_draw.frame);
                }
            }
        }
        if (!entryCurrent()) return false;
        if (!is_usable(entry->current.bounds)) {
#ifdef HYPRIMATE_DIAGNOSTICS
            refuse("unusable-bounds");
#endif
            return true;
        }
        isolated_draw.real_pass = real_pass_value &&
                                  (!publicMapped || (!draw_info.canvas->captures_pixels() &&
                                                        isolated_draw.monitor == entry->monitor)) &&
                                  (!entry->window_lifecycle || !entry->is_mapped() || mappedOwner);
        bool drawn = false;
        visit(handle, [&](IWindowEffectBackend &backend) {
            const auto profileKey =
                profile_key(backend.kind(), entry->is_mapped() ? "shared" : "close");
            const perf::CpuScope profile{profileKey, perf::Phase::Draw};
            if (backend.self_drawn()) {
                if (entryCurrent()) drawn = backend.draw_self(handle, isolated_draw);
            } else {
                const InFlightDraw mesh{*this, handle, WindowAnimationCore::DrawUse::Mesh};
                if (mesh.lease.mesh_access(handle) && entryCurrent())
                    drawn = backend.draw_mesh(
                        handle, mesh.lease, isolated_draw, profileKey, entryCurrent);
            }
        });
        // Stable storage preserves the address on append, not the instance on retirement.
        if (!entryCurrent()) return false;
        auto *current = record(handle);
        if (current->is_mapped() && current->current.native_presentation) {
#ifdef HYPRIMATE_DIAGNOSTICS
            entry = current;
            refuse("native-after-draw");
#endif
            return false;
        }
        if (publicMapped) {
            const auto admittedCapture = capture_observation;
            const bool admittedHandoff = handoff_replay;
            entry = current;
            if (!mappedSourceAllowed()) {
                if (canInterruptSource() && entryCurrent() && mappedOwner &&
                    entry->window_lifecycle) {
                    fail_mapped_lifecycle(handle, isolated_draw.monitor);
                }
                return false;
            }
            if (admittedHandoff != handoff_replay) return false;
            if (admittedCapture &&
                (!capture_observation ||
                    !detail::same_observation(*admittedCapture, *capture_observation) ||
                    admittedCapture->output_transform != capture_observation->output_transform))
                return false;
        }
        if (!entryCurrent()) return false;
        if (drawn && mappedOwner &&
            current->mapped().open_presentation == OpenPresentation::Pending)
            current->mapped().open_presentation = OpenPresentation::Visible;
        if (mappedOwner && current->window_lifecycle && !drawn) {
#ifdef HYPRIMATE_DIAGNOSTICS
            entry = current;
            refuse("style-draw-failed");
#endif
            fail_mapped_lifecycle(handle, isolated_draw.monitor);
            return false;
        }
        if (!close_draw) return drawn;
        const auto settlement = close_draw->settle(drawn, closeHooks);
        if (settlement == CloseDrawResult::InterruptPublic) interrupt_public_close(handle);
        if (settlement == CloseDrawResult::EndInterrupted) end(handle, End::Interrupted);
        return settlement == CloseDrawResult::Allow;
    }
    std::optional<Observation> WindowAnimationRuntime::mapped_worker_source(Handle handle) const {
        std::optional<NativeWindowRef> window_ref;
        CallbackLifetime::Ticket ticket;
        const Tracked *current_window = nullptr;
        return WindowMappedPublication::worker_source({
            .origin = [&]() -> std::optional<WindowId> {
                const auto *entry = mapped_record(handle);
                if (!entry) return std::nullopt;
                return entry->ORIGIN;
            },
            .borrow = [&](WindowId origin) -> std::optional<MappedWorkerSourceBorrow> {
                const auto *window = tracked(origin);
                if (!window || window->handle != handle) return std::nullopt;
                window_ref = window->window;
                ticket = callback_ticket();
                return MappedWorkerSourceBorrow{origin, window->incarnation};
            },
            .observe =
                [&](const MappedWorkerSourceBorrow &) { return m_port.observe(*window_ref); },
            .still_mapped =
                [&](const MappedWorkerSourceBorrow &borrow) {
                    if (!ticket.valid() || !mapped_record(handle)) return false;
                    current_window = tracked(borrow.origin);
                    return current_window && current_window->incarnation == borrow.incarnation &&
                           current_window->handle == handle;
                },
            .has_previous =
                [&](const MappedWorkerSourceBorrow &) {
                    return current_window && current_window->previous.has_value();
                },
            .source_allowed =
                [&](const MappedWorkerSourceBorrow &, const Observation &observation) {
                    return current_window &&
                           public_mapped_source_allowed(*current_window, observation);
                },
            .blur_required =
                [&](const MappedWorkerSourceBorrow &) {
                    return m_port.mapped_blur_required(*window_ref);
                },
        });
    }
    bool WindowAnimationRuntime::mapped_worker_draw_valid(
        Handle handle, const Draw<Canvas> &draw_info, Observation *validated) const {
        const MappedWorkerDrawFacts facts{
            .has_canvas = draw_info.canvas != nullptr,
            .has_image = draw_info.image != nullptr,
            .real_pass = draw_info.real_pass,
            .includes_desktop_pixels = draw_info.includes_desktop_pixels,
            .source = draw_info.source,
            .scale = draw_info.scale,
            .output_transform = draw_info.output_transform,
            .monitor = draw_info.monitor,
            .window = draw_info.window,
            .frame = draw_info.frame,
            .close_bridge_serial = draw_info.close_bridge_serial,
            .worker_raster_serial = draw_info.worker_raster_serial,
        };
        return WindowMappedPublication::draw_valid(facts,
            {
                .canvas_is_live = [&] { return draw_info.canvas->pass() == PassKind::Live; },
                .canvas_captures_pixels = [&] { return draw_info.canvas->captures_pixels(); },
                .draw_allowed = [&] { return allows_draw(*draw_info.canvas); },
                .canvas_blur_mask = [&] { return draw_info.canvas->blur_mask(); },
                .worker_source = [&] { return mapped_worker_source(handle); },
                .recorded_previous = [&](WindowId origin) -> const Observation * {
                    const auto *window = tracked(origin);
                    return window && window->previous ? &*window->previous : nullptr;
                },
            },
            validated,
            m_core,
            handle);
    }
    bool WindowAnimationRuntime::confirm_mapped_worker_presented(
        Handle handle, const Draw<Canvas> &draw_info) {
        if (!mapped_worker_draw_valid(handle, draw_info)) return false;
        bool promoted = false;
        visit(handle, [&](IWindowEffectBackend &backend) {
            promoted = backend.confirm_worker_presented(handle, draw_info);
        });
        return promoted;
    }
    bool WindowAnimationRuntime::confirm_mapped_worker_drawn(
        Handle handle, const Draw<Canvas> &draw_info) {
        return WindowMappedPublication::confirm_drawn(
            {
                .drawn_close_supported = [&] { return m_port.supports_drawn_worker_close(); },
                .workspace_switch = [&] { return m_port.workspace_switch(draw_info.monitor); },
                .draw_valid =
                    [&](Observation &observation) {
                        return mapped_worker_draw_valid(handle, draw_info, &observation);
                    },
                .recorded_previous = [&](WindowId window_id) -> const Observation * {
                    const auto *window = tracked(window_id);
                    return window && window->previous ? &*window->previous : nullptr;
                },
                .confirm_by_style =
                    [&] {
                        bool eligible = false;
                        visit(handle, [&](IWindowEffectBackend &backend) {
                            eligible = backend.confirm_worker_drawn(handle, draw_info);
                        });
                        return eligible;
                    },
            },
            m_core,
            handle);
    }
    bool WindowAnimationRuntime::confirm_mapped_worker_best_effort(
        Handle handle, std::uint64_t serial, MonitorId monitor, FrameId frame) {
        return WindowMappedPublication::confirm_best_effort(serial,
            monitor,
            frame,
            {
                .workspace_switch = [&] { return m_port.workspace_switch(monitor); },
                .session_unlocked = [&] { return m_port.session_unlocked(); },
                .worker_source = [&] { return mapped_worker_source(handle); },
                .confirm_by_style =
                    [&] {
                        bool confirmed = false;
                        visit(handle, [&](IWindowEffectBackend &backend) {
                            confirmed =
                                backend.confirm_worker_best_effort(handle, serial, monitor, frame);
                        });
                        return confirmed;
                    },
            },
            m_core,
            handle);
    }
    void WindowAnimationRuntime::discard_mapped_worker_presentation(
        Handle handle, std::uint64_t serial, MonitorId monitor, FrameId frame) {
        visit(handle, [&](IWindowEffectBackend &backend) {
            backend.discard_worker_presentation(handle, serial, monitor, frame);
        });
    }
    void WindowAnimationRuntime::fail_mapped_lifecycle(Handle handle, MonitorId owner_monitor) {
        auto *entry = record(handle);
        if (entry == nullptr || !entry->is_mapped() || !entry->window_lifecycle ||
            entry->monitor != owner_monitor || entry->mapped().mapped_failed) {
            return;
        }
        entry->mapped().mapped_failed = true;
        const auto originValue = entry->ORIGIN;
        const auto footprintValue = entry->footprint;
        // Revoke CPU work now, including when the transformer rejected the
        // source before entering draw(). Destruction stays on the next tick.
        visit(handle, [&](IWindowEffectBackend &backend) { backend.revoke_mapped_worker(handle); });
        Box native{};
        if (const auto *window = tracked(originValue); window && window->previous) {
            // Source denial may mean even the capture's current location changed.
            // Damage the owning screen without asking the port for another observation.
            native = window->previous->screen;
        }
        if (is_usable(footprintValue)) detail::damage_box(m_port, footprintValue, true);
        if (is_usable(native)) detail::damage_box(m_port, native, true);
        m_port.schedule(owner_monitor);
    }
    void WindowAnimationRuntime::profile_transformed(Handle handle, MonitorId monitor) {
        if (!perf::enabled() || monitor == 0) return;
        auto *entry = record(handle);
        if (entry == nullptr || !entry->is_mapped() || !entry->current.running ||
            entry->current.native_presentation)
            return;
        entry->mapped().profile_monitor = monitor;
        entry->mapped().profile_generation = perf::generation();
    }
    void WindowAnimationRuntime::profile_frame_presented(MonitorId monitor) {
        if (!perf::enabled() || monitor == 0) return;
        const auto session = perf::generation();
        m_tracked.for_each_existing(callback_ticket(), [&](const Tracked &window) {
            if (!window.handle) return;
            auto *entry = record(*window.handle);
            if (!entry || !entry->is_mapped() || entry->mapped().profile_monitor != monitor) return;
            entry->mapped().profile_monitor = 0;
            if (entry->mapped().profile_generation != session || !entry->current.running ||
                entry->current.native_presentation)
                return;
            perf::touch(profile_key(window.handle->style), monitor);
        });
    }

    void WindowAnimationRuntime::before_window(
        WindowId window_id, Canvas &canvas, MonitorId render_monitor, FrameId render_frame) {
        if (!allows_draw(canvas)) {
            return;
        }
        const auto ticket = callback_ticket();
        const auto *window = tracked(window_id);
        const auto incarnationValue = window ? window->incarnation : 0;
        const auto ownerHandle = window ? window->handle : std::nullopt;
        const auto currentOwner = [&] {
            if (!ticket.valid()) return false;
            window = tracked(window_id);
            return window && window->incarnation == incarnationValue &&
                   window->handle == ownerHandle;
        };
        std::optional<Observation> observation;
        if (window) {
            const auto windowValue = window->window;
            auto *entry = ownerHandle ? mapped_record(*ownerHandle) : nullptr;
            if (entry) {
                entry->mapped().profile_monitor = 0;
                if (!entry->current.native_presentation && canvas.pass() == PassKind::Live) {
                    m_port.ensure_transformer(windowValue, *ownerHandle);
                    if (!currentOwner()) return;
                    entry = mapped_record(*ownerHandle);
                }
                if (entry && !entry->current.native_presentation && entry->current.backdrop &&
                    canvas.pass() != PassKind::Inert) {
                    m_port.capture_backdrop(
                        *ownerHandle, windowValue, canvas, entry->window_lifecycle, render_frame);
                    if (!currentOwner()) return;
                }
            }
            observation = m_port.observe(windowValue);
            if (!currentOwner()) return;
        }
        if (!observation || !ticket.valid()) return;
        auto facts = m_port.monitor_facts(observation->monitor);
        if (!facts) {
            return;
        }
        for (auto *backend : m_backends) {
            if (!backend->traits().screen_under_window) continue;
            const ScreenDraw<Canvas> info{
                &canvas, *facts, window_id, canvas.pass() == PassKind::Live};
            const perf::CpuScope profile{profile_key(backend->kind()), perf::Phase::Draw};
            backend->screen_under_window(info);
        }
    }
    void WindowAnimationRuntime::before_windows(MonitorId monitor, Canvas &canvas) {
        if (!allows_draw(canvas) || canvas.pass() != PassKind::Live) {
            return;
        }
        auto facts = m_port.monitor_facts(monitor);
        if (!facts) {
            return;
        }
        for (auto *backend : m_backends) {
            if (!backend->traits().screen_before_windows) continue;
            const ScreenDraw<Canvas> info{&canvas, *facts, 0, true};
            const perf::CpuScope profile{profile_key(backend->kind()), perf::Phase::Draw};
            backend->screen_before_windows(info);
        }
    }
    void WindowAnimationRuntime::after_windows(MonitorId monitor, Canvas &canvas) {
        const auto ticket = callback_ticket();
        if (!allows_draw(canvas) || !ticket.valid()) return;
        auto facts = m_port.monitor_facts(monitor);
        if (!facts || !ticket.valid()) return;
        const auto onDepartingWorkspace = [&](const Tracked &window) {
            return window.handle && window.previous && window.previous->monitor == monitor &&
                   !window.previous->workspace_visible;
        };
        m_tracked.for_each_existing(ticket, [&](const Tracked &window) {
            if (!onDepartingWorkspace(window)) return;
            const auto id = window.id;
            const auto incarnation = window.incarnation;
            const auto handle = *window.handle;
            const auto reborrow = [&]() -> const Tracked * {
                const auto *current = ticket.valid() ? m_tracked.find(id, incarnation) : nullptr;
                return current && current->handle == handle && onDepartingWorkspace(*current)
                           ? current
                           : nullptr;
            };
            const auto *entry = mapped_record(handle);
            if (!entry || !tail_allowed(handle, canvas, entry->mapped().retained_no_screen_share) ||
                !reborrow())
                return;
            auto retained = m_port.retained_mapped_image(handle);
            const auto *current = reborrow();
            if (!current || !retained || !retained->image) return;
            entry = mapped_record(handle);
            if (!entry || !entry->current.running || !entry->current.tail) return;
            const auto &capture =
                current->tail_capture_valid ? current->tail_capture : retained->capture;
            const auto &bounds = entry->current.bounds;
            const Box output{(capture.x + bounds.x - facts->screen.x) * facts->scale,
                (capture.y + bounds.y - facts->screen.y) * facts->scale,
                bounds.w * facts->scale,
                bounds.h * facts->scale};
            const Box source{(retained->capture.x - facts->screen.x) * facts->scale,
                (retained->capture.y - facts->screen.y) * facts->scale,
                retained->capture.w * facts->scale,
                retained->capture.h * facts->scale};
            const TailDraw info{source,
                output,
                output,
                retained->image_origin,
                retained->image_size,
                facts->scale,
                current->previous->window_rounding,
                current->previous->window_rounding_power,
                1,
                monitor,
                facts->frame,
                entry->mapped().retained_no_screen_share};
            if (is_usable(output)) {
                m_port.queue_tail(handle, canvas, retained->image, info);
            }
        });
        for (auto *backend : m_backends) {
            if (!ticket.valid()) return;
            if (!backend->traits().screen_after_windows) continue;
            const ScreenDraw<Canvas> infoValue{&canvas, *facts, 0, canvas.pass() == PassKind::Live};
            const perf::CpuScope profile{profile_key(backend->kind()), perf::Phase::Draw};
            backend->screen_after_windows(infoValue);
        }
    }
}  // namespace hyprimate::animation
