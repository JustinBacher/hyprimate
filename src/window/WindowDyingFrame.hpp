#pragma once

#include <functional>
#include <optional>

#include "WindowAnimationCore.hpp"

namespace hyprimate::animation {
    struct DyingPrivacyHooks {
        std::function_ref<std::optional<OwnerPrivacy>(WindowId)> owner_privacy;
        std::function_ref<std::optional<FadeoutFacts>(std::uint64_t)> fadeout_facts;
        std::function_ref<bool()> session_unlocked;
    };

    enum class DyingPendingPhase { NotPending, Pending, PendingTimeout, Stale };
    enum class DyingAwaitingPhase { NotAwaiting, Awaiting, PresentationTimeout, Stale };

    // Compiled, reentrant decisions for privacy revocation and early dying-frame
    // gates. Hooks borrow host state; records are always re-resolved afterwards.
    class WindowDyingFrame {
      public:
        static bool revoked(WindowAnimationCore &core, Handle handle,
            const CallbackLifetime::Ticket &ticket, const DyingPrivacyHooks &hooks);
        static DyingPendingPhase pending_phase(WindowAnimationCore &core, Handle handle,
            const CallbackLifetime::Ticket &ticket, Clock::time_point now);
        static DyingAwaitingPhase awaiting_phase(WindowAnimationCore &core, Handle handle,
            const CallbackLifetime::Ticket &ticket, const FrameStamp &stamp,
            std::optional<std::function_ref<bool(MonitorId)>> workspace_switch);
    };
}  // namespace hyprimate::animation
