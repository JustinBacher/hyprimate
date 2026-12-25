#include <cmath>
#include <utility>

#include "WindowCloseAdmission.hpp"

namespace hyprimate::animation {
    bool WindowCloseAdmission::same_place(const Observation &lhs, const Observation &rhs) noexcept {
        return lhs.window == rhs.window && lhs.monitor == rhs.monitor &&
               lhs.workspace == rhs.workspace && lhs.scale == rhs.scale &&
               lhs.output_transform == rhs.output_transform && lhs.pinned == rhs.pinned &&
               detail::same_box(lhs.body, rhs.body) && detail::same_box(lhs.capture, rhs.capture) &&
               detail::same_box(lhs.screen, rhs.screen) &&
               detail::same_box(detail::source_device(lhs), detail::source_device(rhs));
    }

    namespace {
        bool usable_capture(const Observation &observation) {
            return observation.mapped && !observation.fullscreen &&
                   is_usable(observation.capture) && is_usable(observation.body) &&
                   std::isfinite(observation.scale) && observation.scale > 0;
        }
        bool observation_valid(const std::optional<Observation> &observation) {
            return observation && usable_capture(*observation);
        }
        bool owns(const WindowAnimationCore &core,
            const CallbackLifetime::Ticket &ticket,
            const CloseAdmissionFacts &facts,
            const CloseAdmissionHooks &hooks) {
            if (!ticket.valid() || !hooks.still_current() || !ticket.valid()) return false;
            if (!facts.handle) return hooks.still_current() && ticket.valid();
            if (!hooks.still_mapped_handle(*facts.handle) || !ticket.valid()) return false;
            const auto *entry = core.mapped_record(*facts.handle);
            return ticket.valid() && entry && entry->ORIGIN == facts.window;
        }
        void finish_end(const WindowAnimationCore &core,
            const CallbackLifetime::Ticket &ticket,
            const CloseAdmissionFacts &facts,
            const CloseAdmissionHooks &hooks,
            CloseAdmissionResult &result) {
            if (!facts.handle || !owns(core, ticket, facts, hooks)) return;
            result.outcome = CloseAdmissionOutcome::EndInterrupted;
            hooks.end(*facts.handle, End::Interrupted);
        }
        bool drawn_gates_allowed(const WindowAnimationCore &core,
            const CallbackLifetime::Ticket &ticket,
            const CloseAdmissionFacts &facts,
            const CloseAdmissionHooks &hooks,
            const std::optional<Observation> &observation) {
            if (!facts.policy.enabled || facts.policy.inert || !facts.policy.close_available ||
                !observation || !facts.previous)
                return false;
            if (!hooks.public_source_allowed(*observation) || !owns(core, ticket, facts, hooks))
                return false;
            if (hooks.mapped_blur_required() || !owns(core, ticket, facts, hooks)) return false;
            if (hooks.workspace_switch(observation->monitor) || !owns(core, ticket, facts, hooks))
                return false;
            return !observation->workspace_moving;
        }
    }  // namespace

