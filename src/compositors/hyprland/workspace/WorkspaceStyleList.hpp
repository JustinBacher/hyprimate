#pragma once

#include <concepts>
#include <type_traits>

#include <hyprland/src/render/Context.hpp>

#include "shared/WindowStyleList.hpp"
#include "compositors/hyprland/workspace/cube/CubeStyle.hpp"
#include "compositors/hyprland/workspace/lava/LavaStyle.hpp"
#include "compositors/hyprland/workspace/planet_hop/PlanetHopStyle.hpp"
#include "compositors/hyprland/workspace/rotation/RotationStyle.hpp"

namespace hyprimate::workspace {
    struct WorkspaceBackendPolicy {
        bool automatic_package = false;
        bool native_fallback = true;
        bool automatic_live_layers = false;
    };

    struct WorkspacePackageStylePolicy {
        bool inherit_builtin;
        bool use_style_scene;
        bool package_window_planes;
    };

    constexpr WorkspacePackageStylePolicy workspace_package_style_policy(
        shader::WorkspaceCaptureProfile profile, bool explicit_effect, bool item_scene) {
        using Profile = shader::WorkspaceCaptureProfile;
        // Legacy identifies the sampling ABI, not the style that owns capture and travel.
        const bool BUILTIN = profile == Profile::Legacy && !explicit_effect;
        return {BUILTIN,
            BUILTIN || item_scene,
            profile == Profile::WindowCoverage || profile == Profile::SceneStack};
    }

    [[nodiscard]] inline WorkspaceBackendPolicy workspace_backend_policy(
        const config::SWorkspaceSettings &settings) {
        using namespace config;
        switch (settings.style) {
            case WorkspaceStyle::Rotation:
                return {true, false, settings.rotation.keepOverlaysStatic};
            case WorkspaceStyle::PlanetHop:
            case WorkspaceStyle::Cube:
            case WorkspaceStyle::Lava:
                return {true, false};
        }
        return {};
    }

    template <class Style>
    concept WorkspaceStyle = requires(Style::Resources &resources,
        const config::SWorkspaceSettings &settings,
        Render::CRenderContext &context,
        const WorkspaceFrame &frame,
        const JourneyEndpoint &endpoint,
        double progress,
        Direction direction,
        bool matching) {
        typename Style::Resources;
        { Style::KIND } -> std::convertible_to<config::WorkspaceStyle>;
        { Style::USES_WALLPAPER } -> std::convertible_to<bool>;
        { Style::LAYERED } -> std::convertible_to<bool>;
        { Style::duration(resources, endpoint, endpoint) } -> std::same_as<double>;
        { Style::travel(resources) } -> std::same_as<WorkspaceTravel>;
        { Style::live_boundary(resources) } -> std::same_as<double>;
        { Style::needs_individual_windows(resources) } -> std::same_as<bool>;
        { Style::uses_native_hud(resources) } -> std::same_as<bool>;
        { Style::uses_workspace_previews(resources) } -> std::same_as<bool>;
        { Style::options(settings) == Style::options(settings) } -> std::same_as<bool>;
        { Style::prepare(resources, settings) } -> std::same_as<void>;
        { resources.settings.prepared.duration } -> std::convertible_to<double>;
        { resources.settings.prepared.curve } -> std::convertible_to<std::string_view>;
    } && (!requires(typename Style::Resources &resources) { resources.renderer; } || requires(
        typename Style::Resources &resources, Render::CRenderContext &context,
        const WorkspaceFrame &frame, double progress, Direction direction, bool matching) {
        { resources.renderer.initialize() } -> std::same_as<bool>;
        { resources.renderer.release() } -> std::same_as<void>;
        { Style::draw(resources, context, frame, progress, direction, matching) } -> std::same_as<bool>;
    });
    // Some styles need pre/post-window capture planes only for selected options.
    template <class Style>
    bool needs_window_planes(const typename Style::Resources &resources) {
        if constexpr (requires { Style::needs_window_planes(resources); }) {
            return Style::needs_window_planes(resources);
        }
        return false;
    }


    template <class... Styles>
    struct UniqueResources : std::true_type {};
    template <class First, class... Rest>
    struct UniqueResources<First, Rest...>
        : std::bool_constant<
              (!std::is_same_v<typename First::Resources, typename Rest::Resources> && ...) &&
              UniqueResources<Rest...>::value> {};

    template <class List>
    struct WorkspaceStyleCoverage;
    template <class... Styles>
    struct WorkspaceStyleCoverage<animation::StyleList<Styles...>> {
        static consteval bool valid() {
            if constexpr (!(WorkspaceStyle<Styles> && ...)) {
                return false;
            } else {
                constexpr std::array<config::WorkspaceStyle, sizeof...(Styles)> KINDS{
                    Styles::KIND...};
                if (sizeof...(Styles) != config::WORKSPACE_STYLES.size()) {
                    return false;
                }
                for (const auto EXPECTED : config::WORKSPACE_STYLES) {
                    unsigned count = 0;
                    for (const auto ACTUAL : KINDS) {
                        count += ACTUAL == EXPECTED;
                    }
                    if (count != 1) {
                        return false;
                    }
                }
                return UniqueResources<Styles...>::value;
            }
        }
    };

    using WorkspaceStyles = animation::StyleList<RotationStyle, PlanetHopStyle, CubeStyle, LavaStyle>;
    static_assert(WorkspaceStyleCoverage<WorkspaceStyles>::valid());
}  // namespace hyprimate::workspace
