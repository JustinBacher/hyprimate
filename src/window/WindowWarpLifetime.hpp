#pragma once

#include <cassert>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include "WindowAnimationCore.hpp"
#include "WindowAnimationPort.hpp"

namespace hyprimate::animation {
    // Scalar snapshot of the tracked entry consulted by the synchronous
    // native continuation check and by incarnation-qualified restoration.
    // The façade fills this from its registry at the original probe points;
    // no tracked entry is ever borrowed across a port/style callback.
    struct WarpTrackedFacts {
        bool present = false;
        std::uint64_t incarnation = 0;
        bool driven = false;
        std::optional<Handle> handle = std::nullopt;
        // Whether the entry resolved from the snapshot handle is mapped.
        // Only consulted on the driving path.
        bool entry_mapped = false;
    };

    // Checked continuation for one synchronous native body write.
    // restoring is the snapshot taken when the flight began (no tracked
    // entry, or an entry that was not driving): continuation then requires
    // absence, or the same incarnation still undriven under the snapshot
    // handle (or none). Driving requires the same incarnation, the
    // snapshot handle, driven ownership, and a mapped record. A ticket
    // invalidated by teardown/reload denies in both cases.
    bool warp_continuing(const CallbackLifetime::Ticket &ticket,
        bool restoring,
        std::uint64_t incarnation,
        const std::optional<Handle> &snapshot_handle,
        const WarpTrackedFacts &current);

    // Restoration is eligible when the tracked entry is gone, or is the
    // same incarnation, still undriven, and holds no handle or exactly the
    // handle recorded when restoration was queued.
    bool warp_restore_eligible(const WarpTrackedFacts &current,
        std::uint64_t incarnation,
        const std::optional<Handle> &restore_handle) noexcept;

    // Explicit scoped owner of the in-flight native warp stack.
    //
    // One Flight lives on the stack frame of each synchronous warp call;
    // flights form a linked stack through `previous` and the head is this
    // object. The native reference is carried by value in the flight and
    // in queued detaches (a weak host ref for the native port, a plain id
    // in tests): it is never type-erased or heap-boxed for this owner, and
    // it is only ever handed to the synchronous FinishHooks below.
    //
    // finish() preserves the historical order exactly: incarnation-checked
    // restoration warp + damage first; then, only once the outermost flight
    // has finished, deferred warp-end retirements (each followed by the
    // expired-without-handle sweep); then the detaches queued on that
    // outermost flight, in queue order.
    template <class WindowRef>
    class WindowWarpLifetime {
      public:
        struct Flight {
            WindowRef window;
            WindowId id = 0;
            std::uint64_t incarnation = 0;
            Flight *previous = nullptr;
            std::optional<Box> restore;
            std::optional<Handle> restore_handle;
            std::vector<std::pair<WindowRef, Handle>> detaches;
        };

        // Synchronous façade hooks, invoked in the original finish order.
        // tracked_facts snapshots the entry for an id; warp_body runs a
        // restoration warp through the façade (a fresh flight); end/unmap
        // retire and sweep; detach_transformer is the direct port detach
        // used for the queued drain, never the deferring façade entry.
        struct FinishHooks {
            std::function_ref<WarpTrackedFacts(WindowId)> tracked_facts;
            std::function_ref<void(const WindowRef &, WindowId, std::uint64_t, const Box &)>
                warp_body;
            std::function_ref<void(const WindowRef &)> damage_window;
            std::function_ref<std::optional<WindowAnimationCore::DeferredWarpEnd>()>
                take_deferred_warp_end;
            std::function_ref<void(Handle, End)> end;
            std::function_ref<bool(WindowId)> expired_without_handle;
            std::function_ref<void(WindowId)> unmap;
            std::function_ref<void(const WindowRef &, Handle)> detach_transformer;
        };

