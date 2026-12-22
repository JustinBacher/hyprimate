#include <string>
#include <vector>

#include "Check.hpp"
#include "window/WindowCloseBind.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;

namespace {
    constexpr auto K_STYLE_VALUE = static_cast<config::Style>(1);
    constexpr WindowId K_WINDOW = 42;
    constexpr MonitorId K_MONITOR = 3;
    constexpr WorkspaceId K_WORKSPACE = 5;

    struct Fixture {
        PendingCloseBindFacts facts;
        bool pending = true;
        bool current = true;
        bool identity = true;
        bool output = true;
        bool partial = false;
        bool invalidate_on_identity = false;
        int report_calls = 0;
        int identity_calls = 0;
        int output_calls = 0;
        int partial_calls = 0;
        std::vector<std::string> calls;

        Fixture() {
            const auto now = Clock::now();
            Observation observation;
            observation.window = K_WINDOW;
            observation.monitor = K_MONITOR;
            observation.workspace = K_WORKSPACE;
            observation.scale = 1;
            facts.fadeout.now = now;
            facts.fadeout.fadeout = 77;
            facts.fadeout.monitor = K_MONITOR;
            facts.fadeout.workspace = K_WORKSPACE;
            facts.fadeout.workspace_bound = true;
            facts.fadeout.native_box = {0, 0, 100, 80};
            facts.fadeout.image_size = {100, 80};
            facts.fadeout.scale = 1;
            facts.fadeout.alive = true;
            facts.fadeout.image_available = true;
            facts.fadeout.alpha = 1;
            facts.observation = observation;
            facts.origin = K_WINDOW;
            facts.handle = {.style = K_STYLE_VALUE, .index = 2, .generation = 9};
            facts.monitor = K_MONITOR;
            facts.workspace = K_WORKSPACE;
            facts.since = now;
            facts.source_device = {10, 10, 30, 20};
            facts.captured_scale = 1;
            facts.blur_allowed = true;
        }

        PendingCloseBindPlan validate() {
            const auto stillPending = [&] {
                calls.emplace_back("pending");
                return pending;
            };
            const auto factsCurrent = [&] {
                calls.emplace_back("current");
                return current;
            };
            const auto report = [&] {
                ++report_calls;
                calls.emplace_back("report");
            };
            const auto identityAllowed = [&] {
                ++identity_calls;
                calls.emplace_back("identity");
                if (invalidate_on_identity) current = false;
                return identity;
            };
            const auto outputMatches = [&] {
                ++output_calls;
                calls.emplace_back("output");
                return output;
            };
            const auto acceptsPartial = [&] {
                ++partial_calls;
                calls.emplace_back("partial");
                return partial;
            };
            const PendingCloseBindHooks hooks{
                stillPending, factsCurrent, report, identityAllowed, outputMatches, acceptsPartial};
            return WindowCloseBind::validate(facts, hooks);
        }
    };

    WindowAnimationCore::PendingCapturePhase pending_phase() {
        WindowAnimationCore::CloseState close;
        close.public_close_only = true;
        close.native_close_blur = true;
        close.recenter_close = true;
        return {.close = close,
            .since = Clock::now(),
            .target = WindowAnimationCore::CaptureTarget::Owned,
            .rollback_fadeout = 77};
    }

    void admit_dying(
        WindowAnimationCore &core, Handle handle, bool running, bool owner_pending = false) {
        auto pending = pending_phase();
        FadeoutFacts fadeout;
        fadeout.fadeout = 77;
        WindowAnimationCore::DyingState dying{.close = std::move(pending.close),
            .FADEOUT = 77,
            .fadeout_info = fadeout,
            .close_revision = 4};
        WindowAnimationCore::Record record{.ORIGIN = K_WINDOW,
            .monitor = K_MONITOR,
            .workspace = K_WORKSPACE,
            .IDENTITY_HANDLE = handle,
            .phase = WindowAnimationCore::DyingOwnedPhase{
                .state = std::move(dying), .captured_alpha = 1, .blank_open = false}};
        record.window_lifecycle = true;
        record.current.running = running;
        record.current.owner_pending = owner_pending;
        core.admit(std::move(record));
    }

