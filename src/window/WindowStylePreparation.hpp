#pragma once

#include <type_traits>
#include <utility>

#include "CloseBatch.hpp"
#include "WindowAnimationEntry.hpp"

namespace hyprimate::animation {
    // The typed style pool and port outlive a synchronous preparation. Until
    // publication, only this scope owns the slot: lookup by the public window
    // registry cannot see it. Rollback ends the exact pool generation and
    // releases a visual acquisition even if that acquisition threw partway.
    template <class Style, class Port, class Resources>
    class WindowStylePreparation {
      public:
        WindowStylePreparation(
            Port &port, Resources &resources, CallbackLifetime::Ticket ticket, std::uint64_t seed)
            : m_port(port),
              m_resources(resources),
              m_ticket(std::move(ticket)),
              m_slot(resources.animations.emplace(
                  std::in_place, [&] { return Style::start(resources, seed); })) {
        }
        ~WindowStylePreparation() {
            if (m_published) return;
            if (m_visuals_started && m_ticket.alive()) m_port.release_visuals(handle());
            auto &pool = m_resources.animations;
            if (auto *slot = pool.get(m_slot)) {
                Style::end(slot->state, m_resources, End::Interrupted);
                pool.erase(m_slot);
            }
        }
        WindowStylePreparation(const WindowStylePreparation &) = delete;
        WindowStylePreparation &operator=(const WindowStylePreparation &) = delete;

        [[nodiscard]] Handle handle() const {
            return {Style::KIND, m_slot.index, m_slot.generation};
        }
        void acquire_visuals() {
            m_visuals_started = true;
            m_port.acquire_visuals(handle());
        }
        void publish() noexcept {
            m_published = true;
        }

      private:
        Port &m_port;
        Resources &m_resources;
        CallbackLifetime::Ticket m_ticket;
        using Pool = std::remove_reference_t<decltype(std::declval<Resources &>().animations)>;
        typename Pool::SHandle m_slot;
        bool m_visuals_started = false;
        bool m_published = false;
    };
}  // namespace hyprimate::animation