        // RAII link for one stack flight. finish() pops before running the
        // finish sequence, exactly as the manual pop did; the destructor
        // is only a safety pop for a frame that exits without finishing
        // while its owner is provably still alive (ticket not expired).
        // It never runs the finish sequence.
        class Scope {
          public:
            Scope(WindowWarpLifetime &owner,
                const WindowRef &window,
                WindowId id,
                std::uint64_t incarnation,
                const CallbackLifetime::Ticket &ticket)
                : m_owner(owner),
                  m_ticket(ticket),
                  m_flight{.window = window,
                      .id = id,
                      .incarnation = incarnation,
                      .previous = owner.m_head,
                      .restore = {},
                      .restore_handle = {},
                      .detaches = {}} {
                owner.m_head = &m_flight;
            }
            Scope(const Scope &) = delete;
            Scope &operator=(const Scope &) = delete;
            Scope(Scope &&) = delete;
            Scope &operator=(Scope &&) = delete;
            ~Scope() {
                if (!m_popped && m_ticket.alive()) pop();
            }

            Flight &flight() {
                return m_flight;
            }
            const CallbackLifetime::Ticket &ticket() const {
                return m_ticket;
            }
            void finish(const FinishHooks &hooks) {
                if (m_popped || !m_ticket.alive()) return;
                pop();
                m_owner.finish(m_flight, m_ticket, hooks);
            }

          private:
            void pop() {
                assert(m_owner.m_head == &m_flight);
                m_popped = true;
                m_owner.m_head = m_flight.previous;
            }

            WindowWarpLifetime &m_owner;
            CallbackLifetime::Ticket m_ticket;
            Flight m_flight;
            bool m_popped = false;
        };

        [[nodiscard]] bool active() const noexcept {
            return m_head != nullptr;
        }

        // The outermost flight for this id+incarnation, or nullptr. The
        // walk assigns every match head-to-tail, so the last match wins:
        // restoration is queued on the outermost matching flight.
        Flight *find_restore_target(WindowId id, std::uint64_t incarnation) {
            Flight *found = nullptr;
            for (Flight *flight = m_head; flight != nullptr; flight = flight->previous) {
                if (flight->id == id && flight->incarnation == incarnation) found = flight;
            }
            return found;
        }

        static void queue_restore(
            Flight &flight, const Box &goal, const std::optional<Handle> &handle) {
            flight.restore = goal;
            flight.restore_handle = handle;
        }

        // Queue a detach on the outermost flight. Caller ensures active().
        void defer_detach(const WindowRef &window, Handle handle) {
            Flight *outermost = m_head;
            while (outermost->previous != nullptr) outermost = outermost->previous;
            outermost->detaches.emplace_back(window, handle);
        }

        // The caller has already popped this flight. A restoration warp
        // started here pushes a fresh flight above any outer flight, so
        // the drain below still runs only at the outermost finish.
        void finish(
            Flight &flight, const CallbackLifetime::Ticket &ticket, const FinishHooks &hooks) {
            if (flight.restore) {
                const auto facts = hooks.tracked_facts(flight.id);
                if (!ticket.alive()) return;
                if (warp_restore_eligible(facts, flight.incarnation, flight.restore_handle)) {
                    hooks.warp_body(flight.window, flight.id, flight.incarnation, *flight.restore);
                    if (!ticket.alive()) return;
                    hooks.damage_window(flight.window);
                }
            }
            if (!ticket.alive() || active()) return;
            while (const auto pending = hooks.take_deferred_warp_end()) {
                if (!ticket.alive()) return;
                hooks.end(pending->handle, pending->why);
                if (!ticket.alive()) return;
                const bool expired = hooks.expired_without_handle(pending->origin);
                if (!ticket.alive()) return;
                if (expired) hooks.unmap(pending->origin);
                if (!ticket.alive()) return;
            }
            for (const auto &detach : flight.detaches) {
                if (!ticket.alive()) return;
                hooks.detach_transformer(detach.first, detach.second);
            }
        }

      private:
        Flight *m_head = nullptr;
    };
}  // namespace hyprimate::animation
