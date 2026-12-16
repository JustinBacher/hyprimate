#include "WindowWarpLifetime.hpp"

namespace hyprimate::animation {
    bool warp_continuing(const CallbackLifetime::Ticket &ticket,
        bool restoring,
        std::uint64_t incarnation,
        const std::optional<Handle> &snapshot_handle,
        const WarpTrackedFacts &current) {
        if (!ticket.valid()) return false;
        if (restoring) {
            return !current.present || (current.incarnation == incarnation && !current.driven &&
                                           (!current.handle || current.handle == snapshot_handle));
        }
        return current.present && current.incarnation == incarnation &&
               current.handle == snapshot_handle && current.driven && current.entry_mapped;
    }

    bool warp_restore_eligible(const WarpTrackedFacts &current,
        std::uint64_t incarnation,
        const std::optional<Handle> &restore_handle) noexcept {
        return !current.present || (current.incarnation == incarnation && !current.driven &&
                                       (!current.handle || current.handle == restore_handle));
    }
}  // namespace hyprimate::animation
