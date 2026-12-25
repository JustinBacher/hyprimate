// Every registered window setting must reach a shipped effect with the same manifest,
// parameters and duration through its config.json as through the style mapping.
#include <algorithm>
#include <array>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "FakeHyprlandConfig.hpp"
#include "shader/EffectSetup.hpp"
#include "shader/RegisteredEffects.hpp"
#include "shader/WindowBackendParameters.hpp"
#include "shader/WorkspaceBackendParameters.hpp"
#include "shader/WorkspaceHostOptions.hpp"
#include "window/swarm/SwarmConfig.hpp"

namespace fs = std::filesystem;
using namespace hyprimate::shader;
namespace backend = hyprimate::backend;

namespace {
    using Entries = std::vector<std::pair<std::string, Config::Values::Entry *>>;

    void check(bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    }

    OptionValue current(const Config::Values::Entry *entry) {
        using namespace Config::Values;
        if (const auto *value = dynamic_cast<const CFloatValue *>(entry))
            return static_cast<double>(value->current);
        if (const auto *value = dynamic_cast<const CIntValue *>(entry))
            return static_cast<std::int64_t>(value->current);
        if (const auto *value = dynamic_cast<const CColorValue *>(entry))
            return static_cast<std::int64_t>(value->current);
        if (const auto *value = dynamic_cast<const CBoolValue *>(entry)) return value->current;
        return dynamic_cast<const CStringValue &>(*entry).current;
    }
    void assign(Config::Values::Entry *entry, const OptionValue &value) {
        using namespace Config::Values;
        entry->specified = true;
        if (auto *target = dynamic_cast<CFloatValue *>(entry))
            target->current = static_cast<float>(std::get<double>(value));
        else if (auto *target = dynamic_cast<CIntValue *>(entry))
            target->current = std::get<std::int64_t>(value);
        else if (auto *target = dynamic_cast<CColorValue *>(entry))
            target->current = static_cast<unsigned>(std::get<std::int64_t>(value));
        else if (auto *target = dynamic_cast<CBoolValue *>(entry))
            target->current = std::get<bool>(value);
        else
            dynamic_cast<CStringValue &>(*entry).current = std::get<std::string>(value);
    }

    std::string setting_path(const std::string &key) {
        auto path = key.substr(std::string_view("plugin:hyprimate:").size());
        std::ranges::replace(path, ':', '.');
        return path;
    }
    // The option and event a registered setting now belongs to.
    std::pair<const EffectOption *, std::size_t> option_for(
        const Effect &effect, const std::string &path) {
        EffectConfig config;
        add_registered_option(config, path, false);
        const auto find = [&](const EffectChoice &choice) -> const EffectOption * {
            if (choice.options.empty()) return nullptr;
            const auto &name = choice.options.front().second.front().first;
            const auto found = std::ranges::find(effect.options, name, &EffectOption::name);
            check(found != effect.options.end(), path + " has no option in " + effect.id);
            return &*found;
        };
        if (const auto *option = find(config.window))
            for (std::size_t i = 0; i < EFFECT_EVENT_COUNT; ++i)
                if (option->events & event_bit(static_cast<Event>(i))) return {option, i};
        for (std::size_t i = 0; i < config.events.size(); ++i)
            if (const auto *option = find(config.events[i])) return {option, i};
        if (const auto *option = find(config.workspace))
            return {option, static_cast<std::size_t>(Event::Workspace)};
        throw std::runtime_error(path + " is not a window option");
    }
    std::vector<OptionValue> changes(const EffectOption &option, std::size_t event) {
        const auto &limits = option.limits[event];
        const auto between = [&](double share) {
            return limits.minimum + share * (limits.maximum - limits.minimum);
        };
        switch (option.type) {
            case OptionType::Float:
                return {between(0.25), between(0.75), limits.maximum};
            case OptionType::Int:
                return {static_cast<std::int64_t>(limits.minimum),
                    static_cast<std::int64_t>(limits.maximum)};
            case OptionType::Bool:
                return {true, false};
            case OptionType::Color:
                return {std::int64_t{0x80402010}, std::int64_t{0}};
            case OptionType::Choice: {
                std::vector<OptionValue> names;
                for (const auto &choice : option.choices) names.emplace_back(choice.name);
                return names;
            }
            case OptionType::Set:
                return {std::string("top"), std::string("bottom, left"), std::string("right")};
            case OptionType::String:
                return {std::string("cat"), std::string("bird")};
            default:
                throw std::runtime_error("unexpected option type for " + option.name);
        }
    }

