#pragma once

// Window bundled-package mapping (split from window/BackendParameters.hpp).
// Builders return NamedValues; consume via mapped_parameter_values on an
// already-loaded package (see BackendParameterValues.hpp). Swarm/Shader
// have no bundled mapping here (separate package routes, no native fallback).

#include <cmath>
#include <string>
#include <utility>

#include "config_settings_generated.hpp"
#include "shader/BackendParameterValues.hpp"
#include "shader/BackendSelection.hpp"
#include "shader/Package.hpp"

namespace hyprimate::backend {
    // Existing-config values for the bundled package of `style`/`which`.
    // Only names declared by the bundled packages are listed.
    inline NamedValues window_parameters(
        const config::SConfig &config, config::Style style, Case which) {
        using namespace config;
        using detail::put;
        NamedValues out;
        const auto fallback = [](auto edge) {
            using Edge = decltype(edge);
            switch (edge) {
                case Edge::Top:
                    return int_value(0);
                case Edge::Bottom:
                    return int_value(1);
                case Edge::Left:
                    return int_value(2);
                case Edge::Right:
                    return int_value(3);
            }
            std::unreachable();
        };
        const auto put_edges = [&](const auto &open, const auto &close) {
            if (which == Case::Open) {
                put(out, "open_edge_bounds", enum_value(open.edgeBounds));
                put(out, "open_fallback_edge", fallback(open.defaultAnimationEdge));
            } else if (which == Case::Close) {
                put(out, "close_edge_bounds", enum_value(close.edgeBounds));
                put(out, "close_fallback_edge", fallback(close.defaultAnimationEdge));
                put(out, "close_side", enum_value(close.side));
            }
        };
        switch (style) {
            case Style::Liquid: {
                const auto &liquid = config.liquid;
                put_edges(liquid.open, liquid.close);
                if (which == Case::Open) {
                    put(out, "open_strength", real_value(liquid.open.strength));
                    put(out, "open_elasticity", real_value(liquid.open.elasticity));
                    put(out, "open_momentum", real_value(liquid.open.momentum));
                    put(out, "open_color", color_value(liquid.open.color));
                    put(out, "emerge_drag", real_value(liquid.open.emergeDrag));
                    put(out, "natural_timing", bool_value(liquid.open.duration < 0));
                } else if (which == Case::Close) {
                    put(out, "close_strength", real_value(liquid.close.strength));
                    put(out, "close_elasticity", real_value(liquid.close.elasticity));
                    put(out, "close_momentum", real_value(liquid.close.momentum));
                    put(out, "close_color", color_value(liquid.close.color));
                    put(out, "close_splash", bool_value(liquid.close.splash));
                    put(out, "natural_timing", bool_value(liquid.close.duration < 0));
                } else {
                    put(out, "movement_strength", real_value(liquid.movement.strength));
                    put(out, "movement_viscosity", real_value(liquid.movement.viscosity));
                    put(out, "movement_elasticity", real_value(liquid.movement.elasticity));
                    put(out, "movement_momentum", real_value(liquid.movement.momentum));
                    put(out, "movement_variation", real_value(liquid.movement.variation));
                }
                break;
            }
            case Style::Paper: {
                const auto &paper = config.paper;
                if (which == Case::Open || which == Case::Close) {
                    const auto &transition = which == Case::Open ? paper.open : paper.close;
                    put(out, "crumpliness", real_value(transition.crumpliness));
                    put(out, "shading", real_value(transition.shading));
                    put(out, "variation", real_value(transition.variation));
                    put(out, "fold_density", real_value(transition.foldDensity));
                    put(out, "paper_stiffness", real_value(transition.paperStiffness));
                    put(out, "crumple_size", real_value(transition.crumpleSize));
                    put(out, "crumple_origin", enum_value(transition.crumpleOrigin));
                    put(out, "force_direction", enum_value(transition.forceDirection));
                    put(out, "rotation_intensity", real_value(transition.rotationIntensity));
                    put(out, "settling", real_value(transition.settling));
                    // Adaptive (0) has no package code: omit it so the bundled
                    // package default (Low) stands; explicit effect_parameters
                    // still win. Low/Medium/High map to codes 1/2/3.
                    if (transition.simulationQuality != PaperSimulationQuality::Adaptive)
                        put(out, "simulation_quality", enum_value(transition.simulationQuality));
                    put(out, "duration_ms", real_value(transition.duration));
                    if (which == Case::Open) {
                        put(out, "unfold_tension", real_value(transition.unfoldTension));
                        put(out, "crease_persistence", real_value(transition.creasePersistence));
                    }
                } else {
                    const auto &shared = paper.shared;
                    put(out,
                        "flutter_air_resistance",
                        real_value(paper.move.flutter.airResistance));
                    put(out, "flutter_intensity", real_value(paper.move.flutter.intensity));
                    put(out, "flutter_frequency", real_value(paper.move.flutter.frequency));
                    put(out, "flutter_lift", real_value(paper.move.flutter.lift));
                    put(out, "flutter_torsion", real_value(paper.move.flutter.torsion));
                    put(out, "glide_friction", real_value(paper.move.glide.friction));
                    put(out, "glide_corner_lift", real_value(paper.move.glide.cornerLift));
                    put(out, "glide_edge_curl", real_value(paper.move.glide.edgeCurl));
                    put(out,
                        "glide_shadow_separation",
                        real_value(paper.move.glide.shadowSeparation));
                    put(out, "move_style", enum_value(paper.move.style));
                    put(out, "stiffness", real_value(shared.stiffness));
                    put(out, "inertia", real_value(shared.inertia));
                    put(out, "settle_damping", real_value(shared.settleDamping));
                    put(out, "shading", real_value(shared.shading));
                    if (which == Case::Resize) {
                        put(out, "resize_fold_intensity", real_value(paper.resize.foldIntensity));
                        put(out, "resize_curl_intensity", real_value(paper.resize.curlIntensity));
                        put(out, "resize_crease_density", real_value(paper.resize.creaseDensity));
                    }
                }
                break;
            }
            case Style::Cloth: {
                const auto &cloth = config.cloth;
                if (which == Case::Move || which == Case::Resize) {
                    put(out, "strength", real_value(cloth.movement.strength));
                    put(out, "springiness", real_value(cloth.movement.springiness));
                    put(out, "gravity", real_value(cloth.movement.gravity));
                    put(out, "flutter", real_value(cloth.movement.flutter));
                    put(out, "shading", real_value(cloth.movement.shading));
                    put(out, "shine", real_value(cloth.movement.shine));
                    put(out, "variation", real_value(cloth.movement.variation));
                } else {
                    put_edges(cloth.open, cloth.close);
                    const auto &transition = which == Case::Open ? cloth.open : cloth.close;
                    put(out, "flutter", real_value(transition.flutter));
                    put(out, "shading", real_value(transition.shading));
                    put(out, "shine", real_value(transition.shine));
                    put(out, "variation", real_value(transition.variation));
                }
                break;
            }
            case Style::Bubble: {
                const auto &bubble = config.bubble;
                if (which == Case::Move) {
                    put(out, "movement_strength", real_value(bubble.movement.strength));
                    put(out, "movement_microbubbles", real_value(bubble.movement.microbubbles));
                    put(out, "movement_trail", real_value(bubble.movement.trail));
                    put(out, "movement_shape", enum_value(bubble.movement.shape));
                    put(out, "movement_roundness", real_value(bubble.movement.roundness));
                    put(out, "movement_shape_speed", real_value(bubble.movement.shapeSpeed));
                    put(out, "movement_transparency", real_value(bubble.movement.transparency));
                } else if (which == Case::Open) {
                    put(out, "open_count", int_value(bubble.open.count));
                    put(out, "open_birth_rate", real_value(bubble.open.birthRate));
                    put(out, "open_size_variation", real_value(bubble.open.sizeVariation));
                    put(out, "open_growth_variation", real_value(bubble.open.growthVariation));
                    put(out, "open_interaction", real_value(bubble.open.interaction));
                    put(out, "open_damping", real_value(bubble.open.damping));
                    put(out, "open_buoyancy", real_value(bubble.open.buoyancy));
                    put(out, "open_linger", real_value(bubble.open.linger));
                }
                break;
            }
            case Style::Burn: {
                const auto &burn = config.burn;
                put(out, "fire_color", color_value(burn.shared.fireColor));
                put(out, "finish", enum_value(burn.shared.finish));
                put(out, "variation", real_value(burn.shared.variation));
                put(out, "fragment_density", real_value(burn.shared.fragmentDensity));
                put(out, "ember_density", real_value(burn.shared.emberDensity));
                put(out, "wind_direction", real_value(burn.shared.windDirection));
                put(out, "wind_strength", real_value(burn.shared.windStrength));
                put(out, "gravity_strength", real_value(burn.shared.gravityStrength));
                put(out, "scorch_lifetime", real_value(burn.shared.scorchLifetime));
                put(out, "healing_duration", real_value(burn.shared.healingDuration));
                // An Open owner can keep its simulation when it starts moving.
                put(out, "smoke_density", real_value(burn.movement.smokeDensity));
                if (which == Case::Close) {
                    put(out,
                        "consume",
                        int_value(
                            burn.close.closingStyle == config::BurnClosingStyle::Consume ? 1 : 0));
                    put(out, "debris_direction", enum_value(burn.close.debrisDirection));
                    put(out, "curl", real_value(burn.close.curlIntensity));
                }
                break;
            }
            case Style::Construction: {
                // The unified guest needs one transport across the lifecycle,
                // so map the movement variant onto every event. The Variant
                // codes match the package transport parameter (0 native
                // opt-out, 1 crew carry, 2 crane, 3 piece by piece).
                const auto &construction = config.construction;
                put(out, "worker_size", real_value(construction.shared.workerSize));
                put(out, "transport", enum_value(construction.movement.variant));
                break;
            }
            case Style::Smoke: {
                const auto &smoke = config.smoke;
                const auto &movement = smoke.movement;
                put(out, "cfg_color", color_value(smoke.shared.color));
                put(out, "cfg_density", real_value(smoke.shared.density));
                put(out, "cfg_variation", real_value(smoke.shared.variation));
                put(out, "cfg_strength", real_value(movement.strength));
                put(out, "cfg_turbulence", real_value(movement.turbulence));
                put(out, "cfg_trail", real_value(movement.trail));
                put(out, "cfg_drag_follow", real_value(movement.dragFollow));
                put(out, "cfg_trail_length", real_value(movement.trailLength));
                put(out, "cfg_trail_lifetime", real_value(movement.trailLifetime));
                put(out, "cfg_trail_thickness", real_value(movement.trailThickness));
                put(out, "cfg_reform", real_value(movement.reform));
                put(out, "cfg_settle_speed", real_value(movement.settleSpeed));
                put(out, "cfg_mass", real_value(movement.mass));
                put(out, "cfg_roundness", real_value(movement.roundness));
                if (which == Case::Open || which == Case::Close) {
                    const auto &transition = which == Case::Open ? smoke.open : smoke.close;
                    put(out, "cfg_transit_turbulence", real_value(transition.turbulence));
                    put(out, "direction", enum_value(transition.direction));
                }
                break;
            }
            case Style::Swarm:
            case Style::Shader:
                break;
        }
        return out;
    }

