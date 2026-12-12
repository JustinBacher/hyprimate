// Generated from config/settings.json; do not edit.
#pragma once

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>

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

inline Backend parse_backend(const std::string& text) noexcept {
    if (text == "native") {
        return Backend::Native;
    }
    if (text == "package") {
        return Backend::Package;
    }
    return Backend::Native;
}

inline Shape parse_shape(const std::string& text) noexcept {
    if (text == "pillow") {
        return Shape::Pillow;
    }
    if (text == "ellipse") {
        return Shape::Ellipse;
    }
    if (text == "circle") {
        return Shape::Circle;
    }
    return Shape::Pillow;
}

inline DefaultAnimationEdge parse_default_animation_edge(const std::string& text) noexcept {
    if (text == "bottom") {
        return DefaultAnimationEdge::Bottom;
    }
    if (text == "top") {
        return DefaultAnimationEdge::Top;
    }
    if (text == "left") {
        return DefaultAnimationEdge::Left;
    }
    if (text == "right") {
        return DefaultAnimationEdge::Right;
    }
    return DefaultAnimationEdge::Bottom;
}

inline EdgeBounds parse_edge_bounds(const std::string& text) noexcept {
    if (text == "screen") {
        return EdgeBounds::Screen;
    }
    if (text == "work_area") {
        return EdgeBounds::WorkArea;
    }
    return EdgeBounds::Screen;
}

inline CrumpleOrigin parse_crumple_origin(const std::string& text) noexcept {
    if (text == "center") {
        return CrumpleOrigin::Center;
    }
    if (text == "random") {
        return CrumpleOrigin::Random;
    }
    if (text == "cursor") {
        return CrumpleOrigin::Cursor;
    }
    if (text == "left") {
        return CrumpleOrigin::Left;
    }
    if (text == "right") {
        return CrumpleOrigin::Right;
    }
    if (text == "top") {
        return CrumpleOrigin::Top;
    }
    if (text == "bottom") {
        return CrumpleOrigin::Bottom;
    }
    return CrumpleOrigin::Center;
}

inline ForceDirection parse_force_direction(const std::string& text) noexcept {
    if (text == "inward") {
        return ForceDirection::Inward;
    }
    if (text == "directional") {
        return ForceDirection::Directional;
    }
    if (text == "rotational") {
        return ForceDirection::Rotational;
    }
    return ForceDirection::Inward;
}

inline SimulationQuality parse_simulation_quality(const std::string& text) noexcept {
    if (text == "adaptive") {
        return SimulationQuality::Adaptive;
    }
    if (text == "low") {
        return SimulationQuality::Low;
    }
    if (text == "medium") {
        return SimulationQuality::Medium;
    }
    if (text == "high") {
        return SimulationQuality::High;
    }
    return SimulationQuality::Adaptive;
}

inline std::optional<Flags<LoneWindowSides>> parse_lone_window_sides(const std::string& text) noexcept {
    Flags<LoneWindowSides> result;
    std::size_t start = 0;
    while (true) {
        const auto END = text.find(',', start);
        const auto FIRST = text.find_first_not_of(" \t", start);
        if (FIRST == std::string::npos || (END != std::string::npos && FIRST >= END)) {
            return std::nullopt;
        }
        const auto LAST = text.find_last_not_of(" \t", END == std::string::npos ? END : END - 1);
        const auto LENGTH = (LAST - FIRST) + 1;
        if (text.compare(FIRST, LENGTH, "all") == 0) {
            result.bits = 15;
        } else if (text.compare(FIRST, LENGTH, "top") == 0) {
            result.bits |= 1U;
        } else if (text.compare(FIRST, LENGTH, "bottom") == 0) {
            result.bits |= 2U;
        } else if (text.compare(FIRST, LENGTH, "left") == 0) {
            result.bits |= 4U;
        } else if (text.compare(FIRST, LENGTH, "right") == 0) {
            result.bits |= 8U;
        } else {
            return std::nullopt;
        }
        if (END == std::string::npos) {
            break;
        }
        start = END + 1;
    }
    return result;
}

inline Direction parse_direction(const std::string& text) noexcept {
    if (text == "inside") {
        return Direction::Inside;
    }
    if (text == "top") {
        return Direction::Top;
    }
    if (text == "bottom") {
        return Direction::Bottom;
    }
    if (text == "left") {
        return Direction::Left;
    }
    if (text == "right") {
        return Direction::Right;
    }
    return Direction::Inside;
}

inline Side parse_side(const std::string& text) noexcept {
    if (text == "auto") {
        return Side::Auto;
    }
    if (text == "nearest") {
        return Side::Nearest;
    }
    if (text == "origin") {
        return Side::Origin;
    }
    if (text == "top") {
        return Side::Top;
    }
    if (text == "bottom") {
        return Side::Bottom;
    }
    if (text == "left") {
        return Side::Left;
    }
    if (text == "right") {
        return Side::Right;
    }
    return Side::Auto;
}

