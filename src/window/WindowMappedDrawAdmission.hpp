#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>

#include "WindowAnimationCore.hpp"
#include "WindowAnimationGeometry.hpp"
#include "WindowMappedPublication.hpp"

namespace hyprimate::animation {
    // Compiled owner of the mapped draw-source admission formerly inlined as
    // the mapped_source_allowed lambda in WindowAnimationsDraw::draw().
    // The façade keeps canvas queries, Style dispatch, and drawing; this
    // owner owns only probe order, the source/previous/queued-source
    // comparisons, and WorkspaceSource capture-observation admission.
    //
    // Every port/tracked observation is captured by value before use: the
    // current observation is returned by the observe hook, the recorded
    // previous observation is copied exactly once per pass (after the blur
    // probe, where the inline code first read it for a denial and then used
    // it consistently for the projected, owner, and capture comparisons),
    // and the queued observation is copied into Facts before any callback.
    // After every hook the owner revalidates ticket, phase, handle, and
    // tracked incarnation before touching live record state; on failure it
    // denies with StaleOwner and never exposes a capture observation.
    class WindowMappedDrawAdmission {
      public:
        enum class Denial {
            None,
            NoBorrow,
            StaleOwner,
            NoObservation,
            SourceAdmission,
            BlurRequired,
            ProjectedOwnerMismatch,
            OwnerSourceMismatch
        };
        // Draw-pass facts copied before any callback. real_pass is the
        // facade-computed REAL_PASS for this pass.
        struct Facts {
            Box source{};
            MonitorId monitor = 0;
            WindowId window = 0;
            double scale = 1;
            std::uint32_t output_transform = 0;
            bool includes_desktop_pixels = false;
            bool real_pass = false;
            std::optional<Observation> queued_source;
            bool mapped_blur_pair = false;
        };
        // Synchronous facade hooks, invoked in the original lambda order.
        // Every hook is required and has no default: an absent hook is a
        // contract violation by the facade, never a permissive fallback.
        // still_current re-resolves ticket + phase + tracked incarnation +
        // handle and refreshes the facade's borrowed tracked window.
        struct Hooks {
            std::function_ref<std::optional<MappedWorkerSourceBorrow>()> borrow;
            std::function_ref<std::optional<Observation>(const MappedWorkerSourceBorrow &)> observe;
            std::function_ref<bool(const MappedWorkerSourceBorrow &)> still_current;
            std::function_ref<bool(const MappedWorkerSourceBorrow &, const Observation &)>
                source_allowed;
            std::function_ref<bool(const MappedWorkerSourceBorrow &)> blur_required;
            std::function_ref<std::optional<Observation>(const MappedWorkerSourceBorrow &)>
                previous;
            std::function_ref<PassKind()> canvas_pass;
            std::function_ref<bool()> canvas_captures_pixels;
            std::function_ref<std::optional<ScreenFacts>(MonitorId)> monitor_facts;
        };
        struct Result {
            bool allowed = false;
            // Read-only draw on a former owner pending rebind.
            bool handoff_replay = false;
            Denial denial = Denial::None;
            // WorkspaceSource capture receipt, copied by value. Set only
            // when the full capture probe and the monitor re-check pass.
            std::optional<Observation> capture_observation;
            // Diagnostics observations, populated exactly where the inline
            // refuse() calls passed an actual/previous pair.
            std::optional<Observation> observation;
            std::optional<Observation> previous;
        };

        WindowMappedDrawAdmission(WindowAnimationCore &core,
            Handle handle,
            const CallbackLifetime::Ticket &ticket,
            std::size_t phase)
            : m_core(core), m_handle(handle), m_ticket(ticket), m_phase(phase) {
        }

        Result admit(const Facts &facts, const Hooks &hooks);

      private:
        WindowAnimationCore::Record *borrow_record() const;
        bool still_current(const MappedWorkerSourceBorrow &borrow, const Hooks &hooks) const;

        WindowAnimationCore &m_core;
        Handle m_handle;
        CallbackLifetime::Ticket m_ticket;
        std::size_t m_phase;
    };
}  // namespace hyprimate::animation
