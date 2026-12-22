#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace hyprimate {

    // Handles are valid only in the pool that created them. Erase and clear invalidate them;
    // a slot whose generation reaches UINT32_MAX is retired rather than wrapping. Pool storage
    // and generations survive clear, so no stale handle can name a later occupant. Fixed-address
    // blocks keep even non-movable T objects stable as capacity grows. The pool itself is not
    // movable or copyable. for_each visits occupied slots in ascending index order and
    // re-checks occupancy before every visit, so slots erased or hidden during destruction
    // by earlier callbacks are not visited.
    template <class T>
    class CSlotPool {
      public:
        struct SHandle {
            std::uint32_t index = std::numeric_limits<std::uint32_t>::max();
            std::uint32_t generation = 0;
            bool operator==(const SHandle &) const = default;
        };

        static constexpr SHandle INVALID_HANDLE{};

        CSlotPool() = default;
        ~CSlotPool() = default;
        CSlotPool(const CSlotPool &) = delete;
        CSlotPool &operator=(const CSlotPool &) = delete;
        CSlotPool(CSlotPool &&) = delete;
        CSlotPool &operator=(CSlotPool &&) = delete;

        // Allocates blocks up to the requested total slot capacity; retired slots count towards it.
        void reserve(std::size_t capacity) {
            if (capacity > INVALID_HANDLE.index) {
                throw std::length_error("slot pool capacity exceeds handle range");
            }
            while (m_capacity < capacity) {
                grow();
            }
        }

        template <class... Args>
        SHandle emplace(Args &&...args) {
            if (m_free == INVALID_HANDLE.index) {
                grow();
            }
            const auto indexValue = m_free;
            auto &slot = slot_at(indexValue);
            // Constructors may enter this pool synchronously. Reserve this slot
            // before invoking user code, but do not expose it until it is built.
            m_free = slot.next;
            try {
                slot.value.emplace(std::forward<Args>(args)...);
            } catch (...) {
                slot.next = m_free;
                m_free = indexValue;
                throw;
            }
            slot.occupied = true;
            mark_occupied(indexValue);
            ++m_size;
            return {indexValue, slot.generation};
        }

        T *get(SHandle handle) {
            if (handle.index >= m_capacity) {
                return nullptr;
            }
            auto &slot = slot_at(handle.index);
            return slot.generation == handle.generation && slot.occupied ? &*slot.value : nullptr;
        }

        [[nodiscard]] const T *get(SHandle handle) const {
            if (handle.index >= m_capacity) {
                return nullptr;
            }
            const auto &slot = slot_at(handle.index);
            return slot.generation == handle.generation && slot.occupied ? &*slot.value : nullptr;
        }

        bool erase(SHandle handle) {
            if (!get(handle)) {
                return false;
            }
            auto &slot = slot_at(handle.index);
            // A destructor may inspect or clear the pool. Hide this slot now, but
            // only return it to the free list after destruction has finished.
            slot.occupied = false;
            clear_occupied(handle.index);
            --m_size;
            slot.value.reset();
            if (slot.generation != std::numeric_limits<std::uint32_t>::max()) {
                ++slot.generation;
                slot.next = m_free;
                m_free = handle.index;
            }
            return true;
        }

        [[nodiscard]] std::size_t size() const {
            return m_size;
        }

        template <class F>
        void for_each(F &&callback) {
            auto &&callable = std::forward<F>(callback);
            for (std::size_t block_index = 0; block_index < m_blocks.size(); ++block_index) {
                std::size_t cursor = 0;
                while (cursor < BLOCK_SIZE) {
                    // Re-read the mask before each visit: an earlier callback in this
                    // block may have erased or replaced a slot not yet reached.
                    std::uint64_t mask = m_blocks[block_index]->occupied_mask;
                    if (cursor > 0) {
                        mask &= (~std::uint64_t{0}) << cursor;
                    }
                    if (mask == 0) {
                        break;
                    }
                    const auto bit = static_cast<unsigned>(std::countr_zero(mask));
                    const auto index = static_cast<std::uint32_t>(block_index * BLOCK_SIZE + bit);
                    auto &slot = slot_at(index);
                    if (!slot.occupied) {
                        cursor = bit + 1;
                        continue;
                    }
                    callable(SHandle{index, slot.generation}, *slot.value);
                    cursor = bit + 1;
                }
            }
        }

        template <class F>
        void for_each(F &&callback) const {
            auto &&callable = std::forward<F>(callback);
            for (std::size_t block_index = 0; block_index < m_blocks.size(); ++block_index) {
                std::size_t cursor = 0;
                while (cursor < BLOCK_SIZE) {
                    // Re-read the mask before each visit: an earlier callback in this
                    // block may have erased or replaced a slot not yet reached.
                    std::uint64_t mask = m_blocks[block_index]->occupied_mask;
                    if (cursor > 0) {
                        mask &= (~std::uint64_t{0}) << cursor;
                    }
                    if (mask == 0) {
                        break;
                    }
                    const auto bit = static_cast<unsigned>(std::countr_zero(mask));
                    const auto index = static_cast<std::uint32_t>(block_index * BLOCK_SIZE + bit);
                    const auto &slot = slot_at(index);
                    if (!slot.occupied) {
                        cursor = bit + 1;
                        continue;
                    }
                    callable(SHandle{index, slot.generation}, *slot.value);
                    cursor = bit + 1;
                }
            }
        }

        void clear() {
            for (std::size_t i = 0; i < m_capacity; ++i) {
                const auto &slot = slot_at(static_cast<std::uint32_t>(i));
                if (slot.occupied) {
                    (void)erase({static_cast<std::uint32_t>(i), slot.generation});
                }
            }
        }

      private:
        static constexpr std::size_t BLOCK_SIZE = 64;
        struct SSlot {
            std::optional<T> value;
            std::uint32_t generation = 1;
            std::uint32_t next = INVALID_HANDLE.index;
            bool occupied = false;
        };
        struct SBlock {
            std::array<SSlot, BLOCK_SIZE> slots{};
            std::uint64_t occupied_mask = 0;
        };

        SSlot &slot_at(std::uint32_t index) {
            return m_blocks[index / BLOCK_SIZE]->slots[index % BLOCK_SIZE];
        }
        [[nodiscard]] const SSlot &slot_at(std::uint32_t index) const {
            return m_blocks[index / BLOCK_SIZE]->slots[index % BLOCK_SIZE];
        }

        void mark_occupied(std::uint32_t index) {
            m_blocks[index / BLOCK_SIZE]->occupied_mask |= std::uint64_t{1} << (index % BLOCK_SIZE);
        }

        void clear_occupied(std::uint32_t index) {
            m_blocks[index / BLOCK_SIZE]->occupied_mask &=
                ~(std::uint64_t{1} << (index % BLOCK_SIZE));
        }

        void grow() {
            if (m_capacity == INVALID_HANDLE.index) {
                throw std::length_error("slot pool exhausted");
            }
            auto block = std::make_unique<SBlock>();
            m_blocks.push_back(std::move(block));
            const auto count =
                std::min(BLOCK_SIZE, static_cast<std::size_t>(INVALID_HANDLE.index) - m_capacity);
            for (std::size_t i = count; i > 0; --i) {
                const auto indexValue = static_cast<std::uint32_t>(m_capacity + i - 1);
                auto &slot = slot_at(indexValue);
                slot.next = m_free;
                m_free = indexValue;
            }
            m_capacity += count;
        }

        std::vector<std::unique_ptr<SBlock>> m_blocks;
        std::size_t m_capacity = 0;
        std::size_t m_size = 0;
        std::uint32_t m_free = INVALID_HANDLE.index;
    };

}  // namespace hyprimate