inline WorkspaceStyle parse_workspace_style(const std::string& text) noexcept {
    if (text == "rotation") {
        return WorkspaceStyle::Rotation;
    }
    if (text == "planet_hop") {
        return WorkspaceStyle::PlanetHop;
    }
    if (text == "cube") {
        return WorkspaceStyle::Cube;
    }
    if (text == "lava") {
        return WorkspaceStyle::Lava;
    }
    return WorkspaceStyle::Rotation;
}

inline PlanetHopBackend parse_planet_hop_backend(const std::string& text) noexcept {
    if (text == "native") {
        return PlanetHopBackend::Native;
    }
    if (text == "package") {
        return PlanetHopBackend::Package;
    }
    return PlanetHopBackend::Native;
}

inline CubeBackend parse_cube_backend(const std::string& text) noexcept {
    if (text == "native") {
        return CubeBackend::Native;
    }
    if (text == "package") {
        return CubeBackend::Package;
    }
    return CubeBackend::Native;
}

inline LavaBackend parse_lava_backend(const std::string& text) noexcept {
    if (text == "native") {
        return LavaBackend::Native;
    }
    if (text == "package") {
        return LavaBackend::Package;
    }
    return LavaBackend::Native;
}

inline RotationGapFillStyle parse_rotation_gap_fill_style(const std::string& text) noexcept {
    if (text == "morph") {
        return RotationGapFillStyle::Morph;
    }
    if (text == "background") {
        return RotationGapFillStyle::Background;
    }
    if (text == "wallpaper") {
        return RotationGapFillStyle::Wallpaper;
    }
    if (text == "still") {
        return RotationGapFillStyle::Still;
    }
    return RotationGapFillStyle::Still;
}

inline PlanetHopWindowMode parse_planet_hop_window_mode(const std::string& text) noexcept {
    if (text == "surface") {
        return PlanetHopWindowMode::Surface;
    }
    if (text == "floating") {
        return PlanetHopWindowMode::Floating;
    }
    if (text == "fade") {
        return PlanetHopWindowMode::Fade;
    }
    return PlanetHopWindowMode::Surface;
}

inline PlanetHopOverlayMode parse_planet_hop_overlay_mode(const std::string& text) noexcept {
    if (text == "world") {
        return PlanetHopOverlayMode::World;
    }
    if (text == "hud") {
        return PlanetHopOverlayMode::Hud;
    }
    if (text == "fade") {
        return PlanetHopOverlayMode::Fade;
    }
    return PlanetHopOverlayMode::Fade;
}

inline PlanetHopPlanetLayout parse_planet_hop_planet_layout(const std::string& text) noexcept {
    if (text == "focused") {
        return PlanetHopPlanetLayout::Focused;
    }
    if (text == "monitor") {
        return PlanetHopPlanetLayout::Monitor;
    }
    if (text == "all") {
        return PlanetHopPlanetLayout::All;
    }
    if (text == "solar_system") {
        return PlanetHopPlanetLayout::SolarSystem;
    }
    return PlanetHopPlanetLayout::Focused;
}

inline CubeVariant parse_cube_variant(const std::string& text) noexcept {
    if (text == "solid") {
        return CubeVariant::Solid;
    }
    if (text == "inside_out") {
        return CubeVariant::InsideOut;
    }
    return CubeVariant::Solid;
}

inline LavaVariant parse_lava_variant(const std::string& text) noexcept {
    if (text == "cooling_flow") {
        return LavaVariant::CoolingFlow;
    }
    if (text == "basalt_flow") {
        return LavaVariant::BasaltFlow;
    }
    if (text == "pahoehoe") {
        return LavaVariant::Pahoehoe;
    }
    if (text == "crust_plates") {
        return LavaVariant::CrustPlates;
    }
    return LavaVariant::CrustPlates;
}

inline LavaWindowBehavior parse_lava_window_behavior(const std::string& text) noexcept {
    if (text == "melt_with_workspace") {
        return LavaWindowBehavior::MeltWithWorkspace;
    }
    if (text == "burn_up") {
        return LavaWindowBehavior::BurnUp;
    }
    return LavaWindowBehavior::MeltWithWorkspace;
}

inline Style parse_style(const std::string& text) noexcept {
    if (text == "liquid") {
        return Style::Liquid;
    }
    if (text == "paper") {
        return Style::Paper;
    }
    if (text == "cloth") {
        return Style::Cloth;
    }
    if (text == "swarm") {
        return Style::Swarm;
    }
    if (text == "bubble") {
        return Style::Bubble;
    }
    if (text == "smoke") {
        return Style::Smoke;
    }
    if (text == "burn") {
        return Style::Burn;
    }
    if (text == "construction") {
        return Style::Construction;
    }
    return Style::Liquid;
}

inline ClosingStyle parse_closing_style(const std::string& text) noexcept {
    if (text == "consume") {
        return ClosingStyle::Consume;
    }
    if (text == "curl") {
        return ClosingStyle::Curl;
    }
    return ClosingStyle::Curl;
}

inline DebrisDirection parse_debris_direction(const std::string& text) noexcept {
    if (text == "natural") {
        return DebrisDirection::Natural;
    }
    if (text == "fall") {
        return DebrisDirection::Fall;
    }
    if (text == "rise") {
        return DebrisDirection::Rise;
    }
    if (text == "wind") {
        return DebrisDirection::Wind;
    }
    return DebrisDirection::Natural;
}

