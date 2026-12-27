#pragma once

#include <string>
#include <string_view>

#include "config_settings_generated.hpp"
#include "shared/StyleSettingsCache.hpp"
#include "workspace/WorkspaceJourney.hpp"
#include "workspace/WorkspaceTransition.hpp"

namespace hyprimate::workspace {
    struct PageStyle {
        static constexpr config::WorkspaceStyle KIND = config::WorkspaceStyle::Page;
        static constexpr std::string_view NAME = "page";
        static constexpr bool USES_WALLPAPER = false;
        static constexpr bool LAYERED = false;

        struct Prepared {
            double duration = 0.0;
            std::string curve;
        };
        struct Resources {
            SStyleSettingsCache<config::SWorkspacePage, Prepared> settings;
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
            return settings.page;
        }
        static void prepare(Resources &resources, const config::SWorkspaceSettings &settings) {
            resources.settings.update(options(settings), [](const auto &value) {
                return Prepared{.duration = value.duration / 1000.0, .curve = value.curve};
            });
        }
    };
}  // namespace hyprimate::workspace
