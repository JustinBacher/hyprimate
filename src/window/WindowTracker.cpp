#include <algorithm>
#include <cmath>

#include "WindowTracker.hpp"

namespace hyprimate::animation {
    namespace {
        Box translated(Box box, Vec2 offset) noexcept {
            box.x += offset.x;
            box.y += offset.y;
            return box;
        }
        // A drag across a shared edge changes both output and workspace IDs.
        // Only the wallpaper-sweep backend consumes that global displacement;
        // ordinary workspace transfers and velocity-based effects rebaseline.
        bool dragged_across(const Observation &from, const Observation &to) noexcept {
            const auto &a = from.screen;
            const auto &b = to.screen;
            if (!from.monitor || !to.monitor || from.monitor == to.monitor ||
                !(to.held || to.resize_held) || !from.mapped || !to.mapped || from.hidden ||
                to.hidden || from.no_screen_share || to.no_screen_share ||
                !from.workspace_visible || !to.workspace_visible || from.workspace_moving ||
                to.workspace_moving || from.pinned != to.pinned || !is_usable(a) || !is_usable(b) ||
                !a.has_finite_edges() || !b.has_finite_edges() || !a.overlaps(from.capture) ||
                !b.overlaps(to.capture))
                return false;
            return ((a.right() == b.x || b.right() == a.x) && a.y < b.bottom() &&
                       b.y < a.bottom()) ||
                   ((a.bottom() == b.y || b.bottom() == a.y) && a.x < b.right() && b.x < a.right());
        }
        bool same_box(const Box &first, const Box &second) noexcept {
            return first.x == second.x && first.y == second.y && first.w == second.w &&
                   first.h == second.h;
        }
    }  // namespace

    std::optional<Motion> observe_motion(const Observation &previous,
        const Observation &current,
        bool previous_workspace_movement,
        bool workspace_movement,
        bool sweep_large_moves) noexcept {
        if (previous_workspace_movement != workspace_movement ||
            ((previous.monitor != current.monitor || previous.workspace != current.workspace) &&
                !(sweep_large_moves && dragged_across(previous, current)))) {
            return std::nullopt;
        }
        const auto OLD_OFFSET = workspace_movement ? previous.workspace_offset : Vec2{};
        const auto NEW_OFFSET = workspace_movement ? current.workspace_offset : Vec2{};
        const auto OLD_BODY = translated(previous.body, OLD_OFFSET);
        const auto NEW_BODY = translated(current.body, NEW_OFFSET);
        const auto OLD_CAPTURE = translated(previous.capture, OLD_OFFSET);
        const auto NEW_CAPTURE = translated(current.capture, NEW_OFFSET);
        if (!is_usable(OLD_BODY) || !is_usable(NEW_BODY) || !is_usable(OLD_CAPTURE) ||
            !is_usable(NEW_CAPTURE)) {
            return std::nullopt;
        }
        const bool MOVED = OLD_BODY.x != NEW_BODY.x || OLD_BODY.y != NEW_BODY.y;
        const bool RESIZED = OLD_BODY.w != NEW_BODY.w || OLD_BODY.h != NEW_BODY.h;
        const bool CAPTURE_CHANGED = !same_box(OLD_CAPTURE, NEW_CAPTURE);
        const double LARGEST =
            std::max({previous.body.w, previous.body.h, current.body.w, current.body.h});
        // A wallpaper sweep is clipped to the output, not extrapolated as window velocity.
        // All other styles rebaseline teleports; workspace slides can be arbitrarily large.
        if ((!sweep_large_moves && std::hypot(current.body.x - previous.body.x,
                                       current.body.y - previous.body.y) > 1.5 * LARGEST) ||
            (!MOVED && !RESIZED && !CAPTURE_CHANGED)) {
            return std::nullopt;
        }
        return Motion{.from_body = OLD_BODY,
            .from_capture = OLD_CAPTURE,
            .body = NEW_BODY,
            .capture = NEW_CAPTURE,
            .translated = MOVED,
            .resized = RESIZED,
            .capture_changed = CAPTURE_CHANGED,
            .layout_animated = current.layout_animated,
            .workspace_moving = workspace_movement && current.workspace_moving,
            .workspace_shifted = OLD_OFFSET.x != NEW_OFFSET.x || OLD_OFFSET.y != NEW_OFFSET.y};
    }
}  // namespace hyprimate::animation
