// Generated from config/settings.json; do not edit.
#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace hyprimate::config {

template <class E> struct Flags {
    std::uint8_t bits = 0;
    [[nodiscard]] constexpr bool has(E value) const noexcept { return (bits & static_cast<std::uint8_t>(value)) != 0; }
    constexpr bool operator==(const Flags &) const = default;
};

enum class BubbleShape : std::uint8_t { Pillow, Ellipse, Circle };
enum class LiquidDefaultAnimationEdge : std::uint8_t { Bottom, Top, Left, Right };
enum class LiquidEdgeBounds : std::uint8_t { Screen, WorkArea };
enum class PaperCrumpleOrigin : std::uint8_t { Center, Random, Cursor, Left, Right, Top, Bottom };
enum class PaperForceDirection : std::uint8_t { Inward, Directional, Rotational };
enum class PaperSimulationQuality : std::uint8_t { Adaptive, Low, Medium, High };
enum class ClothDefaultAnimationEdge : std::uint8_t { Bottom, Top, Left, Right };
enum class ClothEdgeBounds : std::uint8_t { Screen, WorkArea };
enum class SwarmLoneWindowSides : std::uint8_t { Top = 1, Bottom = 2, Left = 4, Right = 8 };
enum class SmokeDirection : std::uint8_t { Inside, Top, Bottom, Left, Right };
enum class LiquidSide : std::uint8_t { Auto, Nearest, Origin, Top, Bottom, Left, Right };
enum class ClothSide : std::uint8_t { Auto, Nearest, Origin, Top, Bottom, Left, Right };
enum class WorkspaceStyle : std::uint8_t { Rotation, PlanetHop, Cube, Page, Lava, None };
inline constexpr std::array WORKSPACE_STYLES{WorkspaceStyle::Rotation, WorkspaceStyle::PlanetHop, WorkspaceStyle::Cube, WorkspaceStyle::Page, WorkspaceStyle::Lava};
enum class RotationGapFillStyle : std::uint8_t { Morph, Background, Wallpaper, Still };
enum class PlanetHopWindowMode : std::uint8_t { Surface, Floating, Fade };
enum class PlanetHopOverlayMode : std::uint8_t { World, Hud, Fade };
enum class PlanetHopPlanetLayout : std::uint8_t { Focused, Monitor, All, SolarSystem };
enum class CubeVariant : std::uint8_t { Solid, InsideOut };
enum class PageVariant : std::uint8_t { Curl, Flip };
enum class LavaVariant : std::uint8_t { CoolingFlow, BasaltFlow, Pahoehoe, CrustPlates };
enum class LavaWindowBehavior : std::uint8_t { MeltWithWorkspace, BurnUp };
enum class Style : std::uint8_t { Liquid, Paper, Cloth, Swarm, Bubble, Smoke, Burn, Construction, None, Shader };
inline constexpr std::array WINDOW_STYLES{Style::Liquid, Style::Paper, Style::Cloth, Style::Swarm, Style::Bubble, Style::Smoke, Style::Burn, Style::Construction};
enum class BurnFinish : std::uint8_t { Ember, Scorch, Erradicate };
enum class BurnClosingStyle : std::uint8_t { Consume, Curl };
enum class BurnDebrisDirection : std::uint8_t { Natural, Fall, Rise, Wind };
enum class ConstructionVariant : std::uint8_t { Native, CrewCarry, Crane, PieceByPiece };

struct SConstructionShared {
    double duration{};
    double workerSize{};
    bool operator==(const SConstructionShared &) const = default;
};

struct SConstructionTransition {
    double duration{};
    bool operator==(const SConstructionTransition &) const = default;
};

struct SConstructionMovement {
    ConstructionVariant variant{};
    bool operator==(const SConstructionMovement &) const = default;
};

struct SConstructionSettings {
    SConstructionShared shared{};
    SConstructionTransition open{};
    SConstructionTransition close{};
    SConstructionMovement movement{};
    bool operator==(const SConstructionSettings &) const = default;
};