    // SwarmLiveStyle.cpp builds these values next to compositor types.
    backend::NamedValues swarm_parameters(const auto &settings) {
        using backend::int_value;
        using backend::real_value;
        backend::NamedValues result{{"count", int_value(settings.count)},
            {"speed", real_value(settings.speed)},
            {"stagger", real_value(settings.stagger)},
            {"cohesion", real_value(settings.cohesion)},
            {"separation", real_value(settings.separation)},
            {"responsiveness", real_value(settings.agility)},
            {"settling", real_value(settings.settling)},
            {"wander", real_value(settings.wander)},
            {"variation", real_value(settings.variation)}};
        if constexpr (requires { settings.loneWindowSides; }) {
            using hyprimate::Edge;
            const auto sides = swarm_sides(settings.loneWindowSides);
            result.emplace_back("lone_window_sides",
                int_value((sides.has(Edge::Top) ? 1 : 0) | (sides.has(Edge::Bottom) ? 2 : 0) |
                          (sides.has(Edge::Left) ? 4 : 0) | (sides.has(Edge::Right) ? 8 : 0)));
        }
        return result;
    }
    EffectConfig translate(const SConfigValues &values, hyprimate::config::SConfig config) {
        OptionValues options;
        visitEffectOptions(values, [&](std::string_view path, EffectOptionValue value) {
            std::visit([&](auto &&item) { options.emplace_back(path, std::move(item)); },
                std::move(value));
        });
        return registered_effects(config, options);
    }
    void compare_swarm(
        const SConfigValues &values, const EffectRoots &roots, const std::string &label) {
        auto config = readConfig(values);
        config.style = hyprimate::config::Style::Swarm;
        const auto prepared = prepare_effects(translate(values, config), roots);
        const auto &swarm = config.swarm;
        const std::array parameters{swarm_parameters(swarm.open),
            swarm_parameters(swarm.close),
            swarm_parameters(swarm.movement),
            swarm_parameters(swarm.movement)};
        const std::array sprites{
            swarm.open.sprite, swarm.close.sprite, swarm.movement.sprite, swarm.movement.sprite};
        const std::array durations{swarm.open.duration, swarm.close.duration, -1.0, -1.0};
        for (std::size_t i = 0; i < WINDOW_EVENT_COUNT; ++i) {
            const auto where = "swarm " + label + ", " +
                               std::string(effect_event_name(static_cast<Event>(i))) + ": ";
            check(prepared[i].error.empty() && prepared[i].package, where + prepared[i].error);
            const auto expected =
                backend::mapped_parameter_values(*prepared[i].package, parameters[i], "{}");
            check(expected && *expected == prepared[i].values, where + "parameters differ");
            check(
                prepared[i].host == OptionValues{{"sprite", sprites[i]}}, where + "sprite differs");
            check(prepared[i].natural == (durations[i] < 0) &&
                      (prepared[i].natural || prepared[i].duration_ms == durations[i]),
                where + "duration differs");
            check(prepared[i].translation_only == (i == 3), where + "resize route differs");
        }
    }

    void compare(const Effect &effect,
        hyprimate::config::Style style,
        const SConfigValues &values,
        const EffectRoots &roots,
        const std::string &label) {
        auto config = readConfig(values);
        config.style = style;
        const auto prepared = prepare_effects(translate(values, config), roots);
        for (std::size_t i = 0; i < WINDOW_EVENT_COUNT; ++i) {
            const auto which = static_cast<backend::Case>(i);
            const auto where = effect.id + ' ' + label + ", " +
                               std::string(effect_event_name(static_cast<Event>(i))) + ": ";
            const auto selector =
                backend::bundled_package_selector(style, which, config.burn.shared.version);
            check(prepared[i].error.empty(), where + prepared[i].error);
            check(selector.has_value() == bool(prepared[i].package), where + "support differs");
            if (!selector) continue;
            const auto path = resolve_package_selection(*selector, roots.shipped);
            check(path && fs::path(*path) == fs::canonical(prepared[i].path),
                where + "uses " + prepared[i].path);
            const auto &package = *prepared[i].package;
            const auto expected = backend::mapped_parameter_values(
                package, backend::window_parameters(config, style, which), "{}");
            check(bool(expected), where + "old mapping failed");
            for (std::size_t p = 0; p < expected->size(); ++p)
                check((*expected)[p] == prepared[i].values[p],
                    where + package.parameters[p].name + " is " +
                        std::to_string(prepared[i].values[p].numbers[0]) + '/' +
                        std::to_string(prepared[i].values[p].integer) + " instead of " +
                        std::to_string((*expected)[p].numbers[0]) + '/' +
                        std::to_string((*expected)[p].integer));
            const double fallback = i < 2 ? 600.0 : 350.0;
            const auto duration =
                backend::window_backend_duration_ms(config, style, which, fallback);
            check(duration == prepared[i].duration_ms,
                where + "duration is " + std::to_string(prepared[i].duration_ms) + " instead of " +
                    std::to_string(duration));
        }
    }

