#include <cstddef>
#include <optional>
#include <utility>

#include "Check.hpp"
#include "window/WindowAnimationCore.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;

int main() {
    WindowAnimationCore core;
    CHECK(core.screen_frame_count() == 0);
    CHECK(!core.screen_frame_seen(1, 10));
    CHECK(!core.screen_frame_seen(2, 20));
    CHECK(!core.screen_frame_seen(3, 30));
    CHECK(core.screen_frame_count() == 3);
    CHECK(core.screen_monitor_at(0) == 1);
    CHECK(core.screen_monitor_at(1) == 2);
    CHECK(core.screen_monitor_at(2) == 3);
    CHECK(core.screen_frame_seen(2, 20));
    CHECK(core.screen_frame_count() == 3);
    CHECK(!core.screen_frame_seen(2, 21));
    CHECK(core.screen_monitor_at(1) == 2);
    CHECK(core.screen_active([](MonitorId monitor) { return monitor == 3; }));
    CHECK(!core.screen_active([](MonitorId monitor) { return monitor == 9; }));
    core.clear_screen_frame(2);
    CHECK(core.screen_frame_count() == 2);
    CHECK(core.screen_monitor_at(0) == 1);
    CHECK(core.screen_monitor_at(1) == 3);
    CHECK(!core.screen_frame_seen(2, 40));
    CHECK(core.screen_frame_count() == 3);
    CHECK(core.screen_monitor_at(2) == 2);
    core.clear_screen_frames();
    CHECK(core.screen_frame_count() == 0);
    CHECK(!core.screen_active([](MonitorId) { return true; }));
    {
        WindowAnimationCore draws;
        CallbackLifetime lifetime;
        constexpr Handle first{.index = 1};
        constexpr Handle other{.index = 2};
        struct Context {
            WindowAnimationCore &draws;
            std::optional<Handle> released;
            unsigned releases = 0;
        } context{draws, std::nullopt};
        const WindowAnimationCore::DrawCleanup cleanup{&context,
            [](void *self, Handle handle, End reason, const CallbackLifetime::Ticket &ticket) {
                auto &context = *static_cast<Context *>(self);
                CHECK(reason == End::Interrupted);
                CHECK(ticket.alive() && !ticket.valid());
                // Cleanup happens after unlinking the oldest lease. Reentry must
                // not be able to defer disposal against that popped operation.
                CHECK(!context.draws.defer_draw_retirement(handle, reason));
                context.released = handle;
                ++context.releases;
            }};
        {
            const auto outer = draws.borrow_draw(first, lifetime.ticket(), cleanup);
            {
                const auto unrelated = draws.borrow_draw(other, lifetime.ticket(), cleanup);
                const auto inner = draws.borrow_draw(first, lifetime.ticket(), cleanup);
                CHECK(draws.defer_draw_retirement(first, End::Interrupted));
                lifetime.invalidate();
            }
            CHECK(context.releases == 0);
        }
        CHECK(context.releases == 1 && context.released == first);
    }
    {
        // A borrowed bridge hook that invalidates the callback ticket or retires the
        // owner after the receipt has matched must fail closed, never accept stale.
        WindowAnimationCore retained;
        CallbackLifetime lifetimes;
        const FadeoutFacts frozen{.fadeout = 42,
            .monitor = 1,
            .workspace = 2,
            .workspace_bound = true,
            .native_box = {0, 0, 100, 80},
            .image_size = {100, 80},
            .scale = 1,
            .alive = true,
            .image_available = true};
        WindowAnimationCore::Record entry{.ORIGIN = 1,
            .monitor = 1,
            .workspace = 2,
            .last_frame = 7,
            .captured_scale = 1,
            .source_device = {0, 0, 100, 80},
            .current = {.running = true,
                .bounds = {0, 0, 100, 80},
                .owner_pending = true,
                .close_bridge_serial = 123},
            .IDENTITY_HANDLE = Handle{},
            .phase =
                WindowAnimationCore::DyingOwnedPhase{
                    .state = WindowAnimationCore::DyingState{.FADEOUT = 42, .fadeout_info = frozen},
                    .captured_alpha = 1},
            .window_lifecycle = true};
        const auto handle = entry.IDENTITY_HANDLE;
        retained.admit(std::move(entry));
        const auto *admitted = retained.record(handle);
        CHECK(admitted != nullptr);
        const auto bridge =
            admitted ? WindowAnimationCore::dying_view(*admitted).bridge : std::nullopt;
        CHECK(bridge.has_value());
        if (bridge) {
            enum class Reentry { None, Invalidate, Retire };
            Reentry reentry = Reentry::None;
            const auto geometrySupported = [&](const WindowAnimationCore::Record &,
                                               const DyingView &) {
                if (reentry == Reentry::Invalidate) {
                    lifetimes.invalidate();
                } else if (reentry == Reentry::Retire) {
                    retained.retire(handle,
                        End::Interrupted,
                        false,
                        [](const WindowAnimationCore::Record &, End) {});
                }
                return true;
            };
            const auto readFadeout = [&](std::uint64_t) {
                return std::optional<FadeoutFacts>{frozen};
            };
            const WindowAnimationCore::RetainedCloseReceiptHooks hooks{
                .revoked = +[](WindowAnimationCore::Record &) { return false; },
                .allowed_workspace = +[](MonitorId) { return true; },
                .geometry_supported = geometrySupported,
                .read_fadeout = readFadeout};
            CHECK(retained.close_bridge_receipt_valid(
                handle, 42, *bridge, lifetimes.ticket(), hooks));
            reentry = Reentry::Invalidate;
            const auto invalidatedTicket = lifetimes.ticket();
            CHECK(!retained.close_bridge_receipt_valid(
                handle, 42, *bridge, invalidatedTicket, hooks));
            CHECK(retained.record(handle) != nullptr);
            reentry = Reentry::Retire;
            CHECK(!retained.close_bridge_receipt_valid(
                handle, 42, *bridge, lifetimes.ticket(), hooks));
            CHECK(retained.record(handle) == nullptr);
        }
        if (retained.record(handle)) {
            retained.retire(
                handle, End::Interrupted, false, [](const WindowAnimationCore::Record &, End) {});
        }
    }
    return g_failures == 0 ? 0 : 1;
}
