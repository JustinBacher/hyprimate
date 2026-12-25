#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>

#include <unistd.h>

#include "shader/BackendParameterValues.hpp"
#include "shader/BackendSelection.hpp"
#include "shader/PackageSelection.hpp"
#include "shader/WindowBackendParameters.hpp"
#include "shader/WorkspaceBackendParameters.hpp"

namespace {
    using namespace hyprimate::backend;
    namespace config = hyprimate::config;
    namespace shader = hyprimate::shader;

    void check(bool condition, const char *message) {
        if (!condition) throw std::runtime_error(message);
    }

    double float_param(
        const shader::Values &values, const shader::Package &package, const char *name) {
        for (std::size_t i = 0; i < package.parameters.size(); ++i)
            if (package.parameters[i].name == name) return values[i].numbers[0];
        throw std::runtime_error(std::string{"missing param "} + name);
    }

    void missing_package() {
        const auto examples = std::filesystem::path{HYPRIMATE_SHADER_EXAMPLES};
        check(
            !shader::resolve_package_selection("bundled:hyprimate-missing-test-package", examples),
            "uninstalled bundled package does not resolve");
        // No JSON serializer/cache: uninstalled package simply does not
        // resolve; callers load first, then mapped_parameter_values(span).
    }

    void window_selection() {
        // Partial coverage is per-case: Bubble declares no Resize package.
        // Construction routes every case to its one unified package so a
        // single guest continues Open through Close.
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize})
            check(bundled_package_selector(config::Style::Liquid, which) ==
                      std::optional{"bundled:liquid"},
                "liquid uses a unified bundle");
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize})
            check(bundled_package_selector(config::Style::Smoke, which) ==
                      std::optional{"bundled:smoke"},
                "smoke uses a unified bundle");
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize})
            check(bundled_package_selector(config::Style::Burn, which) ==
                      std::optional{"bundled:burn"},
                "burn uses one package across the lifecycle");
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize})
            check(bundled_package_selector(config::Style::Burn, which, 2) ==
                      std::optional{"bundled:burn-v2"},
                "burn version 2 uses its own package across the lifecycle");
        for (const auto which : {Case::Open, Case::Move, Case::Close})
            check(bundled_package_selector(config::Style::Bubble, which) ==
                      std::optional{"bundled:bubble"},
                "bubble uses one package through Open, Move and Close");
        check(!bundled_package_selector(config::Style::Bubble, Case::Resize),
            "bubble does not animate size-only Resize");
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize})
            check(bundled_package_selector(config::Style::Construction, which) ==
                      std::optional{"bundled:construction/effect-unified"},
                "construction unified manifest");
        check(bundled_package_selector(config::Style::Paper, Case::Open) ==
                  std::optional{"bundled:paper-crumple"},
            "paper open manifest");
        check(bundled_package_selector(config::Style::Paper, Case::Close) ==
                  std::optional{"bundled:paper-crumple"},
            "paper close manifest");
        check(bundled_package_selector(config::Style::Paper, Case::Move) ==
                  std::optional{"bundled:paper-worker"},
            "paper move manifest");
        check(bundled_package_selector(config::Style::Paper, Case::Resize) ==
                  std::optional{"bundled:paper-resize"},
            "paper resize manifest");
        check(bundled_package_selector(config::Style::Cloth, Case::Move) ==
                  std::optional{"bundled:cloth-gpu"},
            "cloth move manifest");
        check(bundled_package_selector(config::Style::Cloth, Case::Resize) ==
                  std::optional{"bundled:cloth-resize"},
            "cloth resize manifest");
        check(!bundled_package_selector(config::Style::Swarm, Case::Open),
            "swarm uses its separate package route");
        check(!bundled_package_selector(config::Style::Shader, Case::Open),
            "shader is the package route itself");
    }

    void construction_parameters() {
        config::SConfig config{};
        // The movement variant maps onto the package transport parameter on
        // every event, because the unified guest keeps one transport across
        // the Open -> Move/Resize -> Close lifecycle.
        config.construction.shared.workerSize = 1.5;
        for (const auto [variant, transport] : {std::pair{config::ConstructionVariant::Native, 0},
                 std::pair{config::ConstructionVariant::CrewCarry, 1},
                 std::pair{config::ConstructionVariant::Crane, 2},
                 std::pair{config::ConstructionVariant::PieceByPiece, 3}}) {
            config.construction.movement.variant = variant;
            for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize}) {
                const auto mapped = window_parameters(config, config::Style::Construction, which);
                const auto found = std::ranges::find_if(
                    mapped, [](const auto &param) { return param.first == "transport"; });
                check(found != mapped.end() && found->second == int_value(transport),
                    "construction variant maps to transport on every event");
            }
        }
        const auto mapped = window_parameters(config, config::Style::Construction, Case::Move);
        const auto worker = std::ranges::find_if(
            mapped, [](const auto &param) { return param.first == "worker_size"; });
        check(worker != mapped.end() && std::abs(worker->second.numbers[0] - 1.5F) < 1e-6F,
            "builder maps worker_size");
    }

    void liquid_edges_and_timing() {
        config::SConfig config{};
        using config::Style;
        config.liquid.open.edgeBounds = config::LiquidEdgeBounds::WorkArea;
        config.liquid.open.defaultAnimationEdge = config::LiquidDefaultAnimationEdge::Left;
        config.liquid.close.side = config::LiquidSide::Origin;
        config.liquid.close.defaultAnimationEdge = config::LiquidDefaultAnimationEdge::Top;
        const auto opening = window_parameters(config, Style::Liquid, Case::Open);
        const auto closing = window_parameters(config, Style::Liquid, Case::Close);
        const auto maps = [](const auto &values, std::string_view name, int code) {
            return std::ranges::any_of(values, [&](const auto &entry) {
                return entry.first == name && entry.second == int_value(code);
            });
        };
        check(maps(opening, "open_edge_bounds", 1) && maps(opening, "open_fallback_edge", 2),
            "work-area Open and Left fallback reach the package");
        check(maps(closing, "close_edge_bounds", 0) && maps(closing, "close_side", 2) &&
                  maps(closing, "close_fallback_edge", 0),
            "screen Close origin and Top fallback reach the package");

        for (const auto which : {Case::Open, Case::Close}) {
            auto &duration =
                which == Case::Open ? config.liquid.open.duration : config.liquid.close.duration;
            for (const auto requested : {-1.0, 0.0, 880.0}) {
                duration = requested;
                const auto values = window_parameters(config, Style::Liquid, which);
                const auto timing = std::ranges::find_if(
                    values, [](const auto &param) { return param.first == "natural_timing"; });
                check(timing != values.end() && timing->second == bool_value(requested < 0),
                    "Liquid timing mode");
                check(window_backend_duration_ms(config, Style::Liquid, which, 600) ==
                          (requested < 0 ? 600 : requested),
                    "Liquid duration preserves natural, disabled, or explicit timing");
            }
        }
    }

    void burn_settings() {
        config::SConfig config{};
        config.burn.movement.smokeDensity = 0.5;
        config.burn.fire.color = 0xff0088ffU;
        config.burn.fire.distance = 640;
        config.burn.fire.size = 1.5;
        config.burn.char_.color = 0x80ff0000U;
        config.burn.char_.opacity = 0.25;
        config.burn.fire.lifetime = 2.5;
        config.burn.char_.lifetime = 4;
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize}) {
            const auto values = window_parameters(config, config::Style::Burn, which);
            check(std::ranges::any_of(values,
                      [](const auto &value) {
                          return value.first == "smoke_density" && value.second == real_value(0.5);
                      }),
                "burn retains movement smoke density across event handoffs");
            check(std::ranges::any_of(values,
                      [](const auto &value) {
                          return value.first == "fire_color" &&
                                 value.second == color_value(0xff0088ffU);
                      }),
                "burn preserves the fire color across event handoffs");
            check(std::ranges::any_of(values,
                      [](const auto &value) {
                          return value.first == "char_color" &&
                                 value.second == color_value(0x80ff0000U);
                      }) &&
                      std::ranges::any_of(values,
                          [](const auto &value) {
                              return value.first == "char_opacity" &&
                                     value.second == real_value(0.25);
                          }),
                "burn maps the char color and opacity for every event");
            check(std::ranges::any_of(values,
                      [](const auto &value) {
                          return value.first == "fire_distance" && value.second == real_value(640);
                      }) &&
                      std::ranges::any_of(values,
                          [](const auto &value) {
                              return value.first == "fire_size" && value.second == real_value(1.5);
                          }),
                "burn maps the fire distance and size for every event");
            check(std::ranges::any_of(values,
                      [](const auto &value) {
                          return value.first == "fire_lifetime" && value.second == real_value(2.5);
                      }) &&
                      std::ranges::any_of(values,
                          [](const auto &value) {
                              return value.first == "char_lifetime" &&
                                     value.second == real_value(4);
                          }),
                "burn maps the fire and char lifetimes for every event");
        }
        config.burn.close.debrisDirection = config::BurnDebrisDirection::Rise;
        for (const auto [style, consume] : {std::pair{config::BurnClosingStyle::Consume, 1},
                 std::pair{config::BurnClosingStyle::Curl, 0}}) {
            config.burn.close.closingStyle = style;
            const auto values = window_parameters(config, config::Style::Burn, Case::Close);
            const auto maps = [&](std::string_view name, int code) {
                return std::ranges::any_of(values, [&](const auto &entry) {
                    return entry.first == name && entry.second == int_value(code);
                });
            };
            check(maps("consume", consume) && maps("debris_direction", 2),
                "burn maps Close sheet and debris settings to guest inputs");
        }
        for (const auto [finish, code] : {std::pair{config::BurnFinish::Ember, 0},
                 std::pair{config::BurnFinish::Scorch, 1},
                 std::pair{config::BurnFinish::Erradicate, 2}}) {
            config.burn.shared.finish = finish;
            const auto values = window_parameters(config, config::Style::Burn, Case::Move);
            check(std::ranges::any_of(values,
                      [&](const auto &value) {
                          return value.first == "finish" && value.second == int_value(code);
                      }),
                "burn maps the finish choice to its guest index");
        }
        config.burn.open.duration = 0;
        config.burn.close.duration = 1234;
        check(window_backend_duration_ms(config, config::Style::Burn, Case::Open, 600) == 0 &&
                  window_backend_duration_ms(config, config::Style::Burn, Case::Close, 600) == 1234,
            "burn preserves disabled Open and custom Close timing");
    }

    void cloth_edges_and_timing() {
        config::SConfig config{};
        config.cloth.open.edgeBounds = config::ClothEdgeBounds::WorkArea;
        config.cloth.open.defaultAnimationEdge = config::ClothDefaultAnimationEdge::Right;
        config.cloth.close.edgeBounds = config::ClothEdgeBounds::WorkArea;
        config.cloth.close.defaultAnimationEdge = config::ClothDefaultAnimationEdge::Left;
        config.cloth.close.side = config::ClothSide::Origin;
        const auto maps = [&](Case which, std::string_view name, int value) {
            return std::ranges::any_of(
                window_parameters(config, config::Style::Cloth, which), [&](const auto &entry) {
                    return entry.first == name && entry.second == int_value(value);
                });
        };
        check(maps(Case::Open, "open_edge_bounds", 1) &&
                  maps(Case::Open, "open_fallback_edge", 3) &&
                  maps(Case::Close, "close_edge_bounds", 1) &&
                  maps(Case::Close, "close_fallback_edge", 2) && maps(Case::Close, "close_side", 2),
            "cloth maps configured edges and Close origin");
        config.cloth.open.duration = 0;
        config.cloth.close.duration = 1050;
        check(
            window_backend_duration_ms(config, config::Style::Cloth, Case::Open, 600) == 0 &&
                window_backend_duration_ms(config, config::Style::Cloth, Case::Close, 600) == 1050,
            "cloth preserves disabled Open and custom Close timing");
    }

    void parameter_mapping() {
        // Synthetic package mirroring paper-crumple's declared
        // parameters; the source-tree manifest has no built Wasm binary.
        shader::Package package;
        package.parameters = {
            {"crumpliness", real_value(0.5), 0.0, 1.0},
            {"duration_ms", real_value(600.0), 0.0, 100000.0},
            {"crumple_size", real_value(0.2), 0.0, 0.45},
            {"shading", int_value(1), 0.0, 7.0},
        };
        auto values = shader::parameter_values(package, "{}");
        check(bool(values), "paper defaults build");

        check(apply_named_parameter(package, *values, "crumpliness", real_value(0.9)),
            "existing config value applies");
        check(std::abs(float_param(*values, package, "crumpliness") - 0.9F) < 1e-6F,
            "mapped value landed");
        check(!apply_named_parameter(package, *values, "no_such_parameter", real_value(1.0)),
            "undeclared name ignored");
        check(!apply_named_parameter(package, *values, "crumpliness", bool_value(true)),
            "type mismatch ignored");
        check(apply_named_parameter(package, *values, "duration_ms", int_value(800)),
            "int coerces to float parameter");
        check(std::abs(float_param(*values, package, "duration_ms") - 800.F) < 1e-3F,
            "coerced value landed");
        check(apply_named_parameter(package, *values, "crumple_size", real_value(5.0)),
            "out-of-range applies clamped");
        check(float_param(*values, package, "crumple_size") <= 0.45F, "value clamped to range");

        // Float -> int coercion is guarded before conversion: only finite,
        // integral, in-int-range values apply, and rejections do not mutate.
        const auto shadingIt = std::ranges::find_if(package.parameters,
            [](const shader::Parameter &parameter) { return parameter.name == "shading"; });
        check(shadingIt != package.parameters.end(), "shading parameter present");
        const auto shadingIndex = static_cast<std::size_t>(shadingIt - package.parameters.begin());
        check(apply_named_parameter(package, *values, "shading", real_value(3.0)),
            "integral float coerces to int parameter");
        check((*values)[shadingIndex] == int_value(3), "coerced int landed");
        check(apply_named_parameter(package, *values, "shading", real_value(999.0)),
            "out-of-range integral float applies clamped");
        check((*values)[shadingIndex] == int_value(7), "coerced int clamped to range");
        check(apply_named_parameter(package, *values, "shading", real_value(3.0)),
            "reset shading for rejection checks");
        const auto shadingBefore = (*values)[shadingIndex];
        const double rejected[] = {std::numeric_limits<double>::quiet_NaN(),
            std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity(),
            3.0e9,
            -3.0e9,
            2147483648.0,
            2.5,
            -2.5};
        for (const double bad : rejected) {
            check(!apply_named_parameter(package, *values, "shading", real_value(bad)),
                "nonfinite/fractional/overflow float rejected for int parameter");
            check((*values)[shadingIndex] == shadingBefore,
                "rejected float->int conversion leaves value unchanged");
        }

        // Builder: existing paper options reach package parameter names,
        // including enum-valued options as their package integer codes.
        config::SConfig config{};
        config.paper.open.crumpliness = 0.33;
        config.paper.open.crumpleOrigin = config::PaperCrumpleOrigin::Cursor;
        const auto mapped = window_parameters(config, config::Style::Paper, Case::Open);
        bool saw_crumpliness = false;
        bool saw_origin = false;
        for (const auto &[name, value] : mapped) {
            if (name == "crumpliness") {
                saw_crumpliness = std::abs(value.numbers[0] - 0.33F) < 1e-6F;
            } else if (name == "crumple_origin") {
                saw_origin = value.type == shader::ValueType::Int && value.integer == 2;
            }
        }
        check(saw_crumpliness, "builder maps crumpliness");
        check(saw_origin, "builder maps crumple_origin enum");
        // Adaptive is omitted so the package default (Low) stands instead
        // of passing the invalid config code 0; explicit choices map 1/2/3.
        check(std::ranges::none_of(
                  mapped, [](const auto &param) { return param.first == "simulation_quality"; }),
            "adaptive simulation_quality omitted");
        for (const auto [quality, code] : {std::pair{config::PaperSimulationQuality::Low, 1},
                 std::pair{config::PaperSimulationQuality::Medium, 2},
                 std::pair{config::PaperSimulationQuality::High, 3}}) {
            config.paper.open.simulationQuality = quality;
            const auto values = window_parameters(config, config::Style::Paper, Case::Open);
            const auto found = std::ranges::find_if(
                values, [](const auto &param) { return param.first == "simulation_quality"; });
            check(found != values.end() && found->second == int_value(code),
                "explicit simulation_quality maps to package code");
        }
        config.paper.open.simulationQuality = config::PaperSimulationQuality::Adaptive;

        // The unified Smoke guest keeps movement settings through transitions,
        // while each transition has its own turbulence and direction.
        config.smoke.shared.color = 0x80402010;
        config.smoke.shared.density = 1.25;
        config.smoke.shared.variation = 0.3;
        config.smoke.movement.strength = 1.1;
        config.smoke.movement.turbulence = 0.2;
        config.smoke.movement.trail = 0.4;
        config.smoke.movement.dragFollow = 0.6;
        config.smoke.movement.trailLength = 123;
        config.smoke.movement.trailLifetime = 2345;
        config.smoke.movement.trailThickness = 1.2;
        config.smoke.movement.reform = 0.8;
        config.smoke.movement.settleSpeed = 1.4;
        config.smoke.movement.mass = 0.7;
        config.smoke.movement.roundness = 0.9;
        config.smoke.open.turbulence = 0.35;
        config.smoke.close.turbulence = 0.75;
        const NamedValues smokeExpected{{"cfg_color", color_value(0x80402010)},
            {"cfg_density", real_value(1.25)},
            {"cfg_variation", real_value(0.3)},
            {"cfg_strength", real_value(1.1)},
            {"cfg_turbulence", real_value(0.2)},
            {"cfg_trail", real_value(0.4)},
            {"cfg_drag_follow", real_value(0.6)},
            {"cfg_trail_length", real_value(123)},
            {"cfg_trail_lifetime", real_value(2345)},
            {"cfg_trail_thickness", real_value(1.2)},
            {"cfg_reform", real_value(0.8)},
            {"cfg_settle_speed", real_value(1.4)},
            {"cfg_mass", real_value(0.7)},
            {"cfg_roundness", real_value(0.9)}};
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize}) {
            const auto smoke = window_parameters(config, config::Style::Smoke, which);
            for (const auto &[name, value] : smokeExpected) {
                const auto found = std::ranges::find_if(
                    smoke, [&](const auto &param) { return param.first == name; });
                check(found != smoke.end() && found->second == value,
                    "Smoke setting reaches its package parameter on every event");
            }
            if (which == Case::Open || which == Case::Close) {
                const auto transit = std::ranges::find_if(smoke,
                    [](const auto &param) { return param.first == "cfg_transit_turbulence"; });
                check(transit != smoke.end() &&
                          transit->second == real_value(which == Case::Open ? 0.35 : 0.75),
                    "Smoke transition uses event-specific turbulence");
            }
        }
        for (const auto &[direction, code] : {std::pair{config::SmokeDirection::Inside, 0},
                 std::pair{config::SmokeDirection::Top, 1},
                 std::pair{config::SmokeDirection::Bottom, 2},
                 std::pair{config::SmokeDirection::Left, 3},
                 std::pair{config::SmokeDirection::Right, 4}}) {
            config.smoke.open.direction = direction;
            config.smoke.close.direction = direction;
            for (const auto which : {Case::Open, Case::Close}) {
                const auto smoke = window_parameters(config, config::Style::Smoke, which);
                const auto found = std::ranges::find_if(
                    smoke, [](const auto &param) { return param.first == "direction"; });
                check(found != smoke.end() && found->second == int_value(code),
                    "Smoke direction maps to lifecycle edge code");
            }
        }

        // Explicit effect_parameters keys win over mapped values.
        const auto parsed =
            shader::parameter_values_with_explicit_keys(package, R"({"shad\u0069ng":1})");
        check(bool(parsed), "escaped explicit key parses");
        check(parsed->explicit_keys.size() == 1 && parsed->explicit_keys[0] == "shading",
            "escaped key decodes to shading");
        check(parsed->values[shadingIndex] == int_value(1),
            "explicit default-equal value retained in values");
        check(std::ranges::contains(parsed->explicit_keys, std::string{"shading"}),
            "explicit shading beats mapped value even at package default");
        const auto unexplicit = shader::parameter_values_with_explicit_keys(package, "{}");
        check(
            bool(unexplicit) && unexplicit->explicit_keys.empty(), "absent keys are not explicit");
        check(!shader::parameter_values_with_explicit_keys(package, R"({"shading":})"),
            "malformed overrides rejected");
        check(!shader::parameter_values(package, R"({"shading":)"),
            "malformed overrides rejected by parameter_values");

        // End-to-end on already-loaded package via span API (H-13):
        // explicit JSON wins even at default, malformed rejected.
        {
            const NamedValues mapped{{"shading", int_value(5)}};
            const auto controlled =
                mapped_parameter_values(package, std::span<const NamedValue>{mapped}, "{}");
            check(bool(controlled) && (*controlled)[shadingIndex] == int_value(5),
                "mapped shading reaches values via span");
            const auto explicitWins = mapped_parameter_values(
                package, std::span<const NamedValue>{mapped}, R"({"shad\u0069ng":1})");
            check(bool(explicitWins) && (*explicitWins)[shadingIndex] == int_value(1),
                "escaped explicit shading beats mapped value");
            check(!mapped_parameter_values(
                      package, std::span<const NamedValue>{mapped}, R"({"shading":})"),
                "malformed explicit JSON rejected");
            const std::array<NamedValue, 1> arr{{{"shading", int_value(3)}}};
            const auto arrMapped = mapped_parameter_values(package, arr, "{}");
            check(bool(arrMapped) && (*arrMapped)[shadingIndex] == int_value(3),
                "span array mapped without vector");
            // Duration sanitization: non-finite style durations fall back.
            config.burn.open.duration = std::numeric_limits<double>::quiet_NaN();
            check(window_backend_duration_ms(config, config::Style::Burn, Case::Open, 600) == 600,
                "NaN burn duration sanitized to fallback");
            config.burn.open.duration = std::numeric_limits<double>::infinity();
            check(window_backend_duration_ms(config, config::Style::Burn, Case::Open, 700) == 700,
                "inf burn duration sanitized to fallback");
            config::SWorkspaceSettings ws{};
            ws.style = config::WorkspaceStyle::Rotation;
            ws.rotation.duration = std::numeric_limits<double>::quiet_NaN();
            ws.effectDuration = 0;
            check(workspace_backend_duration_ms(ws) == 600,
                "NaN workspace duration sanitized to 600");
            ws.rotation.duration = -5;
            ws.effectDuration = 450;
            check(workspace_backend_duration_ms(ws) == 450,
                "negative workspace duration sanitized to effectDuration");
        }
    }

    void workspace_selection() {
        config::SWorkspaceSettings settings{};
        settings.style = config::WorkspaceStyle::Rotation;
        check(bundled_workspace_selector(settings) == std::optional{"bundled:rotation"},
            "rotation selector");
        settings.style = config::WorkspaceStyle::Lava;
        settings.lava.windowBehavior = config::LavaWindowBehavior::MeltWithWorkspace;
        check(bundled_workspace_selector(settings) == std::optional{"bundled:lava/melt"},
            "lava melt selector");
        settings.lava.windowBehavior = config::LavaWindowBehavior::BurnUp;
        check(bundled_workspace_selector(settings) == std::optional{"bundled:lava/burn-up"},
            "lava burn-up selector");
        settings.style = config::WorkspaceStyle::PlanetHop;
        for (const auto layout : {config::PlanetHopPlanetLayout::Focused,
                 config::PlanetHopPlanetLayout::Monitor,
                 config::PlanetHopPlanetLayout::All,
                 config::PlanetHopPlanetLayout::SolarSystem}) {
            settings.planetHop.planetLayout = layout;
            const bool focused = layout == config::PlanetHopPlanetLayout::Focused;
            for (const auto overlay : {config::PlanetHopOverlayMode::Fade,
                     config::PlanetHopOverlayMode::World,
                     config::PlanetHopOverlayMode::Hud}) {
                settings.planetHop.overlayMode = overlay;
                settings.planetHop.windowMode = config::PlanetHopWindowMode::Fade;
                const auto selector = bundled_workspace_selector(settings);
                check(bool(selector), "Planet Hop supports fading windows in every layout");
                // The source directory keeps the selector's name; the installed one does not.
                const auto name = selector->substr(std::string_view("bundled:").size());
                const auto package = shader::load_package(
                    std::string(HYPRIMATE_SHADER_EXAMPLES "/") + std::string(name) +
                    (name.contains('/') ? ".json" : "/effect.json"));
                check(package && package->supports(shader::Event::Workspace) &&
                          package->workspace_capture.profile ==
                              shader::WorkspaceCaptureProfile::SceneStack,
                    "Planet Hop models compositing with the captured workspace stack");
                check(package->workspace_capture.live_layers ==
                          (overlay == config::PlanetHopOverlayMode::Hud),
                    "Only HUD overlays use native live shell replay");
                check(package->workspace_capture.scene ==
                          (focused ? shader::WorkspaceScene::None
                                   : shader::WorkspaceScene::ItemCards),
                    "Only wide layouts use individually captured scene items");
                settings.planetHop.windowMode = config::PlanetHopWindowMode::Surface;
                check(bundled_workspace_selector(settings) == selector,
                    "Surface mode uses the same scene");
                settings.planetHop.windowMode = config::PlanetHopWindowMode::Floating;
                const auto floating = bundled_workspace_selector(settings);
                check(focused ? !floating : floating == selector, "Floating requires a wide scene");
            }
        }
        settings.style = config::WorkspaceStyle::Cube;
        check(
            bundled_workspace_selector(settings) == std::optional{"bundled:cube"}, "cube selector");
        settings.cube.solid.cubeTilt = 12;
        settings.cube.solid.zoom = 0.25;
        settings.cube.insideOut.cubeTilt = -7;
        settings.cube.insideOut.zoom = 0.75;
        settings.cube.variant = config::CubeVariant::Solid;
        check(workspace_parameters(settings) == NamedValues{{"variant", int_value(0)},
                                                    {"tiltDegrees", real_value(12)},
                                                    {"zoom", real_value(0.25)}},
            "solid cube forwards its own options");
        settings.cube.variant = config::CubeVariant::InsideOut;
        check(bundled_workspace_selector(settings) == std::optional{"bundled:cube"},
            "inside-out cube uses the same package");
        check(workspace_parameters(settings) == NamedValues{{"variant", int_value(1)},
                                                    {"tiltDegrees", real_value(-7)},
                                                    {"zoom", real_value(0.75)}},
            "inside-out cube forwards its own options");
    }
}  // namespace

int main() {
    try {
        missing_package();
        window_selection();
        liquid_edges_and_timing();
        burn_settings();
        cloth_edges_and_timing();
        construction_parameters();
        parameter_mapping();
        workspace_selection();
        std::cout << "BackendSelectionTests passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "BackendSelectionTests: " << error.what() << '\n';
        return 1;
    }
}
