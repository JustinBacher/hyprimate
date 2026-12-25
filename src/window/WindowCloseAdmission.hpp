#pragma once

#include <cstdint>
#include <functional>
#include <optional>

#include "WindowAnimationCore.hpp"
#include "WindowAnimationFacts.hpp"
#include "WindowAnimationGeometry.hpp"

namespace hyprimate::animation {
    // Typed capabilities collected from the selected style after Style::close
    // succeeds. The façade fills this snapshot inside InFlightDraw; the
    // compiled owner only publishes it.
    struct CloseStyleCapabilities {
        bool public_only = false;
        bool allows_blur = false;
        bool allows_pre_blur = true;
        bool requires_posed_blur = false;
        bool native_close_blur = false;
        bool window_lifecycle = false;
        bool recenter = false;
        RetainedCloseRecenter retained_recenter = RetainedCloseRecenter::None;
        bool retained_recenter_available = true;
    };

    // Scalar and observation facts copied before any port or style callback.
    // Later observations are fetched through hooks at the original probe
    // points, never borrowed across a callback.
    struct CloseAdmissionFacts {
        Policy policy;
        WindowId window = 0;
        std::optional<Handle> handle;
        std::optional<Observation> observation;
        std::optional<Observation> previous;
        bool drawn_open = false;
        bool drawn_handoff = false;
        bool original_style_matches_kind = false;
        // Close belongs to another effect than the running one, so it starts afresh.
        bool cross_effect = false;
    };

    struct CloseRejectionFacts {
        bool enabled = false;
        bool inert = false;
        bool closing = false;
        bool available = false;
        std::optional<Observation> observation;
    };

    // Synchronous façade hooks, invoked in the original close() probe order.
    // still_current is the original-owner check (ticket, tracked incarnation,
    // handle identity, mapped record); still_mapped_handle is the
    // post-acquisition owner check. The sequencer re-resolves the core record
    // after every hook and re-checks both before any mutation or end() call.
    struct CloseAdmissionHooks {
        std::function_ref<bool()> still_current;
        std::function_ref<bool(Handle)> still_mapped_handle;
        std::function_ref<std::optional<Observation>()> observe;
        std::function_ref<std::optional<Observation>()> previous;
        std::function_ref<bool(const Observation &)> public_source_allowed;
        std::function_ref<bool()> mapped_blur_required;
        std::function_ref<bool(MonitorId)> workspace_switch;
        std::function_ref<bool()> session_unlocked;
        std::function_ref<bool()> identity_matches;
        std::function_ref<std::optional<ScreenFacts>(MonitorId)> monitor_facts;
        std::function_ref<std::uint64_t()> select_worker_serial;
        std::function_ref<bool(std::uint64_t)> prepare_drawn_close;
        std::function_ref<void()> prepare_mapped_close_or_revoke;
        std::function_ref<void()> revoke_worker;
        std::function_ref<void()> release_drive;
        std::function_ref<bool()> can_retain;
        std::function_ref<std::optional<Handle>(const Observation &)> acquire;
        std::function_ref<Neighbourhood()> neighbourhood;
        std::function_ref<std::uint64_t()> next_seed;
        std::function_ref<void()> abandon_ending;
        std::function_ref<bool()> tracked_without_handle;
        std::function_ref<void(const CloseRejectionFacts &)> report_rejected;
        std::function_ref<void(Handle)> detach_transformer;
        std::function_ref<void(Handle, End)> end;
    };

    struct ClosePublicationHooks {
        std::function_ref<bool(Handle)> still_current;
        std::function_ref<void(Handle)> detach_transformer;
        std::function_ref<void(Handle, End)> end;
    };

    struct CloseAdmissionReady {
        Handle handle;
        Observation observation;
        Place place;
        bool drawn_worker_close = false;
    };

    enum class CloseAdmissionOutcome {
        BlankOpenCapture,
        StandardReady,
        StandardCapture,
        EndInterrupted,
        Declined,
        NoOp
    };

    struct CloseAdmissionResult {
        CloseAdmissionOutcome outcome = CloseAdmissionOutcome::NoOp;
        std::optional<CloseAdmissionReady> ready;
    };

    // Compiled owner of close admission gate order and the atomic
    // MappedPhase -> PendingCapturePhase publication. Style dispatch and
    // InFlightDraw execution stay in the template façade between the two
    // phases; this owner never calls a style or canvas directly.
    class WindowCloseAdmission {
      public:
        static bool same_place(const Observation &lhs, const Observation &rhs) noexcept;

        // Gates up to (and including) event-place construction. Returns
        // StandardReady with the place awaiting the façade's opening-edge
        // and driven-goal adjustment plus Style::close execution.
        static CloseAdmissionResult admit_pre_style(WindowAnimationCore &core,
            const CallbackLifetime::Ticket &ticket,
            const CloseAdmissionFacts &facts,
            const CloseAdmissionHooks &hooks,
            Clock::time_point now);

        // Atomic publication: ticket, current handle, and mapped phase are
        // revalidated immediately before the field writes and begin_capture,
        // with no callback in between.
        static CloseAdmissionOutcome publish_standard(WindowAnimationCore &core,
            const CallbackLifetime::Ticket &ticket,
            Handle handle,
            const Observation &observation,
            Place event_place,
            const CloseStyleCapabilities &capabilities,
            CloseStart result,
            bool drawn_worker_close,
            Clock::time_point now,
            const ClosePublicationHooks &hooks);
    };
}  // namespace hyprimate::animation
