#include <stdexcept>

#include "Check.hpp"
#include "workspace/WorkspaceCaptureActivity.hpp"

namespace {
    struct Frame {};
    struct Entry {
        bool capture_failed = false;
        bool wallpaper_captured = false;
        std::size_t floating_used = 0;
    };

    void nested_and_preview_scopes() {
        hyprimate::workspace::CaptureActivity<Entry, int, Frame> activity;
        Entry entry;
        Entry inner_entry;
        Frame first, second;
        {
            auto outer = activity.enter(entry, 1, &first);
            CHECK(activity.busy());
            CHECK(activity.depth() == 1);
            CHECK(activity.entry() == &entry);
            CHECK(activity.active_frame() == &first);
            outer.fail();
            CHECK(entry.capture_failed);
            CHECK(!entry.wallpaper_captured);
            {
                auto inner = activity.enter(inner_entry, 2, &second);
                CHECK(activity.depth() == 2);
                CHECK(activity.entry() == &inner_entry);
                CHECK(activity.active_frame() == &second);
                CHECK(activity.wallpaper() == 2);
                inner.mark_wallpaper_captured();
                CHECK(inner_entry.wallpaper_captured);
                CHECK(!inner_entry.capture_failed);
                CHECK(entry.capture_failed);
                CHECK(!entry.wallpaper_captured);
            }
            CHECK(activity.wallpaper() == 1);
            CHECK(activity.entry() == &entry);
            CHECK(activity.active_frame() == &first);
            CHECK(entry.capture_failed);
            CHECK(!entry.wallpaper_captured);
            CHECK(inner_entry.wallpaper_captured);
            CHECK(!inner_entry.capture_failed);
        }
        CHECK(!activity.busy());
        CHECK(activity.entry() == nullptr);
        CHECK(entry.capture_failed);
        CHECK(!entry.wallpaper_captured);
        CHECK(activity.active_frame() == nullptr);
        CHECK(inner_entry.wallpaper_captured);
        CHECK(!inner_entry.capture_failed);
        {
            const auto preview = activity.preview_depth();
            CHECK(activity.busy());
            CHECK(activity.entry() == nullptr);
            CHECK(!activity.active_entry());
            CHECK(activity.active_frame() == nullptr);
            CHECK(!activity.fail_active());
            CHECK(!activity.mark_wallpaper_captured_active());
            CHECK(!activity.take_floating_slot().has_value());
        }
        CHECK(!activity.busy());
    }

    void exception_unwind_and_lease() {
        hyprimate::workspace::CaptureActivity<Entry, int, Frame> activity;
        Entry entry;
        Frame frame;
        try {
            const auto lease = activity.lease();
            CHECK(activity.leased());
            const auto scope = activity.enter(entry, 4, &frame);
            CHECK(activity.fail_active());
            CHECK(activity.mark_wallpaper_captured_active());
            CHECK(activity.take_floating_slot() == 0);
            CHECK(activity.take_floating_slot() == 1);
            throw std::runtime_error("unwind");
        } catch (const std::runtime_error &) {
        }
        CHECK(!activity.leased());
        CHECK(!activity.busy());
        CHECK(activity.entry() == nullptr);
        CHECK(entry.capture_failed);
        CHECK(entry.wallpaper_captured);
        CHECK(entry.floating_used == 2);
    }

    void invalidation_does_not_resurrect_state() {
        hyprimate::workspace::CaptureActivity<Entry, int, Frame> activity;
        Entry entry;
        {
            const auto scope = activity.enter(entry, 9);
            CHECK(activity.active_entry());
            activity.invalidate();
            CHECK(activity.busy());
            CHECK(activity.depth() == 1);
            CHECK(activity.entry() == nullptr);
            CHECK(!activity.active_entry());
            CHECK(activity.active_frame() == nullptr);
            CHECK(activity.wallpaper() == 0);
            CHECK(!activity.fail_active());
        }
        CHECK(!activity.busy());
        CHECK(activity.depth() == 0);
        CHECK(activity.entry() == nullptr);
        CHECK(!activity.active_entry());
        CHECK(activity.active_frame() == nullptr);
        CHECK(activity.wallpaper() == 0);
        CHECK(!activity.leased());

        {
            hyprimate::workspace::CaptureActivity<Entry, int, Frame> nested_activity;
            Entry nested_entry;
            {
                const auto outer = nested_activity.enter(nested_entry, 9);
                CHECK(nested_activity.depth() == 1);
                {
                    const auto inner = nested_activity.enter(nested_entry, 10);
                    const auto lease = nested_activity.lease();
                    CHECK(nested_activity.depth() == 2);
                    CHECK(nested_activity.leased());
                    CHECK(nested_activity.entry() == &nested_entry);
                    CHECK(nested_activity.wallpaper() == 10);
                    nested_activity.invalidate();
                    CHECK(nested_activity.busy());
                    CHECK(nested_activity.depth() == 2);
                    CHECK(nested_activity.leased());
                    CHECK(nested_activity.entry() == nullptr);
                    CHECK(!nested_activity.active_entry());
                    CHECK(nested_activity.active_frame() == nullptr);
                    CHECK(nested_activity.wallpaper() == 0);
                    CHECK(!nested_activity.fail_active());
                    // Do not dereference nested_entry after invalidation.
                }
                // Exiting the inner enter and lease must not restore the outer entry,
                // but the outer scope is still live.
                CHECK(nested_activity.busy());
                CHECK(nested_activity.depth() == 1);
                CHECK(!nested_activity.leased());
                CHECK(nested_activity.entry() == nullptr);
                CHECK(nested_activity.wallpaper() == 0);
                CHECK(!nested_activity.active_entry());
                CHECK(nested_activity.active_frame() == nullptr);
                CHECK(!nested_activity.fail_active());
            }
            CHECK(!nested_activity.busy());
            CHECK(nested_activity.depth() == 0);
            CHECK(!nested_activity.leased());
            CHECK(nested_activity.entry() == nullptr);
            CHECK(!nested_activity.active_entry());
            CHECK(nested_activity.active_frame() == nullptr);
            CHECK(nested_activity.wallpaper() == 0);
            CHECK(!nested_activity.fail_active());
        }
    }
}  // namespace

int main() {
    nested_and_preview_scopes();
    exception_unwind_and_lease();
    invalidation_does_not_resurrect_state();
    return g_failures == 0 ? 0 : 1;
}
