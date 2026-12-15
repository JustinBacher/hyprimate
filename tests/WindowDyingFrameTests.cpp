#include <optional>
#include <utility>

#include "Check.hpp"
#include "window/WindowDyingFrame.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;

static WindowAnimationCore::Record owned_record(Handle handle, bool owner) {
    const FadeoutFacts frozen{.fadeout = 41, .alive = true, .image_available = true};
    auto phase = WindowAnimationCore::DyingOwnedPhase{
        .state = WindowAnimationCore::DyingState{.fadeout = 41, .fadeout_info = frozen,
            .continuation_close_owner = owner ? std::optional<ContinuationCloseIdentity>{ContinuationCloseIdentity{.window = 7}} : std::nullopt},
        .captured_alpha = 1};
    return {.origin = 7, .monitor = 1, .handle = handle, .phase = std::move(phase)};
}

static void retire(WindowAnimationCore &core, Handle handle) {
    core.retire(handle, End::Interrupted, false, [](const WindowAnimationCore::Record &, End) {});
}

int main() {
    {
        WindowAnimationCore core;
        CallbackLifetime lifetime;
        WindowAnimationCore::Record initial = owned_record({}, true);
        const auto handle = initial.handle;
        core.admit(std::move(initial));
        OwnerPrivacy privacy{.state = OwnerPrivacyState::Live, .protected_owner = false};
        FadeoutFacts facts{.fadeout = 41, .alive = true, .image_available = true};
        int privacy_calls = 0, facts_calls = 0, session_calls = 0;
        const auto read_privacy = [&](WindowId) -> std::optional<OwnerPrivacy> { ++privacy_calls; return privacy; };
        const auto read_facts = [&](std::uint64_t) -> std::optional<FadeoutFacts> { ++facts_calls; return facts; };
        const auto unlocked = [&] { ++session_calls; return true; };
        DyingPrivacyHooks hooks{read_privacy, read_facts, unlocked};
        CHECK(!WindowDyingFrame::revoked(core, handle, lifetime.ticket(), hooks));
        CHECK(privacy_calls == 1 && facts_calls == 1 && session_calls == 1);
        privacy.protected_owner = true;
        CHECK(WindowDyingFrame::revoked(core, handle, lifetime.ticket(), hooks));
        CHECK(core.record(handle)->no_screen_share);
        CHECK(session_calls == 1);

        const auto now = Clock::now();
        const auto switch_false = +[](MonitorId) { return false; };
        CHECK(WindowDyingFrame::awaiting_phase(core, handle, lifetime.ticket(), {1, 2, now}, switch_false) ==
            DyingAwaitingPhase::NotAwaiting);
        auto *entry = core.record(handle);
        entry->dying().awaiting_close_presentation = true;
        entry->last_step = now;
        CHECK(WindowDyingFrame::awaiting_phase(core, handle, lifetime.ticket(), {1, 3, now}, switch_false) ==
            DyingAwaitingPhase::Awaiting);
        const auto switch_true = +[](MonitorId) { return true; };
        CHECK(WindowDyingFrame::awaiting_phase(core, handle, lifetime.ticket(),
            {1, 4, now + std::chrono::seconds(3)}, switch_true) == DyingAwaitingPhase::Awaiting);
        CHECK(core.record(handle)->last_step == now + std::chrono::seconds(3));
        CHECK(WindowDyingFrame::awaiting_phase(core, handle, lifetime.ticket(),
            {1, 5, now + std::chrono::seconds(6)}, std::nullopt) == DyingAwaitingPhase::PresentationTimeout);
        {
            const auto before = core.record(handle)->last_step;
            const auto bump_revision = [&](MonitorId) {
                ++core.record(handle)->dying().close_revision;
                return true;
            };
            CHECK(WindowDyingFrame::awaiting_phase(core, handle, lifetime.ticket(),
                {1, 6, now + std::chrono::seconds(9)}, bump_revision) == DyingAwaitingPhase::Stale);
            CHECK(core.record(handle)->last_step == before);
            const auto clear_awaiting = [&](MonitorId) {
                core.record(handle)->dying().awaiting_close_presentation = false;
                return true;
            };
            CHECK(WindowDyingFrame::awaiting_phase(core, handle, lifetime.ticket(),
                {1, 7, now + std::chrono::seconds(9)}, clear_awaiting) == DyingAwaitingPhase::Stale);
            CHECK(core.record(handle)->last_step == before);
        }
        retire(core, handle);
    }
    {
        WindowAnimationCore reentrant;
        WindowAnimationCore::Record removed = owned_record({}, true);
        const auto removed_handle = removed.handle;
        reentrant.admit(std::move(removed));
        CallbackLifetime reentrant_lifetime;
        const auto erase = [&](WindowId) -> std::optional<OwnerPrivacy> {
            retire(reentrant, removed_handle);
            return OwnerPrivacy{.state = OwnerPrivacyState::Live, .protected_owner = false};
        };
        int should_not_read_facts = 0;
        const auto facts_after_erase = [&](std::uint64_t) -> std::optional<FadeoutFacts> {
            ++should_not_read_facts;
            return FadeoutFacts{.fadeout = 41, .alive = true, .image_available = true};
        };
        const auto session_after_erase = [] { return true; };
        CHECK(WindowDyingFrame::revoked(reentrant, removed_handle, reentrant_lifetime.ticket(),
            {erase, facts_after_erase, session_after_erase}));
        CHECK(should_not_read_facts == 0);
    }
}