    // The host options must also rebuild what the style's own code reads.
    void compare_workspace(const std::string &name,
        hyprimate::config::WorkspaceStyle style,
        const SConfigValues &values,
        const EffectRoots &roots,
        const std::string &label) {
        auto config = readConfig(values);
        config.workspace.style = style;
        config.workspace.enabled = true;
        const auto &expected = config.workspace;
        const auto effects = prepare_effects(translate(values, config), roots);
        const auto &prepared = effects[static_cast<std::size_t>(Event::Workspace)];
        const auto where = name + ' ' + label + ": ";
        check(prepared.error.empty(), where + prepared.error);
        const auto selector = backend::bundled_workspace_selector(expected);
        check(selector.has_value() == bool(prepared.package), where + "support differs");
        if (!selector) return;
        const auto path = resolve_package_selection(*selector, roots.shipped);
        check(path && fs::path(*path) == fs::canonical(prepared.path), where + prepared.path);
        const auto parameters = backend::mapped_parameter_values(
            *prepared.package, backend::workspace_parameters(expected), "{}");
        check(parameters && *parameters == prepared.values, where + "parameters differ");
        check(prepared.duration_ms == backend::workspace_backend_duration_ms(expected),
            where + "duration differs");

        hyprimate::config::SWorkspaceSettings host;
        backend::apply_workspace_host(host, prepared);
        check(host.style == style, where + "style differs");
        const auto same = [&](const auto &now, const auto &before, const char *field) {
            check(now == before, where + "host option differs: " + field);
        };
        // Hyprland stores these settings in single precision.
        const auto near = [&](double now, double before, const char *field) {
            check(static_cast<float>(now) == static_cast<float>(before),
                where + "host option " + field + " is " + std::to_string(now) + " instead of " +
                    std::to_string(before));
        };
        using hyprimate::config::WorkspaceStyle;
        const auto &planet = host.planetHop, &old = expected.planetHop;
        if (style == WorkspaceStyle::Rotation) {
            near(host.rotation.duration, expected.rotation.duration, "rotation.duration");
            same(host.rotation.curve, expected.rotation.curve, "rotation.curve");
            same(host.rotation.keepOverlaysStatic,
                expected.rotation.keepOverlaysStatic,
                "rotation.keepOverlaysStatic");
        } else if (style == WorkspaceStyle::Cube) {
            near(host.cube.duration, expected.cube.duration, "cube.duration");
            same(host.cube.curve, expected.cube.curve, "cube.curve");
        } else if (style == WorkspaceStyle::PlanetHop) {
            near(planet.duration, old.duration, "planet.duration");
            same(planet.curve, old.curve, "planet.curve");
            near(planet.liveBoundary, old.liveBoundary, "planet.liveBoundary");
            same(planet.windowMode, old.windowMode, "planet.windowMode");
            same(planet.overlayMode, old.overlayMode, "planet.overlayMode");
            near(planet.fade, old.fade, "planet.fade");
            near(planet.solarBackgroundScale,
                old.solarBackgroundScale,
                "planet.solarBackgroundScale");
            near(planet.solarVerticalSpread, old.solarVerticalSpread, "planet.solarVerticalSpread");
            near(planet.depthStrength, old.depthStrength, "planet.depthStrength");
            same(planet.depthEnabled, old.depthEnabled, "planet.depthEnabled");
            same(planet.depthSource, old.depthSource, "planet.depthSource");
            same(planet.planetLayout, old.planetLayout, "planet.planetLayout");
            near(planet.planetSize, old.planetSize, "planet.planetSize");
            near(planet.planetSeparation, old.planetSeparation, "planet.planetSeparation");
            near(planet.planetCoverage, old.planetCoverage, "planet.planetCoverage");
            near(planet.elevation, old.elevation, "planet.elevation");
            same(planet.rotationEnabled, old.rotationEnabled, "planet.rotationEnabled");
            near(planet.rotationLimit, old.rotationLimit, "planet.rotationLimit");
        }
    }

