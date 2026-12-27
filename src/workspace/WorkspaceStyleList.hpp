#pragma once

#include <concepts>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

#include "shader/Package.hpp"
#include "shared/WindowStyleList.hpp"
#include "workspace/WorkspaceTransition.hpp"
#include "workspace/WorkspaceTurn.hpp"
#include "workspace/cube/CubeStyle.hpp"
#include "workspace/lava/LavaStyle.hpp"
#include "workspace/page/PageStyle.hpp"
#include "workspace/planet_hop/PlanetHopStyle.hpp"
#include "workspace/rotation/RotationStyle.hpp"

namespace hyprimate::shader {
    class SceneProgram;
}

namespace hyprimate::workspace {
    struct WorkspacePackageStylePolicy {
        bool inherit_builtin;
        bool use_style_scene;
        bool package_window_planes;
    };

    constexpr WorkspacePackageStylePolicy workspace_package_style_policy(
        shader::WorkspaceCaptureProfile profile, bool explicit_effect, bool item_scene) {
        using Profile = shader::WorkspaceCaptureProfile;
        // Legacy identifies the sampling ABI, not the style that owns capture and travel.
        const bool builtin = profile == Profile::Legacy && !explicit_effect;
        return {builtin,
            builtin || item_scene,
            profile == Profile::WindowCoverage || profile == Profile::SceneStack};
    }

    constexpr bool workspace_automatic_live_layers(
        const config::SWorkspaceSettings &settings, bool explicit_effect) {
        return !explicit_effect && settings.style == config::WorkspaceStyle::Rotation &&
               settings.rotation.keepOverlaysStatic;
    }

    // One prepared value for every package-derived capability. The live
    // program, its timing source, and the per-style scene/plane capabilities
    // stay separate: they are refreshed on different schedules (admission-time
    // native timing, per-style preparation) and latched per monitor at pair
    // creation, so folding them into this snapshot would change live-vs-latched
    // semantics. Defaults equal prepare_workspace_effect_policy for an
    // automatic Legacy effect with no scene, matching a fresh Impl.
    struct WorkspaceEffectPolicy {
        shader::WorkspaceCaptureProfile capture_profile = shader::WorkspaceCaptureProfile::Legacy;
        bool inherit_builtin = true;
        bool use_style_scene = true;
        bool package_window_planes = false;
        bool live_layers = false;
        bool item_scene = false;
        bool native_timing = false;
        bool authored = false;
        bool operator==(const WorkspaceEffectPolicy &) const = default;
    };

    constexpr WorkspaceEffectPolicy prepare_workspace_effect_policy(
        shader::WorkspaceCaptureProfile profile,
        bool explicit_effect,
        bool item_scene,
        bool capture_live_layers,
        bool automatic_live_layers,
        bool native_timing) {
        const auto stylePolicy =
            workspace_package_style_policy(profile, explicit_effect, item_scene);
        const bool authoredValue = profile != shader::WorkspaceCaptureProfile::Legacy;
        return {.capture_profile = profile,
            .inherit_builtin = stylePolicy.inherit_builtin,
            .use_style_scene = stylePolicy.use_style_scene,
            .package_window_planes = stylePolicy.package_window_planes,
            .live_layers = profile == shader::WorkspaceCaptureProfile::SceneStack &&
                           (capture_live_layers || automatic_live_layers),
            .item_scene = item_scene,
            .native_timing = authoredValue && native_timing,
            .authored = authoredValue};
    }

    // Capture invalidation deliberately ignores native_timing,
    // use_style_scene, and package_window_planes: this is the exact field set
    // Impl compared before the policy was grouped, and timing-only refreshes
    // already reach configure() through the settings-changed path.
    constexpr bool workspace_capture_policy_changed(
        const WorkspaceEffectPolicy &current, const WorkspaceEffectPolicy &prepared) {
        return current.capture_profile != prepared.capture_profile ||
               current.inherit_builtin != prepared.inherit_builtin ||
               current.live_layers != prepared.live_layers ||
               current.item_scene != prepared.item_scene;
    }

    // The prepared effect program together with the policy derived from it.
    // configure() builds the program fields locally and publishes program,
    // duration, request, and policy together; admit_turns is the outcome gate
    // assigned later, once hook support is known.
    struct WorkspaceEffectConfig {
        WorkspaceEffectPolicy policy;
        std::shared_ptr<shader::SceneProgram> program;
        double duration = 0.0;
        std::pair<std::string, std::string> request;
        bool style_bundle = false;
        bool admit_turns = false;
    };

