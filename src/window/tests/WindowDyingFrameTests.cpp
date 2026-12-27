#include <optional>
#include <utility>

#include "Check.hpp"
#include "window/WindowDyingFrame.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;

static FadeoutFacts frozen_facts(
    std::uint64_t id, std::optional<ContinuationCloseIdentity> owner = std::nullopt) {
    return {.fadeout = id,
        .monitor = 1,
        .workspace = 2,
        .workspace_bound = true,
        .native_box = {0, 0, 100, 80},
        .image_size = {100, 80},
        .scale = 1,
        .alive = true,
        .image_available = true,
        .continuation_owner = owner};
}

static WindowAnimationCore::Record owned_record(Handle handle, bool owner) {
    const auto frozen = frozen_facts(41,
        owner ? std::optional<ContinuationCloseIdentity>{ContinuationCloseIdentity{
                    .scope = {ScopeKind::Regular, 2},
                    .producer = {1, 2, handle.index, handle.generation},
                    .window = 7,
                    .unambiguous = true}}
              : std::nullopt);
    auto phase = WindowAnimationCore::DyingOwnedPhase{
        .state = WindowAnimationCore::DyingState{.FADEOUT = 41,
            .fadeout_info = frozen,
            .continuation_close_owner = frozen.continuation_owner},
        .captured_alpha = 1};
    return {.ORIGIN = 7,
        .monitor = 1,
        .workspace = 2,
        .captured_scale = 1,
        .source_device = {0, 0, 100, 80},
        .current = {.running = true, .bounds = {0, 0, 100, 80}},
        .IDENTITY_HANDLE = handle,
        .phase = std::move(phase),
        .window_lifecycle = true};
}

static void retire(WindowAnimationCore &core, Handle handle) {
    core.retire(handle, End::Interrupted, false, [](const WindowAnimationCore::Record &, End) {});
}