    std::size_t every_change(const std::string &name,
        std::string_view prefix,
        const EffectRoots &roots,
        const auto &run) {
        const auto location = resolve_effect(name, roots);
        if (!location) throw std::runtime_error(location.error());
        const auto effect = load_effect(*location);
        if (!effect) throw std::runtime_error(effect.error());
        Entries entries;
        for (const auto &[key, entry] : Config::Values::entries())
            if (key.starts_with(prefix) && key.contains(std::string(":options:") + name + ':'))
                entries.emplace_back(key, entry);
        check(!entries.empty(), std::string(name) + " has no registered settings");
        std::ranges::sort(entries);

        run(*effect, entries, "defaults");
        std::size_t compared = 0;
        for (const auto &[key, entry] : entries) {
            const auto path = setting_path(key);
            const auto [option, event] = option_for(*effect, path);
            const auto original = current(entry);
            for (const auto &value : changes(*option, event)) {
                assign(entry, value);
                run(*effect, entries, path);
                ++compared;
            }
            assign(entry, original);
            entry->specified = false;
        }
        return compared;
    }
}  // namespace

int main(int argc, char *const *argv) {
    try {
        check(argc == 2, "expected the installed shader directory");
        using hyprimate::config::Style;
        using hyprimate::config::WorkspaceStyle;
        const EffectRoots roots{.shipped = argv[1], .user = {}};
        SConfigValues values;
        registerConfigValues(nullptr, values);
        std::size_t compared = 0;
        for (const auto &[name, style] : {std::pair{"liquid", Style::Liquid},
                 std::pair{"paper", Style::Paper},
                 std::pair{"cloth", Style::Cloth},
                 std::pair{"bubble", Style::Bubble},
                 std::pair{"smoke", Style::Smoke},
                 std::pair{"burn", Style::Burn},
                 std::pair{"swarm", Style::Swarm},
                 std::pair{"construction", Style::Construction}}) {
            const auto run =
                [&](const Effect &effect, const Entries &entries, const std::string &label) {
                    if (style == Style::Swarm)
                        compare_swarm(values, roots, label);
                    else
                        compare(effect, style, values, roots, label);
                };
            compared += every_change(name, "plugin:hyprimate:window:", roots, run);
        }
        for (const auto &[name, style] : {std::pair{"rotation", WorkspaceStyle::Rotation},
                 std::pair{"planet_hop", WorkspaceStyle::PlanetHop},
                 std::pair{"cube", WorkspaceStyle::Cube},
                 std::pair{"lava", WorkspaceStyle::Lava}}) {
            const auto run = [&](const Effect &, const Entries &entries, const std::string &label) {
                compare_workspace(name, style, values, roots, label);
            };
            compared += every_change(name, "plugin:hyprimate:workspace:", roots, run);
        }
        auto config = readConfig(values);
        config.open.effect = "bundled:fade";
        config.open.effectParameters = R"({"tint":[0.25,0.5,0.75]})";
        config.open.effectDuration = 900;
        config.close.effect = (fs::path(argv[1]) / "fade/effect.json").string();
        config.close.effectParameters = "[1]";
        config.move.shared.effect = "bundled:motion";
        config.move.shared.effectDuration = 0;
        const auto selected = prepare_effects(registered_effects(config, {}), roots);
        check(selected[0].error.empty() && selected[0].duration_ms == 900 &&
                  selected[0].values.at(0).numbers == std::array<float, 4>{0.25F, 0.5F, 0.75F, 0},
            "a bundled selector keeps its JSON parameters and duration: " + selected[0].error);
        check(selected[1].error.contains("must be an object"), "malformed JSON is reported");
        check(!selected[2].enabled && selected[3].package,
            "a zero duration turns off only its own event");
        std::cout << "EffectParityTests passed: " << compared << " changed settings\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "EffectParityTests: " << error.what() << '\n';
        return 1;
    }
}
