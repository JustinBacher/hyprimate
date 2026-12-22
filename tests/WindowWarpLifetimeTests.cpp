#include <deque>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "Check.hpp"
#include "window/WindowWarpLifetime.hpp"

using namespace hyprimate::animation;
using hyprimate::Box;

namespace {
    const Handle H1{static_cast<hyprimate::config::Style>(1), 1, 1};
    const Handle H2{static_cast<hyprimate::config::Style>(2), 2, 1};
    const Handle H3{static_cast<hyprimate::config::Style>(3), 3, 1};

    struct Harness {
        WindowWarpLifetime<WindowId> warps;
        CallbackLifetime callbacks;
        std::vector<std::string> log;
        std::deque<WindowAnimationCore::DeferredWarpEnd> deferred;
        // Tracked facts by window id; absent id means no tracked entry.
        std::vector<std::pair<WindowId, WarpTrackedFacts>> facts;
        WindowId expired_origin = 0;

        WarpTrackedFacts tracked_facts(WindowId id) const {
            for (const auto &[wanted, value] : facts) {
                if (wanted == id) return value;
            }
            return {};
        }
        void set_facts(WindowId id, const WarpTrackedFacts &value) {
            for (auto &[wanted, stored] : facts) {
                if (wanted == id) {
                    stored = value;
                    return;
                }
            }
            facts.emplace_back(id, value);
        }
        // Hook callables are owning members: the FinishHooks function_refs
        // bind to them by address and must outlive every finish() call
        // (binding temporaries would dangle, exactly as in the façade
        // contract where the hooks live across the finish statement).
        std::function<WarpTrackedFacts(WindowId)> hook_tracked_facts = [this](WindowId id) {
            return tracked_facts(id);
        };
        std::function<void(const WindowId &, WindowId, std::uint64_t, const Box &)> hook_warp_body =
            [this](const WindowId &window, WindowId id, std::uint64_t incarnation, const Box &box) {
                log.push_back("warp " + std::to_string(window) + "/" + std::to_string(id) + "/" +
                              std::to_string(incarnation) + " " +
                              std::to_string(static_cast<long long>(box.x)));
            };
        std::function<void(const WindowId &)> hook_damage_window = [this](const WindowId &window) {
            log.push_back("damage " + std::to_string(window));
        };
        std::function<std::optional<WindowAnimationCore::DeferredWarpEnd>()> hook_take_deferred =
            [this]() -> std::optional<WindowAnimationCore::DeferredWarpEnd> {
            if (deferred.empty()) return std::nullopt;
            const auto pending = deferred.front();
            deferred.pop_front();
            return pending;
        };
        std::function<void(Handle, End)> hook_end = [this](Handle handle, End) {
            log.push_back("end " + std::to_string(handle.index));
        };
        std::function<bool(WindowId)> hook_expired = [this](WindowId origin) {
            return origin == expired_origin;
        };
        std::function<void(WindowId)> hook_unmap = [this](WindowId origin) {
            log.push_back("unmap " + std::to_string(origin));
        };
        std::function<void(const WindowId &, Handle)> hook_detach = [this](const WindowId &window,
                                                                        Handle handle) {
            log.push_back("detach " + std::to_string(window) + "/" + std::to_string(handle.index));
        };
        WindowWarpLifetime<WindowId>::FinishHooks m_hooks{
            .tracked_facts = hook_tracked_facts,
            .warp_body = hook_warp_body,
            .damage_window = hook_damage_window,
            .take_deferred_warp_end = hook_take_deferred,
            .end = hook_end,
            .expired_without_handle = hook_expired,
            .unmap = hook_unmap,
            .detach_transformer = hook_detach,
        };
        const WindowWarpLifetime<WindowId>::FinishHooks &hooks() const {
            return m_hooks;
        }
        // The façade warp pattern: finish in the catch (alive only), then
        // rethrow; finish on the normal path likewise.
        void run_warp(WindowId window,
            WindowId id,
            std::uint64_t incarnation,
            bool throw_after,
            const std::function<void()> &during = {}) {
            const auto ticket = callbacks.ticket();
            WindowWarpLifetime<WindowId>::Scope flight{warps, window, id, incarnation, ticket};
            try {
                if (during) during();
                if (throw_after) throw std::runtime_error("warp failed");
            } catch (...) {
                if (ticket.alive()) flight.finish(hooks());
                throw;
            }
            if (ticket.alive()) flight.finish(hooks());
        }
    };