    // Sanitized duration: non-finite/negative style durations (except
    // Liquid natural timing, encoded as <0) and non-finite/negative
    // fallbacks degrade to 600ms safe fallback; 0 preserved where the
    // style previously preserved it (disabled), >0-gated styles retain
    // their previous 0->fallback behaviour. No native fallback here.
    inline double window_backend_duration_ms(
        const config::SConfig &config, config::Style style, Case which, double fallback_ms) {
        using namespace config;
        const double safe_fallback =
            std::isfinite(fallback_ms) && fallback_ms >= 0.0 ? fallback_ms : 600.0;
        const auto finite_nonneg = [](double v) { return std::isfinite(v) && v >= 0.0; };
        switch (style) {
            case Style::Liquid:
                if (which == Case::Open) {
                    const double d = config.liquid.open.duration;
                    return finite_nonneg(d) ? d : safe_fallback;
                }
                if (which == Case::Close) {
                    const double d = config.liquid.close.duration;
                    return finite_nonneg(d) ? d : safe_fallback;
                }
                break;
            case Style::Paper:
                if (which == Case::Open) {
                    const double d = config.paper.open.duration;
                    return std::isfinite(d) && d > 0.0 ? d : safe_fallback;
                }
                if (which == Case::Close) {
                    const double d = config.paper.close.duration;
                    return std::isfinite(d) && d > 0.0 ? d : safe_fallback;
                }
                break;
            case Style::Cloth:
                if (which == Case::Open) {
                    const double d = config.cloth.open.duration;
                    return finite_nonneg(d) ? d : safe_fallback;
                }
                if (which == Case::Close) {
                    const double d = config.cloth.close.duration;
                    return finite_nonneg(d) ? d : safe_fallback;
                }
                break;
            case Style::Bubble:
                if (which == Case::Open) {
                    const double d = config.bubble.open.duration;
                    return std::isfinite(d) && d > 0.0 ? d : safe_fallback;
                }
                if (which == Case::Close) {
                    const double d = config.bubble.close.duration;
                    return std::isfinite(d) && d > 0.0 ? d : safe_fallback;
                }
                break;
            case Style::Smoke:
                if (which == Case::Open) {
                    const double d = config.smoke.open.duration;
                    return std::isfinite(d) && d > 0.0 ? d : safe_fallback;
                }
                if (which == Case::Close) {
                    const double d = config.smoke.close.duration;
                    return std::isfinite(d) && d > 0.0 ? d : safe_fallback;
                }
                break;
            case Style::Burn:
                if (which == Case::Open) {
                    const double d = config.burn.open.duration;
                    return finite_nonneg(d) ? d : safe_fallback;
                }
                if (which == Case::Close) {
                    const double d = config.burn.close.duration;
                    return finite_nonneg(d) ? d : safe_fallback;
                }
                break;
            case Style::Construction:
                if (which == Case::Open) {
                    const double d = config.construction.open.duration;
                    return std::isfinite(d) && d > 0.0 ? d : safe_fallback;
                }
                if (which == Case::Close) {
                    const double d = config.construction.close.duration;
                    return std::isfinite(d) && d > 0.0 ? d : safe_fallback;
                }
                break;
            case Style::Swarm:
            case Style::Shader:
                break;
        }
        return safe_fallback;
    }
}  // namespace hyprimate::backend
