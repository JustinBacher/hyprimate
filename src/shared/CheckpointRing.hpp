#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace hyprimate {

    // Fixed-capacity ring of checkpoints keyed by published serial, shared by the
    // paper guests. Published serials increase: record reuses the slot matching the
    // serial, otherwise the oldest slot. Without a retention fence the oldest slot is
    // always reusable; with a fence a slot at or above retain_from protects a rollback
    // target, and when the fence protects every slot record is refused, leaving the
    // protected checkpoints available for exact rollback.
    template <typename T, std::size_t Capacity>
    class CheckpointRing {
      public:
        [[nodiscard]] T *find(std::uint64_t serial) {
            for (auto &entry : m_entries) {
                if (entry.serial == serial) {
                    return &entry.value;
                }
            }
            return nullptr;
        }
        [[nodiscard]] const T *find(std::uint64_t serial) const {
            for (const auto &entry : m_entries) {
                if (entry.serial == serial) {
                    return &entry.value;
                }
            }
            return nullptr;
        }
        void discard_before(std::uint64_t retain_from) {
            if (retain_from == 0U) {
                return;
            }
            for (auto &entry : m_entries) {
                if (entry.serial < retain_from) {
                    entry.serial = 0;
                }
            }
        }
        // Populate the selected slot only on acceptance, without first copying a checkpoint.
        template <class Store>
        bool record(std::uint64_t serial, std::uint64_t retain_from, Store &&store) {
            auto *slot = &m_entries.front();
            for (auto &entry : m_entries) {
                if (entry.serial == serial) {
                    slot = &entry;
                    break;
                }
                if (entry.serial < slot->serial) {
                    slot = &entry;
                }
            }
            if (retain_from && slot->serial >= retain_from && slot->serial != serial) {
                return false;
            }
            std::forward<Store>(store)(slot->value);
            slot->serial = serial;
            return true;
        }

      private:
        struct Entry {
            std::uint64_t serial = 0;
            T value{};
        };
        std::array<Entry, Capacity> m_entries{};
    };

}  // namespace hyprimate
