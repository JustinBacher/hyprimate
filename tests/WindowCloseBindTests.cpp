#include <string>
#include <vector>

#include "Check.hpp"
#include "window/WindowCloseBind.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;

namespace {
    constexpr auto kStyle = static_cast<config::Style>(1);
    constexpr WindowId kWindow = 42;
    constexpr MonitorId kMonitor = 3;
    constexpr WorkspaceId kWorkspace = 5;

    struct Fixture {
        PendingCloseBindFacts facts;
        bool pending = true;
        bool current = true;
        bool identity = true;
        bool output = true;
        bool partial = false;
        bool crop = true;
        bool invalidate_on_crop = false;
        int report_calls = 0;
        int identity_calls = 0;
        int output_calls = 0;
        int partial_calls = 0;
        int crop_calls = 0;
        std::vector<std::string> calls;

        Fixture() {
            const auto now = Clock::now();
            Observation observation;
            observation.window = kWindow;
            observation.monitor = kMonitor;
            observation.workspace = kWorkspace;
            observation.scale = 1;
            facts.fadeout.now = now;
            facts.fadeout.fadeout = 77;
            facts.fadeout.monitor = kMonitor;
            facts.fadeout.workspace = kWorkspace;
            facts.fadeout.workspace_bound = true;
            facts.fadeout.native_box = {0, 0, 100, 80};
            facts.fadeout.image_size = {100, 80};
            facts.fadeout.scale = 1;
            facts.fadeout.alive = true;
            facts.fadeout.image_available = true;
            facts.fadeout.alpha = 1;
            facts.observation = observation;
            facts.origin = kWindow;
            facts.handle = {.style = kStyle, .index = 2, .generation = 9};
            facts.monitor = kMonitor;
            facts.workspace = kWorkspace;
            facts.since = now;
            facts.source_device = {10, 10, 30, 20};
            facts.captured_scale = 1;
            facts.blur_allowed = true;
        }

        PendingCloseBindPlan validate() {
            const auto still_pending = [&] {
                calls.emplace_back("pending");
                return pending;
            };
            const auto facts_current = [&] {
                calls.emplace_back("current");
                return current;
            };
            const auto report = [&] {
                ++report_calls;
                calls.emplace_back("report");
            };
            const auto identity_allowed = [&] {
                ++identity_calls;
                calls.emplace_back("identity");
                return identity;
            };
            const auto output_matches = [&] {
                ++output_calls;
                calls.emplace_back("output");
                return output;
            };
            const auto accepts_partial = [&] {
                ++partial_calls;
                calls.emplace_back("partial");
                return partial;
            };
            const auto accepts_crop = [&](const Box &, const Box &, double) {
                ++crop_calls;
                calls.emplace_back("crop");
                if (invalidate_on_crop) current = false;
                return crop;
            };
            const PendingCloseBindHooks hooks{still_pending,
                facts_current,
                report,
                identity_allowed,
                output_matches,
                accepts_partial,
                accepts_crop};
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
            .fadeout = 77,
            .fadeout_info = fadeout,
            .close_revision = 4};
        WindowAnimationCore::Record record{.origin = kWindow,
            .monitor = kMonitor,
            .workspace = kWorkspace,
            .handle = handle,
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
        CHECK(fixture.crop_calls == 0);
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
        fixture.facts.initialize_close = true;
        fixture.facts.initialize_style = true;
        fixture.crop = false;
        const auto plan = fixture.validate();
        CHECK(!plan.proceed);
        CHECK(plan.reason == PendingCloseBindPlan::Reason::StyleCrop);
        CHECK(fixture.crop_calls == 1);
    }
    {
        Fixture fixture;
        fixture.facts.public_close_only = true;
        fixture.facts.initialize_close = true;
        fixture.facts.initialize_style = true;
        fixture.crop = false;
        fixture.invalidate_on_crop = true;
        const auto plan = fixture.validate();
        CHECK(!plan.proceed);
        CHECK(plan.reason == PendingCloseBindPlan::Reason::Stale);
        CHECK(!fixture.calls.empty() && fixture.calls.back() == "current");
    }

    {
        WindowAnimationCore core;
        CallbackLifetime lifetime;
        const Handle handle{.style = kStyle, .index = 4, .generation = 3};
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
        CallbackLifetime lifetime;
        const Handle handle{.style = kStyle, .index = 5, .generation = 6};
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
        const Handle handle{.style = kStyle, .index = 6, .generation = 2};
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
        CallbackLifetime lifetime;
        const Handle handle{.style = kStyle, .index = 7, .generation = 1};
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
        const Handle handle{.style = kStyle, .index = 8, .generation = 2};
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
        CallbackLifetime lifetime;
        const Handle handle{.style = kStyle, .index = 9, .generation = 2};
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
