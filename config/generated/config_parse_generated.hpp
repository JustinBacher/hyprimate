// Generated from config/settings.json; do not edit.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "config_settings_generated.hpp"

namespace hyprimate::config {

namespace detail {
template <class Value>
inline decltype(auto) read_value(const Value& entry) {
    if constexpr (requires { entry->value(); }) {
        return entry->value();
    } else if constexpr (requires { entry.value(); }) {
        return entry.value();
    } else {
        return (entry);
    }
}

template <class Flag>
inline bool was_set(const Flag& flag) {
    if constexpr (requires { flag.setByUser(); }) {
        return flag.setByUser();
    } else {
        return static_cast<bool>(flag);
    }
}

// Non-finite values read as the schema minimum, which turns a strength or drain off.
inline double clamp_float(float value, double low, double high) noexcept {
    return std::isfinite(value) ? std::clamp(static_cast<double>(value), low, high) : low;
}

inline double clamp_float(float value, double low) noexcept {
    return std::isfinite(value) ? std::max(static_cast<double>(value), low) : low;
}

inline int clamp_int(long long value, long long low, long long high) noexcept {
    return static_cast<int>(std::clamp(value, low, high));
}

template <class E, std::size_t Size>
inline E parse_choice(const std::string& text, const std::array<std::pair<std::string_view, E>, Size>& choices, E fallback) noexcept {
    for (const auto& [name, value] : choices) {
        if (text == name) {
            return value;
        }
    }
    return fallback;
}

template <class E>
inline std::optional<Flags<E>> parse_set_flags(const std::string& text, std::string_view all_keyword, std::uint8_t all_bits,
    const std::pair<std::string_view, std::uint8_t>* choices, std::size_t count) noexcept {
    Flags<E> result;
    std::size_t start = 0;
    while (true) {
        const auto END = text.find(',', start);
        const auto FIRST = text.find_first_not_of(" \t", start);
        if (FIRST == std::string::npos || (END != std::string::npos && FIRST >= END)) {
            return std::nullopt;
        }
        const auto LAST = text.find_last_not_of(" \t", END == std::string::npos ? END : END - 1);
        const auto LENGTH = (LAST - FIRST) + 1;
        const std::string_view token{text.data() + FIRST, LENGTH};
        if (token == all_keyword) {
            result.bits = all_bits;
        } else {
            bool found = false;
            for (std::size_t i = 0; i < count; ++i) {
                if (token == choices[i].first) {
                    result.bits = static_cast<std::uint8_t>(result.bits | choices[i].second);
                    found = true;
                    break;
                }
            }
            if (!found) {
                return std::nullopt;
            }
        }
        if (END == std::string::npos) {
            break;
        }
        start = END + 1;
    }
    return result;
}

inline BubbleShape parse_bubble_shape(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, BubbleShape>, 3> CHOICES{{{"pillow", BubbleShape::Pillow}, {"ellipse", BubbleShape::Ellipse}, {"circle", BubbleShape::Circle}}};
    return parse_choice(text, CHOICES, BubbleShape::Pillow);
}

inline LiquidDefaultAnimationEdge parse_liquid_default_animation_edge(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, LiquidDefaultAnimationEdge>, 4> CHOICES{{{"bottom", LiquidDefaultAnimationEdge::Bottom}, {"top", LiquidDefaultAnimationEdge::Top}, {"left", LiquidDefaultAnimationEdge::Left}, {"right", LiquidDefaultAnimationEdge::Right}}};
    return parse_choice(text, CHOICES, LiquidDefaultAnimationEdge::Bottom);
}

inline LiquidEdgeBounds parse_liquid_edge_bounds(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, LiquidEdgeBounds>, 2> CHOICES{{{"screen", LiquidEdgeBounds::Screen}, {"work_area", LiquidEdgeBounds::WorkArea}}};
    return parse_choice(text, CHOICES, LiquidEdgeBounds::Screen);
}

inline PaperCrumpleOrigin parse_paper_crumple_origin(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, PaperCrumpleOrigin>, 7> CHOICES{{{"center", PaperCrumpleOrigin::Center}, {"random", PaperCrumpleOrigin::Random}, {"cursor", PaperCrumpleOrigin::Cursor}, {"left", PaperCrumpleOrigin::Left}, {"right", PaperCrumpleOrigin::Right}, {"top", PaperCrumpleOrigin::Top}, {"bottom", PaperCrumpleOrigin::Bottom}}};
    return parse_choice(text, CHOICES, PaperCrumpleOrigin::Center);
}

inline PaperForceDirection parse_paper_force_direction(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, PaperForceDirection>, 3> CHOICES{{{"inward", PaperForceDirection::Inward}, {"directional", PaperForceDirection::Directional}, {"rotational", PaperForceDirection::Rotational}}};
    return parse_choice(text, CHOICES, PaperForceDirection::Inward);
}

inline PaperSimulationQuality parse_paper_simulation_quality(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, PaperSimulationQuality>, 4> CHOICES{{{"adaptive", PaperSimulationQuality::Adaptive}, {"low", PaperSimulationQuality::Low}, {"medium", PaperSimulationQuality::Medium}, {"high", PaperSimulationQuality::High}}};
    return parse_choice(text, CHOICES, PaperSimulationQuality::Adaptive);
}

inline ClothDefaultAnimationEdge parse_cloth_default_animation_edge(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, ClothDefaultAnimationEdge>, 4> CHOICES{{{"bottom", ClothDefaultAnimationEdge::Bottom}, {"top", ClothDefaultAnimationEdge::Top}, {"left", ClothDefaultAnimationEdge::Left}, {"right", ClothDefaultAnimationEdge::Right}}};
    return parse_choice(text, CHOICES, ClothDefaultAnimationEdge::Bottom);
}

inline ClothEdgeBounds parse_cloth_edge_bounds(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, ClothEdgeBounds>, 2> CHOICES{{{"screen", ClothEdgeBounds::Screen}, {"work_area", ClothEdgeBounds::WorkArea}}};
    return parse_choice(text, CHOICES, ClothEdgeBounds::Screen);
}

inline std::optional<Flags<SwarmLoneWindowSides>> parse_swarm_lone_window_sides(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, std::uint8_t>, 4> CHOICES{{{"top", 1U}, {"bottom", 2U}, {"left", 4U}, {"right", 8U}}};
    return parse_set_flags<SwarmLoneWindowSides>(text, "all", 15U, CHOICES.data(), CHOICES.size());
}

inline SmokeDirection parse_smoke_direction(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, SmokeDirection>, 5> CHOICES{{{"inside", SmokeDirection::Inside}, {"top", SmokeDirection::Top}, {"bottom", SmokeDirection::Bottom}, {"left", SmokeDirection::Left}, {"right", SmokeDirection::Right}}};
    return parse_choice(text, CHOICES, SmokeDirection::Inside);
}

inline LiquidSide parse_liquid_side(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, LiquidSide>, 7> CHOICES{{{"auto", LiquidSide::Auto}, {"nearest", LiquidSide::Nearest}, {"origin", LiquidSide::Origin}, {"top", LiquidSide::Top}, {"bottom", LiquidSide::Bottom}, {"left", LiquidSide::Left}, {"right", LiquidSide::Right}}};
    return parse_choice(text, CHOICES, LiquidSide::Auto);
}

inline ClothSide parse_cloth_side(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, ClothSide>, 7> CHOICES{{{"auto", ClothSide::Auto}, {"nearest", ClothSide::Nearest}, {"origin", ClothSide::Origin}, {"top", ClothSide::Top}, {"bottom", ClothSide::Bottom}, {"left", ClothSide::Left}, {"right", ClothSide::Right}}};
    return parse_choice(text, CHOICES, ClothSide::Auto);
}

inline WorkspaceStyle parse_workspace_style(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, WorkspaceStyle>, 5> CHOICES{{{"rotation", WorkspaceStyle::Rotation}, {"planet_hop", WorkspaceStyle::PlanetHop}, {"cube", WorkspaceStyle::Cube}, {"lava", WorkspaceStyle::Lava}, {"none", WorkspaceStyle::None}}};
    return parse_choice(text, CHOICES, WorkspaceStyle::None);
}

inline RotationGapFillStyle parse_rotation_gap_fill_style(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, RotationGapFillStyle>, 4> CHOICES{{{"morph", RotationGapFillStyle::Morph}, {"background", RotationGapFillStyle::Background}, {"wallpaper", RotationGapFillStyle::Wallpaper}, {"still", RotationGapFillStyle::Still}}};
    return parse_choice(text, CHOICES, RotationGapFillStyle::Still);
}

inline PlanetHopWindowMode parse_planet_hop_window_mode(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, PlanetHopWindowMode>, 3> CHOICES{{{"surface", PlanetHopWindowMode::Surface}, {"floating", PlanetHopWindowMode::Floating}, {"fade", PlanetHopWindowMode::Fade}}};
    return parse_choice(text, CHOICES, PlanetHopWindowMode::Surface);
}

inline PlanetHopOverlayMode parse_planet_hop_overlay_mode(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, PlanetHopOverlayMode>, 3> CHOICES{{{"world", PlanetHopOverlayMode::World}, {"hud", PlanetHopOverlayMode::Hud}, {"fade", PlanetHopOverlayMode::Fade}}};
    return parse_choice(text, CHOICES, PlanetHopOverlayMode::Fade);
}

inline PlanetHopPlanetLayout parse_planet_hop_planet_layout(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, PlanetHopPlanetLayout>, 4> CHOICES{{{"focused", PlanetHopPlanetLayout::Focused}, {"monitor", PlanetHopPlanetLayout::Monitor}, {"all", PlanetHopPlanetLayout::All}, {"solar_system", PlanetHopPlanetLayout::SolarSystem}}};
    return parse_choice(text, CHOICES, PlanetHopPlanetLayout::Focused);
}

inline CubeVariant parse_cube_variant(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, CubeVariant>, 2> CHOICES{{{"solid", CubeVariant::Solid}, {"inside_out", CubeVariant::InsideOut}}};
    return parse_choice(text, CHOICES, CubeVariant::Solid);
}

inline LavaVariant parse_lava_variant(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, LavaVariant>, 4> CHOICES{{{"cooling_flow", LavaVariant::CoolingFlow}, {"basalt_flow", LavaVariant::BasaltFlow}, {"pahoehoe", LavaVariant::Pahoehoe}, {"crust_plates", LavaVariant::CrustPlates}}};
    return parse_choice(text, CHOICES, LavaVariant::CrustPlates);
}

inline LavaWindowBehavior parse_lava_window_behavior(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, LavaWindowBehavior>, 2> CHOICES{{{"melt_with_workspace", LavaWindowBehavior::MeltWithWorkspace}, {"burn_up", LavaWindowBehavior::BurnUp}}};
    return parse_choice(text, CHOICES, LavaWindowBehavior::MeltWithWorkspace);
}

inline Style parse_style(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, Style>, 10> CHOICES{{{"liquid", Style::Liquid}, {"paper", Style::Paper}, {"cloth", Style::Cloth}, {"swarm", Style::Swarm}, {"bubble", Style::Bubble}, {"smoke", Style::Smoke}, {"burn", Style::Burn}, {"construction", Style::Construction}, {"shred", Style::Shred}, {"none", Style::None}}};
    return parse_choice(text, CHOICES, Style::None);
}

inline BurnFinish parse_burn_finish(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, BurnFinish>, 3> CHOICES{{{"ember", BurnFinish::Ember}, {"scorch", BurnFinish::Scorch}, {"erradicate", BurnFinish::Erradicate}}};
    return parse_choice(text, CHOICES, BurnFinish::Ember);
}

inline BurnClosingStyle parse_burn_closing_style(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, BurnClosingStyle>, 2> CHOICES{{{"consume", BurnClosingStyle::Consume}, {"curl", BurnClosingStyle::Curl}}};
    return parse_choice(text, CHOICES, BurnClosingStyle::Curl);
}

inline BurnDebrisDirection parse_burn_debris_direction(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, BurnDebrisDirection>, 4> CHOICES{{{"natural", BurnDebrisDirection::Natural}, {"fall", BurnDebrisDirection::Fall}, {"rise", BurnDebrisDirection::Rise}, {"wind", BurnDebrisDirection::Wind}}};
    return parse_choice(text, CHOICES, BurnDebrisDirection::Natural);
}

inline ConstructionVariant parse_construction_variant(const std::string& text) noexcept {
    constexpr std::array<std::pair<std::string_view, ConstructionVariant>, 4> CHOICES{{{"native", ConstructionVariant::Native}, {"crew_carry", ConstructionVariant::CrewCarry}, {"crane", ConstructionVariant::Crane}, {"piece_by_piece", ConstructionVariant::PieceByPiece}}};
    return parse_choice(text, CHOICES, ConstructionVariant::CrewCarry);
}

} // namespace detail

// NOLINTNEXTLINE(readability-function-cognitive-complexity): Schema-generated reads include per-setting inheritance decisions.
template <class Values>
inline SConfig resolveConfig(const Values& values) {
    SConfig config;
    config.construction.shared.duration = detail::clamp_float(detail::read_value(values.m_globalConstructionDuration), 0.0F);
    config.burn.shared.duration = detail::clamp_float(detail::read_value(values.m_globalBurnDuration), 0.0F);
    config.paper.shared.weight = detail::clamp_float(detail::read_value(values.m_globalPaperWeight), 0.0F, 1.0F);
    config.paper.shared.friction = detail::clamp_float(detail::read_value(values.m_globalPaperFriction), 0.0F, 1.0F);
    config.liquid.shared.strength = detail::clamp_float(detail::read_value(values.m_globalLiquidStrength), 0.0F, 1.5F);
    config.liquid.shared.viscosity = detail::clamp_float(detail::read_value(values.m_globalLiquidViscosity), 0.0F, 1.0F);
    config.liquid.shared.elasticity = detail::clamp_float(detail::read_value(values.m_globalLiquidElasticity), 0.0F, 1.0F);
    config.liquid.shared.momentum = detail::clamp_float(detail::read_value(values.m_globalLiquidMomentum), 0.0F, 1.0F);
    config.liquid.shared.variation = detail::clamp_float(detail::read_value(values.m_globalLiquidVariation), 0.0F, 1.0F);
    config.cloth.shared.strength = detail::clamp_float(detail::read_value(values.m_globalClothStrength), 0.0F, 1.5F);
    config.cloth.shared.springiness = detail::clamp_float(detail::read_value(values.m_globalClothSpringiness), 0.0F, 1.0F);
    config.cloth.shared.gravity = detail::clamp_float(detail::read_value(values.m_globalClothGravity), 0.0F, 3.0F);
    config.cloth.shared.flutter = detail::clamp_float(detail::read_value(values.m_globalClothFlutter), 0.0F, 1.0F);
    config.cloth.shared.shading = detail::clamp_float(detail::read_value(values.m_globalClothShading), 0.0F, 1.0F);
    config.cloth.shared.shine = detail::clamp_float(detail::read_value(values.m_globalClothShine), 0.0F, 1.0F);
    config.cloth.shared.variation = detail::clamp_float(detail::read_value(values.m_globalClothVariation), 0.0F, 1.0F);
    config.bubble.shared.strength = detail::clamp_float(detail::read_value(values.m_globalBubbleStrength), 0.0F, 1.5F);
    config.bubble.shared.microbubbles = detail::clamp_float(detail::read_value(values.m_globalBubbleMicrobubbles), 0.0F, 1.0F);
    config.bubble.shared.trail = detail::clamp_float(detail::read_value(values.m_globalBubbleTrail), 0.0F, 1.0F);
    config.bubble.shared.shape = detail::parse_bubble_shape(detail::read_value(values.m_globalBubbleShape));
    config.bubble.shared.roundness = detail::clamp_float(detail::read_value(values.m_globalBubbleRoundness), 0.0F, 1.0F);
    config.bubble.shared.shapeSpeed = detail::clamp_float(detail::read_value(values.m_globalBubbleShapeSpeed), 100.0F, 6000.0F);
    config.bubble.shared.transparency = detail::clamp_float(detail::read_value(values.m_globalBubbleTransparency), 0.0F, 1.0F);
    config.smoke.shared.strength = detail::clamp_float(detail::read_value(values.m_globalSmokeStrength), 0.0F, 1.5F);
    config.smoke.shared.turbulence = detail::clamp_float(detail::read_value(values.m_globalSmokeTurbulence), 0.0F, 1.0F);
    config.smoke.trail.amount = detail::clamp_float(detail::read_value(values.m_globalSmokeTrailAmount), 0.0F, 1.0F);
    config.liquid.shared.duration = detail::clamp_float(detail::read_value(values.m_globalLiquidDuration), 0.0F);
    config.liquid.shared.color = static_cast<std::uint32_t>(detail::read_value(values.m_globalLiquidColor));
    config.liquid.shared.defaultAnimationEdge = detail::parse_liquid_default_animation_edge(detail::read_value(values.m_globalLiquidDefaultAnimationEdge));
    config.liquid.shared.edgeBounds = detail::parse_liquid_edge_bounds(detail::read_value(values.m_globalLiquidEdgeBounds));
    config.liquid.shared.emergeDrag = detail::clamp_float(detail::read_value(values.m_globalLiquidEmergeDrag), 0.0F, 1.0F);
    config.paper.shared.duration = detail::clamp_float(detail::read_value(values.m_globalPaperDuration), 0.0F);
    config.paper.shared.crumpliness = detail::clamp_float(detail::read_value(values.m_globalPaperCrumpliness), 0.0F, 1.0F);
    config.paper.shared.shading = detail::clamp_float(detail::read_value(values.m_globalPaperShading), 0.0F, 1.0F);
    config.paper.shared.variation = detail::clamp_float(detail::read_value(values.m_globalPaperVariation), 0.0F, 1.0F);
    config.paper.shared.foldDensity = detail::clamp_float(detail::read_value(values.m_globalPaperFoldDensity), 0.0F, 1.0F);
    config.paper.shared.paperStiffness = detail::clamp_float(detail::read_value(values.m_globalPaperPaperStiffness), 0.0F, 1.0F);
    config.paper.shared.crumpleSize = detail::clamp_float(detail::read_value(values.m_globalPaperCrumpleSize), 0.1F, 0.45F);
    config.paper.shared.crumpleOrigin = detail::parse_paper_crumple_origin(detail::read_value(values.m_globalPaperCrumpleOrigin));
    config.paper.shared.forceDirection = detail::parse_paper_force_direction(detail::read_value(values.m_globalPaperForceDirection));
    config.paper.shared.rotationIntensity = detail::clamp_float(detail::read_value(values.m_globalPaperRotationIntensity), 0.0F, 1.0F);
    config.paper.shared.settling = detail::clamp_float(detail::read_value(values.m_globalPaperSettling), 0.0F, 1.0F);
    config.paper.shared.simulationQuality = detail::parse_paper_simulation_quality(detail::read_value(values.m_globalPaperSimulationQuality));
    config.cloth.shared.duration = detail::clamp_float(detail::read_value(values.m_globalClothDuration), 0.0F);
    config.cloth.shared.defaultAnimationEdge = detail::parse_cloth_default_animation_edge(detail::read_value(values.m_globalClothDefaultAnimationEdge));
    config.cloth.shared.edgeBounds = detail::parse_cloth_edge_bounds(detail::read_value(values.m_globalClothEdgeBounds));
    config.swarm.shared.duration = detail::clamp_float(detail::read_value(values.m_globalSwarmDuration), 0.0F);
    config.swarm.shared.loneWindowSides = detail::parse_swarm_lone_window_sides(detail::read_value(values.m_globalSwarmLoneWindowSides)).value_or(Flags<SwarmLoneWindowSides>{15});
    config.bubble.shared.duration = detail::clamp_float(detail::read_value(values.m_globalBubbleDuration), 0.0F);
    config.smoke.shared.duration = detail::clamp_float(detail::read_value(values.m_globalSmokeDuration), 0.0F);
    config.smoke.shared.direction = detail::parse_smoke_direction(detail::read_value(values.m_globalSmokeDirection));
    config.shred.shared.duration = detail::clamp_float(detail::read_value(values.m_globalShredDuration), 0.0F);
    config.liquid.shared.side = detail::parse_liquid_side(detail::read_value(values.m_globalLiquidSide));
    config.liquid.shared.splash = detail::read_value(values.m_globalLiquidSplash);
    config.cloth.shared.side = detail::parse_cloth_side(detail::read_value(values.m_globalClothSide));
    config.workspace.enabled = detail::read_value(values.m_workspaceEnabled);
    config.workspace.style = detail::parse_workspace_style(detail::read_value(values.m_workspaceStyle));
    config.workspace.effect = detail::read_value(values.m_workspaceEffect);
    config.workspace.effectParameters = detail::read_value(values.m_workspaceEffectParameters);
    config.workspace.effectDuration = detail::clamp_float(detail::read_value(values.m_workspaceEffectDuration), 0.0F, 60000.0F);
    config.workspace.rotation.duration = detail::clamp_float(detail::read_value(values.m_workspaceRotationDuration), 0.0F);
    config.workspace.rotation.curve = detail::read_value(values.m_workspaceRotationCurve);
    config.workspace.rotation.gapFillStyle = detail::parse_rotation_gap_fill_style(detail::read_value(values.m_workspaceRotationGapFillStyle));
    config.workspace.rotation.gapFillColor = static_cast<std::uint32_t>(detail::read_value(values.m_workspaceRotationGapFillColor));
    config.workspace.rotation.gapFillBlur = detail::clamp_float(detail::read_value(values.m_workspaceRotationGapFillBlur), 0.0F, 64.0F);
    config.workspace.rotation.keepOverlaysStatic = detail::read_value(values.m_workspaceRotationKeepOverlaysStatic);
    config.workspace.planetHop.windowMode = detail::parse_planet_hop_window_mode(detail::read_value(values.m_workspacePlanetHopWindowMode));
    config.workspace.planetHop.overlayMode = detail::parse_planet_hop_overlay_mode(detail::read_value(values.m_workspacePlanetHopOverlayMode));
    config.workspace.planetHop.planetLayout = detail::parse_planet_hop_planet_layout(detail::read_value(values.m_workspacePlanetHopPlanetLayout));
    config.workspace.planetHop.duration = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopDuration), 0.0F);
    config.workspace.planetHop.curve = detail::read_value(values.m_workspacePlanetHopCurve);
    config.workspace.planetHop.liveBoundary = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopLiveBoundary), 0.08F, 0.35F);
    config.workspace.planetHop.samplingQuality = detail::clamp_int(detail::read_value(values.m_workspacePlanetHopSamplingQuality), 0, 2);
    config.workspace.planetHop.planetSize = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopPlanetSize), 0.1F, 4.0F);
    config.workspace.planetHop.planetSeparation = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopPlanetSeparation), 1.0F, 20.0F);
    config.workspace.planetHop.solarVerticalSpread = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopSolarVerticalSpread), 0.0F, 2.0F);
    config.workspace.planetHop.solarBackgroundScale = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopSolarBackgroundScale), 0.25F, 1.0F);
    config.workspace.planetHop.planetCoverage = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopPlanetCoverage), 0.1F, 1.0F);
    config.workspace.planetHop.indirectBrightness = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopIndirectBrightness), 0.0F, 1.0F);
    config.workspace.planetHop.elevation = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopElevation), 0.0F, 1.0F);
    config.workspace.planetHop.fade = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopFade), 0.0F, 1.0F);
    config.workspace.planetHop.rotationEnabled = detail::read_value(values.m_workspacePlanetHopRotationEnabled);
    config.workspace.planetHop.rotationLimit = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopRotationLimit), 0.0F, 3.14F);
    config.workspace.planetHop.starsEnabled = detail::read_value(values.m_workspacePlanetHopStarsEnabled);
    config.workspace.planetHop.starDensity = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopStarDensity), 0.0F, 1.0F);
    config.workspace.planetHop.starParallax = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopStarParallax), 0.0F, 2.0F);
    config.workspace.planetHop.atmosphereEnabled = detail::read_value(values.m_workspacePlanetHopAtmosphereEnabled);
    config.workspace.planetHop.atmosphereIntensity = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopAtmosphereIntensity), 0.0F, 1.0F);
    config.workspace.planetHop.atmosphereThickness = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopAtmosphereThickness), 0.0F, 1.0F);
    config.workspace.planetHop.lightingEnabled = detail::read_value(values.m_workspacePlanetHopLightingEnabled);
    config.workspace.planetHop.lightDirectionX = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopLightDirectionX), -1.0F, 1.0F);
    config.workspace.planetHop.lightDirectionY = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopLightDirectionY), -1.0F, 1.0F);
    config.workspace.planetHop.lightDirectionZ = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopLightDirectionZ), -1.0F, 1.0F);
    config.workspace.planetHop.nightBrightness = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopNightBrightness), 0.0F, 1.0F);
    config.workspace.planetHop.cloudsEnabled = detail::read_value(values.m_workspacePlanetHopCloudsEnabled);
    config.workspace.planetHop.cloudCoverage = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopCloudCoverage), 0.0F, 1.0F);
    config.workspace.planetHop.cloudOpacity = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopCloudOpacity), 0.0F, 1.0F);
    config.workspace.planetHop.cloudSpeed = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopCloudSpeed), 0.0F, 1.0F);
    config.workspace.planetHop.depthEnabled = detail::read_value(values.m_workspacePlanetHopDepthEnabled);
    config.workspace.planetHop.depthStrength = detail::clamp_float(detail::read_value(values.m_workspacePlanetHopDepthStrength), 0.0F, 0.5F);
    config.workspace.planetHop.depthSource = detail::read_value(values.m_workspacePlanetHopDepthSource);
    config.workspace.cube.variant = detail::parse_cube_variant(detail::read_value(values.m_workspaceCubeVariant));
    config.workspace.cube.duration = detail::clamp_float(detail::read_value(values.m_workspaceCubeDuration), 0.0F);
    config.workspace.cube.curve = detail::read_value(values.m_workspaceCubeCurve);
    config.workspace.cube.solid.cubeTilt = detail::clamp_float(detail::read_value(values.m_workspaceCubeSolidCubeTilt), -20.0F, 20.0F);
    config.workspace.cube.solid.zoom = detail::clamp_float(detail::read_value(values.m_workspaceCubeSolidZoom), 0.0F, 1.0F);
    config.workspace.cube.insideOut.cubeTilt = detail::clamp_float(detail::read_value(values.m_workspaceCubeInsideOutCubeTilt), -20.0F, 20.0F);
    config.workspace.cube.insideOut.zoom = detail::clamp_float(detail::read_value(values.m_workspaceCubeInsideOutZoom), 0.0F, 1.0F);
    config.workspace.lava.variant = detail::parse_lava_variant(detail::read_value(values.m_workspaceLavaVariant));
    config.workspace.lava.windowBehavior = detail::parse_lava_window_behavior(detail::read_value(values.m_workspaceLavaWindowBehavior));
    config.workspace.lava.viscosity = detail::clamp_float(detail::read_value(values.m_workspaceLavaViscosity), 0.0F, 1.0F);
    config.workspace.lava.coolingRate = detail::clamp_float(detail::read_value(values.m_workspaceLavaCoolingRate), 0.0F, 1.0F);
    config.workspace.lava.crustAmount = detail::clamp_float(detail::read_value(values.m_workspaceLavaCrustAmount), 0.0F, 1.0F);
    config.workspace.lava.glowIntensity = detail::clamp_float(detail::read_value(values.m_workspaceLavaGlowIntensity), 0.0F, 1.0F);
    config.workspace.lava.detailPreservation = detail::clamp_float(detail::read_value(values.m_workspaceLavaDetailPreservation), 0.0F, 1.0F);
    config.workspace.lava.trailSmear = detail::clamp_float(detail::read_value(values.m_workspaceLavaTrailSmear), 0.0F, 1.0F);
    config.workspace.lava.edgeDrip = detail::clamp_float(detail::read_value(values.m_workspaceLavaEdgeDrip), 0.0F, 1.0F);
    config.workspace.lava.ashAmount = detail::clamp_float(detail::read_value(values.m_workspaceLavaAshAmount), 0.0F, 1.0F);
    config.workspace.lava.coolingFlow.leadingBulge = detail::clamp_float(detail::read_value(values.m_workspaceLavaCoolingFlowLeadingBulge), 0.0F, 1.0F);
    config.workspace.lava.coolingFlow.trailingStretch = detail::clamp_float(detail::read_value(values.m_workspaceLavaCoolingFlowTrailingStretch), 0.0F, 1.0F);
    config.workspace.lava.coolingFlow.moltenTurbulence = detail::clamp_float(detail::read_value(values.m_workspaceLavaCoolingFlowMoltenTurbulence), 0.0F, 1.0F);
    config.workspace.lava.basaltFlow.crustThickness = detail::clamp_float(detail::read_value(values.m_workspaceLavaBasaltFlowCrustThickness), 0.0F, 1.0F);
    config.workspace.lava.basaltFlow.fissureWidth = detail::clamp_float(detail::read_value(values.m_workspaceLavaBasaltFlowFissureWidth), 0.0F, 1.0F);
    config.workspace.lava.basaltFlow.emberVisibility = detail::clamp_float(detail::read_value(values.m_workspaceLavaBasaltFlowEmberVisibility), 0.0F, 1.0F);
    config.workspace.lava.basaltFlow.massDensity = detail::clamp_float(detail::read_value(values.m_workspaceLavaBasaltFlowMassDensity), 0.0F, 1.0F);
    config.workspace.lava.pahoehoe.ropeStrength = detail::clamp_float(detail::read_value(values.m_workspaceLavaPahoehoeRopeStrength), 0.0F, 1.0F);
    config.workspace.lava.pahoehoe.foldScale = detail::clamp_float(detail::read_value(values.m_workspaceLavaPahoehoeFoldScale), 0.0F, 1.0F);
    config.workspace.lava.pahoehoe.rippleSpeed = detail::clamp_float(detail::read_value(values.m_workspaceLavaPahoehoeRippleSpeed), 0.0F, 1.0F);
    config.workspace.lava.pahoehoe.surfaceRoll = detail::clamp_float(detail::read_value(values.m_workspaceLavaPahoehoeSurfaceRoll), 0.0F, 1.0F);
    config.workspace.lava.crustPlates.plateSize = detail::clamp_float(detail::read_value(values.m_workspaceLavaCrustPlatesPlateSize), 0.0F, 1.0F);
    config.workspace.lava.crustPlates.plateRigidity = detail::clamp_float(detail::read_value(values.m_workspaceLavaCrustPlatesPlateRigidity), 0.0F, 1.0F);
    config.workspace.lava.crustPlates.seamGlow = detail::clamp_float(detail::read_value(values.m_workspaceLavaCrustPlatesSeamGlow), 0.0F, 1.0F);
    config.workspace.lava.crustPlates.plateDrift = detail::clamp_float(detail::read_value(values.m_workspaceLavaCrustPlatesPlateDrift), 0.0F, 1.0F);
    config.workspace.lava.crustPlates.plateCompression = detail::clamp_float(detail::read_value(values.m_workspaceLavaCrustPlatesPlateCompression), 0.0F, 1.0F);
    config.workspace.lava.crustPlates.submeltVisibility = detail::clamp_float(detail::read_value(values.m_workspaceLavaCrustPlatesSubmeltVisibility), 0.0F, 1.0F);
    config.wallpaper.effect = detail::read_value(values.m_wallpaperEffect);
    config.wallpaper.effectParameters = detail::read_value(values.m_wallpaperEffectParameters);
    config.wallpaper.effectDuration = detail::clamp_int(detail::read_value(values.m_wallpaperEffectDuration), 0, 60000);
    config.wallpaper.sourceNamespace = detail::read_value(values.m_wallpaperSourceNamespace);
    config.enabled = detail::read_value(values.m_enabled);
    config.duringWorkspaceSwitch = detail::read_value(values.m_duringWorkspaceSwitch);
    config.style = detail::parse_style(detail::read_value(values.m_style));
    config.open.effect = detail::read_value(values.m_openEffect);
    config.close.effect = detail::read_value(values.m_closeEffect);
    config.open.effectParameters = detail::read_value(values.m_openEffectParameters);
    config.close.effectParameters = detail::read_value(values.m_closeEffectParameters);
    config.open.effectDuration = detail::clamp_float(detail::read_value(values.m_openEffectDuration), 0.0F, 60000.0F);
    config.close.effectDuration = detail::clamp_float(detail::read_value(values.m_closeEffectDuration), 0.0F, 60000.0F);
    config.move.shared.effect = detail::read_value(values.m_moveEffect);
    config.move.shared.effectParameters = detail::read_value(values.m_moveEffectParameters);
    config.move.shared.effectDuration = detail::clamp_float(detail::read_value(values.m_moveEffectDuration), 0.0F, 60000.0F);
    config.resize.shared.effect = detail::read_value(values.m_resizeEffect);
    config.resize.shared.effectParameters = detail::read_value(values.m_resizeEffectParameters);
    config.resize.shared.effectDuration = detail::clamp_float(detail::read_value(values.m_resizeEffectDuration), 0.0F, 60000.0F);
    config.construction.open.duration = detail::clamp_float((detail::was_set(values.m_openConstructionDurationSet) || !detail::was_set(values.m_globalConstructionDurationSet) ? detail::read_value(values.m_openConstructionDuration) : detail::read_value(values.m_globalConstructionDuration)), 0.0F);
    config.construction.close.duration = detail::clamp_float((detail::was_set(values.m_closeConstructionDurationSet) || !detail::was_set(values.m_globalConstructionDurationSet) ? detail::read_value(values.m_closeConstructionDuration) : detail::read_value(values.m_globalConstructionDuration)), 0.0F);
    config.construction.shared.workerSize = detail::clamp_float(detail::read_value(values.m_constructionWorkerSize), 0.0F, 2.0F);
    config.burn.shared.version = detail::clamp_int(detail::read_value(values.m_burnVersion), 1, 2);
    config.burn.fire.color = static_cast<std::uint32_t>(detail::read_value(values.m_burnFireColor));
    config.burn.fire.distance = detail::clamp_float(detail::read_value(values.m_burnFireDistance), 0.0F, 4000.0F);
    config.burn.fire.size = detail::clamp_float(detail::read_value(values.m_burnFireSize), 0.0F, 3.0F);
    config.burn.fire.lifetime = detail::clamp_float(detail::read_value(values.m_burnFireLifetime), 0.0F, 5.0F);
    config.burn.shared.finish = detail::parse_burn_finish(detail::read_value(values.m_burnFinish));
    config.burn.char_.color = static_cast<std::uint32_t>(detail::read_value(values.m_burnCharColor));
    config.burn.char_.opacity = detail::clamp_float(detail::read_value(values.m_burnCharOpacity), 0.0F, 1.0F);
    config.burn.char_.lifetime = detail::clamp_float(detail::read_value(values.m_burnCharLifetime), 0.0F, 5.0F);
    config.burn.shared.variation = detail::clamp_float(detail::read_value(values.m_burnVariation), 0.0F, 1.0F);
    config.burn.shared.fragmentDensity = detail::clamp_float(detail::read_value(values.m_burnFragmentDensity), 0.0F, 1.0F);
    config.burn.shared.emberDensity = detail::clamp_float(detail::read_value(values.m_burnEmberDensity), 0.0F, 1.0F);
    config.burn.shared.windDirection = detail::clamp_float(detail::read_value(values.m_burnWindDirection), 0.0F, 360.0F);
    config.burn.shared.windStrength = detail::clamp_float(detail::read_value(values.m_burnWindStrength), 0.0F, 1000.0F);
    config.burn.shared.gravityStrength = detail::clamp_float(detail::read_value(values.m_burnGravityStrength), 0.0F, 1800.0F);
    config.burn.shared.scorchLifetime = detail::clamp_float(detail::read_value(values.m_burnScorchLifetime), 0.0F, 10.0F);
    config.burn.shared.healingDuration = detail::clamp_float(detail::read_value(values.m_burnHealingDuration), 0.1F, 10.0F);
    config.burn.movement.smokeDensity = detail::clamp_float(detail::read_value(values.m_burnMovementSmokeDensity), 0.0F, 1.0F);
    config.burn.open.duration = detail::clamp_float((detail::was_set(values.m_openBurnDurationSet) || !detail::was_set(values.m_globalBurnDurationSet) ? detail::read_value(values.m_openBurnDuration) : detail::read_value(values.m_globalBurnDuration)), 0.0F);
    config.burn.close.duration = detail::clamp_float((detail::was_set(values.m_closeBurnDurationSet) || !detail::was_set(values.m_globalBurnDurationSet) ? detail::read_value(values.m_closeBurnDuration) : detail::read_value(values.m_globalBurnDuration)), 0.0F);
    config.burn.close.closingStyle = detail::parse_burn_closing_style(detail::read_value(values.m_burnClosingStyle));
    config.burn.close.debrisDirection = detail::parse_burn_debris_direction(detail::read_value(values.m_burnDebrisDirection));
    config.burn.close.curlIntensity = detail::clamp_float(detail::read_value(values.m_burnCurlIntensity), 0.0F, 1.0F);
    config.paper.shared.stiffness = detail::clamp_float(detail::read_value(values.m_paperStiffness), 0.0F, 1.0F);
    config.paper.shared.inertia = detail::clamp_float(detail::read_value(values.m_paperInertia), 0.0F, 1.0F);
    config.paper.shared.settleDamping = detail::clamp_float(detail::read_value(values.m_paperSettleDamping), 0.0F, 1.0F);
    config.paper.movement.weight = detail::clamp_float((detail::was_set(values.m_movementPaperWeightSet) || !detail::was_set(values.m_globalPaperWeightSet) ? detail::read_value(values.m_movementPaperWeight) : detail::read_value(values.m_globalPaperWeight)), 0.0F, 1.0F);
    config.paper.movement.friction = detail::clamp_float((detail::was_set(values.m_movementPaperFrictionSet) || !detail::was_set(values.m_globalPaperFrictionSet) ? detail::read_value(values.m_movementPaperFriction) : detail::read_value(values.m_globalPaperFriction)), 0.0F, 1.0F);
    config.paper.resize.foldIntensity = detail::clamp_float(detail::read_value(values.m_paperResizeFoldIntensity), 0.0F, 1.0F);
    config.paper.resize.curlIntensity = detail::clamp_float(detail::read_value(values.m_paperResizeCurlIntensity), 0.0F, 1.0F);
    config.paper.resize.creaseDensity = detail::clamp_float(detail::read_value(values.m_paperResizeCreaseDensity), 0.0F, 1.0F);
    config.swarm.shared.sprite = detail::read_value(values.m_swarmSprite);
    config.swarm.shared.count = detail::clamp_int(detail::read_value(values.m_swarmCount), 1, 400);
    config.swarm.shared.speed = detail::clamp_float(detail::read_value(values.m_swarmSpeed), 100.0F, 6000.0F);
    config.swarm.shared.stagger = detail::clamp_float(detail::read_value(values.m_swarmStagger), 0.0F, 3.0F);
    config.swarm.shared.cohesion = detail::clamp_float(detail::read_value(values.m_swarmCohesion), 0.0F, 1.0F);
    config.swarm.shared.separation = detail::clamp_float(detail::read_value(values.m_swarmSeparation), 0.0F, 1.0F);
    config.swarm.shared.agility = detail::clamp_float(detail::read_value(values.m_swarmAgility), 0.0F, 1.0F);
    config.swarm.shared.settling = detail::clamp_float(detail::read_value(values.m_swarmSettling), 0.0F, 1.0F);
    config.swarm.shared.wander = detail::clamp_float(detail::read_value(values.m_swarmWander), 0.0F, 1.0F);
    config.swarm.shared.variation = detail::clamp_float(detail::read_value(values.m_swarmVariation), 0.0F, 1.0F);
    config.smoke.shared.color = static_cast<std::uint32_t>(detail::read_value(values.m_smokeColor));
    config.smoke.shared.density = detail::clamp_float(detail::read_value(values.m_smokeDensity), 0.25F, 2.0F);
    config.smoke.shared.variation = detail::clamp_float(detail::read_value(values.m_smokeVariation), 0.0F, 1.0F);
    config.shred.shared.strips = detail::clamp_int(detail::read_value(values.m_shredStrips), 8, 64);
    config.shred.shared.spread = detail::clamp_float(detail::read_value(values.m_shredSpread), 0.0F, 1.0F);
    config.shred.shared.curl = detail::clamp_float(detail::read_value(values.m_shredCurl), 0.0F, 1.0F);
    config.shred.shared.shading = detail::clamp_float(detail::read_value(values.m_shredShading), 0.0F, 1.0F);
    config.shred.shared.gravity = detail::clamp_float(detail::read_value(values.m_shredGravity), 0.2F, 2.5F);
    config.movement.enabled = detail::read_value(values.m_movementEnabled);
    config.movement.workspaceMovement = detail::read_value(values.m_workspaceMovement);
    config.construction.movement.variant = detail::parse_construction_variant(detail::read_value(values.m_movementConstructionVariant));
    config.liquid.movement.strength = detail::clamp_float((detail::was_set(values.m_movementLiquidStrengthSet) || !detail::was_set(values.m_globalLiquidStrengthSet) ? detail::read_value(values.m_movementLiquidStrength) : detail::read_value(values.m_globalLiquidStrength)), 0.0F, 1.5F);
    config.liquid.movement.viscosity = detail::clamp_float((detail::was_set(values.m_viscositySet) || !detail::was_set(values.m_globalLiquidViscositySet) ? detail::read_value(values.m_viscosity) : detail::read_value(values.m_globalLiquidViscosity)), 0.0F, 1.0F);
    config.liquid.movement.elasticity = detail::clamp_float((detail::was_set(values.m_elasticitySet) || !detail::was_set(values.m_globalLiquidElasticitySet) ? detail::read_value(values.m_elasticity) : detail::read_value(values.m_globalLiquidElasticity)), 0.0F, 1.0F);
    config.liquid.movement.momentum = detail::clamp_float((detail::was_set(values.m_momentumSet) || !detail::was_set(values.m_globalLiquidMomentumSet) ? detail::read_value(values.m_momentum) : detail::read_value(values.m_globalLiquidMomentum)), 0.0F, 1.0F);
    config.liquid.movement.variation = detail::clamp_float((detail::was_set(values.m_variationSet) || !detail::was_set(values.m_globalLiquidVariationSet) ? detail::read_value(values.m_variation) : detail::read_value(values.m_globalLiquidVariation)), 0.0F, 1.0F);
    config.cloth.movement.strength = detail::clamp_float((detail::was_set(values.m_movementClothStrengthSet) || !detail::was_set(values.m_globalClothStrengthSet) ? detail::read_value(values.m_movementClothStrength) : detail::read_value(values.m_globalClothStrength)), 0.0F, 1.5F);
    config.cloth.movement.springiness = detail::clamp_float((detail::was_set(values.m_movementClothSpringinessSet) || !detail::was_set(values.m_globalClothSpringinessSet) ? detail::read_value(values.m_movementClothSpringiness) : detail::read_value(values.m_globalClothSpringiness)), 0.0F, 1.0F);
    config.cloth.movement.gravity = detail::clamp_float((detail::was_set(values.m_movementClothGravitySet) || !detail::was_set(values.m_globalClothGravitySet) ? detail::read_value(values.m_movementClothGravity) : detail::read_value(values.m_globalClothGravity)), 0.0F, 3.0F);
    config.cloth.movement.flutter = detail::clamp_float((detail::was_set(values.m_movementClothFlutterSet) || !detail::was_set(values.m_globalClothFlutterSet) ? detail::read_value(values.m_movementClothFlutter) : detail::read_value(values.m_globalClothFlutter)), 0.0F, 1.0F);
    config.cloth.movement.shading = detail::clamp_float((detail::was_set(values.m_movementClothShadingSet) || !detail::was_set(values.m_globalClothShadingSet) ? detail::read_value(values.m_movementClothShading) : detail::read_value(values.m_globalClothShading)), 0.0F, 1.0F);
    config.cloth.movement.shine = detail::clamp_float((detail::was_set(values.m_movementClothShineSet) || !detail::was_set(values.m_globalClothShineSet) ? detail::read_value(values.m_movementClothShine) : detail::read_value(values.m_globalClothShine)), 0.0F, 1.0F);
    config.cloth.movement.variation = detail::clamp_float((detail::was_set(values.m_movementClothVariationSet) || !detail::was_set(values.m_globalClothVariationSet) ? detail::read_value(values.m_movementClothVariation) : detail::read_value(values.m_globalClothVariation)), 0.0F, 1.0F);
    config.bubble.movement.strength = detail::clamp_float((detail::was_set(values.m_movementBubbleStrengthSet) || !detail::was_set(values.m_globalBubbleStrengthSet) ? detail::read_value(values.m_movementBubbleStrength) : detail::read_value(values.m_globalBubbleStrength)), 0.0F, 1.5F);
    config.bubble.movement.microbubbles = detail::clamp_float((detail::was_set(values.m_movementBubbleMicrobubblesSet) || !detail::was_set(values.m_globalBubbleMicrobubblesSet) ? detail::read_value(values.m_movementBubbleMicrobubbles) : detail::read_value(values.m_globalBubbleMicrobubbles)), 0.0F, 1.0F);
    config.bubble.movement.trail = detail::clamp_float((detail::was_set(values.m_movementBubbleTrailSet) || !detail::was_set(values.m_globalBubbleTrailSet) ? detail::read_value(values.m_movementBubbleTrail) : detail::read_value(values.m_globalBubbleTrail)), 0.0F, 1.0F);
    config.bubble.movement.shape = detail::parse_bubble_shape((detail::was_set(values.m_movementBubbleShapeSet) || !detail::was_set(values.m_globalBubbleShapeSet) ? detail::read_value(values.m_movementBubbleShape) : detail::read_value(values.m_globalBubbleShape)));
    config.bubble.movement.roundness = detail::clamp_float((detail::was_set(values.m_movementBubbleRoundnessSet) || !detail::was_set(values.m_globalBubbleRoundnessSet) ? detail::read_value(values.m_movementBubbleRoundness) : detail::read_value(values.m_globalBubbleRoundness)), 0.0F, 1.0F);
    config.bubble.movement.shapeSpeed = detail::clamp_float((detail::was_set(values.m_movementBubbleShapeSpeedSet) || !detail::was_set(values.m_globalBubbleShapeSpeedSet) ? detail::read_value(values.m_movementBubbleShapeSpeed) : detail::read_value(values.m_globalBubbleShapeSpeed)), 100.0F, 6000.0F);
    config.bubble.movement.transparency = detail::clamp_float((detail::was_set(values.m_movementBubbleTransparencySet) || !detail::was_set(values.m_globalBubbleTransparencySet) ? detail::read_value(values.m_movementBubbleTransparency) : detail::read_value(values.m_globalBubbleTransparency)), 0.0F, 1.0F);
    config.smoke.movement.strength = detail::clamp_float((detail::was_set(values.m_movementSmokeStrengthSet) || !detail::was_set(values.m_globalSmokeStrengthSet) ? detail::read_value(values.m_movementSmokeStrength) : detail::read_value(values.m_globalSmokeStrength)), 0.0F, 1.5F);
    config.smoke.movement.turbulence = detail::clamp_float((detail::was_set(values.m_movementSmokeTurbulenceSet) || !detail::was_set(values.m_globalSmokeTurbulenceSet) ? detail::read_value(values.m_movementSmokeTurbulence) : detail::read_value(values.m_globalSmokeTurbulence)), 0.0F, 1.0F);
    config.smoke.movement.dragFollow = detail::clamp_float(detail::read_value(values.m_movementSmokeDragFollow), 0.0F, 1.0F);
    config.smoke.movement.trail.amount = detail::clamp_float((detail::was_set(values.m_movementSmokeTrailAmountSet) || !detail::was_set(values.m_globalSmokeTrailAmountSet) ? detail::read_value(values.m_movementSmokeTrailAmount) : detail::read_value(values.m_globalSmokeTrailAmount)), 0.0F, 1.0F);
    config.smoke.movement.trail.length = detail::clamp_float(detail::read_value(values.m_movementSmokeTrailLength), 0.0F, 2400.0F);
    config.smoke.movement.trail.lifetime = detail::clamp_float(detail::read_value(values.m_movementSmokeTrailLifetime), 0.0F, 4000.0F);
    config.smoke.movement.trail.thickness = detail::clamp_float(detail::read_value(values.m_movementSmokeTrailThickness), 0.25F, 2.5F);
    config.smoke.movement.reform = detail::clamp_float(detail::read_value(values.m_movementSmokeReform), 0.15F, 1.5F);
    config.smoke.movement.settleSpeed = detail::clamp_float(detail::read_value(values.m_movementSmokeSettleSpeed), 0.1F, 2.0F);
    config.smoke.movement.mass = detail::clamp_float(detail::read_value(values.m_movementSmokeMass), 0.15F, 1.0F);
    config.smoke.movement.roundness = detail::clamp_float(detail::read_value(values.m_movementSmokeRoundness), 0.0F, 1.0F);
    config.open.enabled = detail::read_value(values.m_openEnabled);
    config.liquid.open.duration = (detail::was_set(values.m_openLiquidDurationSet) || detail::was_set(values.m_globalLiquidDurationSet) ? detail::clamp_float((detail::was_set(values.m_openLiquidDurationSet) || !detail::was_set(values.m_globalLiquidDurationSet) ? detail::read_value(values.m_openLiquidDuration) : detail::read_value(values.m_globalLiquidDuration)), 0.0F) : -1.0);
    config.liquid.open.strength = detail::clamp_float((detail::was_set(values.m_openLiquidStrengthSet) || !detail::was_set(values.m_globalLiquidStrengthSet) ? detail::read_value(values.m_openLiquidStrength) : detail::read_value(values.m_globalLiquidStrength)), 0.0F, 1.5F);
    config.liquid.open.color = static_cast<std::uint32_t>((detail::was_set(values.m_openLiquidColorSet) || !detail::was_set(values.m_globalLiquidColorSet) ? detail::read_value(values.m_openLiquidColor) : detail::read_value(values.m_globalLiquidColor)));
    config.liquid.open.defaultAnimationEdge = detail::parse_liquid_default_animation_edge((detail::was_set(values.m_openDefaultAnimationEdgeSet) || !detail::was_set(values.m_globalLiquidDefaultAnimationEdgeSet) ? detail::read_value(values.m_openDefaultAnimationEdge) : detail::read_value(values.m_globalLiquidDefaultAnimationEdge)));
    config.liquid.open.edgeBounds = detail::parse_liquid_edge_bounds((detail::was_set(values.m_edgeBoundsSet) || !detail::was_set(values.m_globalLiquidEdgeBoundsSet) ? detail::read_value(values.m_edgeBounds) : detail::read_value(values.m_globalLiquidEdgeBounds)));
    config.liquid.open.emergeDrag = detail::clamp_float((detail::was_set(values.m_emergeDragSet) || !detail::was_set(values.m_globalLiquidEmergeDragSet) ? detail::read_value(values.m_emergeDrag) : detail::read_value(values.m_globalLiquidEmergeDrag)), 0.0F, 1.0F);
    config.liquid.open.elasticity = detail::clamp_float((detail::was_set(values.m_openElasticitySet) || !detail::was_set(values.m_globalLiquidElasticitySet) ? detail::read_value(values.m_openElasticity) : detail::read_value(values.m_globalLiquidElasticity)), 0.0F, 1.0F);
    config.liquid.open.momentum = detail::clamp_float((detail::was_set(values.m_openMomentumSet) || !detail::was_set(values.m_globalLiquidMomentumSet) ? detail::read_value(values.m_openMomentum) : detail::read_value(values.m_globalLiquidMomentum)), 0.0F, 1.0F);
    config.paper.open.duration = detail::clamp_float((detail::was_set(values.m_openPaperDurationSet) || !detail::was_set(values.m_globalPaperDurationSet) ? detail::read_value(values.m_openPaperDuration) : detail::read_value(values.m_globalPaperDuration)), 0.0F);
    config.paper.open.crumpliness = detail::clamp_float((detail::was_set(values.m_openPaperCrumplinessSet) || !detail::was_set(values.m_globalPaperCrumplinessSet) ? detail::read_value(values.m_openPaperCrumpliness) : detail::read_value(values.m_globalPaperCrumpliness)), 0.0F, 1.0F);
    config.paper.open.shading = detail::clamp_float((detail::was_set(values.m_openPaperShadingSet) || !detail::was_set(values.m_globalPaperShadingSet) ? detail::read_value(values.m_openPaperShading) : detail::read_value(values.m_globalPaperShading)), 0.0F, 1.0F);
    config.paper.open.variation = detail::clamp_float((detail::was_set(values.m_openPaperVariationSet) || !detail::was_set(values.m_globalPaperVariationSet) ? detail::read_value(values.m_openPaperVariation) : detail::read_value(values.m_globalPaperVariation)), 0.0F, 1.0F);
    config.paper.open.foldDensity = detail::clamp_float((detail::was_set(values.m_openPaperFoldDensitySet) || !detail::was_set(values.m_globalPaperFoldDensitySet) ? detail::read_value(values.m_openPaperFoldDensity) : detail::read_value(values.m_globalPaperFoldDensity)), 0.0F, 1.0F);
    config.paper.open.paperStiffness = detail::clamp_float((!detail::was_set(values.m_openPaperStiffnessSet) && !detail::was_set(values.m_globalPaperPaperStiffnessSet) && detail::was_set(values.m_paperStiffnessSet) ? detail::read_value(values.m_paperStiffness) : (detail::was_set(values.m_openPaperStiffnessSet) || !detail::was_set(values.m_globalPaperPaperStiffnessSet) ? detail::read_value(values.m_openPaperStiffness) : detail::read_value(values.m_globalPaperPaperStiffness))), 0.0F, 1.0F);
    config.paper.open.crumpleSize = detail::clamp_float((detail::was_set(values.m_openPaperCrumpleSizeSet) || !detail::was_set(values.m_globalPaperCrumpleSizeSet) ? detail::read_value(values.m_openPaperCrumpleSize) : detail::read_value(values.m_globalPaperCrumpleSize)), 0.1F, 0.45F);
    config.paper.open.crumpleOrigin = detail::parse_paper_crumple_origin((detail::was_set(values.m_openPaperCrumpleOriginSet) || !detail::was_set(values.m_globalPaperCrumpleOriginSet) ? detail::read_value(values.m_openPaperCrumpleOrigin) : detail::read_value(values.m_globalPaperCrumpleOrigin)));
    config.paper.open.forceDirection = detail::parse_paper_force_direction((detail::was_set(values.m_openPaperForceDirectionSet) || !detail::was_set(values.m_globalPaperForceDirectionSet) ? detail::read_value(values.m_openPaperForceDirection) : detail::read_value(values.m_globalPaperForceDirection)));
    config.paper.open.rotationIntensity = detail::clamp_float((detail::was_set(values.m_openPaperRotationIntensitySet) || !detail::was_set(values.m_globalPaperRotationIntensitySet) ? detail::read_value(values.m_openPaperRotationIntensity) : detail::read_value(values.m_globalPaperRotationIntensity)), 0.0F, 1.0F);
    config.paper.open.unfoldTension = detail::clamp_float(detail::read_value(values.m_openPaperUnfoldTension), 0.0F, 1.0F);
    config.paper.open.settling = detail::clamp_float((!detail::was_set(values.m_openPaperSettlingSet) && !detail::was_set(values.m_globalPaperSettlingSet) && detail::was_set(values.m_paperSettleDampingSet) ? detail::read_value(values.m_paperSettleDamping) : (detail::was_set(values.m_openPaperSettlingSet) || !detail::was_set(values.m_globalPaperSettlingSet) ? detail::read_value(values.m_openPaperSettling) : detail::read_value(values.m_globalPaperSettling))), 0.0F, 1.0F);
    config.paper.open.creasePersistence = detail::clamp_float(detail::read_value(values.m_openPaperCreasePersistence), 0.0F, 1.0F);
    config.paper.open.simulationQuality = detail::parse_paper_simulation_quality((detail::was_set(values.m_openPaperSimulationQualitySet) || !detail::was_set(values.m_globalPaperSimulationQualitySet) ? detail::read_value(values.m_openPaperSimulationQuality) : detail::read_value(values.m_globalPaperSimulationQuality)));
    config.cloth.open.duration = detail::clamp_float((detail::was_set(values.m_openClothDurationSet) || !detail::was_set(values.m_globalClothDurationSet) ? detail::read_value(values.m_openClothDuration) : detail::read_value(values.m_globalClothDuration)), 0.0F);
    config.cloth.open.defaultAnimationEdge = detail::parse_cloth_default_animation_edge((detail::was_set(values.m_openClothDefaultAnimationEdgeSet) || !detail::was_set(values.m_globalClothDefaultAnimationEdgeSet) ? detail::read_value(values.m_openClothDefaultAnimationEdge) : detail::read_value(values.m_globalClothDefaultAnimationEdge)));
    config.cloth.open.edgeBounds = detail::parse_cloth_edge_bounds((detail::was_set(values.m_openClothEdgeBoundsSet) || !detail::was_set(values.m_globalClothEdgeBoundsSet) ? detail::read_value(values.m_openClothEdgeBounds) : detail::read_value(values.m_globalClothEdgeBounds)));
    config.cloth.open.flutter = detail::clamp_float((detail::was_set(values.m_openClothFlutterSet) || !detail::was_set(values.m_globalClothFlutterSet) ? detail::read_value(values.m_openClothFlutter) : detail::read_value(values.m_globalClothFlutter)), 0.0F, 1.0F);
    config.cloth.open.shading = detail::clamp_float((detail::was_set(values.m_openClothShadingSet) || !detail::was_set(values.m_globalClothShadingSet) ? detail::read_value(values.m_openClothShading) : detail::read_value(values.m_globalClothShading)), 0.0F, 1.0F);
    config.cloth.open.shine = detail::clamp_float((detail::was_set(values.m_openClothShineSet) || !detail::was_set(values.m_globalClothShineSet) ? detail::read_value(values.m_openClothShine) : detail::read_value(values.m_globalClothShine)), 0.0F, 1.0F);
    config.cloth.open.variation = detail::clamp_float((detail::was_set(values.m_openClothVariationSet) || !detail::was_set(values.m_globalClothVariationSet) ? detail::read_value(values.m_openClothVariation) : detail::read_value(values.m_globalClothVariation)), 0.0F, 1.0F);
    config.swarm.open.duration = (detail::was_set(values.m_openSwarmDurationSet) || detail::was_set(values.m_globalSwarmDurationSet) ? detail::clamp_float((detail::was_set(values.m_openSwarmDurationSet) || !detail::was_set(values.m_globalSwarmDurationSet) ? detail::read_value(values.m_openSwarmDuration) : detail::read_value(values.m_globalSwarmDuration)), 0.0F) : -1.0);
    config.swarm.open.loneWindowSides = detail::parse_swarm_lone_window_sides((detail::was_set(values.m_openSwarmLoneWindowSidesSet) || !detail::was_set(values.m_globalSwarmLoneWindowSidesSet) ? detail::read_value(values.m_openSwarmLoneWindowSides) : detail::read_value(values.m_globalSwarmLoneWindowSides))).value_or(Flags<SwarmLoneWindowSides>{15});
    config.bubble.open.duration = detail::clamp_float((detail::was_set(values.m_openBubbleDurationSet) || !detail::was_set(values.m_globalBubbleDurationSet) ? detail::read_value(values.m_openBubbleDuration) : detail::read_value(values.m_globalBubbleDuration)), 0.0F);
    config.bubble.open.count = detail::clamp_int(detail::read_value(values.m_openBubbleCount), 0, 160);
    config.bubble.open.birthRate = detail::clamp_float(detail::read_value(values.m_openBubbleBirthRate), 0.25F, 2.0F);
    config.bubble.open.sizeVariation = detail::clamp_float(detail::read_value(values.m_openBubbleSizeVariation), 0.0F, 1.0F);
    config.bubble.open.growthVariation = detail::clamp_float(detail::read_value(values.m_openBubbleGrowthVariation), 0.0F, 1.0F);
    config.bubble.open.interaction = detail::clamp_float(detail::read_value(values.m_openBubbleInteraction), 0.25F, 2.0F);
    config.bubble.open.damping = detail::clamp_float(detail::read_value(values.m_openBubbleDamping), 0.5F, 2.0F);
    config.bubble.open.buoyancy = detail::clamp_float(detail::read_value(values.m_openBubbleBuoyancy), 0.0F, 2.0F);
    config.bubble.open.linger = detail::clamp_float(detail::read_value(values.m_openBubbleLinger), 0.0F, 1.0F);
    config.smoke.open.duration = detail::clamp_float((detail::was_set(values.m_openSmokeDurationSet) || !detail::was_set(values.m_globalSmokeDurationSet) ? detail::read_value(values.m_openSmokeDuration) : detail::read_value(values.m_globalSmokeDuration)), 0.0F);
    config.smoke.open.turbulence = detail::clamp_float((detail::was_set(values.m_openSmokeTurbulenceSet) || !detail::was_set(values.m_globalSmokeTurbulenceSet) ? detail::read_value(values.m_openSmokeTurbulence) : detail::read_value(values.m_globalSmokeTurbulence)), 0.0F, 1.0F);
    config.smoke.open.direction = detail::parse_smoke_direction((detail::was_set(values.m_openSmokeDirectionSet) || !detail::was_set(values.m_globalSmokeDirectionSet) ? detail::read_value(values.m_openSmokeDirection) : detail::read_value(values.m_globalSmokeDirection)));
    config.shred.open.duration = detail::clamp_float((detail::was_set(values.m_openShredDurationSet) || !detail::was_set(values.m_globalShredDurationSet) ? detail::read_value(values.m_openShredDuration) : detail::read_value(values.m_globalShredDuration)), 0.0F);
    config.close.enabled = detail::read_value(values.m_closeEnabled);
    config.liquid.close.duration = (detail::was_set(values.m_closeLiquidDurationSet) || detail::was_set(values.m_globalLiquidDurationSet) ? detail::clamp_float((detail::was_set(values.m_closeLiquidDurationSet) || !detail::was_set(values.m_globalLiquidDurationSet) ? detail::read_value(values.m_closeLiquidDuration) : detail::read_value(values.m_globalLiquidDuration)), 0.0F) : -1.0);
    config.liquid.close.strength = detail::clamp_float((detail::was_set(values.m_closeLiquidStrengthSet) || !detail::was_set(values.m_globalLiquidStrengthSet) ? detail::read_value(values.m_closeLiquidStrength) : detail::read_value(values.m_globalLiquidStrength)), 0.0F, 1.5F);
    config.liquid.close.color = static_cast<std::uint32_t>((detail::was_set(values.m_closeLiquidColorSet) || !detail::was_set(values.m_globalLiquidColorSet) ? detail::read_value(values.m_closeLiquidColor) : detail::read_value(values.m_globalLiquidColor)));
    config.liquid.close.defaultAnimationEdge = detail::parse_liquid_default_animation_edge((detail::was_set(values.m_closeDefaultAnimationEdgeSet) || !detail::was_set(values.m_globalLiquidDefaultAnimationEdgeSet) ? detail::read_value(values.m_closeDefaultAnimationEdge) : detail::read_value(values.m_globalLiquidDefaultAnimationEdge)));
    config.liquid.close.side = detail::parse_liquid_side((detail::was_set(values.m_closeSideSet) || !detail::was_set(values.m_globalLiquidSideSet) ? detail::read_value(values.m_closeSide) : detail::read_value(values.m_globalLiquidSide)));
    config.liquid.close.edgeBounds = detail::parse_liquid_edge_bounds((detail::was_set(values.m_closeEdgeBoundsSet) || !detail::was_set(values.m_globalLiquidEdgeBoundsSet) ? detail::read_value(values.m_closeEdgeBounds) : detail::read_value(values.m_globalLiquidEdgeBounds)));
    config.liquid.close.splash = (detail::was_set(values.m_closeSplashSet) || !detail::was_set(values.m_globalLiquidSplashSet) ? detail::read_value(values.m_closeSplash) : detail::read_value(values.m_globalLiquidSplash));
    config.liquid.close.elasticity = detail::clamp_float((detail::was_set(values.m_closeElasticitySet) || !detail::was_set(values.m_globalLiquidElasticitySet) ? detail::read_value(values.m_closeElasticity) : detail::read_value(values.m_globalLiquidElasticity)), 0.0F, 1.0F);
    config.liquid.close.momentum = detail::clamp_float((detail::was_set(values.m_closeMomentumSet) || !detail::was_set(values.m_globalLiquidMomentumSet) ? detail::read_value(values.m_closeMomentum) : detail::read_value(values.m_globalLiquidMomentum)), 0.0F, 1.0F);
    config.paper.close.duration = detail::clamp_float((detail::was_set(values.m_closePaperDurationSet) || !detail::was_set(values.m_globalPaperDurationSet) ? detail::read_value(values.m_closePaperDuration) : detail::read_value(values.m_globalPaperDuration)), 0.0F);
    config.paper.close.crumpliness = detail::clamp_float((detail::was_set(values.m_closePaperCrumplinessSet) || !detail::was_set(values.m_globalPaperCrumplinessSet) ? detail::read_value(values.m_closePaperCrumpliness) : detail::read_value(values.m_globalPaperCrumpliness)), 0.0F, 1.0F);
    config.paper.close.shading = detail::clamp_float((detail::was_set(values.m_closePaperShadingSet) || !detail::was_set(values.m_globalPaperShadingSet) ? detail::read_value(values.m_closePaperShading) : detail::read_value(values.m_globalPaperShading)), 0.0F, 1.0F);
    config.paper.close.variation = detail::clamp_float((detail::was_set(values.m_closePaperVariationSet) || !detail::was_set(values.m_globalPaperVariationSet) ? detail::read_value(values.m_closePaperVariation) : detail::read_value(values.m_globalPaperVariation)), 0.0F, 1.0F);
    config.paper.close.foldDensity = detail::clamp_float((detail::was_set(values.m_closePaperFoldDensitySet) || !detail::was_set(values.m_globalPaperFoldDensitySet) ? detail::read_value(values.m_closePaperFoldDensity) : detail::read_value(values.m_globalPaperFoldDensity)), 0.0F, 1.0F);
    config.paper.close.paperStiffness = detail::clamp_float((!detail::was_set(values.m_closePaperStiffnessSet) && !detail::was_set(values.m_globalPaperPaperStiffnessSet) && detail::was_set(values.m_paperStiffnessSet) ? detail::read_value(values.m_paperStiffness) : (detail::was_set(values.m_closePaperStiffnessSet) || !detail::was_set(values.m_globalPaperPaperStiffnessSet) ? detail::read_value(values.m_closePaperStiffness) : detail::read_value(values.m_globalPaperPaperStiffness))), 0.0F, 1.0F);
    config.paper.close.crumpleSize = detail::clamp_float((detail::was_set(values.m_closePaperCrumpleSizeSet) || !detail::was_set(values.m_globalPaperCrumpleSizeSet) ? detail::read_value(values.m_closePaperCrumpleSize) : detail::read_value(values.m_globalPaperCrumpleSize)), 0.1F, 0.45F);
    config.paper.close.crumpleOrigin = detail::parse_paper_crumple_origin((detail::was_set(values.m_closePaperCrumpleOriginSet) || !detail::was_set(values.m_globalPaperCrumpleOriginSet) ? detail::read_value(values.m_closePaperCrumpleOrigin) : detail::read_value(values.m_globalPaperCrumpleOrigin)));
    config.paper.close.forceDirection = detail::parse_paper_force_direction((detail::was_set(values.m_closePaperForceDirectionSet) || !detail::was_set(values.m_globalPaperForceDirectionSet) ? detail::read_value(values.m_closePaperForceDirection) : detail::read_value(values.m_globalPaperForceDirection)));
    config.paper.close.rotationIntensity = detail::clamp_float((detail::was_set(values.m_closePaperRotationIntensitySet) || !detail::was_set(values.m_globalPaperRotationIntensitySet) ? detail::read_value(values.m_closePaperRotationIntensity) : detail::read_value(values.m_globalPaperRotationIntensity)), 0.0F, 1.0F);
    config.paper.close.settling = detail::clamp_float((!detail::was_set(values.m_closePaperSettlingSet) && !detail::was_set(values.m_globalPaperSettlingSet) && detail::was_set(values.m_paperSettleDampingSet) ? detail::read_value(values.m_paperSettleDamping) : (detail::was_set(values.m_closePaperSettlingSet) || !detail::was_set(values.m_globalPaperSettlingSet) ? detail::read_value(values.m_closePaperSettling) : detail::read_value(values.m_globalPaperSettling))), 0.0F, 1.0F);
    config.paper.close.simulationQuality = detail::parse_paper_simulation_quality((detail::was_set(values.m_closePaperSimulationQualitySet) || !detail::was_set(values.m_globalPaperSimulationQualitySet) ? detail::read_value(values.m_closePaperSimulationQuality) : detail::read_value(values.m_globalPaperSimulationQuality)));
    config.cloth.close.duration = detail::clamp_float((detail::was_set(values.m_closeClothDurationSet) || !detail::was_set(values.m_globalClothDurationSet) ? detail::read_value(values.m_closeClothDuration) : detail::read_value(values.m_globalClothDuration)), 0.0F);
    config.cloth.close.defaultAnimationEdge = detail::parse_cloth_default_animation_edge((detail::was_set(values.m_closeClothDefaultAnimationEdgeSet) || !detail::was_set(values.m_globalClothDefaultAnimationEdgeSet) ? detail::read_value(values.m_closeClothDefaultAnimationEdge) : detail::read_value(values.m_globalClothDefaultAnimationEdge)));
    config.cloth.close.side = detail::parse_cloth_side((detail::was_set(values.m_closeClothSideSet) || !detail::was_set(values.m_globalClothSideSet) ? detail::read_value(values.m_closeClothSide) : detail::read_value(values.m_globalClothSide)));
    config.cloth.close.edgeBounds = detail::parse_cloth_edge_bounds((detail::was_set(values.m_closeClothEdgeBoundsSet) || !detail::was_set(values.m_globalClothEdgeBoundsSet) ? detail::read_value(values.m_closeClothEdgeBounds) : detail::read_value(values.m_globalClothEdgeBounds)));
    config.cloth.close.flutter = detail::clamp_float((detail::was_set(values.m_closeClothFlutterSet) || !detail::was_set(values.m_globalClothFlutterSet) ? detail::read_value(values.m_closeClothFlutter) : detail::read_value(values.m_globalClothFlutter)), 0.0F, 1.0F);
    config.cloth.close.shading = detail::clamp_float((detail::was_set(values.m_closeClothShadingSet) || !detail::was_set(values.m_globalClothShadingSet) ? detail::read_value(values.m_closeClothShading) : detail::read_value(values.m_globalClothShading)), 0.0F, 1.0F);
    config.cloth.close.shine = detail::clamp_float((detail::was_set(values.m_closeClothShineSet) || !detail::was_set(values.m_globalClothShineSet) ? detail::read_value(values.m_closeClothShine) : detail::read_value(values.m_globalClothShine)), 0.0F, 1.0F);
    config.cloth.close.variation = detail::clamp_float((detail::was_set(values.m_closeClothVariationSet) || !detail::was_set(values.m_globalClothVariationSet) ? detail::read_value(values.m_closeClothVariation) : detail::read_value(values.m_globalClothVariation)), 0.0F, 1.0F);
    config.swarm.close.duration = (detail::was_set(values.m_closeSwarmDurationSet) || detail::was_set(values.m_globalSwarmDurationSet) ? detail::clamp_float((detail::was_set(values.m_closeSwarmDurationSet) || !detail::was_set(values.m_globalSwarmDurationSet) ? detail::read_value(values.m_closeSwarmDuration) : detail::read_value(values.m_globalSwarmDuration)), 0.0F) : -1.0);
    config.swarm.close.loneWindowSides = detail::parse_swarm_lone_window_sides((detail::was_set(values.m_closeSwarmLoneWindowSidesSet) || !detail::was_set(values.m_globalSwarmLoneWindowSidesSet) ? detail::read_value(values.m_closeSwarmLoneWindowSides) : detail::read_value(values.m_globalSwarmLoneWindowSides))).value_or(Flags<SwarmLoneWindowSides>{15});
    config.bubble.close.duration = detail::clamp_float((detail::was_set(values.m_closeBubbleDurationSet) || !detail::was_set(values.m_globalBubbleDurationSet) ? detail::read_value(values.m_closeBubbleDuration) : detail::read_value(values.m_globalBubbleDuration)), 0.0F);
    config.smoke.close.duration = detail::clamp_float((detail::was_set(values.m_closeSmokeDurationSet) || !detail::was_set(values.m_globalSmokeDurationSet) ? detail::read_value(values.m_closeSmokeDuration) : detail::read_value(values.m_globalSmokeDuration)), 0.0F);
    config.smoke.close.turbulence = detail::clamp_float((detail::was_set(values.m_closeSmokeTurbulenceSet) || !detail::was_set(values.m_globalSmokeTurbulenceSet) ? detail::read_value(values.m_closeSmokeTurbulence) : detail::read_value(values.m_globalSmokeTurbulence)), 0.0F, 1.0F);
    config.smoke.close.direction = detail::parse_smoke_direction((detail::was_set(values.m_closeSmokeDirectionSet) || !detail::was_set(values.m_globalSmokeDirectionSet) ? detail::read_value(values.m_closeSmokeDirection) : detail::read_value(values.m_globalSmokeDirection)));
    config.shred.close.duration = detail::clamp_float((detail::was_set(values.m_closeShredDurationSet) || !detail::was_set(values.m_globalShredDurationSet) ? detail::read_value(values.m_closeShredDuration) : detail::read_value(values.m_globalShredDuration)), 0.0F);
    config.swarm.movement.sprite = (detail::was_set(values.m_movementSwarmSpriteSet) ? detail::read_value(values.m_movementSwarmSprite) : detail::read_value(values.m_swarmSprite));
    config.swarm.movement.count = detail::clamp_int((detail::was_set(values.m_movementSwarmCountSet) ? detail::read_value(values.m_movementSwarmCount) : detail::read_value(values.m_swarmCount)), 1, 400);
    config.swarm.movement.speed = detail::clamp_float((detail::was_set(values.m_movementSwarmSpeedSet) ? detail::read_value(values.m_movementSwarmSpeed) : detail::read_value(values.m_swarmSpeed)), 100.0F, 6000.0F);
    config.swarm.movement.stagger = detail::clamp_float((detail::was_set(values.m_movementSwarmStaggerSet) ? detail::read_value(values.m_movementSwarmStagger) : detail::read_value(values.m_swarmStagger)), 0.0F, 3.0F);
    config.swarm.movement.cohesion = detail::clamp_float((detail::was_set(values.m_movementSwarmCohesionSet) ? detail::read_value(values.m_movementSwarmCohesion) : detail::read_value(values.m_swarmCohesion)), 0.0F, 1.0F);
    config.swarm.movement.separation = detail::clamp_float((detail::was_set(values.m_movementSwarmSeparationSet) ? detail::read_value(values.m_movementSwarmSeparation) : detail::read_value(values.m_swarmSeparation)), 0.0F, 1.0F);
    config.swarm.movement.agility = detail::clamp_float((detail::was_set(values.m_movementSwarmAgilitySet) ? detail::read_value(values.m_movementSwarmAgility) : detail::read_value(values.m_swarmAgility)), 0.0F, 1.0F);
    config.swarm.movement.settling = detail::clamp_float((detail::was_set(values.m_movementSwarmSettlingSet) ? detail::read_value(values.m_movementSwarmSettling) : detail::read_value(values.m_swarmSettling)), 0.0F, 1.0F);
    config.swarm.movement.wander = detail::clamp_float((detail::was_set(values.m_movementSwarmWanderSet) ? detail::read_value(values.m_movementSwarmWander) : detail::read_value(values.m_swarmWander)), 0.0F, 1.0F);
    config.swarm.movement.variation = detail::clamp_float((detail::was_set(values.m_movementSwarmVariationSet) ? detail::read_value(values.m_movementSwarmVariation) : detail::read_value(values.m_swarmVariation)), 0.0F, 1.0F);
    config.swarm.open.sprite = (detail::was_set(values.m_openSwarmSpriteSet) ? detail::read_value(values.m_openSwarmSprite) : detail::read_value(values.m_swarmSprite));
    config.swarm.open.count = detail::clamp_int((detail::was_set(values.m_openSwarmCountSet) ? detail::read_value(values.m_openSwarmCount) : detail::read_value(values.m_swarmCount)), 1, 400);
    config.swarm.open.speed = detail::clamp_float((detail::was_set(values.m_openSwarmSpeedSet) ? detail::read_value(values.m_openSwarmSpeed) : detail::read_value(values.m_swarmSpeed)), 100.0F, 6000.0F);
    config.swarm.open.stagger = detail::clamp_float((detail::was_set(values.m_openSwarmStaggerSet) ? detail::read_value(values.m_openSwarmStagger) : detail::read_value(values.m_swarmStagger)), 0.0F, 3.0F);
    config.swarm.open.cohesion = detail::clamp_float((detail::was_set(values.m_openSwarmCohesionSet) ? detail::read_value(values.m_openSwarmCohesion) : detail::read_value(values.m_swarmCohesion)), 0.0F, 1.0F);
    config.swarm.open.separation = detail::clamp_float((detail::was_set(values.m_openSwarmSeparationSet) ? detail::read_value(values.m_openSwarmSeparation) : detail::read_value(values.m_swarmSeparation)), 0.0F, 1.0F);
    config.swarm.open.agility = detail::clamp_float((detail::was_set(values.m_openSwarmAgilitySet) ? detail::read_value(values.m_openSwarmAgility) : detail::read_value(values.m_swarmAgility)), 0.0F, 1.0F);
    config.swarm.open.settling = detail::clamp_float((detail::was_set(values.m_openSwarmSettlingSet) ? detail::read_value(values.m_openSwarmSettling) : detail::read_value(values.m_swarmSettling)), 0.0F, 1.0F);
    config.swarm.open.wander = detail::clamp_float((detail::was_set(values.m_openSwarmWanderSet) ? detail::read_value(values.m_openSwarmWander) : detail::read_value(values.m_swarmWander)), 0.0F, 1.0F);
    config.swarm.open.variation = detail::clamp_float((detail::was_set(values.m_openSwarmVariationSet) ? detail::read_value(values.m_openSwarmVariation) : detail::read_value(values.m_swarmVariation)), 0.0F, 1.0F);
    config.swarm.close.sprite = (detail::was_set(values.m_closeSwarmSpriteSet) ? detail::read_value(values.m_closeSwarmSprite) : detail::read_value(values.m_swarmSprite));
    config.swarm.close.count = detail::clamp_int((detail::was_set(values.m_closeSwarmCountSet) ? detail::read_value(values.m_closeSwarmCount) : detail::read_value(values.m_swarmCount)), 1, 400);
    config.swarm.close.speed = detail::clamp_float((detail::was_set(values.m_closeSwarmSpeedSet) ? detail::read_value(values.m_closeSwarmSpeed) : detail::read_value(values.m_swarmSpeed)), 100.0F, 6000.0F);
    config.swarm.close.stagger = detail::clamp_float((detail::was_set(values.m_closeSwarmStaggerSet) ? detail::read_value(values.m_closeSwarmStagger) : detail::read_value(values.m_swarmStagger)), 0.0F, 3.0F);
    config.swarm.close.cohesion = detail::clamp_float((detail::was_set(values.m_closeSwarmCohesionSet) ? detail::read_value(values.m_closeSwarmCohesion) : detail::read_value(values.m_swarmCohesion)), 0.0F, 1.0F);
    config.swarm.close.separation = detail::clamp_float((detail::was_set(values.m_closeSwarmSeparationSet) ? detail::read_value(values.m_closeSwarmSeparation) : detail::read_value(values.m_swarmSeparation)), 0.0F, 1.0F);
    config.swarm.close.agility = detail::clamp_float((detail::was_set(values.m_closeSwarmAgilitySet) ? detail::read_value(values.m_closeSwarmAgility) : detail::read_value(values.m_swarmAgility)), 0.0F, 1.0F);
    config.swarm.close.settling = detail::clamp_float((detail::was_set(values.m_closeSwarmSettlingSet) ? detail::read_value(values.m_closeSwarmSettling) : detail::read_value(values.m_swarmSettling)), 0.0F, 1.0F);
    config.swarm.close.wander = detail::clamp_float((detail::was_set(values.m_closeSwarmWanderSet) ? detail::read_value(values.m_closeSwarmWander) : detail::read_value(values.m_swarmWander)), 0.0F, 1.0F);
    config.swarm.close.variation = detail::clamp_float((detail::was_set(values.m_closeSwarmVariationSet) ? detail::read_value(values.m_closeSwarmVariation) : detail::read_value(values.m_swarmVariation)), 0.0F, 1.0F);
    return config;
}

} // namespace hyprimate::config