inline PaperMoveStyle parse_paper_move_style(const std::string& text) noexcept {
    if (text == "flutter") {
        return PaperMoveStyle::Flutter;
    }
    if (text == "glide") {
        return PaperMoveStyle::Glide;
    }
    return PaperMoveStyle::Flutter;
}

inline Variant parse_variant(const std::string& text) noexcept {
    if (text == "native") {
        return Variant::Native;
    }
    if (text == "crew_carry") {
        return Variant::CrewCarry;
    }
    if (text == "crane") {
        return Variant::Crane;
    }
    if (text == "piece_by_piece") {
        return Variant::PieceByPiece;
    }
    return Variant::CrewCarry;
}

} // namespace detail

// NOLINTNEXTLINE(readability-function-cognitive-complexity): Schema-generated reads include per-setting inheritance decisions.
template <class Values>
inline SConfig resolveConfig(const Values& values) {
    SConfig config;
    config.smoke.shared.backend = detail::parse_backend(detail::read_value(values.m_globalSmokeBackend));
    config.construction.shared.duration = detail::clamp_float(detail::read_value(values.m_globalConstructionDuration), 0.0F);
    config.burn.shared.duration = detail::clamp_float(detail::read_value(values.m_globalBurnDuration), 0.0F);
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
    config.bubble.shared.shape = detail::parse_shape(detail::read_value(values.m_globalBubbleShape));
    config.bubble.shared.roundness = detail::clamp_float(detail::read_value(values.m_globalBubbleRoundness), 0.0F, 1.0F);
    config.bubble.shared.shapeSpeed = detail::clamp_float(detail::read_value(values.m_globalBubbleShapeSpeed), 100.0F, 6000.0F);
    config.bubble.shared.transparency = detail::clamp_float(detail::read_value(values.m_globalBubbleTransparency), 0.0F, 1.0F);
    config.smoke.shared.strength = detail::clamp_float(detail::read_value(values.m_globalSmokeStrength), 0.0F, 1.5F);
    config.smoke.shared.turbulence = detail::clamp_float(detail::read_value(values.m_globalSmokeTurbulence), 0.0F, 1.0F);
    config.smoke.shared.trail = detail::clamp_float(detail::read_value(values.m_globalSmokeTrail), 0.0F, 1.0F);
    config.liquid.shared.duration = detail::clamp_float(detail::read_value(values.m_globalLiquidDuration), 0.0F);
    config.liquid.shared.color = static_cast<std::uint32_t>(detail::read_value(values.m_globalLiquidColor));
    config.liquid.shared.defaultAnimationEdge = detail::parse_default_animation_edge(detail::read_value(values.m_globalLiquidDefaultAnimationEdge));
    config.liquid.shared.edgeBounds = detail::parse_edge_bounds(detail::read_value(values.m_globalLiquidEdgeBounds));
    config.liquid.shared.emergeDrag = detail::clamp_float(detail::read_value(values.m_globalLiquidEmergeDrag), 0.0F, 1.0F);
    config.paper.shared.duration = detail::clamp_float(detail::read_value(values.m_globalPaperDuration), 0.0F);
    config.paper.shared.crumpliness = detail::clamp_float(detail::read_value(values.m_globalPaperCrumpliness), 0.0F, 1.0F);
    config.paper.shared.shading = detail::clamp_float(detail::read_value(values.m_globalPaperShading), 0.0F, 1.0F);
    config.paper.shared.variation = detail::clamp_float(detail::read_value(values.m_globalPaperVariation), 0.0F, 1.0F);
    config.paper.shared.foldDensity = detail::clamp_float(detail::read_value(values.m_globalPaperFoldDensity), 0.0F, 1.0F);
    config.paper.shared.paperStiffness = detail::clamp_float(detail::read_value(values.m_globalPaperPaperStiffness), 0.0F, 1.0F);
    config.paper.shared.crumpleSize = detail::clamp_float(detail::read_value(values.m_globalPaperCrumpleSize), 0.1F, 0.45F);
    config.paper.shared.crumpleOrigin = detail::parse_crumple_origin(detail::read_value(values.m_globalPaperCrumpleOrigin));
    config.paper.shared.forceDirection = detail::parse_force_direction(detail::read_value(values.m_globalPaperForceDirection));
    config.paper.shared.rotationIntensity = detail::clamp_float(detail::read_value(values.m_globalPaperRotationIntensity), 0.0F, 1.0F);
    config.paper.shared.settling = detail::clamp_float(detail::read_value(values.m_globalPaperSettling), 0.0F, 1.0F);
    config.paper.shared.simulationQuality = detail::parse_simulation_quality(detail::read_value(values.m_globalPaperSimulationQuality));
    config.cloth.shared.duration = detail::clamp_float(detail::read_value(values.m_globalClothDuration), 0.0F);
    config.cloth.shared.defaultAnimationEdge = detail::parse_default_animation_edge(detail::read_value(values.m_globalClothDefaultAnimationEdge));
    config.cloth.shared.edgeBounds = detail::parse_edge_bounds(detail::read_value(values.m_globalClothEdgeBounds));
    config.swarm.shared.duration = detail::clamp_float(detail::read_value(values.m_globalSwarmDuration), 0.0F);
    config.swarm.shared.loneWindowSides = detail::parse_lone_window_sides(detail::read_value(values.m_globalSwarmLoneWindowSides)).value_or(Flags<LoneWindowSides>{15});
    config.bubble.shared.duration = detail::clamp_float(detail::read_value(values.m_globalBubbleDuration), 0.0F);
    config.smoke.shared.duration = detail::clamp_float(detail::read_value(values.m_globalSmokeDuration), 0.0F);
    config.smoke.shared.direction = detail::parse_direction(detail::read_value(values.m_globalSmokeDirection));
    config.liquid.shared.side = detail::parse_side(detail::read_value(values.m_globalLiquidSide));
    config.liquid.shared.splash = detail::read_value(values.m_globalLiquidSplash);
    config.cloth.shared.side = detail::parse_side(detail::read_value(values.m_globalClothSide));
    config.workspace.enabled = detail::read_value(values.m_workspaceEnabled);
    config.workspace.style = detail::parse_workspace_style(detail::read_value(values.m_workspaceStyle));
    config.workspace.effect = detail::read_value(values.m_workspaceEffect);
    config.workspace.effectParameters = detail::read_value(values.m_workspaceEffectParameters);
    config.workspace.effectDuration = detail::clamp_float(detail::read_value(values.m_workspaceEffectDuration), 0.0F, 60000.0F);
    config.workspace.planetHop.backend = detail::parse_planet_hop_backend(detail::read_value(values.m_workspacePlanetHopBackend));
    config.workspace.cube.backend = detail::parse_cube_backend(detail::read_value(values.m_workspaceCubeBackend));
    config.workspace.lava.backend = detail::parse_lava_backend(detail::read_value(values.m_workspaceLavaBackend));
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
    config.smoke.open.backend = detail::parse_backend((detail::was_set(values.m_smokeOpenBackendSet) || !detail::was_set(values.m_globalSmokeBackendSet) ? detail::read_value(values.m_smokeOpenBackend) : detail::read_value(values.m_globalSmokeBackend)));
    config.smoke.close.backend = detail::parse_backend((detail::was_set(values.m_smokeCloseBackendSet) || !detail::was_set(values.m_globalSmokeBackendSet) ? detail::read_value(values.m_smokeCloseBackend) : detail::read_value(values.m_globalSmokeBackend)));
    config.smoke.movement.backend = detail::parse_backend((detail::was_set(values.m_smokeMovementBackendSet) || !detail::was_set(values.m_globalSmokeBackendSet) ? detail::read_value(values.m_smokeMovementBackend) : detail::read_value(values.m_globalSmokeBackend)));
    config.construction.open.duration = detail::clamp_float((detail::was_set(values.m_openConstructionDurationSet) || !detail::was_set(values.m_globalConstructionDurationSet) ? detail::read_value(values.m_openConstructionDuration) : detail::read_value(values.m_globalConstructionDuration)), 0.0F);
    config.construction.close.duration = detail::clamp_float((detail::was_set(values.m_closeConstructionDurationSet) || !detail::was_set(values.m_globalConstructionDurationSet) ? detail::read_value(values.m_closeConstructionDuration) : detail::read_value(values.m_globalConstructionDuration)), 0.0F);
    config.construction.shared.workerSize = detail::clamp_float(detail::read_value(values.m_constructionWorkerSize), 0.0F, 2.0F);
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
    config.burn.close.closingStyle = detail::parse_closing_style(detail::read_value(values.m_burnClosingStyle));
    config.burn.close.debrisDirection = detail::parse_debris_direction(detail::read_value(values.m_burnDebrisDirection));
    config.burn.close.curlIntensity = detail::clamp_float(detail::read_value(values.m_burnCurlIntensity), 0.0F, 1.0F);
    config.paper.shared.stiffness = detail::clamp_float(detail::read_value(values.m_paperStiffness), 0.0F, 1.0F);
    config.paper.shared.inertia = detail::clamp_float(detail::read_value(values.m_paperInertia), 0.0F, 1.0F);
    config.paper.shared.settleDamping = detail::clamp_float(detail::read_value(values.m_paperSettleDamping), 0.0F, 1.0F);
    config.paper.move.style = detail::parse_paper_move_style(detail::read_value(values.m_paperMoveStyle));
    config.paper.move.flutter.airResistance = detail::clamp_float(detail::read_value(values.m_paperFlutterAirResistance), 0.0F, 1.0F);
    config.paper.move.flutter.intensity = detail::clamp_float(detail::read_value(values.m_paperFlutterIntensity), 0.0F, 1.0F);
    config.paper.move.flutter.frequency = detail::clamp_float(detail::read_value(values.m_paperFlutterFrequency), 0.1F, 4.0F);
    config.paper.move.flutter.lift = detail::clamp_float(detail::read_value(values.m_paperFlutterLift), 0.0F, 1.0F);
    config.paper.move.flutter.torsion = detail::clamp_float(detail::read_value(values.m_paperFlutterTorsion), 0.0F, 1.0F);
    config.paper.move.glide.friction = detail::clamp_float(detail::read_value(values.m_paperGlideFriction), 0.0F, 1.0F);
    config.paper.move.glide.cornerLift = detail::clamp_float(detail::read_value(values.m_paperGlideCornerLift), 0.0F, 1.0F);
    config.paper.move.glide.edgeCurl = detail::clamp_float(detail::read_value(values.m_paperGlideEdgeCurl), 0.0F, 1.0F);
    config.paper.move.glide.shadowSeparation = detail::clamp_float(detail::read_value(values.m_paperGlideShadowSeparation), 0.0F, 1.0F);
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
    config.movement.enabled = detail::read_value(values.m_movementEnabled);
    config.movement.workspaceMovement = detail::read_value(values.m_workspaceMovement);
    config.construction.movement.variant = detail::parse_variant(detail::read_value(values.m_movementConstructionVariant));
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
    config.bubble.movement.shape = detail::parse_shape((detail::was_set(values.m_movementBubbleShapeSet) || !detail::was_set(values.m_globalBubbleShapeSet) ? detail::read_value(values.m_movementBubbleShape) : detail::read_value(values.m_globalBubbleShape)));
    config.bubble.movement.roundness = detail::clamp_float((detail::was_set(values.m_movementBubbleRoundnessSet) || !detail::was_set(values.m_globalBubbleRoundnessSet) ? detail::read_value(values.m_movementBubbleRoundness) : detail::read_value(values.m_globalBubbleRoundness)), 0.0F, 1.0F);
    config.bubble.movement.shapeSpeed = detail::clamp_float((detail::was_set(values.m_movementBubbleShapeSpeedSet) || !detail::was_set(values.m_globalBubbleShapeSpeedSet) ? detail::read_value(values.m_movementBubbleShapeSpeed) : detail::read_value(values.m_globalBubbleShapeSpeed)), 100.0F, 6000.0F);
    config.bubble.movement.transparency = detail::clamp_float((detail::was_set(values.m_movementBubbleTransparencySet) || !detail::was_set(values.m_globalBubbleTransparencySet) ? detail::read_value(values.m_movementBubbleTransparency) : detail::read_value(values.m_globalBubbleTransparency)), 0.0F, 1.0F);
    config.smoke.movement.strength = detail::clamp_float((detail::was_set(values.m_movementSmokeStrengthSet) || !detail::was_set(values.m_globalSmokeStrengthSet) ? detail::read_value(values.m_movementSmokeStrength) : detail::read_value(values.m_globalSmokeStrength)), 0.0F, 1.5F);
    config.smoke.movement.turbulence = detail::clamp_float((detail::was_set(values.m_movementSmokeTurbulenceSet) || !detail::was_set(values.m_globalSmokeTurbulenceSet) ? detail::read_value(values.m_movementSmokeTurbulence) : detail::read_value(values.m_globalSmokeTurbulence)), 0.0F, 1.0F);
    config.smoke.movement.trail = detail::clamp_float((detail::was_set(values.m_movementSmokeTrailSet) || !detail::was_set(values.m_globalSmokeTrailSet) ? detail::read_value(values.m_movementSmokeTrail) : detail::read_value(values.m_globalSmokeTrail)), 0.0F, 1.0F);
    config.smoke.movement.dragFollow = detail::clamp_float(detail::read_value(values.m_movementSmokeDragFollow), 0.0F, 1.0F);
    config.smoke.movement.trailLength = detail::clamp_float(detail::read_value(values.m_movementSmokeTrailLength), 0.0F, 2400.0F);
    config.smoke.movement.trailLifetime = detail::clamp_float(detail::read_value(values.m_movementSmokeTrailLifetime), 0.0F, 4000.0F);
    config.smoke.movement.trailThickness = detail::clamp_float(detail::read_value(values.m_movementSmokeTrailThickness), 0.25F, 2.5F);
    config.smoke.movement.reform = detail::clamp_float(detail::read_value(values.m_movementSmokeReform), 0.15F, 1.5F);
    config.smoke.movement.settleSpeed = detail::clamp_float(detail::read_value(values.m_movementSmokeSettleSpeed), 0.1F, 2.0F);
    config.smoke.movement.mass = detail::clamp_float(detail::read_value(values.m_movementSmokeMass), 0.15F, 1.0F);
    config.smoke.movement.roundness = detail::clamp_float(detail::read_value(values.m_movementSmokeRoundness), 0.0F, 1.0F);
    config.open.enabled = detail::read_value(values.m_openEnabled);
    config.liquid.open.duration = (detail::was_set(values.m_openLiquidDurationSet) || detail::was_set(values.m_globalLiquidDurationSet) ? detail::clamp_float((detail::was_set(values.m_openLiquidDurationSet) || !detail::was_set(values.m_globalLiquidDurationSet) ? detail::read_value(values.m_openLiquidDuration) : detail::read_value(values.m_globalLiquidDuration)), 0.0F) : -1.0);
    config.liquid.open.strength = detail::clamp_float((detail::was_set(values.m_openLiquidStrengthSet) || !detail::was_set(values.m_globalLiquidStrengthSet) ? detail::read_value(values.m_openLiquidStrength) : detail::read_value(values.m_globalLiquidStrength)), 0.0F, 1.5F);
    config.liquid.open.color = static_cast<std::uint32_t>((detail::was_set(values.m_openLiquidColorSet) || !detail::was_set(values.m_globalLiquidColorSet) ? detail::read_value(values.m_openLiquidColor) : detail::read_value(values.m_globalLiquidColor)));
    config.liquid.open.defaultAnimationEdge = detail::parse_default_animation_edge((detail::was_set(values.m_openDefaultAnimationEdgeSet) || !detail::was_set(values.m_globalLiquidDefaultAnimationEdgeSet) ? detail::read_value(values.m_openDefaultAnimationEdge) : detail::read_value(values.m_globalLiquidDefaultAnimationEdge)));
    config.liquid.open.edgeBounds = detail::parse_edge_bounds((detail::was_set(values.m_edgeBoundsSet) || !detail::was_set(values.m_globalLiquidEdgeBoundsSet) ? detail::read_value(values.m_edgeBounds) : detail::read_value(values.m_globalLiquidEdgeBounds)));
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
    config.paper.open.crumpleOrigin = detail::parse_crumple_origin((detail::was_set(values.m_openPaperCrumpleOriginSet) || !detail::was_set(values.m_globalPaperCrumpleOriginSet) ? detail::read_value(values.m_openPaperCrumpleOrigin) : detail::read_value(values.m_globalPaperCrumpleOrigin)));
    config.paper.open.forceDirection = detail::parse_force_direction((detail::was_set(values.m_openPaperForceDirectionSet) || !detail::was_set(values.m_globalPaperForceDirectionSet) ? detail::read_value(values.m_openPaperForceDirection) : detail::read_value(values.m_globalPaperForceDirection)));
    config.paper.open.rotationIntensity = detail::clamp_float((detail::was_set(values.m_openPaperRotationIntensitySet) || !detail::was_set(values.m_globalPaperRotationIntensitySet) ? detail::read_value(values.m_openPaperRotationIntensity) : detail::read_value(values.m_globalPaperRotationIntensity)), 0.0F, 1.0F);
    config.paper.open.unfoldTension = detail::clamp_float(detail::read_value(values.m_openPaperUnfoldTension), 0.0F, 1.0F);
    config.paper.open.settling = detail::clamp_float((!detail::was_set(values.m_openPaperSettlingSet) && !detail::was_set(values.m_globalPaperSettlingSet) && detail::was_set(values.m_paperSettleDampingSet) ? detail::read_value(values.m_paperSettleDamping) : (detail::was_set(values.m_openPaperSettlingSet) || !detail::was_set(values.m_globalPaperSettlingSet) ? detail::read_value(values.m_openPaperSettling) : detail::read_value(values.m_globalPaperSettling))), 0.0F, 1.0F);
    config.paper.open.creasePersistence = detail::clamp_float(detail::read_value(values.m_openPaperCreasePersistence), 0.0F, 1.0F);
    config.paper.open.simulationQuality = detail::parse_simulation_quality((detail::was_set(values.m_openPaperSimulationQualitySet) || !detail::was_set(values.m_globalPaperSimulationQualitySet) ? detail::read_value(values.m_openPaperSimulationQuality) : detail::read_value(values.m_globalPaperSimulationQuality)));
    config.cloth.open.duration = detail::clamp_float((detail::was_set(values.m_openClothDurationSet) || !detail::was_set(values.m_globalClothDurationSet) ? detail::read_value(values.m_openClothDuration) : detail::read_value(values.m_globalClothDuration)), 0.0F);
    config.cloth.open.defaultAnimationEdge = detail::parse_default_animation_edge((detail::was_set(values.m_openClothDefaultAnimationEdgeSet) || !detail::was_set(values.m_globalClothDefaultAnimationEdgeSet) ? detail::read_value(values.m_openClothDefaultAnimationEdge) : detail::read_value(values.m_globalClothDefaultAnimationEdge)));
    config.cloth.open.edgeBounds = detail::parse_edge_bounds((detail::was_set(values.m_openClothEdgeBoundsSet) || !detail::was_set(values.m_globalClothEdgeBoundsSet) ? detail::read_value(values.m_openClothEdgeBounds) : detail::read_value(values.m_globalClothEdgeBounds)));
    config.cloth.open.flutter = detail::clamp_float((detail::was_set(values.m_openClothFlutterSet) || !detail::was_set(values.m_globalClothFlutterSet) ? detail::read_value(values.m_openClothFlutter) : detail::read_value(values.m_globalClothFlutter)), 0.0F, 1.0F);
    config.cloth.open.shading = detail::clamp_float((detail::was_set(values.m_openClothShadingSet) || !detail::was_set(values.m_globalClothShadingSet) ? detail::read_value(values.m_openClothShading) : detail::read_value(values.m_globalClothShading)), 0.0F, 1.0F);
    config.cloth.open.shine = detail::clamp_float((detail::was_set(values.m_openClothShineSet) || !detail::was_set(values.m_globalClothShineSet) ? detail::read_value(values.m_openClothShine) : detail::read_value(values.m_globalClothShine)), 0.0F, 1.0F);
    config.cloth.open.variation = detail::clamp_float((detail::was_set(values.m_openClothVariationSet) || !detail::was_set(values.m_globalClothVariationSet) ? detail::read_value(values.m_openClothVariation) : detail::read_value(values.m_globalClothVariation)), 0.0F, 1.0F);
    config.swarm.open.duration = (detail::was_set(values.m_openSwarmDurationSet) || detail::was_set(values.m_globalSwarmDurationSet) ? detail::clamp_float((detail::was_set(values.m_openSwarmDurationSet) || !detail::was_set(values.m_globalSwarmDurationSet) ? detail::read_value(values.m_openSwarmDuration) : detail::read_value(values.m_globalSwarmDuration)), 0.0F) : -1.0);
    config.swarm.open.loneWindowSides = detail::parse_lone_window_sides((detail::was_set(values.m_openSwarmLoneWindowSidesSet) || !detail::was_set(values.m_globalSwarmLoneWindowSidesSet) ? detail::read_value(values.m_openSwarmLoneWindowSides) : detail::read_value(values.m_globalSwarmLoneWindowSides))).value_or(Flags<LoneWindowSides>{15});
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
    config.smoke.open.direction = detail::parse_direction((detail::was_set(values.m_openSmokeDirectionSet) || !detail::was_set(values.m_globalSmokeDirectionSet) ? detail::read_value(values.m_openSmokeDirection) : detail::read_value(values.m_globalSmokeDirection)));
    config.close.enabled = detail::read_value(values.m_closeEnabled);
    config.liquid.close.duration = (detail::was_set(values.m_closeLiquidDurationSet) || detail::was_set(values.m_globalLiquidDurationSet) ? detail::clamp_float((detail::was_set(values.m_closeLiquidDurationSet) || !detail::was_set(values.m_globalLiquidDurationSet) ? detail::read_value(values.m_closeLiquidDuration) : detail::read_value(values.m_globalLiquidDuration)), 0.0F) : -1.0);
    config.liquid.close.strength = detail::clamp_float((detail::was_set(values.m_closeLiquidStrengthSet) || !detail::was_set(values.m_globalLiquidStrengthSet) ? detail::read_value(values.m_closeLiquidStrength) : detail::read_value(values.m_globalLiquidStrength)), 0.0F, 1.5F);
    config.liquid.close.color = static_cast<std::uint32_t>((detail::was_set(values.m_closeLiquidColorSet) || !detail::was_set(values.m_globalLiquidColorSet) ? detail::read_value(values.m_closeLiquidColor) : detail::read_value(values.m_globalLiquidColor)));
    config.liquid.close.defaultAnimationEdge = detail::parse_default_animation_edge((detail::was_set(values.m_closeDefaultAnimationEdgeSet) || !detail::was_set(values.m_globalLiquidDefaultAnimationEdgeSet) ? detail::read_value(values.m_closeDefaultAnimationEdge) : detail::read_value(values.m_globalLiquidDefaultAnimationEdge)));
    config.liquid.close.side = detail::parse_side((detail::was_set(values.m_closeSideSet) || !detail::was_set(values.m_globalLiquidSideSet) ? detail::read_value(values.m_closeSide) : detail::read_value(values.m_globalLiquidSide)));
    config.liquid.close.edgeBounds = detail::parse_edge_bounds((detail::was_set(values.m_closeEdgeBoundsSet) || !detail::was_set(values.m_globalLiquidEdgeBoundsSet) ? detail::read_value(values.m_closeEdgeBounds) : detail::read_value(values.m_globalLiquidEdgeBounds)));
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
    config.paper.close.crumpleOrigin = detail::parse_crumple_origin((detail::was_set(values.m_closePaperCrumpleOriginSet) || !detail::was_set(values.m_globalPaperCrumpleOriginSet) ? detail::read_value(values.m_closePaperCrumpleOrigin) : detail::read_value(values.m_globalPaperCrumpleOrigin)));
    config.paper.close.forceDirection = detail::parse_force_direction((detail::was_set(values.m_closePaperForceDirectionSet) || !detail::was_set(values.m_globalPaperForceDirectionSet) ? detail::read_value(values.m_closePaperForceDirection) : detail::read_value(values.m_globalPaperForceDirection)));
    config.paper.close.rotationIntensity = detail::clamp_float((detail::was_set(values.m_closePaperRotationIntensitySet) || !detail::was_set(values.m_globalPaperRotationIntensitySet) ? detail::read_value(values.m_closePaperRotationIntensity) : detail::read_value(values.m_globalPaperRotationIntensity)), 0.0F, 1.0F);
    config.paper.close.settling = detail::clamp_float((!detail::was_set(values.m_closePaperSettlingSet) && !detail::was_set(values.m_globalPaperSettlingSet) && detail::was_set(values.m_paperSettleDampingSet) ? detail::read_value(values.m_paperSettleDamping) : (detail::was_set(values.m_closePaperSettlingSet) || !detail::was_set(values.m_globalPaperSettlingSet) ? detail::read_value(values.m_closePaperSettling) : detail::read_value(values.m_globalPaperSettling))), 0.0F, 1.0F);
    config.paper.close.simulationQuality = detail::parse_simulation_quality((detail::was_set(values.m_closePaperSimulationQualitySet) || !detail::was_set(values.m_globalPaperSimulationQualitySet) ? detail::read_value(values.m_closePaperSimulationQuality) : detail::read_value(values.m_globalPaperSimulationQuality)));
    config.cloth.close.duration = detail::clamp_float((detail::was_set(values.m_closeClothDurationSet) || !detail::was_set(values.m_globalClothDurationSet) ? detail::read_value(values.m_closeClothDuration) : detail::read_value(values.m_globalClothDuration)), 0.0F);
    config.cloth.close.defaultAnimationEdge = detail::parse_default_animation_edge((detail::was_set(values.m_closeClothDefaultAnimationEdgeSet) || !detail::was_set(values.m_globalClothDefaultAnimationEdgeSet) ? detail::read_value(values.m_closeClothDefaultAnimationEdge) : detail::read_value(values.m_globalClothDefaultAnimationEdge)));
    config.cloth.close.side = detail::parse_side((detail::was_set(values.m_closeClothSideSet) || !detail::was_set(values.m_globalClothSideSet) ? detail::read_value(values.m_closeClothSide) : detail::read_value(values.m_globalClothSide)));
    config.cloth.close.edgeBounds = detail::parse_edge_bounds((detail::was_set(values.m_closeClothEdgeBoundsSet) || !detail::was_set(values.m_globalClothEdgeBoundsSet) ? detail::read_value(values.m_closeClothEdgeBounds) : detail::read_value(values.m_globalClothEdgeBounds)));
    config.cloth.close.flutter = detail::clamp_float((detail::was_set(values.m_closeClothFlutterSet) || !detail::was_set(values.m_globalClothFlutterSet) ? detail::read_value(values.m_closeClothFlutter) : detail::read_value(values.m_globalClothFlutter)), 0.0F, 1.0F);
    config.cloth.close.shading = detail::clamp_float((detail::was_set(values.m_closeClothShadingSet) || !detail::was_set(values.m_globalClothShadingSet) ? detail::read_value(values.m_closeClothShading) : detail::read_value(values.m_globalClothShading)), 0.0F, 1.0F);
    config.cloth.close.shine = detail::clamp_float((detail::was_set(values.m_closeClothShineSet) || !detail::was_set(values.m_globalClothShineSet) ? detail::read_value(values.m_closeClothShine) : detail::read_value(values.m_globalClothShine)), 0.0F, 1.0F);
    config.cloth.close.variation = detail::clamp_float((detail::was_set(values.m_closeClothVariationSet) || !detail::was_set(values.m_globalClothVariationSet) ? detail::read_value(values.m_closeClothVariation) : detail::read_value(values.m_globalClothVariation)), 0.0F, 1.0F);
    config.swarm.close.duration = (detail::was_set(values.m_closeSwarmDurationSet) || detail::was_set(values.m_globalSwarmDurationSet) ? detail::clamp_float((detail::was_set(values.m_closeSwarmDurationSet) || !detail::was_set(values.m_globalSwarmDurationSet) ? detail::read_value(values.m_closeSwarmDuration) : detail::read_value(values.m_globalSwarmDuration)), 0.0F) : -1.0);
    config.swarm.close.loneWindowSides = detail::parse_lone_window_sides((detail::was_set(values.m_closeSwarmLoneWindowSidesSet) || !detail::was_set(values.m_globalSwarmLoneWindowSidesSet) ? detail::read_value(values.m_closeSwarmLoneWindowSides) : detail::read_value(values.m_globalSwarmLoneWindowSides))).value_or(Flags<LoneWindowSides>{15});
    config.bubble.close.duration = detail::clamp_float((detail::was_set(values.m_closeBubbleDurationSet) || !detail::was_set(values.m_globalBubbleDurationSet) ? detail::read_value(values.m_closeBubbleDuration) : detail::read_value(values.m_globalBubbleDuration)), 0.0F);
    config.smoke.close.duration = detail::clamp_float((detail::was_set(values.m_closeSmokeDurationSet) || !detail::was_set(values.m_globalSmokeDurationSet) ? detail::read_value(values.m_closeSmokeDuration) : detail::read_value(values.m_globalSmokeDuration)), 0.0F);
    config.smoke.close.turbulence = detail::clamp_float((detail::was_set(values.m_closeSmokeTurbulenceSet) || !detail::was_set(values.m_globalSmokeTurbulenceSet) ? detail::read_value(values.m_closeSmokeTurbulence) : detail::read_value(values.m_globalSmokeTurbulence)), 0.0F, 1.0F);
    config.smoke.close.direction = detail::parse_direction((detail::was_set(values.m_closeSmokeDirectionSet) || !detail::was_set(values.m_globalSmokeDirectionSet) ? detail::read_value(values.m_closeSmokeDirection) : detail::read_value(values.m_globalSmokeDirection)));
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