    CloseAdmissionResult WindowCloseAdmission::admit_pre_style(WindowAnimationCore &core,
        const CallbackLifetime::Ticket &ticket,
        const CloseAdmissionFacts &facts,
        const CloseAdmissionHooks &hooks,
        Clock::time_point now) {
        CloseAdmissionResult result;
        if (!ticket.valid() || !hooks.still_current()) return result;
        if (facts.handle) {
            const auto *entry = core.record(*facts.handle);
            if (entry && !entry->is_mapped()) return result;
        }
        if (!owns(core, ticket, facts, hooks)) return result;

        auto observation = facts.observation;
        bool blank_open = false;
        if (facts.drawn_open && facts.handle && !facts.cross_effect) {
            const auto *mapped = core.record(*facts.handle);
            blank_open = mapped && mapped->is_mapped() && !mapped->mapped().mapped_failed &&
                         mapped->mapped().open_presentation ==
                             WindowAnimationCore::OpenPresentation::Pending;
        }
        if (facts.drawn_handoff || blank_open) {
            const bool allowed = drawn_gates_allowed(core, ticket, facts, hooks, observation);
            if (!owns(core, ticket, facts, hooks)) return result;
            if (!allowed) {
                finish_end(core, ticket, facts, hooks, result);
                return result;
            }
        }

        bool drawn_worker_close = false;
        if (facts.handle) {
            auto *entry = core.mapped_record(*facts.handle);
            if (!entry) return result;
            const bool blankCandidate =
                !facts.cross_effect &&
                entry->mapped().open_presentation ==
                    WindowAnimationCore::OpenPresentation::Pending &&
                !entry->mapped().mapped_failed && observation && observation->mapped &&
                !observation->fullscreen && is_usable(observation->capture) &&
                is_usable(observation->body) && std::isfinite(observation->scale) &&
                observation->scale > 0 && facts.policy.enabled && !facts.policy.inert &&
                !observation->no_screen_share;
            if (blankCandidate) {
                if (!hooks.session_unlocked() || !owns(core, ticket, facts, hooks)) return result;
                if (!hooks.identity_matches() || !owns(core, ticket, facts, hooks)) return result;
                const auto handle = *facts.handle;
                hooks.revoke_worker();
                if (!owns(core, ticket, facts, hooks)) return result;
                hooks.release_drive();
                if (!owns(core, ticket, facts, hooks)) return result;
                observation = hooks.observe();
                if (!owns(core, ticket, facts, hooks)) return result;
                entry = core.mapped_record(handle);
                if (!entry ||
                    entry->mapped().open_presentation !=
                        WindowAnimationCore::OpenPresentation::Pending ||
                    entry->mapped().mapped_failed)
                    return result;
                bool invalid = !observation || !observation->mapped || observation->fullscreen ||
                               !is_usable(observation->capture) || !is_usable(observation->body);
                if (!invalid && facts.drawn_open) {
                    invalid = !hooks.public_source_allowed(*observation) ||
                              !owns(core, ticket, facts, hooks);
                    if (!invalid)
                        invalid = hooks.mapped_blur_required() || !owns(core, ticket, facts, hooks);
                }
                if (!owns(core, ticket, facts, hooks)) return result;
                if (invalid) {
                    finish_end(core, ticket, facts, hooks, result);
                    return result;
                }
                entry = core.mapped_record(handle);
                if (!entry || !entry->is_mapped() ||
                    entry->mapped().open_presentation !=
                        WindowAnimationCore::OpenPresentation::Pending ||
                    entry->mapped().mapped_failed || !ticket.valid())
                    return result;
                auto place = detail::place(*observation, {}, hooks.next_seed());
                entry = core.mapped_record(handle);
                if (!ticket.valid() || !entry || !entry->is_mapped() ||
                    entry->mapped().open_presentation !=
                        WindowAnimationCore::OpenPresentation::Pending ||
                    entry->mapped().mapped_failed)
                    return result;
                entry->monitor = observation->monitor;
                entry->workspace = observation->workspace;
                entry->continuation_event_seed = place.seed;
                entry->no_screen_share = observation->no_screen_share;
                entry->window_lifecycle = false;
                entry->captured_scale = observation->scale;
                entry->source_device = detail::source_device(*observation);
                entry->current = {};
                entry->begin_capture(
                    {.close = {.place = std::move(place), .public_close_only = true},
                        .since = now,
                        .target = WindowAnimationCore::CaptureTarget::BlankOpen,
                        .drawn_worker_close = facts.drawn_open});
                hooks.detach_transformer(handle);
                result.outcome = CloseAdmissionOutcome::BlankOpenCapture;
                return result;
            }

            entry = core.mapped_record(*facts.handle);
            if (entry && facts.drawn_handoff) {
                if (!facts.policy.closing) {
                    finish_end(core, ticket, facts, hooks, result);
                    return result;
                }
                const auto saved = entry->mapped().drawn_worker_place;
                const auto output =
                    observation ? hooks.monitor_facts(observation->monitor) : std::nullopt;
                if (!owns(core, ticket, facts, hooks)) return result;
                entry = core.mapped_record(*facts.handle);
                if (!entry) return result;
                const auto serial = hooks.select_worker_serial();
                if (!owns(core, ticket, facts, hooks)) return result;
                const auto previous = hooks.previous();
                if (!owns(core, ticket, facts, hooks)) return result;
                entry = core.mapped_record(*facts.handle);
                if (!entry) return result;
                bool prepared = false;
                if (!entry->mapped().mapped_failed && entry->current.running &&
                    !entry->current.owner_pending && !entry->current.native_presentation &&
                    observation && saved && previous && serial && output &&
                    output->monitor == observation->monitor &&
                    output->scale == observation->scale &&
                    detail::same_box(output->screen, observation->screen) &&
                    same_place(*saved, *observation) && same_place(*saved, *previous)) {
                    if (!hooks.identity_matches() || !owns(core, ticket, facts, hooks))
                        return result;
                    if (!hooks.public_source_allowed(*observation) ||
                        !owns(core, ticket, facts, hooks))
                        return result;
                    if (hooks.mapped_blur_required() || !owns(core, ticket, facts, hooks))
                        return result;
                    prepared = hooks.prepare_drawn_close(serial);
                }
                if (!owns(core, ticket, facts, hooks)) return result;
                if (!prepared) {
                    finish_end(core, ticket, facts, hooks, result);
                    return result;
                }
                drawn_worker_close = true;
            }
            entry = core.mapped_record(*facts.handle);
            if (entry && entry->window_lifecycle && !facts.drawn_handoff && !facts.cross_effect) {
                hooks.prepare_mapped_close_or_revoke();
                if (!owns(core, ticket, facts, hooks)) return result;
            }
        }

        if (!owns(core, ticket, facts, hooks)) return result;
        if (!facts.policy.enabled || facts.policy.inert || !facts.policy.closing ||
            !facts.policy.close_available || !observation_valid(observation)) {
            hooks.report_rejected({facts.policy.enabled,
                facts.policy.inert,
                facts.policy.closing,
                facts.policy.close_available,
                observation});
            if (!ticket.valid() || !hooks.still_current()) return result;
            finish_end(core, ticket, facts, hooks, result);
            return result;
        }

        bool retain = !facts.handle || (facts.original_style_matches_kind && !facts.cross_effect);
        if (facts.drawn_open && !facts.drawn_handoff) retain = false;
        if (facts.handle) {
            const auto *existing = core.record(*facts.handle);
            if (existing && existing->is_mapped() && existing->window_lifecycle &&
                existing->mapped().mapped_failed)
                retain = false;
        }
        if (retain && facts.handle) {
            retain = hooks.can_retain();
            if (!owns(core, ticket, facts, hooks)) return result;
        }
        if (facts.drawn_handoff && !retain) {
            finish_end(core, ticket, facts, hooks, result);
            return result;
        }

        auto handle = facts.handle;
        if (!retain && facts.handle) {
            if (!owns(core, ticket, facts, hooks)) return result;
            hooks.end(*facts.handle, End::Interrupted);
            if (!ticket.valid()) return result;
            hooks.abandon_ending();
            if (!ticket.valid() || !hooks.tracked_without_handle()) return result;
            observation = hooks.observe();
            if (!ticket.valid() || !hooks.tracked_without_handle()) return result;
            if (!observation_valid(observation)) return result;
            handle.reset();
        }
        if (!handle) {
            handle = hooks.acquire(*observation);
            if (!ticket.valid() || !handle || !hooks.still_mapped_handle(*handle)) return result;
        }
        if (!ticket.valid() || !hooks.still_mapped_handle(*handle)) return result;
        const auto near = hooks.neighbourhood();
        if (!ticket.valid() || !hooks.still_mapped_handle(*handle)) return result;
        const auto seed = hooks.next_seed();
        if (!ticket.valid() || !hooks.still_mapped_handle(*handle)) return result;
        auto place = detail::place(*observation, near, seed);
        if (!ticket.valid() || !hooks.still_mapped_handle(*handle) || !core.mapped_record(*handle))
            return result;
        result.ready.emplace(
            CloseAdmissionReady{*handle, *observation, std::move(place), drawn_worker_close});
        result.outcome = CloseAdmissionOutcome::StandardReady;
        return result;
    }