    void continuing_decisions() {
        CallbackLifetime callbacks;
        const auto ticket = callbacks.ticket();
        const WarpTrackedFacts driving{
            .present = true, .incarnation = 7, .driven = true, .handle = H1, .entry_mapped = true};
        CHECK(warp_continuing(ticket, false, 7, H1, driving));
        CHECK(!warp_continuing(ticket, false, 8, H1, driving));
        CHECK(!warp_continuing(ticket, false, 7, H2, driving));
        CHECK(!warp_continuing(ticket,
            false,
            7,
            H1,
            {.present = true,
                .incarnation = 7,
                .driven = false,
                .handle = H1,
                .entry_mapped = true}));
        CHECK(!warp_continuing(ticket,
            false,
            7,
            H1,
            {.present = true,
                .incarnation = 7,
                .driven = true,
                .handle = H1,
                .entry_mapped = false}));
        CHECK(!warp_continuing(ticket, false, 7, H1, {}));

        // Restoring: absent tracked entry continues; the same incarnation,
        // undriven, under the snapshot handle (or none) continues.
        CHECK(warp_continuing(ticket, true, 7, H1, {}));
        CHECK(warp_continuing(ticket,
            true,
            7,
            H1,
            {.present = true, .incarnation = 7, .driven = false, .handle = H1}));
        CHECK(warp_continuing(
            ticket, true, 7, H1, {.present = true, .incarnation = 7, .driven = false}));
        CHECK(!warp_continuing(ticket,
            true,
            7,
            H1,
            {.present = true, .incarnation = 7, .driven = true, .handle = H1}));
        CHECK(!warp_continuing(ticket,
            true,
            7,
            H1,
            {.present = true, .incarnation = 8, .driven = false, .handle = H1}));
        CHECK(!warp_continuing(ticket,
            true,
            7,
            H1,
            {.present = true, .incarnation = 7, .driven = false, .handle = H2}));

        // Invalidation denies both paths; restore eligibility follows the
        // restoring predicate with the queued restore handle.
        callbacks.invalidate();
        CHECK(!warp_continuing(ticket, false, 7, H1, driving));
        CHECK(!warp_continuing(ticket, true, 7, H1, {}));
        CHECK(warp_restore_eligible({}, 7, H1));
        CHECK(warp_restore_eligible(
            {.present = true, .incarnation = 7, .driven = false, .handle = H2}, 7, H2));
        CHECK(!warp_restore_eligible(
            {.present = true, .incarnation = 7, .driven = false, .handle = H1}, 7, H2));
        CHECK(!warp_restore_eligible(
            {.present = true, .incarnation = 7, .driven = true, .handle = H2}, 7, H2));
        CHECK(!warp_restore_eligible(
            {.present = true, .incarnation = 8, .driven = false}, 7, std::nullopt));
    }

