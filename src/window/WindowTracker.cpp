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
        // A drag across a shared edge changes both output and workspace IDs but
        // stays continuous in global coordinates. Ordinary workspace transfers
        // rebaseline.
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
                !dragged_across(previous, current))) {
            return std::nullopt;
        }
        const auto oldOffset = workspace_movement ? previous.workspace_offset : Vec2{};
        const auto newOffset = workspace_movement ? current.workspace_offset : Vec2{};
        const auto oldBody = translated(previous.body, oldOffset);
        const auto newBody = translated(current.body, newOffset);
        const auto oldCapture = translated(previous.capture, oldOffset);
        const auto newCapture = translated(current.capture, newOffset);
        if (!is_usable(oldBody) || !is_usable(newBody) || !is_usable(oldCapture) ||
            !is_usable(newCapture)) {
            return std::nullopt;
        }
        const bool moved = oldBody.x != newBody.x || oldBody.y != newBody.y;
        const bool resizedValue = oldBody.w != newBody.w || oldBody.h != newBody.h;
        const bool captureChanged = !same_box(oldCapture, newCapture);
        const double largest =
            std::max({previous.body.w, previous.body.h, current.body.w, current.body.h});
        // A wallpaper sweep is clipped to the output, not extrapolated as window velocity.
        // All other styles rebaseline teleports; workspace slides can be arbitrarily large.
        if ((!sweep_large_moves && std::hypot(current.body.x - previous.body.x,
                                       current.body.y - previous.body.y) > 1.5 * largest) ||
            (!moved && !resizedValue && !captureChanged)) {
            return std::nullopt;
        }
        return Motion{.from_body = oldBody,
            .from_capture = oldCapture,
            .body = newBody,
            .capture = newCapture,
            .translated = moved,
            .resized = resizedValue,
            .capture_changed = captureChanged,
            .layout_animated = current.layout_animated,
            .workspace_moving = workspace_movement && current.workspace_moving,
            .workspace_shifted = oldOffset.x != newOffset.x || oldOffset.y != newOffset.y};
    }
}  // namespace hyprimate::animation
