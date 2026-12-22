#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace hyprimate::animation {
    enum class PublicationResult : std::uint32_t { Pending, Accepted, Rejected, Expired, Revoked };
    struct PublicationSnapshot {
        std::uint64_t id = 0;
        PublicationResult result = PublicationResult::Pending;
    };
    // One receipt per producer declaration, shared across worker and compositor.
    // V4 retains up to eight outstanding correlations until explicitly acknowledged.
    class PublicationReceipt {
      public:
        bool begin(std::uint64_t id) noexcept {
            const std::lock_guard lock(m_mutex);
            if (!id || id <= m_last_id || m_pending) return false;
            m_last_id = m_pending = id;
            return true;
        }
        bool begin_fifo(std::uint64_t id) noexcept {
            const std::lock_guard lock(m_mutex);
            if (!id || id <= m_last_id || m_pending || m_count == m_fifo.size()) return false;
            m_last_id = id;
            m_fifo[(m_head + m_count++) % m_fifo.size()] = {id, PublicationResult::Pending};
            return true;
        }
        bool finish(std::uint64_t id, PublicationResult result) noexcept {
            const std::lock_guard lock(m_mutex);
            if (!id || result == PublicationResult::Pending) return false;
            for (std::size_t i = 0; i < m_count; ++i) {
                auto &entry = m_fifo[(m_head + i) % m_fifo.size()];
                if (entry.id == id) {
                    if (entry.result != PublicationResult::Pending) return false;
                    entry.result = result;
                    return true;
                }
            }
            if (id != m_pending) return false;
            m_terminal = {id, result};
            m_pending = 0;
            return true;
        }
        void revoke_pending() noexcept {
            const std::lock_guard lock(m_mutex);
            for (std::size_t i = 0; i < m_count; ++i) {
                auto &entry = m_fifo[(m_head + i) % m_fifo.size()];
                if (entry.result == PublicationResult::Pending)
                    entry.result = PublicationResult::Revoked;
            }
            if (m_pending) {
                m_terminal = {m_pending, PublicationResult::Revoked};
                m_pending = 0;
            }
        }
        bool ready() const noexcept {
            const std::lock_guard lock(m_mutex);
            return m_pending == 0 && m_count < m_fifo.size();
        }
        PublicationSnapshot snapshot() const noexcept {
            const std::lock_guard lock(m_mutex);
            return m_terminal;
        }
        PublicationSnapshot fifo_snapshot() const noexcept {
            const std::lock_guard lock(m_mutex);
            if (!m_count || m_fifo[m_head].result == PublicationResult::Pending) return {};
            return m_fifo[m_head];
        }
        bool acknowledge(std::uint64_t id) noexcept {
            const std::lock_guard lock(m_mutex);
            if (!id || !m_count || m_fifo[m_head].id != id ||
                m_fifo[m_head].result == PublicationResult::Pending)
                return false;
            m_fifo[m_head] = {};
            m_head = (m_head + 1) % m_fifo.size();
            --m_count;
            return true;
        }

      private:
        mutable std::mutex m_mutex;
        std::uint64_t m_last_id = 0, m_pending = 0;
        PublicationSnapshot m_terminal{};
        std::array<PublicationSnapshot, 8> m_fifo{};
        std::size_t m_head = 0, m_count = 0;
    };
}  // namespace hyprimate::animation
