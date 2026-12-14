#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "compositors/hyprland/workspace/WorkspaceFrame.hpp"
#include "compositors/hyprland/workspace/WorkspaceNativeTiming.hpp"
#include "config_settings_generated.hpp"

namespace hyprimate::workspace {
    struct LavaStyle {
        static constexpr config::WorkspaceStyle KIND = config::WorkspaceStyle::Lava;
        static constexpr std::string_view NAME = "lava";
        static constexpr bool USES_WALLPAPER = false;  // Unified mode uses complete scene RGB.
        static constexpr bool LAYERED = false;
        static constexpr bool USES_NATIVE_DIRECTION = true;

        struct Timing {
            double duration = 0;
            std::string curve;
        };
        struct Settings {
            // The turn compares this value on reload: option changes clear latched turns.
            std::optional<config::SWorkspaceLava> last;
            Timing prepared;
        };
        // Lava is package-only; native workspace timing is kept so missing or
        // faulted bundles still resolve the same curve and duration.
        using NativeCurves = WorkspaceNativeTiming;
        struct Resources {
            Settings settings;
            NativeCurves curves;
        };

        static double duration(const Resources &resources,
            const JourneyEndpoint & /*from*/,
            const JourneyEndpoint & /*to*/) {
            return resources.settings.prepared.duration;
        }
        static constexpr WorkspaceTravel travel(const Resources & /*resources*/) {
            return nullptr;
        }
        static constexpr double live_boundary(const Resources & /*resources*/) {
            return 1.0;
        }
        static constexpr bool needs_individual_windows(const Resources & /*resources*/) {
            return false;
        }
        static constexpr bool uses_native_hud(const Resources & /*resources*/) {
            return false;
        }
        static constexpr bool uses_workspace_previews(const Resources & /*resources*/) {
            return false;
        }

        static const auto &options(const config::SWorkspaceSettings &settings) {
            return settings.lava;
        }
        static void prepare(Resources &resources, const config::SWorkspaceSettings &settings) {
            resources.settings.last = settings.lava;
            refresh_timing(resources);
        }

        static bool refresh_timing(Resources &resources) {
            const bool CHANGED = resources.curves.update();
            resources.settings.prepared.duration = resources.curves.duration;
            resources.settings.prepared.curve = resources.curves.curve;
            return CHANGED;
        }
    };
}  // namespace hyprimate::workspace
