#pragma once

#include <string>
#include <string_view>

#include "config_settings_generated.hpp"
#include "shared/StyleSettingsCache.hpp"
#include "workspace/WorkspaceJourney.hpp"
#include "workspace/WorkspaceTransition.hpp"

namespace hyprimate::workspace {
    struct RotationStyle {
        static constexpr config::WorkspaceStyle KIND = config::WorkspaceStyle::Rotation;
        static constexpr std::string_view NAME = "rotation";
        static constexpr bool USES_WALLPAPER = true;
        static constexpr bool LAYERED = false;
        struct Prepared {
            double duration = 0.0;
            std::string curve;
        };
        struct Resources {
            SStyleSettingsCache<config::SWorkspaceRotation, Prepared> settings;
        };
        static double duration(const Resources &resources,
            const JourneyEndpoint & /*from*/,
            const JourneyEndpoint & /*to*/) {
            return resources.settings.prepared.duration;
        }
        // Path progress is already a fraction of the wheel's angular displacement.
        static constexpr WorkspaceTravel travel(const Resources & /*resources*/) {
            return +[](double position, bool destination) {
                return destination ? 1.0 - position : position;
            };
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
            return settings.rotation;
        }
        static void prepare(Resources &resources, const config::SWorkspaceSettings &settings) {
            resources.settings.update(options(settings), [](const auto &value) {
                Prepared result;
                result.duration = value.duration / 1000.0;
                result.curve = value.curve;
                return result;
            });
        }
    };
}  // namespace hyprimate::workspace
