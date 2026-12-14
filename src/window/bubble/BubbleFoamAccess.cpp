#include <stdexcept>

#include "window/bubble/BubbleFoam.hpp"

namespace hyprimate {
    template <std::size_t Slots>
    std::size_t BubbleFoamImpl<Slots>::checked_slot(int slot) const {
        const auto index = static_cast<std::size_t>(slot);
        if (index >= budget) {
            throw std::out_of_range("BubbleFoam::film slot");
        }
        return index;
    }
    template std::size_t BubbleFoamImpl<BUBBLE_FOAM_CAPACITY>::checked_slot(int) const;
    template std::size_t BubbleFoamImpl<BUBBLE_WAKE_FOAM_CAPACITY>::checked_slot(int) const;
}  // namespace hyprimate
