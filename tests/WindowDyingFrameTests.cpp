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
        .state = WindowAnimationCore::DyingState{.fadeout = 41,
            .fadeout_info = frozen,
            .continuation_close_owner = frozen.continuation_owner},
        .captured_alpha = 1};
    return {.origin = 7,
        .monitor = 1,
        .workspace = 2,
        .captured_scale = 1,
        .source_device = {0, 0, 100, 80},
        .current = {.running = true, .bounds = {0, 0, 100, 80}},
        .handle = handle,
        .phase = std::move(phase),
        .window_lifecycle = true};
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
        FadeoutFacts facts =
            frozen_facts(41, core.record(handle)->dying().continuation_close_owner);
        int privacy_calls = 0, facts_calls = 0, session_calls = 0;
        const auto read_privacy = [&](WindowId) -> std::optional<OwnerPrivacy> {
            ++privacy_calls;
            return privacy;
        };
        const auto read_facts = [&](std::uint64_t) -> std::optional<FadeoutFacts> {
            ++facts_calls;
            return facts;
        };
        const auto unlocked = [&] {
            ++session_calls;
            return true;
        };
        DyingPrivacyHooks hooks{read_privacy, read_facts, unlocked};
        CHECK(!WindowDyingFrame::revoked(core, handle, lifetime.ticket(), hooks));
        CHECK(privacy_calls == 1 && facts_calls == 1 && session_calls == 1);
        privacy.protected_owner = true;
        CHECK(WindowDyingFrame::revoked(core, handle, lifetime.ticket(), hooks));
        CHECK(core.record(handle)->no_screen_share);
        CHECK(session_calls == 1);

        const auto now = Clock::now();
        const auto switch_false = +[](MonitorId) { return false; };
        CHECK(WindowDyingFrame::awaiting_phase(
                  core, handle, lifetime.ticket(), {1, 2, now}, switch_false) ==
              DyingAwaitingPhase::NotAwaiting);
        auto *entry = core.record(handle);
        entry->dying().awaiting_close_presentation = true;
        entry->last_step = now;
        CHECK(WindowDyingFrame::awaiting_phase(
                  core, handle, lifetime.ticket(), {1, 3, now}, switch_false) ==
              DyingAwaitingPhase::Awaiting);
        const auto switch_true = +[](MonitorId) { return true; };
        CHECK(WindowDyingFrame::awaiting_phase(core,
                  handle,
                  lifetime.ticket(),
                  {1, 4, now + std::chrono::seconds(3)},
                  switch_true) == DyingAwaitingPhase::Awaiting);
        CHECK(core.record(handle)->last_step == now + std::chrono::seconds(3));
        CHECK(WindowDyingFrame::awaiting_phase(core,
                  handle,
                  lifetime.ticket(),
                  {1, 5, now + std::chrono::seconds(6)},
                  std::nullopt) == DyingAwaitingPhase::PresentationTimeout);
        {
            const auto before = core.record(handle)->last_step;
            const auto bump_revision = [&](MonitorId) {
                ++core.record(handle)->dying().close_revision;
                return true;
            };
            CHECK(WindowDyingFrame::awaiting_phase(core,
                      handle,
                      lifetime.ticket(),
                      {1, 6, now + std::chrono::seconds(9)},
                      bump_revision) == DyingAwaitingPhase::Stale);
            CHECK(core.record(handle)->last_step == before);
            const auto clear_awaiting = [&](MonitorId) {
                core.record(handle)->dying().awaiting_close_presentation = false;
                return true;
            };
            CHECK(WindowDyingFrame::awaiting_phase(core,
                      handle,
                      lifetime.ticket(),
                      {1, 7, now + std::chrono::seconds(9)},
                      clear_awaiting) == DyingAwaitingPhase::Stale);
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
            return frozen_facts(41);
        };
        const auto session_after_erase = [] { return true; };
        CHECK(WindowDyingFrame::revoked(reentrant,
            removed_handle,
            reentrant_lifetime.ticket(),
            {erase, facts_after_erase, session_after_erase}));
        CHECK(should_not_read_facts == 0);
    }
    {
        WindowAnimationCore core;
        CallbackLifetime lifetime;
        WindowAnimationCore::Record initial = owned_record({}, true);
        const auto handle = initial.handle;
        core.admit(std::move(initial));
        auto generation = DyingFrameGeneration{lifetime.ticket(), 3, 5};
        int geometries = 0, damages = 0;
        const auto advance_current = [&](std::uint64_t configure, std::uint64_t continuation) {
            return configure == 3 && continuation == 5;
        };
        const auto geometry = [&](const WindowAnimationCore::Record &, const DyingView &) {
            ++geometries;
            return true;
        };
        const auto damage = [&](WindowAnimationCore::Record &, const DyingView &) { ++damages; };
        const Frame next{.running = true, .bounds = {1, 2, 50, 40}};
        const auto stamp_time = Clock::now();
        const auto post = WindowDyingFrame::post_advance(
            core, handle, {next, stamp_time, generation}, {advance_current, geometry, damage});
        CHECK(post.kind == DyingPostAdvanceResult::Kind::Continue);
        CHECK(geometries == 1 && damages == 1);
        CHECK(core.record(handle)->dying().close_revision == 1);
        CHECK(core.record(handle)->dying().awaiting_close_presentation);
        CHECK(core.record(handle)->last_step == stamp_time);
        CHECK(WindowDyingFrame::terminal_phase({false, false, true, true, true, 41, 1}).kind ==
              DyingTerminalPhaseResult::Kind::Observe);
        CHECK(WindowDyingFrame::terminal_phase({false, false, true, false, false, 41, 1}).kind ==
              DyingTerminalPhaseResult::Kind::EndFrame);
        const auto revisions_current = [](const DyingFrameGeneration &) { return true; };
        CHECK(WindowDyingFrame::terminal_availability(true, generation, revisions_current) ==
              DyingTerminalAvailability::Available);
        CHECK(WindowDyingFrame::terminal_availability(false, generation, revisions_current) ==
              DyingTerminalAvailability::Unavailable);
        retire(core, handle);
    }
    {
        WindowAnimationCore core;
        CallbackLifetime lifetime;
        WindowAnimationCore::Record initial = owned_record({}, true);
        const auto handle = initial.handle;
        core.admit(std::move(initial));
        core.record(handle)->last_frame = 10;
        const auto generation = DyingFrameGeneration{lifetime.ticket(), 3, 5};
        bool approved = false;
        const auto make_terminal_facts = [&] {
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
        const auto close_facts = [&](std::uint64_t) -> std::optional<FadeoutFacts> {
            return facts;
        };
        const auto unlocked = [] { return true; };
        const auto no_switch = [](MonitorId) { return false; };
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
        auto terminal_facts = make_terminal_facts();
        terminal_facts.terminal_observation = true;
        const auto result = WindowDyingFrame::terminal_approval(core,
            handle,
            terminal_facts,
            {close_facts, unlocked, no_switch, geometry, approval, current});
        CHECK(result.outcome == DyingTerminalApprovalOutcome::Approved);
        CHECK(approved);
        approved = false;
        const auto erase_during_read = [&](std::uint64_t) -> std::optional<FadeoutFacts> {
            retire(core, handle);
            return facts;
        };
        const auto stale = WindowDyingFrame::terminal_approval(core,
            handle,
            terminal_facts,
            {erase_during_read, unlocked, no_switch, geometry, approval, current});
        CHECK(stale.outcome == DyingTerminalApprovalOutcome::Unavailable);
        CHECK(!approved);

        WindowAnimationCore superseded;
        WindowAnimationCore::Record replacement = owned_record({}, true);
        const auto replacement_handle = replacement.handle;
        superseded.admit(std::move(replacement));
        superseded.record(replacement_handle)->last_frame = 10;
        auto superseded_facts = DyingTerminalApprovalFacts{{1, 10, Clock::now()},
            41,
            superseded.record(replacement_handle)->dying().close_revision,
            false,
            true,
            false,
            {0, 0, 100, 80},
            {0, 0, 100, 80},
            9,
            generation};
        bool superseded_approval = false;
        const auto bumping_geometry = [&](const WindowAnimationCore::Record &, const DyingView &) {
            ++superseded.record(replacement_handle)->dying().close_revision;
            return true;
        };
        const auto no_approval = [&](Handle,
                                     const FadeoutFacts &,
                                     const FrameStamp &,
                                     const ContinuationObservationGeometry &) {
            superseded_approval = true;
        };
        const auto superseded_result = WindowDyingFrame::terminal_approval(superseded,
            replacement_handle,
            superseded_facts,
            {close_facts, unlocked, no_switch, bumping_geometry, no_approval, current});
        CHECK(superseded_result.outcome == DyingTerminalApprovalOutcome::Unavailable);
        CHECK(!superseded_approval);
        retire(superseded, replacement_handle);
    }
}
