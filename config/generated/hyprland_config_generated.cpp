// Generated from config/settings.json; do not edit.
#include <array>
#include <expected>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#ifndef HYPRIMATE_CONFIG_FAKE_HOST
#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprland/src/config/values/types/BoolValue.hpp>
#include <hyprland/src/config/values/types/ColorValue.hpp>
#include <hyprland/src/config/values/types/FloatValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>
#include <hyprland/src/config/values/types/StringValue.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#endif

#include "hyprland_config_generated.hpp"

namespace hyprimate::config {
namespace {
// One validator for every enumerated string and comma-separated set value.
inline std::expected<void, std::string> validate_config_value(const Config::STRING& value, std::string_view key,
    std::span<const std::string_view> choices, bool comma_separated) {
    bool valid = false;
    if (!comma_separated) {
        valid = std::ranges::contains(choices, std::string_view(value));
    } else {
        valid = true;
        std::size_t start = 0;
        while (valid) {
            const auto end = value.find(',', start);
            const auto first = value.find_first_not_of(" \t", start);
            if (first == std::string::npos || (end != std::string::npos && first >= end)) {
                valid = false;
                break;
            }
            const auto last = value.find_last_not_of(" \t", end == std::string::npos ? end : end - 1);
            const std::string_view token = std::string_view(value).substr(first, last - first + 1);
            if (!std::ranges::contains(choices, token)) {
                valid = false;
            }
            if (end == std::string::npos) {
                break;
            }
            start = end + 1;
        }
    }
    if (valid) {
        return {};
    }
    std::string error{key};
    error += comma_separated ? " must be a comma-separated list of: " : " must be one of: ";
    for (std::size_t i = 0; i < choices.size(); ++i) {
        if (i != 0) {
            error += ", ";
        }
        error += choices[i];
    }
    return std::unexpected(std::move(error));
}

template <class Value, class Default, class Options = std::monostate>
struct Slot {
    using Type = Value;
    SP<Value> SConfigValues::*member;
    Default initial;
    Options options{};
};

struct StringOptions {
    std::span<const std::string_view> choices;
    bool comma_separated = false;
};

using namespace Config::Values;
using Bool = Slot<CBoolValue, Config::BOOL>;
using Int = Slot<CIntValue, Config::INTEGER, SIntValueOptions>;
using Float = Slot<CFloatValue, Config::FLOAT, SFloatValueOptions>;
using String = Slot<CStringValue, const char*, StringOptions>;
using Color = Slot<CColorValue, std::uint32_t>;

struct Registration {
    const char* key;
    const char* description;
    std::variant<Bool, Int, Float, String, Color> slot;
    std::variant<std::monostate,
        CConfigValue<Config::BOOL> SConfigValues::*,
        CConfigValue<Config::INTEGER> SConfigValues::*,
        CConfigValue<Config::FLOAT> SConfigValues::*,
        CConfigValue<Config::STRING> SConfigValues::*> set_flag{};
};
constexpr std::array<std::string_view, 3> CHOICES_0{"pillow", "ellipse", "circle"};
constexpr std::array<std::string_view, 4> CHOICES_1{"bottom", "top", "left", "right"};
constexpr std::array<std::string_view, 2> CHOICES_2{"screen", "work_area"};
constexpr std::array<std::string_view, 7> CHOICES_3{"center", "random", "cursor", "left", "right", "top", "bottom"};
constexpr std::array<std::string_view, 3> CHOICES_4{"inward", "directional", "rotational"};
constexpr std::array<std::string_view, 4> CHOICES_5{"adaptive", "low", "medium", "high"};
constexpr std::array<std::string_view, 5> CHOICES_6{"top", "bottom", "left", "right", "all"};
constexpr std::array<std::string_view, 5> CHOICES_7{"inside", "top", "bottom", "left", "right"};
constexpr std::array<std::string_view, 7> CHOICES_8{"auto", "nearest", "origin", "top", "bottom", "left", "right"};
constexpr std::array<std::string_view, 4> CHOICES_9{"rotation", "planet_hop", "cube", "lava"};
constexpr std::array<std::string_view, 4> CHOICES_10{"morph", "background", "wallpaper", "still"};
constexpr std::array<std::string_view, 3> CHOICES_11{"surface", "floating", "fade"};
constexpr std::array<std::string_view, 3> CHOICES_12{"world", "hud", "fade"};
constexpr std::array<std::string_view, 4> CHOICES_13{"focused", "monitor", "all", "solar_system"};
constexpr std::array<std::string_view, 2> CHOICES_14{"solid", "inside_out"};
constexpr std::array<std::string_view, 4> CHOICES_15{"cooling_flow", "basalt_flow", "pahoehoe", "crust_plates"};
constexpr std::array<std::string_view, 2> CHOICES_16{"melt_with_workspace", "burn_up"};
constexpr std::array<std::string_view, 8> CHOICES_17{"liquid", "paper", "cloth", "swarm", "bubble", "smoke", "burn", "construction"};
constexpr std::array<std::string_view, 3> CHOICES_18{"ember", "scorch", "erradicate"};
constexpr std::array<std::string_view, 2> CHOICES_19{"consume", "curl"};
constexpr std::array<std::string_view, 4> CHOICES_20{"natural", "fall", "rise", "wind"};
constexpr std::array<std::string_view, 4> CHOICES_21{"native", "crew_carry", "crane", "piece_by_piece"};

constexpr Registration REGISTRATIONS[]{
    {"plugin:hyprimate:window:options:construction:duration", "Shared construction duration setting.", Float{&SConfigValues::m_globalConstructionDuration, 620.0F, {.min = 0.0F}}, &SConfigValues::m_globalConstructionDurationSet},
    {"plugin:hyprimate:window:options:burn:duration", "Shared burn duration setting.", Float{&SConfigValues::m_globalBurnDuration, 1000.0F, {.min = 0.0F}}, &SConfigValues::m_globalBurnDurationSet},
    {"plugin:hyprimate:window:options:paper:weight", "Shared paper weight setting.", Float{&SConfigValues::m_globalPaperWeight, 0.45F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalPaperWeightSet},
    {"plugin:hyprimate:window:options:paper:friction", "Shared paper friction setting.", Float{&SConfigValues::m_globalPaperFriction, 0.55F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalPaperFrictionSet},
    {"plugin:hyprimate:window:options:liquid:strength", "Shared liquid strength setting.", Float{&SConfigValues::m_globalLiquidStrength, 0.65F, {.min = 0.0F, .max = 1.5F}}, &SConfigValues::m_globalLiquidStrengthSet},
    {"plugin:hyprimate:window:options:liquid:viscosity", "Shared liquid viscosity setting.", Float{&SConfigValues::m_globalLiquidViscosity, 0.75F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalLiquidViscositySet},
    {"plugin:hyprimate:window:options:liquid:elasticity", "Shared liquid elasticity setting.", Float{&SConfigValues::m_globalLiquidElasticity, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalLiquidElasticitySet},
    {"plugin:hyprimate:window:options:liquid:momentum", "Shared liquid momentum setting.", Float{&SConfigValues::m_globalLiquidMomentum, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalLiquidMomentumSet},
    {"plugin:hyprimate:window:options:liquid:variation", "Shared liquid variation setting.", Float{&SConfigValues::m_globalLiquidVariation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalLiquidVariationSet},
    {"plugin:hyprimate:window:options:cloth:strength", "Shared cloth strength setting.", Float{&SConfigValues::m_globalClothStrength, 0.65F, {.min = 0.0F, .max = 1.5F}}, &SConfigValues::m_globalClothStrengthSet},
    {"plugin:hyprimate:window:options:cloth:springiness", "Shared cloth springiness setting.", Float{&SConfigValues::m_globalClothSpringiness, 0.0F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalClothSpringinessSet},
    {"plugin:hyprimate:window:options:cloth:gravity", "Shared cloth gravity setting.", Float{&SConfigValues::m_globalClothGravity, 1.0F, {.min = 0.0F, .max = 3.0F}}, &SConfigValues::m_globalClothGravitySet},
    {"plugin:hyprimate:window:options:cloth:flutter", "Shared cloth flutter setting.", Float{&SConfigValues::m_globalClothFlutter, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalClothFlutterSet},
    {"plugin:hyprimate:window:options:cloth:shading", "Shared cloth shading setting.", Float{&SConfigValues::m_globalClothShading, 0.7F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalClothShadingSet},
    {"plugin:hyprimate:window:options:cloth:shine", "Shared cloth shine setting.", Float{&SConfigValues::m_globalClothShine, 0.0F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalClothShineSet},
    {"plugin:hyprimate:window:options:cloth:variation", "Shared cloth variation setting.", Float{&SConfigValues::m_globalClothVariation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalClothVariationSet},
    {"plugin:hyprimate:window:options:bubble:strength", "Shared bubble strength setting.", Float{&SConfigValues::m_globalBubbleStrength, 0.65F, {.min = 0.0F, .max = 1.5F}}, &SConfigValues::m_globalBubbleStrengthSet},
    {"plugin:hyprimate:window:options:bubble:microbubbles", "Shared bubble microbubbles setting.", Float{&SConfigValues::m_globalBubbleMicrobubbles, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalBubbleMicrobubblesSet},
    {"plugin:hyprimate:window:options:bubble:trail", "Shared bubble trail setting.", Float{&SConfigValues::m_globalBubbleTrail, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalBubbleTrailSet},
    {"plugin:hyprimate:window:options:bubble:shape", "Shared bubble shape setting.", String{&SConfigValues::m_globalBubbleShape, "pillow", {CHOICES_0, false}}, &SConfigValues::m_globalBubbleShapeSet},
    {"plugin:hyprimate:window:options:bubble:roundness", "Shared bubble roundness setting.", Float{&SConfigValues::m_globalBubbleRoundness, 1.0F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalBubbleRoundnessSet},
    {"plugin:hyprimate:window:options:bubble:shape_speed", "Shared bubble shape speed setting.", Float{&SConfigValues::m_globalBubbleShapeSpeed, 1200.0F, {.min = 100.0F, .max = 6000.0F}}, &SConfigValues::m_globalBubbleShapeSpeedSet},
    {"plugin:hyprimate:window:options:bubble:transparency", "Shared bubble transparency setting.", Float{&SConfigValues::m_globalBubbleTransparency, 0.88F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalBubbleTransparencySet},
    {"plugin:hyprimate:window:options:smoke:strength", "Shared smoke strength setting.", Float{&SConfigValues::m_globalSmokeStrength, 0.85F, {.min = 0.0F, .max = 1.5F}}, &SConfigValues::m_globalSmokeStrengthSet},
    {"plugin:hyprimate:window:options:smoke:turbulence", "Shared smoke turbulence setting.", Float{&SConfigValues::m_globalSmokeTurbulence, 0.65F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalSmokeTurbulenceSet},
    {"plugin:hyprimate:window:options:smoke:trail", "Shared smoke trail setting.", Float{&SConfigValues::m_globalSmokeTrail, 0.65F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalSmokeTrailSet},
    {"plugin:hyprimate:window:options:liquid:duration", "Shared liquid duration setting.", Float{&SConfigValues::m_globalLiquidDuration, 0.0F, {.min = 0.0F}}, &SConfigValues::m_globalLiquidDurationSet},
    {"plugin:hyprimate:window:options:liquid:color", "Shared liquid color setting.", Color{&SConfigValues::m_globalLiquidColor, 0xff000000}, &SConfigValues::m_globalLiquidColorSet},
    {"plugin:hyprimate:window:options:liquid:default_animation_edge", "Shared liquid default animation edge setting.", String{&SConfigValues::m_globalLiquidDefaultAnimationEdge, "bottom", {CHOICES_1, false}}, &SConfigValues::m_globalLiquidDefaultAnimationEdgeSet},
    {"plugin:hyprimate:window:options:liquid:edge_bounds", "Shared liquid edge bounds setting.", String{&SConfigValues::m_globalLiquidEdgeBounds, "screen", {CHOICES_2, false}}, &SConfigValues::m_globalLiquidEdgeBoundsSet},
    {"plugin:hyprimate:window:options:liquid:emerge_drag", "Shared liquid emerge drag setting.", Float{&SConfigValues::m_globalLiquidEmergeDrag, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalLiquidEmergeDragSet},
    {"plugin:hyprimate:window:options:paper:duration", "Shared paper duration setting.", Float{&SConfigValues::m_globalPaperDuration, 600.0F, {.min = 0.0F}}, &SConfigValues::m_globalPaperDurationSet},
    {"plugin:hyprimate:window:options:paper:crumpliness", "Shared paper crumpliness setting.", Float{&SConfigValues::m_globalPaperCrumpliness, 0.6F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalPaperCrumplinessSet},
    {"plugin:hyprimate:window:options:paper:shading", "Shared paper shading setting.", Float{&SConfigValues::m_globalPaperShading, 0.7F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalPaperShadingSet},
    {"plugin:hyprimate:window:options:paper:variation", "Shared paper variation setting.", Float{&SConfigValues::m_globalPaperVariation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalPaperVariationSet},
    {"plugin:hyprimate:window:options:paper:fold_density", "Shared paper fold density setting.", Float{&SConfigValues::m_globalPaperFoldDensity, 0.55F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalPaperFoldDensitySet},
    {"plugin:hyprimate:window:options:paper:paper_stiffness", "Shared paper paper stiffness setting.", Float{&SConfigValues::m_globalPaperPaperStiffness, 0.72F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalPaperPaperStiffnessSet},
    {"plugin:hyprimate:window:options:paper:crumple_size", "Shared paper crumple size setting.", Float{&SConfigValues::m_globalPaperCrumpleSize, 0.18F, {.min = 0.1F, .max = 0.45F}}, &SConfigValues::m_globalPaperCrumpleSizeSet},
    {"plugin:hyprimate:window:options:paper:crumple_origin", "Shared paper crumple origin setting.", String{&SConfigValues::m_globalPaperCrumpleOrigin, "center", {CHOICES_3, false}}, &SConfigValues::m_globalPaperCrumpleOriginSet},
    {"plugin:hyprimate:window:options:paper:force_direction", "Shared paper force direction setting.", String{&SConfigValues::m_globalPaperForceDirection, "inward", {CHOICES_4, false}}, &SConfigValues::m_globalPaperForceDirectionSet},
    {"plugin:hyprimate:window:options:paper:rotation_intensity", "Shared paper rotation intensity setting.", Float{&SConfigValues::m_globalPaperRotationIntensity, 0.22F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalPaperRotationIntensitySet},
    {"plugin:hyprimate:window:options:paper:settling", "Shared paper settling setting.", Float{&SConfigValues::m_globalPaperSettling, 0.45F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_globalPaperSettlingSet},
    {"plugin:hyprimate:window:options:paper:simulation_quality", "Shared paper simulation quality setting.", String{&SConfigValues::m_globalPaperSimulationQuality, "adaptive", {CHOICES_5, false}}, &SConfigValues::m_globalPaperSimulationQualitySet},
    {"plugin:hyprimate:window:options:cloth:duration", "Shared cloth duration setting.", Float{&SConfigValues::m_globalClothDuration, 1000.0F, {.min = 0.0F}}, &SConfigValues::m_globalClothDurationSet},
    {"plugin:hyprimate:window:options:cloth:default_animation_edge", "Shared cloth default animation edge setting.", String{&SConfigValues::m_globalClothDefaultAnimationEdge, "bottom", {CHOICES_1, false}}, &SConfigValues::m_globalClothDefaultAnimationEdgeSet},
    {"plugin:hyprimate:window:options:cloth:edge_bounds", "Shared cloth edge bounds setting.", String{&SConfigValues::m_globalClothEdgeBounds, "screen", {CHOICES_2, false}}, &SConfigValues::m_globalClothEdgeBoundsSet},
    {"plugin:hyprimate:window:options:swarm:duration", "Shared swarm duration setting.", Float{&SConfigValues::m_globalSwarmDuration, 0.0F, {.min = 0.0F}}, &SConfigValues::m_globalSwarmDurationSet},
    {"plugin:hyprimate:window:options:swarm:lone_window_sides", "Shared swarm lone window sides setting.", String{&SConfigValues::m_globalSwarmLoneWindowSides, "all", {CHOICES_6, true}}, &SConfigValues::m_globalSwarmLoneWindowSidesSet},
    {"plugin:hyprimate:window:options:bubble:duration", "Shared bubble duration setting.", Float{&SConfigValues::m_globalBubbleDuration, 1000.0F, {.min = 0.0F}}, &SConfigValues::m_globalBubbleDurationSet},
    {"plugin:hyprimate:window:options:smoke:duration", "Shared smoke duration setting.", Float{&SConfigValues::m_globalSmokeDuration, 1400.0F, {.min = 0.0F}}, &SConfigValues::m_globalSmokeDurationSet},
    {"plugin:hyprimate:window:options:smoke:direction", "Shared smoke direction setting.", String{&SConfigValues::m_globalSmokeDirection, "inside", {CHOICES_7, false}}, &SConfigValues::m_globalSmokeDirectionSet},
    {"plugin:hyprimate:window:options:liquid:side", "Shared liquid side setting.", String{&SConfigValues::m_globalLiquidSide, "auto", {CHOICES_8, false}}, &SConfigValues::m_globalLiquidSideSet},
    {"plugin:hyprimate:window:options:liquid:splash", "Shared liquid splash setting.", Bool{&SConfigValues::m_globalLiquidSplash, true}, &SConfigValues::m_globalLiquidSplashSet},
    {"plugin:hyprimate:window:options:cloth:side", "Shared cloth side setting.", String{&SConfigValues::m_globalClothSide, "auto", {CHOICES_8, false}}, &SConfigValues::m_globalClothSideSet},
    {"plugin:hyprimate:workspace:enabled", "Turns workspace transition effects on or off independently of window animations.", Bool{&SConfigValues::m_workspaceEnabled, false}},
    {"plugin:hyprimate:workspace:style", "Chooses the workspace transition: `rotation`, `planet_hop`, `cube` or `lava`. Invalid names are rejected.", String{&SConfigValues::m_workspaceStyle, "rotation", {CHOICES_9, false}}},
    {"plugin:hyprimate:workspace:effect", "Selects a custom shader transition using the path to its manifest. An empty string uses the selected workspace style. Rotation, Planet Hop, Cube, and Lava use their bundled packages by default.", String{&SConfigValues::m_workspaceEffect, ""}},
    {"plugin:hyprimate:workspace:effect_parameters", "Changes the selected custom transition by overriding its declared shader parameters with a JSON object.", String{&SConfigValues::m_workspaceEffectParameters, "{}"}},
    {"plugin:hyprimate:workspace:effect_duration", "Sets the custom shader transition length in milliseconds. Zero uses the selected workspace style instead.", Float{&SConfigValues::m_workspaceEffectDuration, 600.0F, {.min = 0.0F, .max = 60000.0F}}},
    {"plugin:hyprimate:workspace:options:rotation:duration", "Sets how long the workspace rotation takes in milliseconds.", Float{&SConfigValues::m_workspaceRotationDuration, 600.0F, {.min = 0.0F}}},
    {"plugin:hyprimate:workspace:options:rotation:curve", "Changes the pace of rotation using an animation curve name, as defined with hl.curve. Unknown names leave the previous valid curve in place, and overshoot is limited to the rotation range.", String{&SConfigValues::m_workspaceRotationCurve, "default"}},
    {"plugin:hyprimate:workspace:options:rotation:gap_fill_style", "Fills the gaps during rotation: `morph` stretches the incoming wallpaper, `background` uses a solid color, `wallpaper` blends enlarged wallpaper copies, and `still` keeps the outgoing wallpaper fixed. In `still`, a different incoming wallpaper rotates in with its windows.", String{&SConfigValues::m_workspaceRotationGapFillStyle, "still", {CHOICES_10, false}}},
    {"plugin:hyprimate:workspace:options:rotation:gap_fill_color", "Sets the color filling gaps when the `background` gap style is selected.", Color{&SConfigValues::m_workspaceRotationGapFillColor, 0xff000000}},
    {"plugin:hyprimate:workspace:options:rotation:gap_fill_blur", "Blurs the enlarged wallpaper copies used to fill gaps in `wallpaper` mode. The radius is in pixels; zero disables the blur.", Float{&SConfigValues::m_workspaceRotationGapFillBlur, 0.0F, {.min = 0.0F, .max = 64.0F}}},
    {"plugin:hyprimate:workspace:options:rotation:keep_overlays_static", "Keeps bars, overlays, and their popups still on screen instead of rotating with the workspace.", Bool{&SConfigValues::m_workspaceRotationKeepOverlaysStatic, false}},
    {"plugin:hyprimate:workspace:options:planet_hop:window_mode", "Changes how windows travel: `surface` places them on the planet, `floating` lifts them above it, and `fade` fades them during the hop. Floating windows are only supported with the `monitor`, `all`, and `solar_system` layouts.", String{&SConfigValues::m_workspacePlanetHopWindowMode, "surface", {CHOICES_11, false}}},
    {"plugin:hyprimate:workspace:options:planet_hop:overlay_mode", "Changes how bars and overlays appear: `world` places them in the scene, `hud` keeps them aligned with the screen, and `fade` fades them during the hop.", String{&SConfigValues::m_workspacePlanetHopOverlayMode, "fade", {CHOICES_12, false}}},
    {"plugin:hyprimate:workspace:options:planet_hop:planet_layout", "Chooses which workspaces appear as planets: `focused` shows only the start and destination, `monitor` shows every workspace on this monitor, `all` shows every workspace on every monitor, and `solar_system` shows them all arranged like a solar system.", String{&SConfigValues::m_workspacePlanetHopPlanetLayout, "focused", {CHOICES_13, false}}},
    {"plugin:hyprimate:workspace:options:planet_hop:duration", "Sets the total journey time in milliseconds, even when skipping workspaces. Zero skips the animation.", Float{&SConfigValues::m_workspacePlanetHopDuration, 800.0F, {.min = 0.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:curve", "Changes the pace of the journey using an animation curve name, as defined with hl.curve, or a Planet Hop spring name.", String{&SConfigValues::m_workspacePlanetHopCurve, "linear"}},
    {"plugin:hyprimate:workspace:options:planet_hop:live_boundary", "Changes how much of the beginning and end of the journey shows refreshed workspace content. Higher values keep it live for longer near each endpoint.", Float{&SConfigValues::m_workspacePlanetHopLiveBoundary, 0.22F, {.min = 0.08F, .max = 0.35F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:sampling_quality", "Changes the smoothness and detail of the planets. Lower values reduce rendering work without turning off the individual visual effects.", Int{&SConfigValues::m_workspacePlanetHopSamplingQuality, 2, {.min = 0, .max = 2}}},
    {"plugin:hyprimate:workspace:options:planet_hop:planet_size", "Changes the apparent size of the planets.", Float{&SConfigValues::m_workspacePlanetHopPlanetSize, 1.0F, {.min = 0.1F, .max = 4.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:planet_separation", "Changes the distance between planets, measured in planet radii.", Float{&SConfigValues::m_workspacePlanetHopPlanetSeparation, 4.0F, {.min = 1.0F, .max = 20.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:solar_vertical_spread", "Changes how far apart the planets are spread vertically in the `solar_system` layout.", Float{&SConfigValues::m_workspacePlanetHopSolarVerticalSpread, 0.65F, {.min = 0.0F, .max = 2.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:solar_background_scale", "Changes the size of other workspace planets relative to the departure and destination planets in `monitor`, `all`, and `solar_system` layouts.", Float{&SConfigValues::m_workspacePlanetHopSolarBackgroundScale, 0.75F, {.min = 0.25F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:planet_coverage", "Changes how much of the planet front is occupied by the center of the desktop. Higher values give the center more room while the desktop edges still reach the planet edge.", Float{&SConfigValues::m_workspacePlanetHopPlanetCoverage, 0.7F, {.min = 0.1F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:indirect_brightness", "Changes the ambient brightness of the planet.", Float{&SConfigValues::m_workspacePlanetHopIndirectBrightness, 0.18F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:elevation", "Changes how high floating windows and world overlays sit above the planet.", Float{&SConfigValues::m_workspacePlanetHopElevation, 0.2F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:fade", "Changes how much of the hop is spent fading windows and overlays when their fade modes are selected.", Float{&SConfigValues::m_workspacePlanetHopFade, 0.2F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:rotation_enabled", "Turns planet rotation during the hop on or off.", Bool{&SConfigValues::m_workspacePlanetHopRotationEnabled, true}},
    {"plugin:hyprimate:workspace:options:planet_hop:rotation_limit", "Limits how far the planet can rotate, in radians.", Float{&SConfigValues::m_workspacePlanetHopRotationLimit, 0.35F, {.min = 0.0F, .max = 3.14F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:stars_enabled", "Shows or hides the background stars.", Bool{&SConfigValues::m_workspacePlanetHopStarsEnabled, true}},
    {"plugin:hyprimate:workspace:options:planet_hop:star_density", "Changes how many stars appear in the background.", Float{&SConfigValues::m_workspacePlanetHopStarDensity, 0.5F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:star_parallax", "Changes how much background stars appear to move as the viewpoint travels.", Float{&SConfigValues::m_workspacePlanetHopStarParallax, 1.0F, {.min = 0.0F, .max = 2.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:atmosphere_enabled", "Shows or hides the glow around the planet.", Bool{&SConfigValues::m_workspacePlanetHopAtmosphereEnabled, true}},
    {"plugin:hyprimate:workspace:options:planet_hop:atmosphere_intensity", "Changes the brightness of the glow around the planet.", Float{&SConfigValues::m_workspacePlanetHopAtmosphereIntensity, 0.3F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:atmosphere_thickness", "Changes the thickness of the glow around the planet relative to its radius.", Float{&SConfigValues::m_workspacePlanetHopAtmosphereThickness, 0.035F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:lighting_enabled", "Turns directional lighting on the planet on or off.", Bool{&SConfigValues::m_workspacePlanetHopLightingEnabled, true}},
    {"plugin:hyprimate:workspace:options:planet_hop:light_direction_x", "Changes the horizontal direction of the light shining on the planet.", Float{&SConfigValues::m_workspacePlanetHopLightDirectionX, -0.6F, {.min = -1.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:light_direction_y", "Changes the vertical direction of the light shining on the planet.", Float{&SConfigValues::m_workspacePlanetHopLightDirectionY, -0.3F, {.min = -1.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:light_direction_z", "Changes the front-to-back direction of the light shining on the planet.", Float{&SConfigValues::m_workspacePlanetHopLightDirectionZ, 1.0F, {.min = -1.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:night_brightness", "Changes the brightness of the unlit side of the planet.", Float{&SConfigValues::m_workspacePlanetHopNightBrightness, 0.45F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:clouds_enabled", "Shows or hides clouds over the planet.", Bool{&SConfigValues::m_workspacePlanetHopCloudsEnabled, true}},
    {"plugin:hyprimate:workspace:options:planet_hop:cloud_coverage", "Changes how much of the planet is covered by clouds.", Float{&SConfigValues::m_workspacePlanetHopCloudCoverage, 0.45F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:cloud_opacity", "Changes how solid or transparent the clouds look.", Float{&SConfigValues::m_workspacePlanetHopCloudOpacity, 0.18F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:cloud_speed", "Changes the speed of cloud drift in radians per second.", Float{&SConfigValues::m_workspacePlanetHopCloudSpeed, 0.025F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:depth_enabled", "Turns the raised and recessed appearance of the planet surface on or off.", Bool{&SConfigValues::m_workspacePlanetHopDepthEnabled, true}},
    {"plugin:hyprimate:workspace:options:planet_hop:depth_strength", "Changes how raised or recessed the planet surface looks, relative to the planet radius. At zero the surface has no relief.", Float{&SConfigValues::m_workspacePlanetHopDepthStrength, 0.018F, {.min = 0.0F, .max = 0.5F}}},
    {"plugin:hyprimate:workspace:options:planet_hop:depth_source", "Selects a grayscale PNG image to give the planet surface raised and recessed areas. An empty path or unusable image uses generated relief; images are limited to 4096 pixels per side and 16 MiB.", String{&SConfigValues::m_workspacePlanetHopDepthSource, ""}},
    {"plugin:hyprimate:workspace:options:cube:variant", "Changes where workspaces appear: `solid` uses the outside faces of a cube, while `inside_out` uses the walls of a room.", String{&SConfigValues::m_workspaceCubeVariant, "solid", {CHOICES_14, false}}},
    {"plugin:hyprimate:workspace:options:cube:duration", "Sets how long the cube turn takes in milliseconds. Zero skips the transition.", Float{&SConfigValues::m_workspaceCubeDuration, 600.0F, {.min = 0.0F}}},
    {"plugin:hyprimate:workspace:options:cube:curve", "Changes the pace of the turn using an animation curve name, as defined with hl.curve. An unknown name keeps the previous valid curve, or uses the default if none was valid.", String{&SConfigValues::m_workspaceCubeCurve, "default"}},
    {"plugin:hyprimate:workspace:options:cube:solid:cube_tilt", "Tilts the cube halfway through the turn, in degrees. Positive values tip the workspace face up; zero keeps it level.", Float{&SConfigValues::m_workspaceCubeSolidCubeTilt, 0.0F, {.min = -20.0F, .max = 20.0F}}},
    {"plugin:hyprimate:workspace:options:cube:solid:zoom", "Pulls the viewpoint back during the middle of the turn, measured in workspace widths.", Float{&SConfigValues::m_workspaceCubeSolidZoom, 0.25F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:cube:inside_out:cube_tilt", "Tilts the room halfway through the turn, in degrees. Positive values tip the workspace face up; zero keeps it level.", Float{&SConfigValues::m_workspaceCubeInsideOutCubeTilt, 0.0F, {.min = -20.0F, .max = 20.0F}}},
    {"plugin:hyprimate:workspace:options:cube:inside_out:zoom", "Pulls the viewpoint back inside the room during the middle of the turn. Higher values move it closer to the maximum safe distance.", Float{&SConfigValues::m_workspaceCubeInsideOutZoom, 0.45F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:variant", "Chooses the lava appearance: `cooling_flow` flows and hardens, `basalt_flow` forms dark cracked rock, `pahoehoe` makes rolling folds, and `crust_plates` makes drifting plates. Only the selected variant's settings apply.", String{&SConfigValues::m_workspaceLavaVariant, "crust_plates", {CHOICES_15, false}}},
    {"plugin:hyprimate:workspace:options:lava:window_behavior", "Changes how windows melt: `melt_with_workspace` carries them with the desktop, while `burn_up` burns away outgoing windows as the rest of the desktop melts.", String{&SConfigValues::m_workspaceLavaWindowBehavior, "melt_with_workspace", {CHOICES_16, false}}},
    {"plugin:hyprimate:workspace:options:lava:viscosity", "Makes the flowing desktop look thicker and hold together more.", Float{&SConfigValues::m_workspaceLavaViscosity, 0.72F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:cooling_rate", "Changes how early the lava cools during the transition. Higher values cool it sooner.", Float{&SConfigValues::m_workspaceLavaCoolingRate, 0.8F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:crust_amount", "Changes how much cooled crust covers the glowing lava.", Float{&SConfigValues::m_workspaceLavaCrustAmount, 0.68F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:glow_intensity", "Changes the brightness of hot lava between cooler areas.", Float{&SConfigValues::m_workspaceLavaGlowIntensity, 0.55F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:detail_preservation", "Keeps more desktop detail recognizable through the molten lava at higher values.", Float{&SConfigValues::m_workspaceLavaDetailPreservation, 0.75F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:trail_smear", "Stretches desktop details into longer streaks behind the flowing lava.", Float{&SConfigValues::m_workspaceLavaTrailSmear, 0.35F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:edge_drip", "Makes the molten edge sag and drip more at higher values.", Float{&SConfigValues::m_workspaceLavaEdgeDrip, 0.15F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:ash_amount", "Adds more dark ash flecks to the cooling lava at higher values.", Float{&SConfigValues::m_workspaceLavaAshAmount, 0.08F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:cooling_flow:leading_bulge", "Makes the front of the flowing lava more rounded at higher values.", Float{&SConfigValues::m_workspaceLavaCoolingFlowLeadingBulge, 0.45F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:cooling_flow:trailing_stretch", "Pulls the back of the flowing lava into a longer tail at higher values.", Float{&SConfigValues::m_workspaceLavaCoolingFlowTrailingStretch, 0.4F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:cooling_flow:molten_turbulence", "Adds more warping within the flowing lava at higher values.", Float{&SConfigValues::m_workspaceLavaCoolingFlowMoltenTurbulence, 0.3F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:basalt_flow:crust_thickness", "Makes the dark rock around the cracks thicker at higher values.", Float{&SConfigValues::m_workspaceLavaBasaltFlowCrustThickness, 0.75F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:basalt_flow:fissure_width", "Makes cracks in the cooled rock wider at higher values.", Float{&SConfigValues::m_workspaceLavaBasaltFlowFissureWidth, 0.28F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:basalt_flow:ember_visibility", "Makes hot embers in the cooled rock more visible at higher values.", Float{&SConfigValues::m_workspaceLavaBasaltFlowEmberVisibility, 0.12F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:basalt_flow:mass_density", "Makes the flowing rock look denser and heavier at higher values.", Float{&SConfigValues::m_workspaceLavaBasaltFlowMassDensity, 0.8F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:pahoehoe:rope_strength", "Makes the rope-like ridges in the lava more pronounced. At zero they are not emphasized.", Float{&SConfigValues::m_workspaceLavaPahoehoeRopeStrength, 0.65F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:pahoehoe:fold_scale", "Changes the size of the rope-like lava folds.", Float{&SConfigValues::m_workspaceLavaPahoehoeFoldScale, 0.5F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:pahoehoe:ripple_speed", "Makes ripples travel farther along the folds during the same transition at higher values.", Float{&SConfigValues::m_workspaceLavaPahoehoeRippleSpeed, 0.4F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:pahoehoe:surface_roll", "Makes the folded lava roll more at higher values.", Float{&SConfigValues::m_workspaceLavaPahoehoeSurfaceRoll, 0.55F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:crust_plates:plate_size", "Changes the size of the individual cooled lava plates.", Float{&SConfigValues::m_workspaceLavaCrustPlatesPlateSize, 0.55F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:crust_plates:plate_rigidity", "Keeps the desktop image on each moving plate more rigid at higher values.", Float{&SConfigValues::m_workspaceLavaCrustPlatesPlateRigidity, 0.7F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:crust_plates:seam_glow", "Makes the hot seams between plates brighter at higher values.", Float{&SConfigValues::m_workspaceLavaCrustPlatesSeamGlow, 0.6F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:crust_plates:plate_drift", "Lets neighboring plates move farther apart relative to each other at higher values.", Float{&SConfigValues::m_workspaceLavaCrustPlatesPlateDrift, 0.35F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:crust_plates:plate_compression", "Presses the plates more tightly together during the flow at higher values.", Float{&SConfigValues::m_workspaceLavaCrustPlatesPlateCompression, 0.25F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:workspace:options:lava:crust_plates:submelt_visibility", "Reveals more of the molten lava beneath the plates at higher values.", Float{&SConfigValues::m_workspaceLavaCrustPlatesSubmeltVisibility, 0.45F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:wallpaper:effect", "Selects a custom wallpaper shader using the path to its manifest. An empty string keeps the normal background.", String{&SConfigValues::m_wallpaperEffect, ""}},
    {"plugin:hyprimate:wallpaper:effect_parameters", "Changes the selected wallpaper shader by overriding its declared parameters with a JSON object.", String{&SConfigValues::m_wallpaperEffectParameters, "{}"}},
    {"plugin:hyprimate:wallpaper:effect_duration", "Sets how long the wallpaper effect runs in milliseconds before holding its final frame. Zero runs it continuously.", Int{&SConfigValues::m_wallpaperEffectDuration, 0, {.min = 0, .max = 60000}}},
    {"plugin:hyprimate:wallpaper:source_namespace", "Selects the exact background layer namespace that a wallpaper shader may use as its source. An empty string allows only the unobscured stock wallpaper.", String{&SConfigValues::m_wallpaperSourceNamespace, ""}},
    {"plugin:hyprimate:window:enabled", "Turns window movement, opening and closing effects on or off.", Bool{&SConfigValues::m_enabled, true}},
    {"plugin:hyprimate:window:during_workspace_switch", "Shows window effects during workspace switches. When off, windows use Hyprland's normal appearance where available until the switch ends.", Bool{&SConfigValues::m_duringWorkspaceSwitch, false}},
    {"plugin:hyprimate:window:style", "Chooses the window animation: `liquid` flows like water, `paper` crumples, `cloth` drapes like a curtain, `swarm` scatters into little creatures, `bubble` becomes a soap bubble, `smoke` turns to smoke, `burn` burns away like a page, and `construction` has a tiny crew build the window. Liquid, Paper, Cloth, Swarm, Bubble, Smoke, Burn and Construction use their bundled packages. If a package is unavailable, denied, or faults, ordinary compositor presentation remains. Bubble has no bundled effect for resizing alone.", String{&SConfigValues::m_style, "liquid", {CHOICES_17, false}}},
    {"plugin:hyprimate:window:open:effect", "Replaces the built-in opening style with a custom shader effect package. Give the path to its `effect.json`; an empty string uses `window.style`.", String{&SConfigValues::m_openEffect, ""}},
    {"plugin:hyprimate:window:close:effect", "Replaces the built-in closing style with a custom shader effect package. Give the path to its `effect.json`; an empty string uses `window.style`.", String{&SConfigValues::m_closeEffect, ""}},
    {"plugin:hyprimate:window:open:effect_parameters", "Changes the opening shader effect using JSON text that overrides parameters declared by its package.", String{&SConfigValues::m_openEffectParameters, "{}"}},
    {"plugin:hyprimate:window:close:effect_parameters", "Changes the closing shader effect using JSON text that overrides parameters declared by its package.", String{&SConfigValues::m_closeEffectParameters, "{}"}},
    {"plugin:hyprimate:window:open:effect_duration", "Sets how long the custom opening effect lasts, in milliseconds. Zero falls back to Hyprland's own opening animation.", Float{&SConfigValues::m_openEffectDuration, 600.0F, {.min = 0.0F, .max = 60000.0F}}},
    {"plugin:hyprimate:window:close:effect_duration", "Sets how long the custom closing effect lasts, in milliseconds. Zero falls back to Hyprland's own closing animation.", Float{&SConfigValues::m_closeEffectDuration, 600.0F, {.min = 0.0F, .max = 60000.0F}}},
    {"plugin:hyprimate:window:move:effect", "Replaces the built-in movement style with a custom shader effect package. Give the path to its `effect.json`; an empty string uses `window.style`.", String{&SConfigValues::m_moveEffect, ""}},
    {"plugin:hyprimate:window:move:effect_parameters", "Changes the movement shader effect using JSON text that overrides parameters declared by its package.", String{&SConfigValues::m_moveEffectParameters, "{}"}},
    {"plugin:hyprimate:window:move:effect_duration", "Sets how long the custom movement effect settles, in milliseconds. Zero falls back to Hyprland's own movement animation.", Float{&SConfigValues::m_moveEffectDuration, 350.0F, {.min = 0.0F, .max = 60000.0F}}},
    {"plugin:hyprimate:window:resize:effect", "Replaces the built-in resize style with a custom shader effect package. Give the path to its `effect.json`; an empty string uses `window.style`.", String{&SConfigValues::m_resizeEffect, ""}},
    {"plugin:hyprimate:window:resize:effect_parameters", "Changes the resize shader effect using JSON text that overrides parameters declared by its package.", String{&SConfigValues::m_resizeEffectParameters, "{}"}},
    {"plugin:hyprimate:window:resize:effect_duration", "Sets how long the custom resize effect settles, in milliseconds. Zero falls back to Hyprland's own resize animation.", Float{&SConfigValues::m_resizeEffectDuration, 350.0F, {.min = 0.0F, .max = 60000.0F}}},
    {"plugin:hyprimate:window:open:options:construction:duration", "Sets how long the crew takes to build the opening window, in milliseconds.", Float{&SConfigValues::m_openConstructionDuration, 620.0F, {.min = 0.0F}}, &SConfigValues::m_openConstructionDurationSet},
    {"plugin:hyprimate:window:close:options:construction:duration", "Sets how long the crew takes to clear the closing window and let it collapse, in milliseconds.", Float{&SConfigValues::m_closeConstructionDuration, 850.0F, {.min = 0.0F}}, &SConfigValues::m_closeConstructionDurationSet},
    {"plugin:hyprimate:window:options:construction:worker_size", "Changes the size of the workers relative to the window's shorter side. Zero hides the people without turning off the effect.", Float{&SConfigValues::m_constructionWorkerSize, 1.0F, {.min = 0.0F, .max = 2.0F}}},
    {"plugin:hyprimate:window:options:burn:version", "Selects the Burn effect: 1 is the original, and 2 is the newer version, which simulates the fire, torn paper and debris on the GPU.", Int{&SConfigValues::m_burnVersion, 1, {.min = 1, .max = 2}}},
    {"plugin:hyprimate:window:options:burn:fire:color", "Tints Burn flames, embers and the wallpaper trail. Use #0088ff for blue. Alpha controls tint strength; zero keeps the original orange fire.", Color{&SConfigValues::m_burnFireColor, 0x00000000}},
    {"plugin:hyprimate:window:options:burn:fire:distance", "Sets how far behind a moving window its fire lasts, in pixels. The char and embers end with it. Zero lets the fire burn out by itself. Burn version 2 only.", Float{&SConfigValues::m_burnFireDistance, 0.0F, {.min = 0.0F, .max = 4000.0F}}},
    {"plugin:hyprimate:window:options:burn:fire:size", "Changes how high the flames plume and how many embers they throw. Zero removes both. Burn version 2 only.", Float{&SConfigValues::m_burnFireSize, 1.0F, {.min = 0.0F, .max = 3.0F}}},
    {"plugin:hyprimate:window:options:burn:fire:lifetime", "Sets the burn duration in seconds for the paper edge left by a move or resize. Zero uses automatic timing. Fire distance still limits the visible trail. Burn version 2 only.", Float{&SConfigValues::m_burnFireLifetime, 0.0F, {.min = 0.0F, .max = 5.0F}}},
    {"plugin:hyprimate:window:options:burn:finish", "Sets how the wallpaper is left after the window burns: ember leaves char and cracks, scorch preserves the print, and erradicate leaves literal black holes.", String{&SConfigValues::m_burnFinish, "ember", {CHOICES_18, false}}},
    {"plugin:hyprimate:window:options:burn:char:color", "Tints the burnt, charred surface the fire leaves. Alpha controls tint strength; zero keeps the original brown and gray. Burn version 2 only.", Color{&SConfigValues::m_burnCharColor, 0x00000000}},
    {"plugin:hyprimate:window:options:burn:char:opacity", "Changes how solid the burnt, charred surface looks. Zero hides it and leaves only the flames, embers and flying pieces. Burn version 2 only.", Float{&SConfigValues::m_burnCharOpacity, 1.0F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:burn:char:lifetime", "Sets how long the char stays visible after the burning ends, including its fade, in seconds. Zero keeps the automatic timing. Burn version 2 only.", Float{&SConfigValues::m_burnCharLifetime, 0.0F, {.min = 0.0F, .max = 5.0F}}},
    {"plugin:hyprimate:window:options:burn:variation", "Changes how unevenly the fire spreads across the window.", Float{&SConfigValues::m_burnVariation, 0.7F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:burn:fragment_density", "Changes how many pieces break away from the burning window or wallpaper. Zero stops the pieces.", Float{&SConfigValues::m_burnFragmentDensity, 0.55F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:burn:ember_density", "Changes how many glowing embers appear. Zero turns them off.", Float{&SConfigValues::m_burnEmberDensity, 0.65F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:burn:wind_direction", "Changes the direction wind carries ash and debris, in degrees clockwise from the right. 90 points down and 270 points up; wind does not steer the fire.", Float{&SConfigValues::m_burnWindDirection, 0.0F, {.min = 0.0F, .max = 360.0F}}},
    {"plugin:hyprimate:window:options:burn:wind_strength", "Changes wind speed in pixels per second, affecting ash and debris but not the fire's path. Light ash follows the wind more readily than paper; zero stops the wind.", Float{&SConfigValues::m_burnWindStrength, 100.0F, {.min = 0.0F, .max = 1000.0F}}},
    {"plugin:hyprimate:window:options:burn:gravity_strength", "Changes how quickly debris accelerates downward, in pixels per second squared. At zero, gravity does not pull it down.", Float{&SConfigValues::m_burnGravityStrength, 300.0F, {.min = 0.0F, .max = 1800.0F}}},
    {"plugin:hyprimate:window:options:burn:scorch_lifetime", "Sets how long a fresh scorch on the wallpaper cools before it begins to heal, in seconds.", Float{&SConfigValues::m_burnScorchLifetime, 1.4F, {.min = 0.0F, .max = 10.0F}}},
    {"plugin:hyprimate:window:options:burn:healing_duration", "Sets how long the scorched wallpaper takes to recover after cooling, in seconds. The wallpaper file is not changed.", Float{&SConfigValues::m_burnHealingDuration, 1.8F, {.min = 0.1F, .max = 10.0F}}},
    {"plugin:hyprimate:window:movement:options:burn:smoke_density", "Changes how much smoke rises from wallpaper newly scorched by a moving window. Zero removes the smoke but leaves the damage and falling pieces visible.", Float{&SConfigValues::m_burnMovementSmokeDensity, 0.22F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:open:options:burn:duration", "Sets how long the opening takes to burn a hole that reveals the window, in milliseconds. Zero skips the plugin transition.", Float{&SConfigValues::m_openBurnDuration, 1000.0F, {.min = 0.0F}}, &SConfigValues::m_openBurnDurationSet},
    {"plugin:hyprimate:window:close:options:burn:duration", "Sets how long the closing window takes to burn away, in milliseconds. Detached pieces cool separately; zero skips the plugin transition.", Float{&SConfigValues::m_closeBurnDuration, 1500.0F, {.min = 0.0F}}, &SConfigValues::m_closeBurnDurationSet},
    {"plugin:hyprimate:window:close:options:burn:closing_style", "Changes how the closing window burns: `consume` burns it in place, while `curl` also bends its edges and exposed paper.", String{&SConfigValues::m_burnClosingStyle, "curl", {CHOICES_19, false}}},
    {"plugin:hyprimate:window:close:options:burn:debris_direction", "Changes where closing debris travels: `natural` follows forces on each piece, `fall` goes down, `rise` goes up, and `wind` follows the wind. This does not steer the fire.", String{&SConfigValues::m_burnDebrisDirection, "natural", {CHOICES_20, false}}},
    {"plugin:hyprimate:window:close:options:burn:curl_intensity", "Changes how strongly the burning edges bend when the closing style is `curl`.", Float{&SConfigValues::m_burnCurlIntensity, 0.8F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:paper:stiffness", "How strongly the window resists bending while moving or resizing. If set, this also supplies opening and closing stiffness unless those settings override it.", Float{&SConfigValues::m_paperStiffness, 0.75F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_paperStiffnessSet},
    {"plugin:hyprimate:window:options:paper:inertia", "How long bends keep moving after the window changes direction or size. Zero minimizes leftover motion; higher values make it linger longer.", Float{&SConfigValues::m_paperInertia, 0.45F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:paper:settle_damping", "How quickly bends settle after the window moves or resizes. If set, this also supplies opening and closing settling unless those settings override it.", Float{&SConfigValues::m_paperSettleDamping, 0.8F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_paperSettleDampingSet},
    {"plugin:hyprimate:window:movement:options:paper:weight", "Changes how heavy the paper feels while sliding. Lower values curl more easily; higher values behave like stiff cardstock.", Float{&SConfigValues::m_movementPaperWeight, 0.45F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementPaperWeightSet},
    {"plugin:hyprimate:window:movement:options:paper:friction", "Changes how much table friction rotates the window while sliding. Zero prevents rotation; higher values swing more strongly.", Float{&SConfigValues::m_movementPaperFriction, 0.55F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementPaperFrictionSet},
    {"plugin:hyprimate:window:options:paper:resize:fold_intensity", "How strongly the window buckles and folds as it is made smaller. Zero removes these folds.", Float{&SConfigValues::m_paperResizeFoldIntensity, 0.6F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:paper:resize:curl_intensity", "How strongly the window edges curl as it is made larger. Zero removes these curls.", Float{&SConfigValues::m_paperResizeCurlIntensity, 0.45F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:paper:resize:crease_density", "How close together folds appear when the window is made smaller. Lower values make broad folds; higher values make finer pleats.", Float{&SConfigValues::m_paperResizeCreaseDensity, 0.5F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:swarm:sprite", "Changes the creatures that carry the window. Use a sprite name from the sprites directory, with or without .png, or a PNG path; the image must have four columns and two rows of frames, with transparency shaping each creature.", String{&SConfigValues::m_swarmSprite, "spider"}},
    {"plugin:hyprimate:window:options:swarm:count", "Changes how many creatures carry each window. Fewer creatures carry larger pieces.", Int{&SConfigValues::m_swarmCount, 250, {.min = 1, .max = 400}}},
    {"plugin:hyprimate:window:options:swarm:speed", "Changes how fast the creatures travel, in pixels per second.", Float{&SConfigValues::m_swarmSpeed, 1400.0F, {.min = 100.0F, .max = 6000.0F}}},
    {"plugin:hyprimate:window:options:swarm:stagger", "Spreads the creatures' arrivals or departures over this many seconds in random order. Moving a window releases them over half that time; zero makes them move together.", Float{&SConfigValues::m_swarmStagger, 0.6F, {.min = 0.0F, .max = 3.0F}}},
    {"plugin:hyprimate:window:options:swarm:cohesion", "Changes how closely nearby creatures travel together. Zero lets each find its own way.", Float{&SConfigValues::m_swarmCohesion, 0.5F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:swarm:separation", "Changes how much creatures avoid and bump into each other. Zero lets them pass through each other.", Float{&SConfigValues::m_swarmSeparation, 0.5F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:swarm:agility", "Changes how quickly creatures accelerate and turn. Higher values keep them together during faster movement; lower values let them spread out and trail farther behind.", Float{&SConfigValues::m_swarmAgility, 0.5F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:swarm:settling", "Changes how quickly creatures regroup and merge back into the window. Lower values make them mill about longer.", Float{&SConfigValues::m_swarmSettling, 0.5F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:swarm:wander", "Changes how much creatures wander and hesitate on their way. Zero makes them follow their routes steadily.", Float{&SConfigValues::m_swarmWander, 0.5F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:swarm:variation", "Changes how much creatures differ in speed, grip and curved paths. Zero makes them travel straight and alike.", Float{&SConfigValues::m_swarmVariation, 0.5F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:options:smoke:color", "Tints the smoke body and wisps while retaining some window color. The color's alpha controls tint strength rather than smoke opacity; zero alpha uses the window's colors.", Color{&SConfigValues::m_smokeColor, 0x00000000}},
    {"plugin:hyprimate:window:options:smoke:density", "Changes how thick and layered the smoke looks. Lower values make the body lighter and wispier; thin outer smoke remains translucent.", Float{&SConfigValues::m_smokeDensity, 1.0F, {.min = 0.25F, .max = 2.0F}}},
    {"plugin:hyprimate:window:options:smoke:variation", "Changes how much the smoke's shape, movement, density and wisps vary between windows and animations. Zero makes animations alike while keeping natural motion and respecting the chosen directions.", Float{&SConfigValues::m_smokeVariation, 0.5F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:movement:enabled", "Turns window movement effects on or off without changing opening or closing effects.", Bool{&SConfigValues::m_movementEnabled, true}},
    {"plugin:hyprimate:window:movement:workspace_movement", "Lets workspace slides trigger window movement effects. Turning this off does not affect ordinary movement, opening or closing.", Bool{&SConfigValues::m_workspaceMovement, true}},
    {"plugin:hyprimate:window:movement:options:construction:variant", "Chooses how windows move: `crew_carry` carries the whole window, `crane` lifts it, and `piece_by_piece` moves its pieces. These use workers to resize; `native` uses Hyprland's normal movement and resizing.", String{&SConfigValues::m_movementConstructionVariant, "crew_carry", {CHOICES_21, false}}},
    {"plugin:hyprimate:window:movement:options:liquid:strength", "Changes how much the window bends like liquid while moving. At zero it moves without bending.", Float{&SConfigValues::m_movementLiquidStrength, 0.65F, {.min = 0.0F, .max = 1.5F}}, &SConfigValues::m_movementLiquidStrengthSet},
    {"plugin:hyprimate:window:movement:options:liquid:viscosity", "Changes how thick and cohesive the liquid looks as the window moves. Higher values make it resist flowing more.", Float{&SConfigValues::m_viscosity, 0.75F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_viscositySet},
    {"plugin:hyprimate:window:movement:options:liquid:elasticity", "Changes how quickly the liquid window snaps back into shape. Higher values make it recover faster.", Float{&SConfigValues::m_elasticity, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_elasticitySet},
    {"plugin:hyprimate:window:movement:options:liquid:momentum", "Changes how much the liquid window keeps moving after movement stops. At zero it settles without overshooting.", Float{&SConfigValues::m_momentum, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_momentumSet},
    {"plugin:hyprimate:window:movement:options:liquid:variation", "Changes how much the liquid motion varies between windows and movements. Zero makes the motion identical.", Float{&SConfigValues::m_variation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_variationSet},
    {"plugin:hyprimate:window:movement:options:cloth:strength", "Changes how much the window bends like cloth while moving. At zero it moves without bending.", Float{&SConfigValues::m_movementClothStrength, 0.65F, {.min = 0.0F, .max = 1.5F}}, &SConfigValues::m_movementClothStrengthSet},
    {"plugin:hyprimate:window:movement:options:cloth:springiness", "Changes how much the curtain's top edge gathers and springs back horizontally while moving. Zero keeps the top stiff; the lower curtain remains free-flowing.", Float{&SConfigValues::m_movementClothSpringiness, 0.0F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementClothSpringinessSet},
    {"plugin:hyprimate:window:movement:options:cloth:gravity", "Changes how strongly the moving cloth falls. Zero turns gravity off, and lower values let it lift more easily; opening and closing are unaffected.", Float{&SConfigValues::m_movementClothGravity, 1.0F, {.min = 0.0F, .max = 3.0F}}, &SConfigValues::m_movementClothGravitySet},
    {"plugin:hyprimate:window:movement:options:cloth:flutter", "Changes the ripples caused by gusts in the cloth. Zero removes the gusts, but movement still bends the window.", Float{&SConfigValues::m_movementClothFlutter, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementClothFlutterSet},
    {"plugin:hyprimate:window:movement:options:cloth:shading", "Changes the light and shadow on the cloth folds. Zero removes the lighting.", Float{&SConfigValues::m_movementClothShading, 0.7F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementClothShadingSet},
    {"plugin:hyprimate:window:movement:options:cloth:shine", "Changes the highlights on the cloth folds. Zero removes them.", Float{&SConfigValues::m_movementClothShine, 0.0F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementClothShineSet},
    {"plugin:hyprimate:window:movement:options:cloth:variation", "Changes how much the cloth motion varies between windows. Zero gives every window the same motion.", Float{&SConfigValues::m_movementClothVariation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementClothVariationSet},
    {"plugin:hyprimate:window:movement:options:bubble:strength", "How much the moving window's bubble film lags, ripples and overshoots. At zero the window moves without deforming.", Float{&SConfigValues::m_movementBubbleStrength, 0.65F, {.min = 0.0F, .max = 1.5F}}, &SConfigValues::m_movementBubbleStrengthSet},
    {"plugin:hyprimate:window:movement:options:bubble:microbubbles", "How often small bubbles form along the moving window, especially behind it and during acceleration. They can join the trail, sink back or pop; zero forms none.", Float{&SConfigValues::m_movementBubbleMicrobubbles, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementBubbleMicrobubblesSet},
    {"plugin:hyprimate:window:movement:options:bubble:trail", "How much soap film trails behind a fast-moving window before breaking apart. Zero leaves no trail.", Float{&SConfigValues::m_movementBubbleTrail, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementBubbleTrailSet},
    {"plugin:hyprimate:window:movement:options:bubble:shape", "The shape the moving window pulls toward: `pillow` keeps straight sides with rounded corners, `ellipse` preserves the window's proportions, and `circle` makes a round disc.", String{&SConfigValues::m_movementBubbleShape, "pillow", {CHOICES_0, false}}, &SConfigValues::m_movementBubbleShapeSet},
    {"plugin:hyprimate:window:movement:options:bubble:roundness", "How much the moving window changes toward its bubble shape at `shape_speed`. Zero keeps it rectangular; it returns to a rectangle when stopped.", Float{&SConfigValues::m_movementBubbleRoundness, 1.0F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementBubbleRoundnessSet},
    {"plugin:hyprimate:window:movement:options:bubble:shape_speed", "The window speed in pixels per second at which the bubble shape reaches its full amount. Slower movement produces less change in shape.", Float{&SConfigValues::m_movementBubbleShapeSpeed, 1200.0F, {.min = 100.0F, .max = 6000.0F}}, &SConfigValues::m_movementBubbleShapeSpeedSet},
    {"plugin:hyprimate:window:movement:options:bubble:transparency", "How transparent the window becomes in bubble form. At zero its contents stay opaque; at one only the distorted desktop and bubble highlights and colors remain visible. The window returns to normal when movement settles.", Float{&SConfigValues::m_movementBubbleTransparency, 0.88F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementBubbleTransparencySet},
    {"plugin:hyprimate:window:movement:options:smoke:strength", "Changes how readily a moving window unravels into smoke. At zero, movement does not transform the window; opening and closing are unaffected.", Float{&SConfigValues::m_movementSmokeStrength, 0.85F, {.min = 0.0F, .max = 1.5F}}, &SConfigValues::m_movementSmokeStrengthSet},
    {"plugin:hyprimate:window:movement:options:smoke:turbulence", "Changes the strength of rolling folds and curling wisps in the smoke.", Float{&SConfigValues::m_movementSmokeTurbulence, 0.65F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementSmokeTurbulenceSet},
    {"plugin:hyprimate:window:movement:options:smoke:trail", "Changes how much window-colored smoke a moving window leaves behind. Zero stops new smoke from appearing in the trail; existing wisps still fade naturally.", Float{&SConfigValues::m_movementSmokeTrail, 0.65F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementSmokeTrailSet},
    {"plugin:hyprimate:window:movement:options:smoke:drag_follow", "Changes how closely the main smoke body follows the pointer while dragging. At zero it lags and coasts; at 1 it follows exactly, while the loose tail remains unaffected.", Float{&SConfigValues::m_movementSmokeDragFollow, 0.0F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:movement:options:smoke:trail_length", "Limits how far the smoke trail can extend beyond the main body, in pixels. Zero chooses the distance automatically.", Float{&SConfigValues::m_movementSmokeTrailLength, 0.0F, {.min = 0.0F, .max = 2400.0F}}},
    {"plugin:hyprimate:window:movement:options:smoke:trail_lifetime", "Sets how long trail smoke lasts, in milliseconds. Zero chooses a lifetime based on the trail amount; positive values below 100 milliseconds are treated as 100.", Float{&SConfigValues::m_movementSmokeTrailLifetime, 0.0F, {.min = 0.0F, .max = 4000.0F}}},
    {"plugin:hyprimate:window:movement:options:smoke:trail_thickness", "Changes the width of the smoke trail without changing the main smoke body.", Float{&SConfigValues::m_movementSmokeTrailThickness, 1.0F, {.min = 0.25F, .max = 2.5F}}},
    {"plugin:hyprimate:window:movement:options:smoke:reform", "Changes how long moving smoke takes to condense back into the window after movement stops, in seconds.", Float{&SConfigValues::m_movementSmokeReform, 0.48F, {.min = 0.15F, .max = 1.5F}}},
    {"plugin:hyprimate:window:movement:options:smoke:settle_speed", "Changes how quickly the smoke body expands and reforms after moving or resizing stops. Higher values reform faster; opening and closing times stay the same.", Float{&SConfigValues::m_movementSmokeSettleSpeed, 1.0F, {.min = 0.1F, .max = 2.0F}}},
    {"plugin:hyprimate:window:movement:options:smoke:mass", "Changes the moving smoke body's size relative to the window. Smaller values make it contract into a denser mass that expands again when movement stops.", Float{&SConfigValues::m_movementSmokeMass, 0.45F, {.min = 0.15F, .max = 1.0F}}},
    {"plugin:hyprimate:window:movement:options:smoke:roundness", "Changes the shape of the moving smoke body without changing its size. Zero keeps the window's rectangular proportions; higher values make it rounder.", Float{&SConfigValues::m_movementSmokeRoundness, 0.7F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:open:enabled", "Turns the selected window opening effect on or off without affecting movement.", Bool{&SConfigValues::m_openEnabled, true}},
    {"plugin:hyprimate:window:open:options:liquid:duration", "Changes how long the liquid pop-out takes, in milliseconds.", Float{&SConfigValues::m_openLiquidDuration, 0.0F, {.min = 0.0F}}, &SConfigValues::m_openLiquidDurationSet},
    {"plugin:hyprimate:window:open:options:liquid:strength", "Changes the size and bending of the liquid pop-out. Zero removes the pop-out.", Float{&SConfigValues::m_openLiquidStrength, 0.65F, {.min = 0.0F, .max = 1.5F}}, &SConfigValues::m_openLiquidStrengthSet},
    {"plugin:hyprimate:window:open:options:liquid:color", "Changes the color of the liquid at the edge. A fully transparent color hides the liquid.", Color{&SConfigValues::m_openLiquidColor, 0xff000000}, &SConfigValues::m_openLiquidColorSet},
    {"plugin:hyprimate:window:open:options:liquid:default_animation_edge", "Chooses the preferred opening edge for the first window on a workspace. Later windows use their placement; if the chosen edge cannot be used, another valid edge is used.", String{&SConfigValues::m_openDefaultAnimationEdge, "bottom", {CHOICES_1, false}}, &SConfigValues::m_openDefaultAnimationEdgeSet},
    {"plugin:hyprimate:window:open:options:liquid:edge_bounds", "Chooses whether the liquid uses the screen edges or the edges of the work area, which is the screen minus bars and reserved areas.", String{&SConfigValues::m_edgeBounds, "screen", {CHOICES_2, false}}, &SConfigValues::m_edgeBoundsSet},
    {"plugin:hyprimate:window:open:options:liquid:emerge_drag", "Changes how much the opening liquid pulls the window as it pops out. Zero makes the pop-out rigid.", Float{&SConfigValues::m_emergeDrag, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_emergeDragSet},
    {"plugin:hyprimate:window:open:options:liquid:elasticity", "Changes how quickly the liquid window snaps back into shape. Higher values make it recover faster.", Float{&SConfigValues::m_openElasticity, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openElasticitySet},
    {"plugin:hyprimate:window:open:options:liquid:momentum", "Changes how much the liquid window keeps moving after movement stops. At zero it settles without overshooting.", Float{&SConfigValues::m_openMomentum, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openMomentumSet},
    {"plugin:hyprimate:window:open:options:paper:duration", "How long the paper ball takes to unfold into the window, in milliseconds.", Float{&SConfigValues::m_openPaperDuration, 600.0F, {.min = 0.0F}}, &SConfigValues::m_openPaperDurationSet},
    {"plugin:hyprimate:window:open:options:paper:crumpliness", "How strongly the window is gathered and creased into a paper ball.", Float{&SConfigValues::m_openPaperCrumpliness, 0.6F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openPaperCrumplinessSet},
    {"plugin:hyprimate:window:open:options:paper:shading", "How strong the lighting and fold shadows appear on the paper. Zero leaves the folds unlit.", Float{&SConfigValues::m_openPaperShading, 0.7F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openPaperShadingSet},
    {"plugin:hyprimate:window:open:options:paper:variation", "How much the position, strength and timing of the crumpling vary between animations. Even at zero, animations differ slightly.", Float{&SConfigValues::m_openPaperVariation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openPaperVariationSet},
    {"plugin:hyprimate:window:open:options:paper:fold_density", "How closely spaced the paper folds are. Lower values make broad folds; higher values make more closely spaced creases.", Float{&SConfigValues::m_openPaperFoldDensity, 0.55F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openPaperFoldDensitySet},
    {"plugin:hyprimate:window:open:options:paper:paper_stiffness", "How strongly the paper resists bending and forming creases. If set, this overrides the shared `stiffness` for this animation.", Float{&SConfigValues::m_openPaperStiffness, 0.72F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openPaperStiffnessSet},
    {"plugin:hyprimate:window:open:options:paper:crumple_size", "How large the crumpled paper ball is relative to the window. Higher values make a larger ball.", Float{&SConfigValues::m_openPaperCrumpleSize, 0.18F, {.min = 0.1F, .max = 0.45F}}, &SConfigValues::m_openPaperCrumpleSizeSet},
    {"plugin:hyprimate:window:open:options:paper:crumple_origin", "Where the paper gathers into a ball. `cursor` uses the nearest point on the window to the pointer; `random` chooses a different position.", String{&SConfigValues::m_openPaperCrumpleOrigin, "center", {CHOICES_3, false}}, &SConfigValues::m_openPaperCrumpleOriginSet},
    {"plugin:hyprimate:window:open:options:paper:force_direction", "How the paper gathers: `inward` pulls toward the chosen origin, `directional` favors one direction, and `rotational` adds twisting.", String{&SConfigValues::m_openPaperForceDirection, "inward", {CHOICES_4, false}}, &SConfigValues::m_openPaperForceDirectionSet},
    {"plugin:hyprimate:window:open:options:paper:rotation_intensity", "How much the paper twists as it is crumpled.", Float{&SConfigValues::m_openPaperRotationIntensity, 0.22F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openPaperRotationIntensitySet},
    {"plugin:hyprimate:window:open:options:paper:unfold_tension", "How strongly the folded paper is pulled open as the window appears.", Float{&SConfigValues::m_openPaperUnfoldTension, 0.62F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:open:options:paper:settling", "How quickly paper motion settles and how much folded layers resist sliding. If set, this overrides the shared `settle_damping` for this animation.", Float{&SConfigValues::m_openPaperSettling, 0.45F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openPaperSettlingSet},
    {"plugin:hyprimate:window:open:options:paper:crease_persistence", "How long creases remain visible as the paper unfolds. Higher values make them flatten more slowly.", Float{&SConfigValues::m_openPaperCreasePersistence, 0.62F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:open:options:paper:simulation_quality", "How much detail appears in the paper folds. `adaptive` uses the bundled paper package's default quality (Low) rather than choosing by window size or workload; `low`, `medium`, and `high` select that detail directly. Higher detail can cost more performance.", String{&SConfigValues::m_openPaperSimulationQuality, "adaptive", {CHOICES_5, false}}, &SConfigValues::m_openPaperSimulationQualitySet},
    {"plugin:hyprimate:window:open:options:cloth:duration", "Changes how long the gathered curtain takes to spread from its top edge and settle flat, in milliseconds.", Float{&SConfigValues::m_openClothDuration, 1000.0F, {.min = 0.0F}}, &SConfigValues::m_openClothDurationSet},
    {"plugin:hyprimate:window:open:options:cloth:default_animation_edge", "Chooses the opening edge remembered for the first window on a workspace when the closing `side` is `origin`. Later windows use their placement; the cloth itself still opens in place.", String{&SConfigValues::m_openClothDefaultAnimationEdge, "bottom", {CHOICES_1, false}}, &SConfigValues::m_openClothDefaultAnimationEdgeSet},
    {"plugin:hyprimate:window:open:options:cloth:edge_bounds", "Chooses whether the remembered opening edge uses the screen or the work area, which is the screen minus bars and reserved areas.", String{&SConfigValues::m_openClothEdgeBounds, "screen", {CHOICES_2, false}}, &SConfigValues::m_openClothEdgeBoundsSet},
    {"plugin:hyprimate:window:open:options:cloth:flutter", "Changes the gusts that ripple the cloth. Zero removes flutter, but gravity still moves the window.", Float{&SConfigValues::m_openClothFlutter, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openClothFlutterSet},
    {"plugin:hyprimate:window:open:options:cloth:shading", "Changes the light and shadow on the cloth folds. Zero removes the lighting.", Float{&SConfigValues::m_openClothShading, 0.7F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openClothShadingSet},
    {"plugin:hyprimate:window:open:options:cloth:shine", "Changes the highlights on the cloth folds. Zero removes them.", Float{&SConfigValues::m_openClothShine, 0.0F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openClothShineSet},
    {"plugin:hyprimate:window:open:options:cloth:variation", "Changes how much the cloth motion varies between windows. Zero gives every window the same motion.", Float{&SConfigValues::m_openClothVariation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openClothVariationSet},
    {"plugin:hyprimate:window:open:options:swarm:duration", "Changes how long the swarm takes to arrive and form the window, in milliseconds.", Float{&SConfigValues::m_openSwarmDuration, 0.0F, {.min = 0.0F}}, &SConfigValues::m_openSwarmDurationSet},
    {"plugin:hyprimate:window:open:options:swarm:lone_window_sides", "Chooses the screen sides creatures enter from for the first window on a workspace. Later windows use the side where they appear.", String{&SConfigValues::m_openSwarmLoneWindowSides, "all", {CHOICES_6, true}}, &SConfigValues::m_openSwarmLoneWindowSidesSet},
    {"plugin:hyprimate:window:open:options:bubble:duration", "How long the opening takes, in milliseconds. Small bubbles appear first, then the window bubble grows and settles into the window shape.", Float{&SConfigValues::m_openBubbleDuration, 1000.0F, {.min = 0.0F}}, &SConfigValues::m_openBubbleDurationSet},
    {"plugin:hyprimate:window:open:options:bubble:count", "The maximum number of small bubbles visible at once while the window opens. As bubbles merge or pop, new ones can appear; zero forms the window bubble without them.", Int{&SConfigValues::m_openBubbleCount, 140, {.min = 0, .max = 160}}},
    {"plugin:hyprimate:window:open:options:bubble:birth_rate", "How quickly small bubbles appear while the window opens. Higher values make the foam busier within the `count` limit.", Float{&SConfigValues::m_openBubbleBirthRate, 1.0F, {.min = 0.25F, .max = 2.0F}}},
    {"plugin:hyprimate:window:open:options:bubble:size_variation", "How much the starting sizes of small bubbles differ. Even at zero, bubbles can grow larger by merging.", Float{&SConfigValues::m_openBubbleSizeVariation, 0.75F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:open:options:bubble:growth_variation", "How much small bubbles differ in how quickly they appear and grow. Even at zero, merging and pressure can make their growth speeds differ.", Float{&SConfigValues::m_openBubbleGrowthVariation, 0.6F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:open:options:bubble:interaction", "How strongly small bubbles push against and stick to each other and the growing window bubble.", Float{&SConfigValues::m_openBubbleInteraction, 1.0F, {.min = 0.25F, .max = 2.0F}}},
    {"plugin:hyprimate:window:open:options:bubble:damping", "How quickly the small bubbles slow down. Higher values calm the foam sooner; lower values let bubbles keep moving longer.", Float{&SConfigValues::m_openBubbleDamping, 1.0F, {.min = 0.5F, .max = 2.0F}}},
    {"plugin:hyprimate:window:open:options:bubble:buoyancy", "How strongly small bubbles drift upward. Zero removes upward drift, but bubbles can still move with the liquid or when they touch.", Float{&SConfigValues::m_openBubbleBuoyancy, 1.0F, {.min = 0.0F, .max = 2.0F}}},
    {"plugin:hyprimate:window:open:options:bubble:linger", "How long small bubbles last before popping. Higher values leave them around the opened window longer, but all pop within the animation duration.", Float{&SConfigValues::m_openBubbleLinger, 0.5F, {.min = 0.0F, .max = 1.0F}}},
    {"plugin:hyprimate:window:open:options:smoke:duration", "Sets how long smoke takes to gather and form the opening window, in milliseconds.", Float{&SConfigValues::m_openSmokeDuration, 1400.0F, {.min = 0.0F}}, &SConfigValues::m_openSmokeDurationSet},
    {"plugin:hyprimate:window:open:options:smoke:turbulence", "Changes the strength of rolling folds and curling wisps in the smoke.", Float{&SConfigValues::m_openSmokeTurbulence, 0.65F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openSmokeTurbulenceSet},
    {"plugin:hyprimate:window:open:options:smoke:direction", "Chooses where opening smoke comes from: `inside` starts at a random point inside the window, while an edge streams smoke from that screen edge. An edge the window does not face uses liquid's `default_animation_edge` choice instead.", String{&SConfigValues::m_openSmokeDirection, "inside", {CHOICES_7, false}}, &SConfigValues::m_openSmokeDirectionSet},
    {"plugin:hyprimate:window:close:enabled", "Turns the selected window closing effect on or off without affecting movement. When off, Hyprland handles closing normally.", Bool{&SConfigValues::m_closeEnabled, true}},
    {"plugin:hyprimate:window:close:options:liquid:duration", "Changes how long the window takes to drain to the screen edge, in milliseconds.", Float{&SConfigValues::m_closeLiquidDuration, 0.0F, {.min = 0.0F}}, &SConfigValues::m_closeLiquidDurationSet},
    {"plugin:hyprimate:window:close:options:liquid:strength", "Changes how much the window bends as it drains away. At zero it closes without the liquid animation.", Float{&SConfigValues::m_closeLiquidStrength, 0.65F, {.min = 0.0F, .max = 1.5F}}, &SConfigValues::m_closeLiquidStrengthSet},
    {"plugin:hyprimate:window:close:options:liquid:color", "Changes the color of the liquid at the edge. A fully transparent color hides the liquid.", Color{&SConfigValues::m_closeLiquidColor, 0xff000000}, &SConfigValues::m_closeLiquidColorSet},
    {"plugin:hyprimate:window:close:options:liquid:default_animation_edge", "Chooses the preferred closing edge for the last window on a workspace when `side` is `auto`. Other windows use their placement; if the chosen edge cannot be used, another valid edge is used.", String{&SConfigValues::m_closeDefaultAnimationEdge, "bottom", {CHOICES_1, false}}, &SConfigValues::m_closeDefaultAnimationEdgeSet},
    {"plugin:hyprimate:window:close:options:liquid:side", "Chooses where the window drains away: `auto` uses the side where it appeared, `nearest` the nearest valid edge, `origin` the edge it opened from, or a fixed edge. An unusable choice falls back to normal edge selection.", String{&SConfigValues::m_closeSide, "auto", {CHOICES_8, false}}, &SConfigValues::m_closeSideSet},
    {"plugin:hyprimate:window:close:options:liquid:edge_bounds", "Chooses whether the liquid uses the screen edges or the edges of the work area, which is the screen minus bars and reserved areas.", String{&SConfigValues::m_closeEdgeBounds, "screen", {CHOICES_2, false}}, &SConfigValues::m_closeEdgeBoundsSet},
    {"plugin:hyprimate:window:close:options:liquid:splash", "Shows a small splash at the edge where the window closes. Turning this off removes the closing liquid.", Bool{&SConfigValues::m_closeSplash, true}, &SConfigValues::m_closeSplashSet},
    {"plugin:hyprimate:window:close:options:liquid:elasticity", "Changes how quickly the liquid window snaps back into shape. Higher values make it recover faster.", Float{&SConfigValues::m_closeElasticity, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closeElasticitySet},
    {"plugin:hyprimate:window:close:options:liquid:momentum", "Changes how quickly the window dives toward the edge as it closes. Higher values make the dive advance faster.", Float{&SConfigValues::m_closeMomentum, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closeMomentumSet},
    {"plugin:hyprimate:window:close:options:paper:duration", "How long the window takes to crumple into a paper ball and vanish, in milliseconds.", Float{&SConfigValues::m_closePaperDuration, 500.0F, {.min = 0.0F}}, &SConfigValues::m_closePaperDurationSet},
    {"plugin:hyprimate:window:close:options:paper:crumpliness", "How strongly the window is gathered and creased into a paper ball.", Float{&SConfigValues::m_closePaperCrumpliness, 0.6F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closePaperCrumplinessSet},
    {"plugin:hyprimate:window:close:options:paper:shading", "How strong the lighting and fold shadows appear on the paper. Zero leaves the folds unlit.", Float{&SConfigValues::m_closePaperShading, 0.7F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closePaperShadingSet},
    {"plugin:hyprimate:window:close:options:paper:variation", "How much the position, strength and timing of the crumpling vary between animations. Even at zero, animations differ slightly.", Float{&SConfigValues::m_closePaperVariation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closePaperVariationSet},
    {"plugin:hyprimate:window:close:options:paper:fold_density", "How closely spaced the paper folds are. Lower values make broad folds; higher values make more closely spaced creases.", Float{&SConfigValues::m_closePaperFoldDensity, 0.55F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closePaperFoldDensitySet},
    {"plugin:hyprimate:window:close:options:paper:paper_stiffness", "How strongly the paper resists bending and forming creases. If set, this overrides the shared `stiffness` for this animation.", Float{&SConfigValues::m_closePaperStiffness, 0.72F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closePaperStiffnessSet},
    {"plugin:hyprimate:window:close:options:paper:crumple_size", "How large the crumpled paper ball is relative to the window. Higher values make a larger ball.", Float{&SConfigValues::m_closePaperCrumpleSize, 0.18F, {.min = 0.1F, .max = 0.45F}}, &SConfigValues::m_closePaperCrumpleSizeSet},
    {"plugin:hyprimate:window:close:options:paper:crumple_origin", "Where the paper gathers into a ball. `cursor` uses the nearest point on the window to the pointer; `random` chooses a different position.", String{&SConfigValues::m_closePaperCrumpleOrigin, "center", {CHOICES_3, false}}, &SConfigValues::m_closePaperCrumpleOriginSet},
    {"plugin:hyprimate:window:close:options:paper:force_direction", "How the paper gathers: `inward` pulls toward the chosen origin, `directional` favors one direction, and `rotational` adds twisting.", String{&SConfigValues::m_closePaperForceDirection, "inward", {CHOICES_4, false}}, &SConfigValues::m_closePaperForceDirectionSet},
    {"plugin:hyprimate:window:close:options:paper:rotation_intensity", "How much the paper twists as it is crumpled.", Float{&SConfigValues::m_closePaperRotationIntensity, 0.22F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closePaperRotationIntensitySet},
    {"plugin:hyprimate:window:close:options:paper:settling", "How quickly paper motion settles and how much folded layers resist sliding. If set, this overrides the shared `settle_damping` for this animation.", Float{&SConfigValues::m_closePaperSettling, 0.45F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closePaperSettlingSet},
    {"plugin:hyprimate:window:close:options:paper:simulation_quality", "How much detail appears in the paper folds. `adaptive` uses the bundled paper package's default quality (Low) rather than choosing by window size or workload; `low`, `medium`, and `high` select that detail directly. Higher detail can cost more performance.", String{&SConfigValues::m_closePaperSimulationQuality, "adaptive", {CHOICES_5, false}}, &SConfigValues::m_closePaperSimulationQualitySet},
    {"plugin:hyprimate:window:close:options:cloth:duration", "Changes how long the curtain's top edge takes to carry it beyond the selected screen edge, in milliseconds.", Float{&SConfigValues::m_closeClothDuration, 900.0F, {.min = 0.0F}}, &SConfigValues::m_closeClothDurationSet},
    {"plugin:hyprimate:window:close:options:cloth:default_animation_edge", "Chooses the preferred closing edge for the last window on a workspace when `side` is `auto`. If the chosen edge cannot be used, another valid edge is used.", String{&SConfigValues::m_closeClothDefaultAnimationEdge, "bottom", {CHOICES_1, false}}, &SConfigValues::m_closeClothDefaultAnimationEdgeSet},
    {"plugin:hyprimate:window:close:options:cloth:side", "Chooses where the window leaves: `auto` uses the side where it appeared, `nearest` the nearest valid edge, `origin` the edge it opened from, or a fixed edge. An unusable choice falls back to normal edge selection.", String{&SConfigValues::m_closeClothSide, "auto", {CHOICES_8, false}}, &SConfigValues::m_closeClothSideSet},
    {"plugin:hyprimate:window:close:options:cloth:edge_bounds", "Chooses whether the closing edge is selected from the screen or the work area, which is the screen minus bars and reserved areas. The cloth still travels beyond the screen before disappearing.", String{&SConfigValues::m_closeClothEdgeBounds, "screen", {CHOICES_2, false}}, &SConfigValues::m_closeClothEdgeBoundsSet},
    {"plugin:hyprimate:window:close:options:cloth:flutter", "Changes the gusts that ripple the cloth. Zero removes flutter, but gravity still moves the window.", Float{&SConfigValues::m_closeClothFlutter, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closeClothFlutterSet},
    {"plugin:hyprimate:window:close:options:cloth:shading", "Changes the light and shadow on the cloth folds. Zero removes the lighting.", Float{&SConfigValues::m_closeClothShading, 0.7F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closeClothShadingSet},
    {"plugin:hyprimate:window:close:options:cloth:shine", "Changes the highlights on the cloth folds. Zero removes them.", Float{&SConfigValues::m_closeClothShine, 0.0F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closeClothShineSet},
    {"plugin:hyprimate:window:close:options:cloth:variation", "Changes how much the cloth motion varies between windows. Zero gives every window the same motion.", Float{&SConfigValues::m_closeClothVariation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closeClothVariationSet},
    {"plugin:hyprimate:window:close:options:swarm:duration", "Changes how long the swarm takes to break up and leave the window, in milliseconds.", Float{&SConfigValues::m_closeSwarmDuration, 0.0F, {.min = 0.0F}}, &SConfigValues::m_closeSwarmDurationSet},
    {"plugin:hyprimate:window:close:options:swarm:lone_window_sides", "Chooses the screen sides creatures leave through for the last window on a workspace. Other windows use the side where they sit.", String{&SConfigValues::m_closeSwarmLoneWindowSides, "all", {CHOICES_6, true}}, &SConfigValues::m_closeSwarmLoneWindowSidesSet},
    {"plugin:hyprimate:window:close:options:bubble:duration", "How long the bubble takes to thin, tear into strands and droplets, and disappear, in milliseconds.", Float{&SConfigValues::m_closeBubbleDuration, 420.0F, {.min = 0.0F}}, &SConfigValues::m_closeBubbleDurationSet},
    {"plugin:hyprimate:window:close:options:smoke:duration", "Sets how long the closing window takes to gather into smoke and leave, in milliseconds. Trailing wisps can fade briefly afterward.", Float{&SConfigValues::m_closeSmokeDuration, 1600.0F, {.min = 0.0F}}, &SConfigValues::m_closeSmokeDurationSet},
    {"plugin:hyprimate:window:close:options:smoke:turbulence", "Changes the strength of rolling folds and curling wisps in the smoke.", Float{&SConfigValues::m_closeSmokeTurbulence, 0.65F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closeSmokeTurbulenceSet},
    {"plugin:hyprimate:window:close:options:smoke:direction", "Chooses where closing smoke goes: `inside` gathers it at a random point in the window; an edge draws it toward that screen edge. An edge the window does not face uses liquid's `default_animation_edge` choice instead.", String{&SConfigValues::m_closeSmokeDirection, "bottom", {CHOICES_7, false}}, &SConfigValues::m_closeSmokeDirectionSet},
    {"plugin:hyprimate:window:movement:options:swarm:sprite", "Changes the creatures that carry the window. Use a sprite name from the sprites directory, with or without .png, or a PNG path; the image must have four columns and two rows of frames, with transparency shaping each creature.", String{&SConfigValues::m_movementSwarmSprite, "spider"}, &SConfigValues::m_movementSwarmSpriteSet},
    {"plugin:hyprimate:window:movement:options:swarm:count", "Changes how many creatures carry each window. Fewer creatures carry larger pieces.", Int{&SConfigValues::m_movementSwarmCount, 250, {.min = 1, .max = 400}}, &SConfigValues::m_movementSwarmCountSet},
    {"plugin:hyprimate:window:movement:options:swarm:speed", "Changes how fast the creatures travel, in pixels per second.", Float{&SConfigValues::m_movementSwarmSpeed, 1400.0F, {.min = 100.0F, .max = 6000.0F}}, &SConfigValues::m_movementSwarmSpeedSet},
    {"plugin:hyprimate:window:movement:options:swarm:stagger", "Spreads the creatures' arrivals or departures over this many seconds in random order. Moving a window releases them over half that time; zero makes them move together.", Float{&SConfigValues::m_movementSwarmStagger, 0.6F, {.min = 0.0F, .max = 3.0F}}, &SConfigValues::m_movementSwarmStaggerSet},
    {"plugin:hyprimate:window:movement:options:swarm:cohesion", "Changes how closely nearby creatures travel together. Zero lets each find its own way.", Float{&SConfigValues::m_movementSwarmCohesion, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementSwarmCohesionSet},
    {"plugin:hyprimate:window:movement:options:swarm:separation", "Changes how much creatures avoid and bump into each other. Zero lets them pass through each other.", Float{&SConfigValues::m_movementSwarmSeparation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementSwarmSeparationSet},
    {"plugin:hyprimate:window:movement:options:swarm:agility", "Changes how quickly creatures accelerate and turn. Higher values keep them together during faster movement; lower values let them spread out and trail farther behind.", Float{&SConfigValues::m_movementSwarmAgility, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementSwarmAgilitySet},
    {"plugin:hyprimate:window:movement:options:swarm:settling", "Changes how quickly creatures regroup and merge back into the window. Lower values make them mill about longer.", Float{&SConfigValues::m_movementSwarmSettling, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementSwarmSettlingSet},
    {"plugin:hyprimate:window:movement:options:swarm:wander", "Changes how much creatures wander and hesitate on their way. Zero makes them follow their routes steadily.", Float{&SConfigValues::m_movementSwarmWander, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementSwarmWanderSet},
    {"plugin:hyprimate:window:movement:options:swarm:variation", "Changes how much creatures differ in speed, grip and curved paths. Zero makes them travel straight and alike.", Float{&SConfigValues::m_movementSwarmVariation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_movementSwarmVariationSet},
    {"plugin:hyprimate:window:open:options:swarm:sprite", "Changes the creatures that carry the window. Use a sprite name from the sprites directory, with or without .png, or a PNG path; the image must have four columns and two rows of frames, with transparency shaping each creature.", String{&SConfigValues::m_openSwarmSprite, "spider"}, &SConfigValues::m_openSwarmSpriteSet},
    {"plugin:hyprimate:window:open:options:swarm:count", "Changes how many creatures carry each window. Fewer creatures carry larger pieces.", Int{&SConfigValues::m_openSwarmCount, 250, {.min = 1, .max = 400}}, &SConfigValues::m_openSwarmCountSet},
    {"plugin:hyprimate:window:open:options:swarm:speed", "Changes how fast the creatures travel, in pixels per second.", Float{&SConfigValues::m_openSwarmSpeed, 1400.0F, {.min = 100.0F, .max = 6000.0F}}, &SConfigValues::m_openSwarmSpeedSet},
    {"plugin:hyprimate:window:open:options:swarm:stagger", "Spreads the creatures' arrivals or departures over this many seconds in random order. Moving a window releases them over half that time; zero makes them move together.", Float{&SConfigValues::m_openSwarmStagger, 0.6F, {.min = 0.0F, .max = 3.0F}}, &SConfigValues::m_openSwarmStaggerSet},
    {"plugin:hyprimate:window:open:options:swarm:cohesion", "Changes how closely nearby creatures travel together. Zero lets each find its own way.", Float{&SConfigValues::m_openSwarmCohesion, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openSwarmCohesionSet},
    {"plugin:hyprimate:window:open:options:swarm:separation", "Changes how much creatures avoid and bump into each other. Zero lets them pass through each other.", Float{&SConfigValues::m_openSwarmSeparation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openSwarmSeparationSet},
    {"plugin:hyprimate:window:open:options:swarm:agility", "Changes how quickly creatures accelerate and turn. Higher values keep them together during faster movement; lower values let them spread out and trail farther behind.", Float{&SConfigValues::m_openSwarmAgility, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openSwarmAgilitySet},
    {"plugin:hyprimate:window:open:options:swarm:settling", "Changes how quickly creatures regroup and merge back into the window. Lower values make them mill about longer.", Float{&SConfigValues::m_openSwarmSettling, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openSwarmSettlingSet},
    {"plugin:hyprimate:window:open:options:swarm:wander", "Changes how much creatures wander and hesitate on their way. Zero makes them follow their routes steadily.", Float{&SConfigValues::m_openSwarmWander, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openSwarmWanderSet},
    {"plugin:hyprimate:window:open:options:swarm:variation", "Changes how much creatures differ in speed, grip and curved paths. Zero makes them travel straight and alike.", Float{&SConfigValues::m_openSwarmVariation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_openSwarmVariationSet},
    {"plugin:hyprimate:window:close:options:swarm:sprite", "Changes the creatures that carry the window. Use a sprite name from the sprites directory, with or without .png, or a PNG path; the image must have four columns and two rows of frames, with transparency shaping each creature.", String{&SConfigValues::m_closeSwarmSprite, "spider"}, &SConfigValues::m_closeSwarmSpriteSet},
    {"plugin:hyprimate:window:close:options:swarm:count", "Changes how many creatures carry each window. Fewer creatures carry larger pieces.", Int{&SConfigValues::m_closeSwarmCount, 250, {.min = 1, .max = 400}}, &SConfigValues::m_closeSwarmCountSet},
    {"plugin:hyprimate:window:close:options:swarm:speed", "Changes how fast the creatures travel, in pixels per second.", Float{&SConfigValues::m_closeSwarmSpeed, 1400.0F, {.min = 100.0F, .max = 6000.0F}}, &SConfigValues::m_closeSwarmSpeedSet},
    {"plugin:hyprimate:window:close:options:swarm:stagger", "Spreads the creatures' arrivals or departures over this many seconds in random order. Moving a window releases them over half that time; zero makes them move together.", Float{&SConfigValues::m_closeSwarmStagger, 0.6F, {.min = 0.0F, .max = 3.0F}}, &SConfigValues::m_closeSwarmStaggerSet},
    {"plugin:hyprimate:window:close:options:swarm:cohesion", "Changes how closely nearby creatures travel together. Zero lets each find its own way.", Float{&SConfigValues::m_closeSwarmCohesion, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closeSwarmCohesionSet},
    {"plugin:hyprimate:window:close:options:swarm:separation", "Changes how much creatures avoid and bump into each other. Zero lets them pass through each other.", Float{&SConfigValues::m_closeSwarmSeparation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closeSwarmSeparationSet},
    {"plugin:hyprimate:window:close:options:swarm:agility", "Changes how quickly creatures accelerate and turn. Higher values keep them together during faster movement; lower values let them spread out and trail farther behind.", Float{&SConfigValues::m_closeSwarmAgility, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closeSwarmAgilitySet},
    {"plugin:hyprimate:window:close:options:swarm:settling", "Changes how quickly creatures regroup and merge back into the window. Lower values make them mill about longer.", Float{&SConfigValues::m_closeSwarmSettling, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closeSwarmSettlingSet},
    {"plugin:hyprimate:window:close:options:swarm:wander", "Changes how much creatures wander and hesitate on their way. Zero makes them follow their routes steadily.", Float{&SConfigValues::m_closeSwarmWander, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closeSwarmWanderSet},
    {"plugin:hyprimate:window:close:options:swarm:variation", "Changes how much creatures differ in speed, grip and curved paths. Zero makes them travel straight and alike.", Float{&SConfigValues::m_closeSwarmVariation, 0.5F, {.min = 0.0F, .max = 1.0F}}, &SConfigValues::m_closeSwarmVariationSet},
};
} // namespace

void registerConfigValues(HANDLE handle, SConfigValues& values) {
    for (const auto& entry : REGISTRATIONS) {
        std::visit([&](const auto& slot) {
            using Spec = std::remove_cvref_t<decltype(slot)>;
            using Value = typename Spec::Type;
            auto& value = values.*slot.member;
            if constexpr (std::is_same_v<Spec, String>) {
                SStringValueOptions options{};
                if (!slot.options.choices.empty()) {
                    options.validator = [key = entry.key, rules = slot.options](const Config::STRING& input) {
                        return validate_config_value(input, key, rules.choices, rules.comma_separated);
                    };
                }
                value = makeShared<Value>(entry.key, entry.description, slot.initial, std::move(options));
            } else if constexpr (std::is_same_v<Spec, Float> || std::is_same_v<Spec, Int>) {
                value = makeShared<Value>(entry.key, entry.description, slot.initial, std::remove_cvref_t<decltype(slot.options)>{slot.options});
            } else {
                value = makeShared<Value>(entry.key, entry.description, slot.initial);
            }
        }, entry.slot);
    }
    for (const auto& entry : REGISTRATIONS) {
        if (!std::visit([&](const auto& slot) {
                return HyprlandAPI::addConfigValueV2(handle, values.*slot.member);
            }, entry.slot)) {
            throw std::runtime_error("[hyprimate] failed to register configuration values");
        }
    }
    for (const auto& entry : REGISTRATIONS) {
        std::visit([&](auto flag) {
            if constexpr (!std::is_same_v<decltype(flag), std::monostate>) {
                (values.*flag).bind(entry.key);
            }
        }, entry.set_flag);
    }
}

} // namespace hyprimate::config
