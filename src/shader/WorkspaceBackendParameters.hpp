#pragma once

// Workspace bundled-package mapping (split from window/BackendParameters.hpp).
// Builders return NamedValues; consume via mapped_parameter_values on an
// already-loaded package (see BackendParameterValues.hpp).

#include <cmath>
#include <string>
#include <utility>

#include "config_settings_generated.hpp"
#include "shader/BackendParameterValues.hpp"
#include "shader/BackendSelection.hpp"
#include "shader/Package.hpp"

namespace hyprimate::backend {
    // Existing workspace-config values for the bundled workspace package.
    inline NamedValues workspace_parameters(const config::SWorkspaceSettings &settings) {
        using namespace config;
        using detail::put;
        NamedValues out;
        switch (settings.style) {
            case WorkspaceStyle::Rotation:
                put(out, "gap_fill_style", enum_value(settings.rotation.gapFillStyle));
                put(out, "gap_fill_color", color_value(settings.rotation.gapFillColor));
                put(out, "gap_fill_blur", real_value(settings.rotation.gapFillBlur));
                break;
            case WorkspaceStyle::PlanetHop: {
                const auto &planet = settings.planetHop;
                put(out,
                    "overlay_world",
                    bool_value(planet.overlayMode == PlanetHopOverlayMode::World));
                put(out, "window_fade", bool_value(planet.windowMode == PlanetHopWindowMode::Fade));
                put(out, "stars_enabled", bool_value(planet.starsEnabled));
                put(out, "star_density", real_value(planet.starDensity));
                put(out, "star_parallax", real_value(planet.starParallax));
                put(out, "atmosphere_enabled", bool_value(planet.atmosphereEnabled));
                put(out, "atmosphere_intensity", real_value(planet.atmosphereIntensity));
                put(out, "atmosphere_thickness", real_value(planet.atmosphereThickness));
                put(out, "lighting_enabled", bool_value(planet.lightingEnabled));
                put(out,
                    "light_direction",
                    vec3_value({static_cast<float>(planet.lightDirectionX),
                        static_cast<float>(planet.lightDirectionY),
                        static_cast<float>(planet.lightDirectionZ)}));
                put(out, "night_brightness", real_value(planet.nightBrightness));
                put(out, "indirect_brightness", real_value(planet.indirectBrightness));
                put(out, "clouds_enabled", bool_value(planet.cloudsEnabled));
                put(out, "cloud_coverage", real_value(planet.cloudCoverage));
                put(out, "cloud_opacity", real_value(planet.cloudOpacity));
                put(out, "cloud_speed", real_value(planet.cloudSpeed));
                put(out, "depth_enabled", bool_value(planet.depthEnabled));
                put(out, "depth_strength", real_value(planet.depthStrength));
                put(out, "sampling_quality", int_value(planet.samplingQuality));
                put(out, "elevation", real_value(planet.elevation));
                put(out, "fade", real_value(planet.fade));
                put(out, "planet_size", real_value(planet.planetSize));
                put(out, "planet_separation", real_value(planet.planetSeparation));
                put(out, "planet_coverage", real_value(planet.planetCoverage));
                put(out, "rotation_enabled", bool_value(planet.rotationEnabled));
                put(out, "rotation_limit", real_value(planet.rotationLimit));
                break;
            }
            case WorkspaceStyle::Cube:
                put(out, "variant", enum_value(settings.cube.variant));
                if (settings.cube.variant == CubeVariant::Solid) {
                    put(out, "tiltDegrees", real_value(settings.cube.solid.cubeTilt));
                    put(out, "zoom", real_value(settings.cube.solid.zoom));
                } else {
                    put(out, "tiltDegrees", real_value(settings.cube.insideOut.cubeTilt));
                    put(out, "zoom", real_value(settings.cube.insideOut.zoom));
                }
                break;
            case WorkspaceStyle::Lava: {
                const auto &lava = settings.lava;
                put(out, "variant", enum_value(lava.variant));
                put(out, "viscosity", real_value(lava.viscosity));
                put(out, "cooling_rate", real_value(lava.coolingRate));
                put(out, "crust_amount", real_value(lava.crustAmount));
                put(out, "glow_intensity", real_value(lava.glowIntensity));
                put(out, "detail_preservation", real_value(lava.detailPreservation));
                put(out, "trail_smear", real_value(lava.trailSmear));
                put(out, "edge_drip", real_value(lava.edgeDrip));
                put(out, "ash_amount", real_value(lava.ashAmount));
                put(out, "cooling_flow_leading_bulge", real_value(lava.coolingFlow.leadingBulge));
                put(out,
                    "cooling_flow_trailing_stretch",
                    real_value(lava.coolingFlow.trailingStretch));
                put(out,
                    "cooling_flow_molten_turbulence",
                    real_value(lava.coolingFlow.moltenTurbulence));
                put(out, "basalt_flow_crust_thickness", real_value(lava.basaltFlow.crustThickness));
                put(out, "basalt_flow_fissure_width", real_value(lava.basaltFlow.fissureWidth));
                put(out,
                    "basalt_flow_ember_visibility",
                    real_value(lava.basaltFlow.emberVisibility));
                put(out, "basalt_flow_mass_density", real_value(lava.basaltFlow.massDensity));
                put(out, "pahoehoe_rope_strength", real_value(lava.pahoehoe.ropeStrength));
                put(out, "pahoehoe_fold_scale", real_value(lava.pahoehoe.foldScale));
                put(out, "pahoehoe_ripple_speed", real_value(lava.pahoehoe.rippleSpeed));
                put(out, "pahoehoe_surface_roll", real_value(lava.pahoehoe.surfaceRoll));
                put(out, "crust_plates_plate_size", real_value(lava.crustPlates.plateSize));
                put(out, "crust_plates_plate_rigidity", real_value(lava.crustPlates.plateRigidity));
                put(out, "crust_plates_seam_glow", real_value(lava.crustPlates.seamGlow));
                put(out, "crust_plates_plate_drift", real_value(lava.crustPlates.plateDrift));
                put(out,
                    "crust_plates_plate_compression",
                    real_value(lava.crustPlates.plateCompression));
                put(out,
                    "crust_plates_submelt_visibility",
                    real_value(lava.crustPlates.submeltVisibility));
                break;
            }
        }
        return out;
    }

    // Sanitized: Rotation/PlanetHop/Cube preserve finite >=0 (0=disabled);
    // non-finite/negative degrade to sanitized effectDuration else 600.
    // Lava keeps previous >0 gate on effectDuration else 600.
    inline double workspace_backend_duration_ms(const config::SWorkspaceSettings &settings) {
        using namespace config;
        const double effect =
            std::isfinite(settings.effectDuration) && settings.effectDuration > 0.0
                ? settings.effectDuration
                : 600.0;
        const auto sanitize = [&](double v) { return std::isfinite(v) && v >= 0.0 ? v : effect; };
        switch (settings.style) {
            case WorkspaceStyle::Rotation:
                return sanitize(settings.rotation.duration);
            case WorkspaceStyle::PlanetHop:
                return sanitize(settings.planetHop.duration);
            case WorkspaceStyle::Cube:
                return sanitize(settings.cube.duration);
            case WorkspaceStyle::Lava:
                break;
        }
        return effect;
    }
}  // namespace hyprimate::backend
