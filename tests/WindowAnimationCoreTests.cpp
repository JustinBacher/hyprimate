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
        WindowAnimationCore::Record entry{.origin = 1,
            .monitor = 1,
            .workspace = 2,
            .last_frame = 7,
            .captured_scale = 1,
            .source_device = {0, 0, 100, 80},
            .current = {.running = true,
                .bounds = {0, 0, 100, 80},
                .owner_pending = true,
                .close_bridge_serial = 123},
            .handle = Handle{},
            .phase = WindowAnimationCore::DyingOwnedPhase{
                .state = WindowAnimationCore::DyingState{.fadeout = 42, .fadeout_info = frozen},
                .captured_alpha = 1},
            .window_lifecycle = true};
        const auto handle = entry.handle;
        retained.admit(std::move(entry));
        const auto *admitted = retained.record(handle);
        CHECK(admitted != nullptr);
        const auto bridge =
            admitted ? WindowAnimationCore::dying_view(*admitted).bridge : std::nullopt;
        CHECK(bridge.has_value());
        if (bridge) {
            enum class Reentry { None, Invalidate, Retire };
            Reentry reentry = Reentry::None;
            const auto geometry_supported =
                [&](const WindowAnimationCore::Record &, const DyingView &) {
                    if (reentry == Reentry::Invalidate) {
                        lifetimes.invalidate();
                    } else if (reentry == Reentry::Retire) {
                        retained.retire(handle, End::Interrupted, false,
                            [](const WindowAnimationCore::Record &, End) {});
                    }
                    return true;
                };
            const auto read_fadeout = [&](std::uint64_t) {
                return std::optional<FadeoutFacts>{frozen};
            };
            WindowAnimationCore::RetainedCloseReceiptHooks hooks{
                .revoked = +[](WindowAnimationCore::Record &) { return false; },
                .allowed_workspace = +[](MonitorId) { return true; },
                .geometry_supported = geometry_supported,
                .read_fadeout = read_fadeout};
            CHECK(retained.close_bridge_receipt_valid(handle, 42, *bridge, lifetimes.ticket(), hooks));
            reentry = Reentry::Invalidate;
            const auto invalidated_ticket = lifetimes.ticket();
            CHECK(!retained.close_bridge_receipt_valid(
                handle, 42, *bridge, invalidated_ticket, hooks));
            CHECK(retained.record(handle) != nullptr);
            reentry = Reentry::Retire;
            CHECK(!retained.close_bridge_receipt_valid(
                handle, 42, *bridge, lifetimes.ticket(), hooks));
            CHECK(retained.record(handle) == nullptr);
        }
        if (retained.record(handle)) {
            retained.retire(handle, End::Interrupted, false,
                [](const WindowAnimationCore::Record &, End) {});
        }
    }
    return g_failures == 0 ? 0 : 1;
}
