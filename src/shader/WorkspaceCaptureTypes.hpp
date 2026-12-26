#pragma once

#include <cstddef>

namespace hyprimate::shader {
    enum class WorkspaceCaptureProfile { Legacy, Composite, WindowCoverage, SceneStack };
    enum class WorkspaceCaptureTiming { Configured, Native };
    enum class WorkspaceScene { None, ItemCards };
    struct WorkspaceCaptureOptions {
        WorkspaceCaptureProfile profile = WorkspaceCaptureProfile::Legacy;
        WorkspaceCaptureTiming timing = WorkspaceCaptureTiming::Configured;
        double live_boundary = 1.0;
        bool live_layers = false;
        WorkspaceScene scene = WorkspaceScene::None;
        bool operator==(const WorkspaceCaptureOptions &) const = default;
    };
    enum class WorkspaceView {
        Composite,
        BeforeWindows,
        AfterWindows,
        AfterShell,
        Wallpaper,
        Count
    };
    inline constexpr std::size_t WORKSPACE_VIEW_PLANES =
        static_cast<std::size_t>(WorkspaceView::Count);
    inline constexpr std::size_t WORKSPACE_CURRENT_VIEW_COUNT = 2 * WORKSPACE_VIEW_PLANES;
    inline constexpr std::size_t WORKSPACE_VIEW_COUNT = 2 * WORKSPACE_CURRENT_VIEW_COUNT;
    static_assert(WORKSPACE_VIEW_COUNT <= 32);  // Prepared program and live lease masks.

    constexpr std::size_t workspace_view_index(
        bool destination, WorkspaceView view, bool previous = false) noexcept {
        return (previous ? WORKSPACE_CURRENT_VIEW_COUNT : 0) +
               (destination ? WORKSPACE_VIEW_PLANES : 0) + static_cast<std::size_t>(view);
    }

    constexpr bool workspace_view_allowed(
        WorkspaceCaptureProfile profile, std::size_t index) noexcept {
        if (index >= WORKSPACE_VIEW_COUNT) return false;
        const auto plane = static_cast<WorkspaceView>(index % WORKSPACE_VIEW_PLANES);
        if (profile == WorkspaceCaptureProfile::SceneStack)
            return plane != WorkspaceView::Composite;
        if (index >= WORKSPACE_CURRENT_VIEW_COUNT) return false;
        if (profile == WorkspaceCaptureProfile::Composite) return plane == WorkspaceView::Composite;
        return profile == WorkspaceCaptureProfile::WindowCoverage &&
               plane >= WorkspaceView::BeforeWindows && plane <= WorkspaceView::AfterShell;
    }
}  // namespace hyprimate::shader