struct SBurnShared {
    double duration{};
    int version{};
    BurnFinish finish{};
    double variation{};
    double fragmentDensity{};
    double emberDensity{};
    double windDirection{};
    double windStrength{};
    double gravityStrength{};
    double scorchLifetime{};
    double healingDuration{};
    bool operator==(const SBurnShared &) const = default;
};

struct SBurnFire {
    std::uint32_t color{};
    double distance{};
    double size{};
    double lifetime{};
    bool operator==(const SBurnFire &) const = default;
};

struct SBurnChar {
    std::uint32_t color{};
    double opacity{};
    double lifetime{};
    bool operator==(const SBurnChar &) const = default;
};

struct SBurnMovement {
    double smokeDensity{};
    bool operator==(const SBurnMovement &) const = default;
};

struct SBurnTransition {
    double duration{};
    BurnClosingStyle closingStyle{};
    BurnDebrisDirection debrisDirection{};
    double curlIntensity{};
    bool operator==(const SBurnTransition &) const = default;
};

struct SBurnSettings {
    SBurnShared shared{};
    SBurnFire fire{};
    SBurnChar char_{};
    SBurnMovement movement{};
    SBurnTransition open{};
    SBurnTransition close{};
    bool operator==(const SBurnSettings &) const = default;
};

struct SPaperShared {
    double weight{};
    double friction{};
    double duration{};
    double crumpliness{};
    double shading{};
    double variation{};
    double foldDensity{};
    double paperStiffness{};
    double crumpleSize{};
    PaperCrumpleOrigin crumpleOrigin{};
    PaperForceDirection forceDirection{};
    double rotationIntensity{};
    double settling{};
    PaperSimulationQuality simulationQuality{};
    double stiffness{};
    double inertia{};
    double settleDamping{};
    bool operator==(const SPaperShared &) const = default;
};

struct SPaperMovement {
    double weight{};
    double friction{};
    bool operator==(const SPaperMovement &) const = default;
};

struct SPaperResize {
    double foldIntensity{};
    double curlIntensity{};
    double creaseDensity{};
    bool operator==(const SPaperResize &) const = default;
};

struct SPaperTransition {
    double duration{};
    double crumpliness{};
    double shading{};
    double variation{};
    double foldDensity{};
    double paperStiffness{};
    double crumpleSize{};
    PaperCrumpleOrigin crumpleOrigin{};
    PaperForceDirection forceDirection{};
    double rotationIntensity{};
    double unfoldTension{};
    double settling{};
    double creasePersistence{};
    PaperSimulationQuality simulationQuality{};
    bool operator==(const SPaperTransition &) const = default;
};

struct SPaperSettings {
    SPaperShared shared{};
    SPaperMovement movement{};
    SPaperResize resize{};
    SPaperTransition open{};
    SPaperTransition close{};
    bool operator==(const SPaperSettings &) const = default;
};

struct SLiquidShared {
    double strength{};
    double viscosity{};
    double elasticity{};
    double momentum{};
    double variation{};
    double duration{};
    std::uint32_t color{};
    LiquidDefaultAnimationEdge defaultAnimationEdge{};
    LiquidEdgeBounds edgeBounds{};
    double emergeDrag{};
    LiquidSide side{};
    bool splash{};
    bool operator==(const SLiquidShared &) const = default;
};

struct SLiquidMovement {
    double strength{};
    double viscosity{};
    double elasticity{};
    double momentum{};
    double variation{};
    bool operator==(const SLiquidMovement &) const = default;
};

struct SLiquidTransition {
    double duration{};
    double strength{};
    std::uint32_t color{};
    LiquidDefaultAnimationEdge defaultAnimationEdge{};
    LiquidEdgeBounds edgeBounds{};
    double emergeDrag{};
    double elasticity{};
    double momentum{};
    LiquidSide side{};
    bool splash{};
    bool operator==(const SLiquidTransition &) const = default;
};

struct SLiquidSettings {
    SLiquidShared shared{};
    SLiquidMovement movement{};
    SLiquidTransition open{};
    SLiquidTransition close{};
    bool operator==(const SLiquidSettings &) const = default;
};