    template <class Style>
    concept WorkspaceStyle = requires(Style::Resources &resources,
        const config::SWorkspaceSettings &settings,
        const JourneyEndpoint &endpoint) {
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
    };
    // Some styles need pre/post-window capture planes only for selected options.
    template <class Style>
    bool needs_window_planes(const typename Style::Resources &resources) {
        if constexpr (requires { Style::needs_window_planes(resources); }) {
            return Style::needs_window_planes(resources);
        }
        return false;
    }

    // Per-style capabilities derived from one prepared policy plus the style's
    // prepared resources. Scene and planes are assigned at the same two points
    // Impl used before this grouping: scene after Style::prepare and the
    // clear()/expire decision, planes inside configure_style(). Defaults match
    // a fresh Impl (no travel yet, standard stall limit, no planes).
    struct WorkspaceStyleCapabilities {
        struct Scene {
            WorkspaceTravel travel = nullptr;
            double max_frame_gap = STALL_SECONDS;
            bool individual_windows = false;
            bool native_hud = false;
            bool uses_previews = false;
        };
        struct Planes {
            bool layered = false;
            bool window_planes = false;
            bool uses_wallpaper = false;
            bool native_direction = false;
        };
        Scene scene;
        Planes planes;
    };

    template <class Style>
    WorkspaceStyleCapabilities::Scene prepare_workspace_scene_capabilities(
        const WorkspaceEffectPolicy &policy,
        bool enabled,
        bool style_bundle,
        const typename Style::Resources &resources) {
        // NOLINTNEXTLINE(misc-const-correctness): assigned inside if constexpr requires-block
        double max_frame_gap = STALL_SECONDS;
        if constexpr (requires { Style::max_frame_gap(resources); }) {
            max_frame_gap = configured_frame_gap(
                Style::max_frame_gap(resources), !policy.inherit_builtin, style_bundle);
        }
        return {.travel = policy.use_style_scene ? Style::travel(resources) : nullptr,
            .max_frame_gap = max_frame_gap,
            .individual_windows =
                policy.use_style_scene && Style::needs_individual_windows(resources),
            .native_hud = policy.inherit_builtin && Style::uses_native_hud(resources),
            .uses_previews =
                policy.use_style_scene && enabled && Style::uses_workspace_previews(resources)};
    }

    template <class Style>
    WorkspaceStyleCapabilities::Planes prepare_workspace_plane_capabilities(
        const WorkspaceEffectPolicy &policy, const typename Style::Resources &resources) {
        const bool windowPlanes = policy.package_window_planes ||
                                  (policy.inherit_builtin && needs_window_planes<Style>(resources));
        // NOLINTNEXTLINE(misc-const-correctness): assigned inside if constexpr requires-block
        bool native_direction = policy.native_timing;
        if constexpr (requires { Style::USES_NATIVE_DIRECTION; }) {
            if (policy.inherit_builtin) native_direction = Style::USES_NATIVE_DIRECTION;
        }
        return {.layered = windowPlanes || (policy.inherit_builtin && Style::LAYERED),
            .window_planes = windowPlanes,
            .uses_wallpaper = windowPlanes || (policy.inherit_builtin && Style::USES_WALLPAPER),
            .native_direction = native_direction};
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
                constexpr std::array<config::WorkspaceStyle, sizeof...(Styles)> kinds{
                    Styles::KIND...};
                if (sizeof...(Styles) != config::WORKSPACE_STYLES.size()) {
                    return false;
                }
                for (const auto expected : config::WORKSPACE_STYLES) {
                    unsigned count = 0;
                    for (const auto actual : kinds) {
                        count += actual == expected;
                    }
                    if (count != 1) {
                        return false;
                    }
                }
                return UniqueResources<Styles...>::value;
            }
        }
    };

    template <class NativeTiming, class NamedCurves>
    using WorkspaceStyles = animation::StyleList<RotationStyle,
        PlanetHopStyle<NamedCurves>,
        CubeStyle,
        PageStyle,
        LavaStyle<NativeTiming>>;
}  // namespace hyprimate::workspace