    void retire(WindowAnimationCore &core, Handle handle) {
        core.retire(handle, End::Interrupted, false, [](const auto &, End) {});
    }
}  // namespace

int main() {
    {
        Fixture fixture;
        fixture.facts.public_close_only = true;
        fixture.facts.requires_posed_blur = true;
        fixture.facts.blur_allowed = false;
        fixture.facts.observation->no_screen_share = true;
        fixture.facts.fadeout.no_screen_share = true;
        const auto plan = fixture.validate();
        CHECK(!plan.proceed);
        CHECK(plan.reason == PendingCloseBindPlan::Reason::Facts);
        CHECK(fixture.report_calls == 1);
        CHECK(fixture.identity_calls == 0);
    }
    {
        Fixture fixture;
        fixture.facts.public_close_only = true;
        fixture.current = false;
        const auto plan = fixture.validate();
        CHECK(!plan.proceed);
        CHECK(plan.reason == PendingCloseBindPlan::Reason::Stale);
        CHECK(fixture.identity_calls == 0);
        CHECK(fixture.output_calls == 0);
        CHECK(fixture.partial_calls == 0);
    }
    {
        Fixture fixture;
        fixture.facts.public_close_only = true;
        fixture.identity = false;
        const auto plan = fixture.validate();
        CHECK(!plan.proceed);
        CHECK(plan.reason == PendingCloseBindPlan::Reason::Facts);
        CHECK(fixture.identity_calls == 1);
        CHECK(fixture.output_calls == 0);
    }
    {
        Fixture fixture;
        fixture.facts.recenter = RetainedCloseRecenter::Required;
        fixture.output = false;
        const auto plan = fixture.validate();
        CHECK(!plan.proceed);
        CHECK(plan.reason == PendingCloseBindPlan::Reason::RecenterRequired);
        CHECK(fixture.output_calls == 1);
        CHECK(fixture.partial_calls == 0);
    }
    {
        Fixture fixture;
        fixture.facts.recenter = RetainedCloseRecenter::Optional;
        const auto plan = fixture.validate();
        CHECK(plan.proceed);
        CHECK(plan.centered_close);
    }
    {
        Fixture fixture;
        fixture.facts.lifecycle = true;
        fixture.facts.source_device = {-5, 10, 30, 20};
        fixture.partial = true;
        const auto plan = fixture.validate();
        CHECK(plan.proceed);
        CHECK(fixture.partial_calls == 1);
    }
    {
        Fixture fixture;
        fixture.facts.lifecycle = true;
        fixture.facts.source_device = {-5, 10, 30, 20};
        const auto plan = fixture.validate();
        CHECK(!plan.proceed);
        CHECK(plan.reason == PendingCloseBindPlan::Reason::LifecycleCrop);
    }
    {
        Fixture fixture;
        fixture.facts.public_close_only = true;
        fixture.invalidate_on_identity = true;
        const auto plan = fixture.validate();
        CHECK(!plan.proceed);
        CHECK(plan.reason == PendingCloseBindPlan::Reason::Stale);
        CHECK(!fixture.calls.empty() && fixture.calls.back() == "current");
    }

    {
        WindowAnimationCore core;
        const CallbackLifetime lifetime;
        const Handle handle{.style = K_STYLE_VALUE, .index = 4, .generation = 3};
        admit_dying(core, handle, true);
        const auto view = WindowAnimationCore::dying_view(*core.record(handle));
        bool geometry_called = false;
        const auto allowed = [&](const WindowAnimationCore::Record &, const DyingView &) {
            geometry_called = true;
            return false;
        };
        const auto result = WindowCloseBind::rollback_if_geometry_rejected(
            core, handle, lifetime.ticket(), 77, view, pending_phase(), allowed);
        CHECK(result == WindowCloseBind::GeometryRollback::RolledBack);
        CHECK(geometry_called);
        CHECK(core.record(handle) && core.record(handle)->is_pending());
        CHECK(core.record(handle)->pending().rollback_fadeout == 77);
        CHECK(core.record(handle)->closing().native_close_blur);
        CHECK(core.record(handle)->closing().recenter_close);
        retire(core, handle);
    }
    {
        WindowAnimationCore core;
        const CallbackLifetime lifetime;
        const Handle handle{.style = K_STYLE_VALUE, .index = 5, .generation = 6};
        admit_dying(core, handle, true);
        const auto view = WindowAnimationCore::dying_view(*core.record(handle));
        const auto allowed = [](const WindowAnimationCore::Record &, const DyingView &) {
            return true;
        };
        const auto result = WindowCloseBind::rollback_if_geometry_rejected(
            core, handle, lifetime.ticket(), 77, view, pending_phase(), allowed);
        CHECK(result == WindowCloseBind::GeometryRollback::Accepted);
        CHECK(core.record(handle) && core.record(handle)->is_dying());
        retire(core, handle);
    }
    {
        WindowAnimationCore core;
        CallbackLifetime lifetime;
        const Handle handle{.style = K_STYLE_VALUE, .index = 6, .generation = 2};
        admit_dying(core, handle, true);
        const auto ticket = lifetime.ticket();
        lifetime.invalidate();
        bool geometry_called = false;
        const auto allowed = [&](const WindowAnimationCore::Record &, const DyingView &) {
            geometry_called = true;
            return false;
        };
        const auto result = WindowCloseBind::rollback_if_geometry_rejected(
            core, handle, ticket, 77, std::nullopt, pending_phase(), allowed);
        CHECK(result == WindowCloseBind::GeometryRollback::Stale);
        CHECK(!geometry_called);
        CHECK(core.record(handle) && core.record(handle)->is_dying());
        retire(core, handle);
    }
    {
        WindowAnimationCore core;
        const CallbackLifetime lifetime;
        const Handle handle{.style = K_STYLE_VALUE, .index = 7, .generation = 1};
        admit_dying(core, handle, false);
        bool geometry_called = false;
        const auto allowed = [&](const WindowAnimationCore::Record &, const DyingView &) {
            geometry_called = true;
            return false;
        };
        const auto result = WindowCloseBind::rollback_if_geometry_rejected(
            core, handle, lifetime.ticket(), 77, std::nullopt, pending_phase(), allowed);
        CHECK(result == WindowCloseBind::GeometryRollback::Accepted);
        CHECK(!geometry_called);
        CHECK(core.record(handle) && core.record(handle)->is_dying());
        retire(core, handle);
    }
    {
        WindowAnimationCore core;
        CallbackLifetime lifetime;
        const Handle handle{.style = K_STYLE_VALUE, .index = 8, .generation = 2};
        admit_dying(core, handle, true);
        const auto ticket = lifetime.ticket();
        const auto allowed = [&](const WindowAnimationCore::Record &, const DyingView &) {
            lifetime.invalidate();
            return false;
        };
        const auto view = WindowAnimationCore::dying_view(*core.record(handle));
        const auto result = WindowCloseBind::rollback_if_geometry_rejected(
            core, handle, ticket, 77, view, pending_phase(), allowed);
        CHECK(result == WindowCloseBind::GeometryRollback::Stale);
        CHECK(core.record(handle) && core.record(handle)->is_dying());
        retire(core, handle);
    }
    {
        WindowAnimationCore core;
        const CallbackLifetime lifetime;
        const Handle handle{.style = K_STYLE_VALUE, .index = 9, .generation = 2};
        admit_dying(core, handle, true);
        const auto ticket = lifetime.ticket();
        const auto view = WindowAnimationCore::dying_view(*core.record(handle));
        const auto allowed = [](const WindowAnimationCore::Record &record, const DyingView &) {
            ++const_cast<WindowAnimationCore::Record &>(record).last_frame;
            return false;
        };
        const auto result = WindowCloseBind::rollback_if_geometry_rejected(
            core, handle, ticket, 77, view, pending_phase(), allowed);
        CHECK(result == WindowCloseBind::GeometryRollback::Stale);
        CHECK(core.record(handle) && core.record(handle)->is_dying());
        CHECK(core.record(handle)->last_frame == 1);
        retire(core, handle);
    }
    return g_failures == 0 ? 0 : 1;
}