struct SClothShared {
    double strength{};
    double springiness{};
    double gravity{};
    double flutter{};
    double shading{};
    double shine{};
    double variation{};
    double duration{};
    ClothDefaultAnimationEdge defaultAnimationEdge{};
    ClothEdgeBounds edgeBounds{};
    ClothSide side{};
    bool operator==(const SClothShared &) const = default;
};

struct SClothMovement {
    double strength{};
    double springiness{};
    double gravity{};
    double flutter{};
    double shading{};
    double shine{};
    double variation{};
    bool operator==(const SClothMovement &) const = default;
};

struct SClothTransition {
    double duration{};
    ClothDefaultAnimationEdge defaultAnimationEdge{};
    ClothEdgeBounds edgeBounds{};
    double flutter{};
    double shading{};
    double shine{};
    double variation{};
    ClothSide side{};
    bool operator==(const SClothTransition &) const = default;
};

struct SClothSettings {
    SClothShared shared{};
    SClothMovement movement{};
    SClothTransition open{};
    SClothTransition close{};
    bool operator==(const SClothSettings &) const = default;
};

struct SBubbleShared {
    double strength{};
    double microbubbles{};
    double trail{};
    BubbleShape shape{};
    double roundness{};
    double shapeSpeed{};
    double transparency{};
    double duration{};
    bool operator==(const SBubbleShared &) const = default;
};

struct SBubbleMovement {
    double strength{};
    double microbubbles{};
    double trail{};
    BubbleShape shape{};
    double roundness{};
    double shapeSpeed{};
    double transparency{};
    bool operator==(const SBubbleMovement &) const = default;
};

struct SBubbleTransition {
    double duration{};
    int count{};
    double birthRate{};
    double sizeVariation{};
    double growthVariation{};
    double interaction{};
    double damping{};
    double buoyancy{};
    double linger{};
    bool operator==(const SBubbleTransition &) const = default;
};

struct SBubbleSettings {
    SBubbleShared shared{};
    SBubbleMovement movement{};
    SBubbleTransition open{};
    SBubbleTransition close{};
    bool operator==(const SBubbleSettings &) const = default;
};

struct SSmokeShared {
    double strength{};
    double turbulence{};
    double duration{};
    SmokeDirection direction{};
    std::uint32_t color{};
    double density{};
    double variation{};
    bool operator==(const SSmokeShared &) const = default;
};

struct SSmokeTrail {
    double amount{};
    bool operator==(const SSmokeTrail &) const = default;
};

struct SSmokeMovementTrail {
    double amount{};
    double length{};
    double lifetime{};
    double thickness{};
    bool operator==(const SSmokeMovementTrail &) const = default;
};

struct SSmokeMovement {
    double strength{};
    double turbulence{};
    double dragFollow{};
    SSmokeMovementTrail trail{};
    double reform{};
    double settleSpeed{};
    double mass{};
    double roundness{};
    bool operator==(const SSmokeMovement &) const = default;
};

struct SSmokeTransition {
    double duration{};
    double turbulence{};
    SmokeDirection direction{};
    bool operator==(const SSmokeTransition &) const = default;
};

struct SSmokeSettings {
    SSmokeShared shared{};
    SSmokeTrail trail{};
    SSmokeMovement movement{};
    SSmokeTransition open{};
    SSmokeTransition close{};
    bool operator==(const SSmokeSettings &) const = default;
};

struct SSwarmShared {
    double duration{};
    Flags<SwarmLoneWindowSides> loneWindowSides{};
    std::string sprite;
    int count{};
    double speed{};
    double stagger{};
    double cohesion{};
    double separation{};
    double agility{};
    double settling{};
    double wander{};
    double variation{};
    bool operator==(const SSwarmShared &) const = default;
};

struct SSwarmTransition {
    double duration{};
    Flags<SwarmLoneWindowSides> loneWindowSides{};
    std::string sprite;
    int count{};
    double speed{};
    double stagger{};
    double cohesion{};
    double separation{};
    double agility{};
    double settling{};
    double wander{};
    double variation{};
    bool operator==(const SSwarmTransition &) const = default;
};

