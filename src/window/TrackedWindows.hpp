#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "CloseBatch.hpp"
#include "SlotPool.hpp"
#include "WindowAnimationFacts.hpp"
#include "WindowAnimationHandle.hpp"

namespace hyprimate::animation {
    // Copy the port's native reference (weak on the compositor) before calling
    // it. The copy survives registry erasure but grants no authority itself:
    // observation and publication must reborrow the exact tracked incarnation.
    // The port may pin the underlying native object only within its own call.
    template <class Ref>
    class NativeWindowBorrow {
      public:
        NativeWindowBorrow(
            const Ref &ref, WindowId id, std::uint64_t incarnation, CallbackLifetime::Ticket ticket)
            : m_ref(ref), m_id(id), m_incarnation(incarnation), m_ticket(std::move(ticket)) {
        }

        [[nodiscard]] const Ref &reference() const {
            return m_ref;
        }
        [[nodiscard]] WindowId id() const {
            return m_id;
        }
        [[nodiscard]] std::uint64_t incarnation() const {
            return m_incarnation;
        }
        [[nodiscard]] const CallbackLifetime::Ticket &ticket() const {
            return m_ticket;
        }

        [[nodiscard]] auto *reborrow(auto &registry) const {
            return m_ticket.valid() ? registry.find(m_id, m_incarnation) : nullptr;
        }
        [[nodiscard]] auto *reborrow_owner(auto &registry, std::optional<Handle> handle) const {
            auto *entry = reborrow(registry);
            return entry && entry->handle == handle ? entry : nullptr;
        }
        // Teardown still owes cleanup after logical invalidation; it never
        // uses this path to publish work or borrows a replacement incarnation.
        [[nodiscard]] auto *reborrow_for_cleanup(auto &registry, Handle handle) const {
            auto *entry = m_ticket.alive() ? registry.find(m_id, m_incarnation) : nullptr;
            return entry && entry->handle == handle ? entry : nullptr;
        }

      private:
        Ref m_ref;
        WindowId m_id;
        std::uint64_t m_incarnation;
        CallbackLifetime::Ticket m_ticket;
    };

    // Tracked entries carry the port's native reference type, but identity, lifetime
    // and admission order must not depend on the port or effect backend.
    template <class Entry>
    class TrackedWindows {
      public:
        [[nodiscard]] auto borrow(const Entry &entry, CallbackLifetime::Ticket ticket) const {
            return NativeWindowBorrow{entry.window, entry.id, entry.incarnation, std::move(ticket)};
        }

        void admit(Entry &&entry) {
            if (!entry.id || find(entry.id)) return;
            entry.incarnation = ++m_next_incarnation;
            const auto id = entry.id;
            const auto slot = m_entries.emplace(std::move(entry));
            try {
                m_order.push_back({id, m_next_incarnation, slot});
            } catch (...) {
                m_entries.erase(slot);
                throw;
            }
        }

        auto *find(this auto &self, WindowId id) {
            const auto match = std::ranges::find(self.m_order, id, &Item::id);
            return match == self.m_order.end() ? nullptr : self.m_entries.get(match->slot);
        }
        auto *find(this auto &self, WindowId id, std::uint64_t incarnation) {
            auto *entry = self.find(id);
            return entry && entry->incarnation == incarnation ? entry : nullptr;
        }

        // A callback may replace the window or attach another owner before it returns.
        void forget(WindowId id, std::uint64_t incarnation) {
            const auto match = std::ranges::find(m_order, id, &Item::id);
            if (match != m_order.end() && match->incarnation == incarnation &&
                !m_entries.get(match->slot)->handle)
                erase(match);
        }

        std::optional<WindowId> take_expired() {
            const auto match = std::ranges::find_if(m_order, [&](const Item &item) {
                const auto &entry = *m_entries.get(item.slot);
                return entry.expired && !entry.handle;
            });
            if (match == m_order.end()) return std::nullopt;
            const auto id = match->id;
            erase(match);
            return id;
        }

        // Callbacks can retire/retrack entries. Do not visit new incarnations in
        // this sweep, and never dereference the previously visited entry again.
        void for_each_existing(
            this auto &self, const CallbackLifetime::Ticket &ticket, auto &&visit) {
            if (!ticket.valid()) return;
            const auto limit = self.m_next_incarnation;
            std::size_t index = 0;
            while (index < self.m_order.size()) {
                const auto item = self.m_order[index];
                if (item.incarnation > limit) break;
                visit(*self.m_entries.get(item.slot));
                if (!ticket.valid()) return;
                if (index < self.m_order.size() &&
                    self.m_order[index].incarnation == item.incarnation) {
                    ++index;
                } else {
                    const auto next = std::ranges::upper_bound(
                        self.m_order, item.incarnation, {}, &Item::incarnation);
                    index = static_cast<std::size_t>(next - self.m_order.begin());
                }
            }
        }

      private:
        using Entries = CSlotPool<Entry>;
        struct Item {
            WindowId id;
            std::uint64_t incarnation;
            typename Entries::SHandle slot;
        };
        void erase(typename std::vector<Item>::iterator item) {
            const auto slot = item->slot;
            m_order.erase(item);
            m_entries.erase(slot);
        }

        Entries m_entries;
        std::vector<Item> m_order;
        std::uint64_t m_next_incarnation = 0;
    };
}  // namespace hyprimate::animation