    CloseAdmissionOutcome WindowCloseAdmission::publish_standard(WindowAnimationCore &core,
        const CallbackLifetime::Ticket &ticket,
        Handle handle,
        const Observation &observation,
        Place event_place,
        const CloseStyleCapabilities &capabilities,
        CloseStart result,
        bool drawn_worker_close,
        Clock::time_point now,
        const ClosePublicationHooks &hooks) {
        if (!ticket.valid() || !hooks.still_current(handle) || !ticket.valid())
            return CloseAdmissionOutcome::NoOp;
        if (result == CloseStart::Declined) {
            hooks.end(handle, End::Interrupted);
            return CloseAdmissionOutcome::Declined;
        }
        auto *entry = core.mapped_record(handle);
        if (!entry || !ticket.valid()) return CloseAdmissionOutcome::NoOp;
        if (entry->monitor != observation.monitor) entry->stall_count = 0;
        entry->monitor = observation.monitor;
        entry->workspace = observation.workspace;
        entry->last_step = now;
        entry->stepped = true;
        entry->continuation_event_seed = event_place.seed;
        event_place.near = {};
        entry->no_screen_share = observation.no_screen_share;
        entry->window_lifecycle = capabilities.window_lifecycle;
        entry->captured_scale = observation.scale;
        entry->source_device = detail::source_device(observation);
        entry->begin_capture({.close = {.place = std::move(event_place),
                                  .public_close_only = capabilities.public_only,
                                  .allows_close_blur = capabilities.allows_blur,
                                  .allows_close_pre_blur = capabilities.allows_pre_blur,
                                  .requires_posed_close_blur = capabilities.requires_posed_blur,
                                  .native_close_blur = capabilities.native_close_blur,
                                  .recenter_close = capabilities.recenter},
            .since = now,
            .target = result == CloseStart::Owned ? WindowAnimationCore::CaptureTarget::Owned
                                                  : WindowAnimationCore::CaptureTarget::Native,
            .retained_close_recenter = capabilities.retained_recenter,
            .centered_close_supported = capabilities.retained_recenter_available,
            .drawn_worker_close = drawn_worker_close});
        hooks.detach_transformer(handle);
        return CloseAdmissionOutcome::StandardCapture;
    }
}  // namespace hyprimate::animation