struct SSwarmMovement {
    std::string sprite;
    int count{};
    double speed{};
    double stagger{};
    double cohesion{};
    double separation{};
    double agility{};
    double settling{};
    double wander{};
    double variation{};
    bool operator==(const SSwarmMovement &) const = default;
};

struct SSwarmSettings {
    SSwarmShared shared{};
    SSwarmTransition open{};
    SSwarmTransition close{};
    SSwarmMovement movement{};
    bool operator==(const SSwarmSettings &) const = default;
};

struct SWorkspaceRotation {
    double duration{};
    std::string curve;
    RotationGapFillStyle gapFillStyle{};
    std::uint32_t gapFillColor{};
    double gapFillBlur{};
    bool keepOverlaysStatic{};
    bool operator==(const SWorkspaceRotation &) const = default;
};

struct SWorkspacePlanetHopPlanet {
    PlanetHopPlanetLayout layout{};
    double size{};
    double separation{};
    double solarVerticalSpread{};
    double backgroundScale{};
    double coverage{};
    bool operator==(const SWorkspacePlanetHopPlanet &) const = default;
};

struct SWorkspacePlanetHopLightingDirection {
    double x{};
    double y{};
    double z{};
    bool operator==(const SWorkspacePlanetHopLightingDirection &) const = default;
};

struct SWorkspacePlanetHopLighting {
    double indirectBrightness{};
    bool enabled{};
    SWorkspacePlanetHopLightingDirection direction{};
    double nightBrightness{};
    bool operator==(const SWorkspacePlanetHopLighting &) const = default;
};

struct SWorkspacePlanetHopRotation {
    bool enabled{};
    double limit{};
    bool operator==(const SWorkspacePlanetHopRotation &) const = default;
};

struct SWorkspacePlanetHopStars {
    bool enabled{};
    double density{};
    double parallax{};
    bool operator==(const SWorkspacePlanetHopStars &) const = default;
};

struct SWorkspacePlanetHopAtmosphere {
    bool enabled{};
    double intensity{};
    double thickness{};
    bool operator==(const SWorkspacePlanetHopAtmosphere &) const = default;
};

struct SWorkspacePlanetHopClouds {
    bool enabled{};
    double coverage{};
    double opacity{};
    double speed{};
    bool operator==(const SWorkspacePlanetHopClouds &) const = default;
};

struct SWorkspacePlanetHopDepth {
    bool enabled{};
    double strength{};
    int seed{};
    bool operator==(const SWorkspacePlanetHopDepth &) const = default;
};

struct SWorkspacePlanetHop {
    PlanetHopWindowMode windowMode{};
    PlanetHopOverlayMode overlayMode{};
    SWorkspacePlanetHopPlanet planet{};
    double duration{};
    std::string curve;
    double liveBoundary{};
    int samplingQuality{};
    SWorkspacePlanetHopLighting lighting{};
    double elevation{};
    double fade{};
    SWorkspacePlanetHopRotation rotation{};
    SWorkspacePlanetHopStars stars{};
    SWorkspacePlanetHopAtmosphere atmosphere{};
    SWorkspacePlanetHopClouds clouds{};
    SWorkspacePlanetHopDepth depth{};
    bool operator==(const SWorkspacePlanetHop &) const = default;
};

struct SWorkspaceCubeSolid {
    double cubeTilt{};
    double zoom{};
    bool operator==(const SWorkspaceCubeSolid &) const = default;
};

struct SWorkspaceCubeInsideOut {
    double cubeTilt{};
    double zoom{};
    bool operator==(const SWorkspaceCubeInsideOut &) const = default;
};

struct SWorkspaceCube {
    CubeVariant variant{};
    double duration{};
    std::string curve;
    SWorkspaceCubeSolid solid{};
    SWorkspaceCubeInsideOut insideOut{};
    bool operator==(const SWorkspaceCube &) const = default;
};