int main() {
    {
        WindowAnimationCore core;
        const CallbackLifetime lifetime;
        WindowAnimationCore::Record initial = owned_record({}, true);
        const auto handle = initial.IDENTITY_HANDLE;
        core.admit(std::move(initial));
        OwnerPrivacy privacy{.state = OwnerPrivacyState::Live, .protected_owner = false};
        FadeoutFacts facts =
            frozen_facts(41, core.record(handle)->dying().continuation_close_owner);
        int privacy_calls = 0, facts_calls = 0, session_calls = 0;
        const auto readPrivacy = [&](WindowId) -> std::optional<OwnerPrivacy> {
            ++privacy_calls;
            return privacy;
        };
        const auto readFacts = [&](std::uint64_t) -> std::optional<FadeoutFacts> {
            ++facts_calls;
            return facts;
        };
        const auto unlocked = [&] {
            ++session_calls;
            return true;
        };
        const DyingPrivacyHooks hooks{readPrivacy, readFacts, unlocked};
        CHECK(!WindowDyingFrame::revoked(core, handle, lifetime.ticket(), hooks));
        CHECK(privacy_calls == 1 && facts_calls == 1 && session_calls == 1);
        privacy.protected_owner = true;
        CHECK(WindowDyingFrame::revoked(core, handle, lifetime.ticket(), hooks));
        CHECK(core.record(handle)->no_screen_share);
        CHECK(session_calls == 1);

        const auto now = Clock::now();
        const auto switchFalse = +[](MonitorId) { return false; };
        CHECK(WindowDyingFrame::awaiting_phase(
                  core, handle, lifetime.ticket(), {1, 2, now}, switchFalse) ==
              DyingAwaitingPhase::NotAwaiting);
        auto *entry = core.record(handle);
        entry->dying().awaiting_close_presentation = true;
        entry->last_step = now;
        CHECK(WindowDyingFrame::awaiting_phase(
                  core, handle, lifetime.ticket(), {1, 3, now}, switchFalse) ==
              DyingAwaitingPhase::Awaiting);
        const auto switchTrue = +[](MonitorId) { return true; };
        CHECK(WindowDyingFrame::awaiting_phase(core,
                  handle,
                  lifetime.ticket(),
                  {1, 4, now + std::chrono::seconds(3)},
                  switchTrue) == DyingAwaitingPhase::Awaiting);
        CHECK(core.record(handle)->last_step == now + std::chrono::seconds(3));
        CHECK(WindowDyingFrame::awaiting_phase(core,
                  handle,
                  lifetime.ticket(),
                  {1, 5, now + std::chrono::seconds(6)},
                  std::nullopt) == DyingAwaitingPhase::PresentationTimeout);
        {
            const auto before = core.record(handle)->last_step;
            const auto bumpRevision = [&](MonitorId) {
                ++core.record(handle)->dying().close_revision;
                return true;
            };
            CHECK(WindowDyingFrame::awaiting_phase(core,
                      handle,
                      lifetime.ticket(),
                      {1, 6, now + std::chrono::seconds(9)},
                      bumpRevision) == DyingAwaitingPhase::Stale);
            CHECK(core.record(handle)->last_step == before);
            const auto clearAwaiting = [&](MonitorId) {
                core.record(handle)->dying().awaiting_close_presentation = false;
                return true;
            };
            CHECK(WindowDyingFrame::awaiting_phase(core,
                      handle,
                      lifetime.ticket(),
                      {1, 7, now + std::chrono::seconds(9)},
                      clearAwaiting) == DyingAwaitingPhase::Stale);
            CHECK(core.record(handle)->last_step == before);
        }
        retire(core, handle);
    }
    {
        WindowAnimationCore reentrant;
        WindowAnimationCore::Record removed = owned_record({}, true);
        const auto removedHandle = removed.IDENTITY_HANDLE;
        reentrant.admit(std::move(removed));
        const CallbackLifetime reentrantLifetime;
        const auto erase = [&](WindowId) -> std::optional<OwnerPrivacy> {
            retire(reentrant, removedHandle);
            return OwnerPrivacy{.state = OwnerPrivacyState::Live, .protected_owner = false};
        };
        int should_not_read_facts = 0;
        const auto factsAfterErase = [&](std::uint64_t) -> std::optional<FadeoutFacts> {
            ++should_not_read_facts;
            return frozen_facts(41);
        };
        const auto sessionAfterErase = [] { return true; };
        CHECK(WindowDyingFrame::revoked(reentrant,
            removedHandle,
            reentrantLifetime.ticket(),
            {erase, factsAfterErase, sessionAfterErase}));
        CHECK(should_not_read_facts == 0);
    }
    {
        WindowAnimationCore core;
        const CallbackLifetime lifetime;
        WindowAnimationCore::Record initial = owned_record({}, true);
        const auto handle = initial.IDENTITY_HANDLE;
        core.admit(std::move(initial));
        const auto generation = DyingFrameGeneration{lifetime.ticket(), 3, 5};
        int geometries = 0, damages = 0;
        const auto advanceCurrent = [&](std::uint64_t configure, std::uint64_t continuation) {
            return configure == 3 && continuation == 5;
        };
        const auto geometry = [&](const WindowAnimationCore::Record &, const DyingView &) {
            ++geometries;
            return true;
        };
        const auto damage = [&](WindowAnimationCore::Record &, const DyingView &) { ++damages; };
        const Frame next{.running = true, .bounds = {1, 2, 50, 40}};
        const auto stampTime = Clock::now();
        const auto post = WindowDyingFrame::post_advance(
            core, handle, {next, stampTime, generation}, {advanceCurrent, geometry, damage});
        CHECK(post.kind == DyingPostAdvanceResult::Kind::Continue);
        CHECK(geometries == 1 && damages == 1);
        CHECK(core.record(handle)->dying().close_revision == 1);
        CHECK(core.record(handle)->dying().awaiting_close_presentation);
        CHECK(core.record(handle)->last_step == stampTime);
        CHECK(WindowDyingFrame::terminal_phase({false, false, true, true, true, 41, 1}).kind ==
              DyingTerminalPhaseResult::Kind::Observe);
        CHECK(WindowDyingFrame::terminal_phase({false, false, true, false, false, 41, 1}).kind ==
              DyingTerminalPhaseResult::Kind::EndFrame);
        const auto revisionsCurrent = [](const DyingFrameGeneration &) { return true; };
        CHECK(WindowDyingFrame::terminal_availability(true, generation, revisionsCurrent) ==
              DyingTerminalAvailability::Available);
        CHECK(WindowDyingFrame::terminal_availability(false, generation, revisionsCurrent) ==
              DyingTerminalAvailability::Unavailable);
        retire(core, handle);
    }
    {
        WindowAnimationCore core;
        const CallbackLifetime lifetime;
        WindowAnimationCore::Record initial = owned_record({}, true);
        const auto handle = initial.IDENTITY_HANDLE;
        core.admit(std::move(initial));
        core.record(handle)->last_frame = 10;
        const auto generation = DyingFrameGeneration{lifetime.ticket(), 3, 5};
        bool approved = false;
        const auto makeTerminalFacts = [&] {
            const auto *entry = core.record(handle);
            return DyingTerminalApprovalFacts{{1, 10, Clock::now()},
                41,
                entry->dying().close_revision,
                false,
                true,
                false,
                {0, 0, 100, 80},
                {0, 0, 100, 80},
                9,
                generation};
        };
        const auto facts = frozen_facts(41, core.record(handle)->dying().continuation_close_owner);
        const auto closeFacts = [&](std::uint64_t) -> std::optional<FadeoutFacts> { return facts; };
        const auto unlocked = [] { return true; };
        const auto noSwitch = [](MonitorId) { return false; };
        const auto geometry = [](const WindowAnimationCore::Record &, const DyingView &) {
            return true;
        };
        const auto approval = [&](Handle,
                                  const FadeoutFacts &,
                                  const FrameStamp &,
                                  const ContinuationObservationGeometry &geometry) {
            approved = geometry.completed;
        };
        const auto current = [&](const DyingFrameGeneration &value) {
            return value.configure_revision == 3 && value.continuation_revision == 5;
        };
        auto terminal_facts = makeTerminalFacts();
        terminal_facts.terminal_observation = true;
        const auto result = WindowDyingFrame::terminal_approval(core,
            handle,
            terminal_facts,
            {closeFacts, unlocked, noSwitch, geometry, approval, current});
        CHECK(result.outcome == DyingTerminalApprovalOutcome::Approved);
        CHECK(approved);
        approved = false;
        const auto eraseDuringRead = [&](std::uint64_t) -> std::optional<FadeoutFacts> {
            retire(core, handle);
            return facts;
        };
        const auto stale = WindowDyingFrame::terminal_approval(core,
            handle,
            terminal_facts,
            {eraseDuringRead, unlocked, noSwitch, geometry, approval, current});
        CHECK(stale.outcome == DyingTerminalApprovalOutcome::Unavailable);
        CHECK(!approved);

        WindowAnimationCore superseded;
        WindowAnimationCore::Record replacement = owned_record({}, true);
        const auto replacementHandle = replacement.IDENTITY_HANDLE;
        superseded.admit(std::move(replacement));
        superseded.record(replacementHandle)->last_frame = 10;
        const auto supersededFacts = DyingTerminalApprovalFacts{{1, 10, Clock::now()},
            41,
            superseded.record(replacementHandle)->dying().close_revision,
            false,
            true,
            false,
            {0, 0, 100, 80},
            {0, 0, 100, 80},
            9,
            generation};
        bool superseded_approval = false;
        const auto bumpingGeometry = [&](const WindowAnimationCore::Record &, const DyingView &) {
            ++superseded.record(replacementHandle)->dying().close_revision;
            return true;
        };
        const auto noApproval = [&](Handle,
                                    const FadeoutFacts &,
                                    const FrameStamp &,
                                    const ContinuationObservationGeometry &) {
            superseded_approval = true;
        };
        const auto supersededResult = WindowDyingFrame::terminal_approval(superseded,
            replacementHandle,
            supersededFacts,
            {closeFacts, unlocked, noSwitch, bumpingGeometry, noApproval, current});
        CHECK(supersededResult.outcome == DyingTerminalApprovalOutcome::Unavailable);
        CHECK(!superseded_approval);
        retire(superseded, replacementHandle);
    }
}