    void nested_restore_and_outermost_drain() {
        Harness h;
        const auto ticket = h.callbacks.ticket();
        WindowWarpLifetime<WindowId>::Scope outer{h.warps, 10, 1, 3, ticket};
        CHECK(h.warps.active());
        h.warps.defer_detach(20, H2);
        {
            WindowWarpLifetime<WindowId>::Scope inner{h.warps, 20, 2, 5, ticket};
            h.warps.defer_detach(30, H3);
            // Restoration targets resolve to the matching flight, and with
            // two flights for one id+incarnation the outermost wins.
            CHECK(h.warps.find_restore_target(2, 5) == &inner.flight());
            CHECK(h.warps.find_restore_target(1, 3) == &outer.flight());
            CHECK(h.warps.find_restore_target(1, 4) == nullptr);
            WindowWarpLifetime<WindowId>::Scope same{h.warps, 10, 1, 3, ticket};
            CHECK(h.warps.find_restore_target(1, 3) == &outer.flight());
            WindowWarpLifetime<WindowId>::queue_restore(
                *h.warps.find_restore_target(1, 3), Box{.x = 42}, H1);
            same.finish(h.hooks());
        }
        // Started detaches are still queued on the outer flight only: the
        // inner finish drained nothing while the outer flight was active.
        CHECK(h.log.empty());
        CHECK(h.warps.active());

        // Queued restore with no tracked entry restores, damages, then the
        // deferred ends drain (with the expired sweep) before detaches.
        h.deferred.push_back({H1, End::Completed, 77});
        h.deferred.push_back({H2, End::Interrupted, 78});
        h.expired_origin = 77;
        outer.finish(h.hooks());
        CHECK(!h.warps.active());
        CHECK((h.log == std::vector<std::string>{"warp 10/1/3 42",
                            "damage 10",
                            "end 1",
                            "unmap 77",
                            "end 2",
                            "detach 20/2",
                            "detach 30/3"}));
    }

    void ineligible_restore_still_drains() {
        Harness h;
        const auto ticket = h.callbacks.ticket();
        {
            WindowWarpLifetime<WindowId>::Scope flight{h.warps, 10, 1, 3, ticket};
            WindowWarpLifetime<WindowId>::queue_restore(flight.flight(), Box{.x = 9}, H1);
            // A new generation owns the window: no restoration warp.
            h.set_facts(1, {.present = true, .incarnation = 4, .driven = false});
            h.warps.defer_detach(10, H1);
            flight.finish(h.hooks());
        }
        CHECK((h.log == std::vector<std::string>{"detach 10/1"}));
    }

    void throw_finishes_before_rethrow() {
        Harness h;
        bool caught = false;
        try {
            h.run_warp(10, 1, 3, true);
        } catch (const std::runtime_error &) {
            caught = true;
            CHECK(!h.warps.active());
        }
        CHECK(caught);
        CHECK(!h.warps.active());
        CHECK(h.log.empty());

        // Queued work finishes in the catch path, before the rethrow lands.
        try {
            h.run_warp(10, 1, 3, true, [&] {
                h.warps.defer_detach(10, H1);
                h.deferred.push_back({H2, End::Interrupted, 2});
            });
            CHECK(false);
        } catch (const std::runtime_error &) {
            CHECK(!h.warps.active());
            CHECK((h.log == std::vector<std::string>{"end 2", "detach 10/1"}));
        }

        h.log.clear();
        const auto ticket = h.callbacks.ticket();
        bool outer_caught = false;
        try {
            const WindowWarpLifetime<WindowId>::Scope outer{h.warps, 10, 1, 3, ticket};
            h.warps.defer_detach(10, H1);
            try {
                const WindowWarpLifetime<WindowId>::Scope inner{h.warps, 20, 2, 5, ticket};
                throw std::runtime_error("inner");
            } catch (...) {
                // The inner finish cannot drain while the outer flight lives.
                CHECK(h.warps.active());
                throw;
            }
        } catch (const std::runtime_error &) {
            outer_caught = true;
        }
        CHECK(outer_caught);
        CHECK(!h.warps.active());
        // The safety pop ran for both scopes; no finish sequence ran, so
        // the queued detach was never drained (owner teardown semantics).
        CHECK(h.log.empty());
    }

    void invalidated_ticket_still_alive_drains() {
        Harness h;
        const auto ticket = h.callbacks.ticket();
        WindowWarpLifetime<WindowId>::Scope flight{h.warps, 10, 1, 3, ticket};
        h.warps.defer_detach(10, H1);
        h.callbacks.invalidate();
        CHECK(!ticket.valid());
        CHECK(ticket.alive());
        flight.finish(h.hooks());
        CHECK((h.log == std::vector<std::string>{"detach 10/1"}));
    }
}  // namespace

int main() {
    continuing_decisions();
    nested_restore_and_outermost_drain();
    ineligible_restore_still_drains();
    throw_finishes_before_rethrow();
    invalidated_ticket_still_alive_drains();
    return g_failures == 0 ? 0 : 1;
}