struct SWorkspacePage {
    PageVariant variant{};
    double duration{};
    std::string curve;
    double curl{};
    double shadow{};
    double tilt{};
    bool operator==(const SWorkspacePage &) const = default;
};

struct SWorkspaceLavaCoolingFlow {
    double leadingBulge{};
    double trailingStretch{};
    double moltenTurbulence{};
    bool operator==(const SWorkspaceLavaCoolingFlow &) const = default;
};

struct SWorkspaceLavaBasaltFlow {
    double crustThickness{};
    double fissureWidth{};
    double emberVisibility{};
    double massDensity{};
    bool operator==(const SWorkspaceLavaBasaltFlow &) const = default;
};

struct SWorkspaceLavaPahoehoe {
    double ropeStrength{};
    double foldScale{};
    double rippleSpeed{};
    double surfaceRoll{};
    bool operator==(const SWorkspaceLavaPahoehoe &) const = default;
};

struct SWorkspaceLavaCrustPlates {
    double plateSize{};
    double plateRigidity{};
    double seamGlow{};
    double plateDrift{};
    double plateCompression{};
    double submeltVisibility{};
    bool operator==(const SWorkspaceLavaCrustPlates &) const = default;
};

struct SWorkspaceLava {
    LavaVariant variant{};
    LavaWindowBehavior windowBehavior{};
    double viscosity{};
    double coolingRate{};
    double crustAmount{};
    double glowIntensity{};
    double detailPreservation{};
    double trailSmear{};
    double edgeDrip{};
    double ashAmount{};
    SWorkspaceLavaCoolingFlow coolingFlow{};
    SWorkspaceLavaBasaltFlow basaltFlow{};
    SWorkspaceLavaPahoehoe pahoehoe{};
    SWorkspaceLavaCrustPlates crustPlates{};
    bool operator==(const SWorkspaceLava &) const = default;
};

struct SWorkspaceSettings {
    bool enabled{};
    WorkspaceStyle style{};
    std::string effect;
    std::string effectParameters;
    double effectDuration{};
    SWorkspaceRotation rotation{};
    SWorkspacePlanetHop planetHop{};
    SWorkspaceCube cube{};
    SWorkspacePage page{};
    SWorkspaceLava lava{};
    bool operator==(const SWorkspaceSettings &) const = default;
};

struct SWallpaperSettings {
    std::string effect;
    std::string effectParameters;
    int effectDuration{};
    std::string sourceNamespace;
    bool operator==(const SWallpaperSettings &) const = default;
};

struct STransitionConfig {
    std::string effect;
    std::string effectParameters;
    double effectDuration{};
    bool enabled{};
    bool operator==(const STransitionConfig &) const = default;
};

struct SMoveShared {
    std::string effect;
    std::string effectParameters;
    double effectDuration{};
    bool operator==(const SMoveShared &) const = default;
};

struct SMoveSettings {
    SMoveShared shared{};
    bool operator==(const SMoveSettings &) const = default;
};

struct SResizeShared {
    std::string effect;
    std::string effectParameters;
    double effectDuration{};
    bool operator==(const SResizeShared &) const = default;
};

struct SResizeSettings {
    SResizeShared shared{};
    bool operator==(const SResizeSettings &) const = default;
};

struct SMovement {
    bool enabled{};
    bool workspaceMovement{};
    bool operator==(const SMovement &) const = default;
};

struct SConfig {
    SConstructionSettings construction{};
    SBurnSettings burn{};
    SPaperSettings paper{};
    SLiquidSettings liquid{};
    SClothSettings cloth{};
    SBubbleSettings bubble{};
    SSmokeSettings smoke{};
    SSwarmSettings swarm{};
    SWorkspaceSettings workspace{};
    SWallpaperSettings wallpaper{};
    bool enabled{};
    bool duringWorkspaceSwitch{};
    Style style{};
    STransitionConfig open{};
    STransitionConfig close{};
    SMoveSettings move{};
    SResizeSettings resize{};
    SMovement movement{};
    bool operator==(const SConfig &) const = default;
};

} // namespace hyprimate::config
