#include "shader/BackendSelection.hpp"
#include "shader/PackageSelection.hpp"
#include "window/BackendParameters.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace {
    using namespace hyprimate::backend;
    namespace config = hyprimate::config;
    namespace shader = hyprimate::shader;

    void check(bool condition, const char *message) {
        if (!condition) throw std::runtime_error(message);
    }

    double float_param(const shader::Values &values, const shader::Package &package,
        const char *name) {
        for (std::size_t i = 0; i < package.parameters.size(); ++i)
            if (package.parameters[i].name == name) return values[i].numbers[0];
        throw std::runtime_error(std::string{"missing param "} + name);
    }

    void parsing_and_defaults() {
        check(parse_backend("package") == Backend::Package, "package parses");
        check(parse_backend("native") == Backend::Native, "native parses");
        check(parse_backend("") == Backend::Native, "empty reads native");
        check(parse_backend("garbage") == Backend::Native, "unknown reads native");
        check(parse_backend("Package") == Backend::Native, "case-sensitive");
        check(backend_name(Backend::Package) == "package", "name round trip");

        const config::SConfig config{};
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize})
            check(window_backend(config, config::Style::Smoke, which) == Backend::Package,
                "Smoke selects its package for every event");
        check(resolve_backend(Backend::Native, std::nullopt) == Backend::Native, "default shared");
        const auto decision = decide(Backend::Native, true, false);
        check(decision.effective == Backend::Native && !decision.fell_back, "native stays native");
    }

    void missing_package_fallback() {
        // Requested package, but unavailable: native serves the case.
        const auto decision = decide(Backend::Package, false, false);
        check(decision.effective == Backend::Native && decision.fell_back, "missing falls back");
        // A bundled selector naming a package that is not installed fails
        // resolution, which is exactly the missing-package signal.
        const auto examples = std::filesystem::path{HYPRIMATE_SHADER_EXAMPLES};
        check(!shader::resolve_package_selection("bundled:hyprimate-missing-test-package", examples),
            "uninstalled bundled package does not resolve");
        check(!mapped_parameters_json("bundled:hyprimate-missing-test-package", {}, "{}"),
            "uninstalled package yields no mapped parameters");
    }

    void faulting_package_fallback() {
        FallbackLatch latch;
        const auto open_key = FallbackLatch::key("compat", Case::Open, "example");
        const auto close_key = FallbackLatch::key("compat", Case::Close, "example");
        check(latch.record_failure(open_key), "first fault warns");
        check(!latch.record_failure(open_key), "second fault does not warn again");
        check(latch.faulted(open_key) && latch.warned(open_key), "fault latched");

        // The faulted case falls back; the sibling case of the same effect
        // and other effects keep their package decision.
        check(decide(Backend::Package, true, latch.faulted(open_key)).effective == Backend::Native,
            "faulted open falls back to native");
        check(decide(Backend::Package, true, latch.faulted(close_key)).effective == Backend::Package,
            "close unaffected by open fault");

        // A changed request (or reload) resets the latch and may retry.
        latch.reset(open_key);
        check(!latch.faulted(open_key), "reset clears fault");
        check(decide(Backend::Package, true, latch.faulted(open_key)).effective == Backend::Package,
            "reset retries package");
        latch.record_failure(open_key);
        latch.reset_all();
        check(!latch.faulted(open_key) && !latch.warned(open_key), "reset_all clears");
    }

    void per_case_selection() {
        // Shared opt-in with a per-case opt-out: only that case is native.
        check(resolve_backend(Backend::Package, Backend::Native) == Backend::Native, "per-case opt-out");
        check(resolve_backend(Backend::Package, Backend::Package) == Backend::Package, "per-case opt-in");
        check(resolve_backend(Backend::Native, Backend::Package) == Backend::Package,
            "per-case opt-in over shared native");
        check(resolve_backend(Backend::Package, std::nullopt) == Backend::Package, "inherits shared");

        // Partial coverage is per-case: Bubble declares no Resize package.
        // Construction routes every case to its one unified package so a
        // single guest continues Open through Close.
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize})
            check(bundled_package_selector(config::Style::Liquid, which) == std::optional{"bundled:wasm-liquid"},
                "liquid uses a unified bundle");
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize})
            check(bundled_package_selector(config::Style::Smoke, which) == std::optional{"bundled:wasm-smoke"},
                "smoke uses a unified bundle");
        for (const auto which : {Case::Open, Case::Move, Case::Close})
            check(bundled_package_selector(config::Style::Bubble, which) == std::optional{"bundled:wasm-bubble"},
                "bubble uses one package through Open, Move and Close");
        check(!bundled_package_selector(config::Style::Bubble, Case::Resize), "bubble does not animate size-only Resize");
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize})
            check(bundled_package_selector(config::Style::Construction, which) ==
                      std::optional{"bundled:wasm-construction/effect-unified"},
                "construction unified manifest");
        check(bundled_package_selector(config::Style::Paper, Case::Open) ==
                  std::optional{"bundled:wasm-paper-crumple"},
            "paper open manifest");
        check(bundled_package_selector(config::Style::Paper, Case::Close) ==
                  std::optional{"bundled:wasm-paper-crumple"},
            "paper close manifest");
        check(bundled_package_selector(config::Style::Paper, Case::Move) ==
                  std::optional{"bundled:wasm-paper-worker"},
            "paper move manifest");
        check(bundled_package_selector(config::Style::Paper, Case::Resize) ==
                  std::optional{"bundled:wasm-paper-resize"},
            "paper resize manifest");
        check(bundled_package_selector(config::Style::Cloth, Case::Resize) ==
                  std::optional{"bundled:wasm-cloth-resize"},
            "cloth resize manifest");
        check(!bundled_package_selector(config::Style::Swarm, Case::Open),
            "swarm is not an opt-in backend");
        check(!bundled_package_selector(config::Style::Shader, Case::Open),
            "shader is the package route itself");

        // Mixed decisions across cases of one effect resolve independently.
        const std::array choices{Backend::Package, Backend::Native, Backend::Package,
            Backend::Native};
        const std::array expected{Backend::Package, Backend::Native, Backend::Package,
            Backend::Native};
        for (std::size_t i = 0; i < choices.size(); ++i)
            check(decide(choices[i], true, false).effective == expected[i], "per-case decision");
    }

    void package_only_backends() {
        check(!allows_native_fallback(config::Style::Liquid), "liquid has no native fallback");
        check(!allows_native_fallback(config::Style::Construction), "construction has no native fallback");
        check(!allows_native_fallback(config::Style::Paper), "paper has no native fallback");
        check(!allows_native_fallback(config::Style::Burn), "burn has no native fallback");
        check(!allows_native_fallback(config::Style::Cloth), "cloth has no native fallback");
        check(!allows_native_fallback(config::Style::Bubble), "bubble has no native fallback");
        check(!allows_native_fallback(config::Style::Smoke), "smoke has no native fallback");
        check(allows_native_fallback(config::Style::Shader), "shader keeps native fallback");

        config::SConfig config{};
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize}) {
            check(window_backend(config, config::Style::Liquid, which) == Backend::Package,
                "liquid always selects its package");
            check(window_backend(config, config::Style::Construction, which) == Backend::Package,
                "construction always selects its package");
            check(window_backend(config, config::Style::Paper, which) == Backend::Package,
                "paper always selects its package");
            check(window_backend(config, config::Style::Burn, which) == Backend::Package &&
                      bundled_package_selector(config::Style::Burn, which) == std::optional{"bundled:wasm-burn"},
                "burn uses one package across the lifecycle");
            check(window_backend(config, config::Style::Cloth, which) == Backend::Package,
                "cloth always selects its package");
            check(window_backend(config, config::Style::Bubble, which) == Backend::Package,
                "bubble has no built-in route even for unbundled Resize");
        }
        // The movement variant maps onto the package transport parameter on
        // every event, because the unified guest keeps one transport across
        // the Open -> Move/Resize -> Close lifecycle.
        config.construction.shared.workerSize = 1.5;
        for (const auto [variant, transport] : {std::pair{config::Variant::Native, 0},
                 std::pair{config::Variant::CrewCarry, 1}, std::pair{config::Variant::Crane, 2},
                 std::pair{config::Variant::PieceByPiece, 3}}) {
            config.construction.movement.variant = variant;
            for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize}) {
                const auto mapped = window_parameters(config, config::Style::Construction, which);
                const auto found = std::ranges::find_if(mapped, [](const auto &param) {
                    return param.first == "transport";
                });
                check(found != mapped.end() && found->second == int_value(transport),
                    "construction variant maps to transport on every event");
            }
        }
        const auto mapped = window_parameters(config, config::Style::Construction, Case::Move);
        const auto worker = std::ranges::find_if(mapped, [](const auto &param) {
            return param.first == "worker_size";
        });
        check(worker != mapped.end() && std::abs(worker->second.numbers[0] - 1.5F) < 1e-6F,
            "builder maps worker_size");
    }

    void liquid_edges_and_timing() {
        config::SConfig config{};
        using config::Style;
        config.liquid.open.edgeBounds = config::EdgeBounds::WorkArea;
        config.liquid.open.defaultAnimationEdge = config::DefaultAnimationEdge::Left;
        config.liquid.close.side = config::Side::Origin;
        config.liquid.close.defaultAnimationEdge = config::DefaultAnimationEdge::Top;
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
                  maps(closing, "close_fallback_edge", 0), "screen Close origin and Top fallback reach the package");

        for (const auto which : {Case::Open, Case::Close}) {
            auto &duration = which == Case::Open ? config.liquid.open.duration : config.liquid.close.duration;
            for (const auto requested : {-1.0, 0.0, 880.0}) {
                duration = requested;
                const auto values = window_parameters(config, Style::Liquid, which);
                const auto timing = std::ranges::find_if(values, [](const auto &param) {
                    return param.first == "natural_timing";
                });
                check(timing != values.end() && timing->second == bool_value(requested < 0), "Liquid timing mode");
                check(window_backend_duration_ms(config, Style::Liquid, which, 600) ==
                    (requested < 0 ? 600 : requested), "Liquid duration preserves natural, disabled, or explicit timing");
            }
        }
    }

    void burn_settings() {
        config::SConfig config{};
        config.burn.movement.smokeDensity = 0.5;
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize}) {
            const auto values = window_parameters(config, config::Style::Burn, which);
            check(std::ranges::any_of(values, [](const auto &value) {
                      return value.first == "smoke_density" && value.second == real_value(0.5);
                  }), "burn retains movement smoke density across event handoffs");
        }
        config.burn.close.debrisDirection = config::DebrisDirection::Rise;
        for (const auto [style, consume] : {std::pair{config::ClosingStyle::Consume, 1},
                 std::pair{config::ClosingStyle::Curl, 0}}) {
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
        config.burn.open.duration = 0;
        config.burn.close.duration = 1234;
        check(window_backend_duration_ms(config, config::Style::Burn, Case::Open, 600) == 0 &&
                  window_backend_duration_ms(config, config::Style::Burn, Case::Close, 600) == 1234,
              "burn preserves disabled Open and custom Close timing");
    }

    void cloth_edges_and_timing() {
        config::SConfig config{};
        config.cloth.open.edgeBounds = config::EdgeBounds::WorkArea;
        config.cloth.open.defaultAnimationEdge = config::DefaultAnimationEdge::Right;
        config.cloth.close.edgeBounds = config::EdgeBounds::WorkArea;
        config.cloth.close.defaultAnimationEdge = config::DefaultAnimationEdge::Left;
        config.cloth.close.side = config::Side::Origin;
        const auto maps = [&](Case which, std::string_view name, int value) {
            return std::ranges::any_of(window_parameters(config, config::Style::Cloth, which),
                [&](const auto &entry) { return entry.first == name && entry.second == int_value(value); });
        };
        check(maps(Case::Open, "open_edge_bounds", 1) && maps(Case::Open, "open_fallback_edge", 3) &&
                  maps(Case::Close, "close_edge_bounds", 1) && maps(Case::Close, "close_fallback_edge", 2) &&
                  maps(Case::Close, "close_side", 2), "cloth maps configured edges and Close origin");
        config.cloth.open.duration = 0;
        config.cloth.close.duration = 1050;
        check(window_backend_duration_ms(config, config::Style::Cloth, Case::Open, 600) == 0 &&
                  window_backend_duration_ms(config, config::Style::Cloth, Case::Close, 600) == 1050,
              "cloth preserves disabled Open and custom Close timing");
    }

    void parameter_mapping() {
        // Synthetic package mirroring wasm-paper-crumple's declared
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
        const auto shading_it = std::ranges::find_if(package.parameters,
            [](const shader::Parameter &parameter) { return parameter.name == "shading"; });
        check(shading_it != package.parameters.end(), "shading parameter present");
        const auto shading_index =
            static_cast<std::size_t>(shading_it - package.parameters.begin());
        check(apply_named_parameter(package, *values, "shading", real_value(3.0)),
            "integral float coerces to int parameter");
        check((*values)[shading_index] == int_value(3), "coerced int landed");
        check(apply_named_parameter(package, *values, "shading", real_value(999.0)),
            "out-of-range integral float applies clamped");
        check((*values)[shading_index] == int_value(7), "coerced int clamped to range");
        check(apply_named_parameter(package, *values, "shading", real_value(3.0)),
            "reset shading for rejection checks");
        const auto shading_before = (*values)[shading_index];
        const double rejected[] = {std::numeric_limits<double>::quiet_NaN(),
            std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity(), 3.0e9, -3.0e9, 2147483648.0, 2.5,
            -2.5};
        for (const double bad : rejected) {
            check(!apply_named_parameter(package, *values, "shading", real_value(bad)),
                "nonfinite/fractional/overflow float rejected for int parameter");
            check((*values)[shading_index] == shading_before,
                "rejected float->int conversion leaves value unchanged");
        }

        // Builder: existing paper options reach package parameter names,
        // including enum-valued options as their package integer codes.
        config::SConfig config{};
        config.paper.open.crumpliness = 0.33;
        config.paper.open.crumpleOrigin = config::CrumpleOrigin::Cursor;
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
        check(std::ranges::none_of(mapped, [](const auto &param) {
                  return param.first == "simulation_quality";
              }),
            "adaptive simulation_quality omitted");
        for (const auto [quality, code] : {std::pair{config::SimulationQuality::Low, 1},
                 std::pair{config::SimulationQuality::Medium, 2},
                 std::pair{config::SimulationQuality::High, 3}}) {
            config.paper.open.simulationQuality = quality;
            const auto values = window_parameters(config, config::Style::Paper, Case::Open);
            const auto found = std::ranges::find_if(values, [](const auto &param) {
                return param.first == "simulation_quality";
            });
            check(found != values.end() && found->second == int_value(code),
                "explicit simulation_quality maps to package code");
        }
        config.paper.open.simulationQuality = config::SimulationQuality::Adaptive;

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
        const NamedValues smoke_expected{{"cfg_color", color_value(0x80402010)},
            {"cfg_density", real_value(1.25)}, {"cfg_variation", real_value(0.3)},
            {"cfg_strength", real_value(1.1)}, {"cfg_turbulence", real_value(0.2)},
            {"cfg_trail", real_value(0.4)}, {"cfg_drag_follow", real_value(0.6)},
            {"cfg_trail_length", real_value(123)}, {"cfg_trail_lifetime", real_value(2345)},
            {"cfg_trail_thickness", real_value(1.2)}, {"cfg_reform", real_value(0.8)},
            {"cfg_settle_speed", real_value(1.4)}, {"cfg_mass", real_value(0.7)},
            {"cfg_roundness", real_value(0.9)}};
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize}) {
            const auto smoke = window_parameters(config, config::Style::Smoke, which);
            for (const auto &[name, value] : smoke_expected) {
                const auto found = std::ranges::find_if(smoke, [&](const auto &param) {
                    return param.first == name;
                });
                check(found != smoke.end() && found->second == value,
                    "Smoke setting reaches its package parameter on every event");
            }
            if (which == Case::Open || which == Case::Close) {
                const auto transit = std::ranges::find_if(smoke, [](const auto &param) {
                    return param.first == "cfg_transit_turbulence";
                });
                check(transit != smoke.end() && transit->second ==
                        real_value(which == Case::Open ? 0.35 : 0.75),
                    "Smoke transition uses event-specific turbulence");
            }
        }
        for (const auto &[direction, code] : {std::pair{config::Direction::Inside, 0},
                 std::pair{config::Direction::Top, 1}, std::pair{config::Direction::Bottom, 2},
                 std::pair{config::Direction::Left, 3}, std::pair{config::Direction::Right, 4}}) {
            config.smoke.open.direction = direction;
            config.smoke.close.direction = direction;
            for (const auto which : {Case::Open, Case::Close}) {
                const auto smoke = window_parameters(config, config::Style::Smoke, which);
                const auto found = std::ranges::find_if(smoke, [](const auto &param) {
                    return param.first == "direction";
                });
                check(found != smoke.end() && found->second == int_value(code),
                    "Smoke direction maps to lifecycle edge code");
            }
        }

        // Explicit effect_parameters keys win over mapped values.
        const auto parsed = shader::parameter_values_with_explicit_keys(
            package, R"({"shad\u0069ng":1})");
        check(bool(parsed), "escaped explicit key parses");
        check(parsed->explicit_keys.size() == 1 && parsed->explicit_keys[0] == "shading",
            "escaped key decodes to shading");
        check(parsed->values[shading_index] == int_value(1),
            "explicit default-equal value retained in values");
        check(std::ranges::contains(parsed->explicit_keys, std::string{"shading"}),
            "explicit shading beats mapped value even at package default");
        const auto unexplicit = shader::parameter_values_with_explicit_keys(package, "{}");
        check(bool(unexplicit) && unexplicit->explicit_keys.empty(),
            "absent keys are not explicit");
        check(!shader::parameter_values_with_explicit_keys(package, R"({"shading":})"),
            "malformed overrides rejected");
        check(!shader::parameter_values(package, R"({"shading":)"),
            "malformed overrides rejected by parameter_values");

        // End-to-end through the actual mapped_parameters_json consumer:
        // a disposable loadable manifest whose shading default (1) equals
        // the escaped explicit value, while the mapped value differs (5).
        // If explicit-key precedence regresses in the consumer, the mapped
        // value lands and this fails; the no-explicit control proves the
        // mapped path itself reaches the output.
        {
            struct DisposableDirectory {
                std::filesystem::path directory;
                ~DisposableDirectory() {
                    std::error_code error;
                    std::filesystem::remove_all(directory, error);
                }
            };
            auto pattern =
                (std::filesystem::temp_directory_path() / "hyprimate-backend-selection-XXXXXX")
                    .string();
            char *created = mkdtemp(pattern.data());
            check(created != nullptr, "mapped consumer fixture directory");
            DisposableDirectory fixture{std::filesystem::path{created}};
            const auto write_file = [&fixture](const char *name, const char *contents) {
                std::ofstream stream(fixture.directory / name, std::ios::binary);
                stream << contents;
                check(bool(stream), "mapped consumer fixture write");
            };
            write_file("simple.frag",
                "layout(location=0) out vec4 color; void main() { color=hypr_sample_source(hypr_uv); }\n");
            write_file("effect.json",
                R"({"version":1,"events":["open"],"fragment":"simple.frag",)"
                R"("parameters":{"shading":{"type":"int","default":1,"min":0,"max":7}}})");
            const std::string selector = (fixture.directory / "effect.json").string();
            const NamedValues mapped{{"shading", int_value(5)}};

            const auto controlled = mapped_parameters_json(selector, mapped, "{}");
            check(bool(controlled), "mapped consumer loads disposable manifest");
            check(controlled->find(R"("shading":5)") != std::string::npos,
                "mapped shading reaches mapped_parameters_json output");

            const auto explicit_wins = mapped_parameters_json(
                selector, mapped, R"({"shad\u0069ng":1})");
            check(bool(explicit_wins), "escaped explicit shading parses in consumer");
            check(explicit_wins->find(R"("shading":1)") != std::string::npos,
                "escaped explicit shading beats mapped value in consumer output");
            check(explicit_wins->find(R"("shading":5)") == std::string::npos,
                "mapped shading suppressed by escaped explicit key in consumer");
            check(!mapped_parameters_json(selector, mapped, R"({"shading":})"),
                "malformed explicit JSON fails mapped_parameters_json");

            // Cached mapping: one success per case. An unchanged key hits
            // without reloading the manifest; a changed key evicts the
            // case's slot, so returning to the old key remaps it; failures
            // are not retained and clear() (forced reload) invalidates.
            {
                MappedParametersCache cache;
                const auto first = mapped_parameters_json_cached(cache, Case::Open, selector,
                    mapped, "{}");
                check(bool(first) && first->find(R"("shading":5)") != std::string::npos,
                    "mapped cache computes on miss");
                check(cache.size() == 1, "mapped cache stores one success");
                const auto again = mapped_parameters_json_cached(cache, Case::Open, selector,
                    mapped, "{}");
                check(again == first && cache.size() == 1, "mapped cache hits unchanged inputs");
                // A unique key for the same case evicts the prior entry;
                // the cache stays at one entry for that case.
                const NamedValues distinct{{"shading", int_value(3)}};
                const auto remapped = mapped_parameters_json_cached(cache, Case::Open, selector,
                    distinct, "{}");
                check(bool(remapped) && remapped->find(R"("shading":3)") != std::string::npos &&
                        cache.size() == 1,
                    "changed key evicts the case slot");
                // Explicit JSON is part of the key; another case keeps its
                // own slot.
                const auto explicit_keyed = mapped_parameters_json_cached(cache, Case::Close,
                    selector, mapped, R"({"shading":1})");
                check(bool(explicit_keyed) &&
                        explicit_keyed->find(R"("shading":1)") != std::string::npos &&
                        cache.size() == 2,
                    "mapped cache keys on explicit JSON per case");
                std::error_code remove_error;
                std::filesystem::remove(fixture.directory / "effect.json", remove_error);
                check(!remove_error, "mapped cache fixture manifest removed");
                // The live key still hits with no manifest to open.
                check(mapped_parameters_json_cached(cache, Case::Open, selector, distinct,
                        "{}") == remapped,
                    "mapped cache hit needs no manifest reload");
                check(!mapped_parameters_json(selector, distinct, "{}"),
                    "uncached mapping still needs the manifest");
                // Returning to the evicted key remaps it (and now fails
                // without the manifest) instead of serving the stale entry.
                check(!mapped_parameters_json_cached(cache, Case::Open, selector, mapped, "{}"),
                    "evicted key remaps on return");
                const NamedValues unseen{{"shading", int_value(2)}};
                check(!mapped_parameters_json_cached(cache, Case::Open, selector, unseen,
                        "{}") &&
                        cache.size() == 2,
                    "mapped cache does not retain failures");
                cache.clear();
                check(cache.empty() &&
                        !mapped_parameters_json_cached(cache, Case::Open, selector, distinct,
                            "{}"),
                    "mapped cache clear invalidates for reload");
            }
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
                 config::PlanetHopPlanetLayout::Monitor, config::PlanetHopPlanetLayout::All,
                 config::PlanetHopPlanetLayout::SolarSystem}) {
            settings.planetHop.planetLayout = layout;
            const bool focused = layout == config::PlanetHopPlanetLayout::Focused;
            for (const auto overlay : {config::PlanetHopOverlayMode::Fade,
                     config::PlanetHopOverlayMode::World, config::PlanetHopOverlayMode::Hud}) {
                settings.planetHop.overlayMode = overlay;
                settings.planetHop.windowMode = config::PlanetHopWindowMode::Fade;
                const auto selector = bundled_workspace_selector(settings);
                check(bool(selector), "Planet Hop supports fading windows in every layout");
                const auto path = shader::resolve_package_selection(*selector, HYPRIMATE_SHADER_EXAMPLES);
                check(bool(path), "Planet Hop selector loads a bundled manifest");
                const auto package = shader::load_package(*path);
                check(package && package->supports(shader::Event::Workspace) &&
                          package->workspace_capture.profile == shader::WorkspaceCaptureProfile::SceneStack,
                    "Planet Hop models compositing with the captured workspace stack");
                check(package->workspace_capture.live_layers == (overlay == config::PlanetHopOverlayMode::Hud),
                    "Only HUD overlays use native live shell replay");
                check(package->workspace_capture.scene == (focused ? shader::WorkspaceScene::None :
                          shader::WorkspaceScene::PlanetHop),
                    "Only wide layouts use individually captured scene items");
                settings.planetHop.windowMode = config::PlanetHopWindowMode::Surface;
                check(bundled_workspace_selector(settings) == selector, "Surface mode uses the same scene");
                settings.planetHop.windowMode = config::PlanetHopWindowMode::Floating;
                const auto floating = bundled_workspace_selector(settings);
                check(focused ? !floating : floating == selector, "Floating requires a wide scene");
            }
        }
        settings.style = config::WorkspaceStyle::Cube;
        check(bundled_workspace_selector(settings) == std::optional{"bundled:cube"}, "cube selector");
        settings.cube.solid.cubeTilt = 12;
        settings.cube.solid.zoom = 0.25;
        settings.cube.insideOut.cubeTilt = -7;
        settings.cube.insideOut.zoom = 0.75;
        settings.cube.variant = config::CubeVariant::Solid;
        check(workspace_parameters(settings) == NamedValues{{"variant", int_value(0)},
                {"tiltDegrees", real_value(12)}, {"zoom", real_value(0.25)}},
            "solid cube forwards its own options");
        settings.cube.variant = config::CubeVariant::InsideOut;
        check(bundled_workspace_selector(settings) == std::optional{"bundled:cube"},
            "inside-out cube uses the same package");
        check(workspace_parameters(settings) == NamedValues{{"variant", int_value(1)},
                {"tiltDegrees", real_value(-7)}, {"zoom", real_value(0.75)}},
            "inside-out cube forwards its own options");
    }
}  // namespace

int main() {
    try {
        parsing_and_defaults();
        missing_package_fallback();
        faulting_package_fallback();
        per_case_selection();
        liquid_edges_and_timing();
        burn_settings();
        cloth_edges_and_timing();
        package_only_backends();
        parameter_mapping();
        workspace_selection();
        std::cout << "BackendSelectionTests passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "BackendSelectionTests: " << error.what() << '\n';
        return 1;
    }
}
