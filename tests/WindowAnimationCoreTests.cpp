#include <cstddef>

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
    return g_failures == 0 ? 0 : 1;
}
