// Every registered setting must have an option in a shipped effect, prepare without error,
// change what that effect prepares, and reach its shader or host consumer.
#include <algorithm>
#include <array>
#include <filesystem>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "FakeHyprlandConfig.hpp"
#include "shader/EffectCatalog.hpp"
#include "shader/EffectSetup.hpp"
#include "shader/RegisteredEffects.hpp"
#include "shader/WorkspaceEffectRequest.hpp"

namespace fs = std::filesystem;
using namespace hyprimate::shader;
namespace workspace = hyprimate::workspace;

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

    EffectConfig translate(const SConfigValues &values, hyprimate::config::SConfig config) {
        OptionValues options;
        visitEffectOptions(values, [&](std::string_view path, EffectOptionValue value) {
            std::visit([&](auto &&item) { options.emplace_back(path, std::move(item)); },
                std::move(value));
        });
        return registered_effects(config, options);
    }

    void check_swarm(const hyprimate::config::SSwarmSettings &swarm,
        const PreparedEffects &prepared,
        const std::string &label) {
        const std::array sprites{
            swarm.open.sprite, swarm.close.sprite, swarm.movement.sprite, swarm.movement.sprite};
        const std::array durations{swarm.open.duration, swarm.close.duration, -1.0, -1.0};
        for (std::size_t i = 0; i < WINDOW_EVENT_COUNT; ++i) {
            const auto where = "swarm " + label + ", " +
                               std::string(effect_event_name(static_cast<Event>(i))) + ": ";
            check(
                prepared[i].host == OptionValues{{"sprite", sprites[i]}}, where + "sprite differs");
            check(prepared[i].natural == (durations[i] < 0) &&
                      (prepared[i].natural || prepared[i].duration_ms == durations[i]),
                where + "duration differs");
            check(prepared[i].translation_only == (i == 3), where + "resize route differs");
        }
    }

    PreparedEffects check_window(const std::string &name,
        hyprimate::config::Style style,
        const SConfigValues &values,
        const EffectRoots &roots,
        const std::string &label) {
        using hyprimate::config::Style;
        auto config = readConfig(values);
        config.style = style;
        auto prepared = prepare_effects(translate(values, config), roots);
        for (std::size_t i = 0; i < WINDOW_EVENT_COUNT; ++i) {
            const auto event = static_cast<Event>(i);
            const auto where =
                name + ' ' + label + ", " + std::string(effect_event_name(event)) + ": ";
            check(prepared[i].error.empty(), where + prepared[i].error);
            // The Bubble effect has no Resize.
            const bool supported = style != Style::Bubble || event != Event::Resize;
            check(supported == bool(prepared[i].package), where + "support differs");
        }
        if (style == Style::Swarm) check_swarm(config.swarm, prepared, label);
        return prepared;
    }

    // The host options must also rebuild what the style's own code reads.
    PreparedEffects check_workspace(const std::string &name,
        hyprimate::config::WorkspaceStyle style,
        const SConfigValues &values,
        const EffectRoots &roots,
        const std::string &label) {
        using hyprimate::config::WorkspaceStyle;
        auto config = readConfig(values);
        config.workspace.style = style;
        config.workspace.enabled = true;
        const auto &expected = config.workspace;
        auto effects = prepare_effects(translate(values, config), roots);
        const auto &prepared = effects[static_cast<std::size_t>(Event::Workspace)];
        const auto where = name + ' ' + label + ": ";
        check(prepared.error.empty(), where + prepared.error);
        // Floating windows need a wide Planet Hop layout.
        const bool supported =
            style != WorkspaceStyle::PlanetHop ||
            expected.planetHop.planet.layout != hyprimate::config::PlanetHopPlanetLayout::Focused ||
            expected.planetHop.windowMode != hyprimate::config::PlanetHopWindowMode::Floating;
        check(supported == bool(prepared.package), where + "support differs");
        const auto request = workspace::prepare_workspace_request({}, prepared);
        const auto &host = request.settings;
        check(host.enabled == supported, where + "host support differs");
        check(host.effect.empty(), where + "host effect differs: " + host.effect);
        check(host.effectDuration == prepared.duration_ms,
            where + "host effect duration differs: " + std::to_string(host.effectDuration));
        check(request.package == prepared.package && request.path == prepared.path &&
                  request.values == prepared.values,
            where + "host effect preparation differs");
        if (!supported) return effects;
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
        const auto &hop = host.planetHop, &old = expected.planetHop;
        if (style == WorkspaceStyle::Rotation) {
            near(host.rotation.duration, expected.rotation.duration, "rotation.duration");
            same(host.rotation.curve, expected.rotation.curve, "rotation.curve");
            same(host.rotation.keepOverlaysStatic,
                expected.rotation.keepOverlaysStatic,
                "rotation.keepOverlaysStatic");
        } else if (style == WorkspaceStyle::Cube) {
            near(host.cube.duration, expected.cube.duration, "cube.duration");
            same(host.cube.curve, expected.cube.curve, "cube.curve");
        } else if (style == WorkspaceStyle::Page) {
            near(host.page.duration, expected.page.duration, "page.duration");
            same(host.page.curve, expected.page.curve, "page.curve");
        } else if (style == WorkspaceStyle::PlanetHop) {
            near(hop.duration, old.duration, "planet.duration");
            same(hop.curve, old.curve, "planet.curve");
            near(hop.liveBoundary, old.liveBoundary, "planet.liveBoundary");
            same(hop.windowMode, old.windowMode, "planet.windowMode");
            same(hop.overlayMode, old.overlayMode, "planet.overlayMode");
            same(hop.planet.layout, old.planet.layout, "hop.planet.layout");
            const auto value = [&](std::string_view key) -> const hyprimate::shader::Value & {
                const auto &parameters = prepared.package->parameters;
                const auto found =
                    std::ranges::find(parameters, key, &hyprimate::shader::Parameter::name);
                check(found != parameters.end(),
                    where + "missing Planet shader parameter " + std::string(key));
                return prepared.values[static_cast<std::size_t>(found - parameters.begin())];
            };
            const auto float_value = [&](std::string_view key, double expected) {
                const auto &entry = value(key);
                check(entry.type == ValueType::Float &&
                          entry.numbers[0] == static_cast<float>(expected),
                    where + "shader float " + std::string(key) + " differs");
            };
            const auto bool_value = [&](std::string_view key, bool expected) {
                const auto &entry = value(key);
                check(entry.type == ValueType::Bool && entry.integer == static_cast<int>(expected),
                    where + "shader bool " + std::string(key) + " differs");
            };
            float_value("depth_strength", old.depth.strength);
            float_value("fade", old.fade);
            float_value("planet_size", old.planet.size);
            float_value("planet_separation", old.planet.separation);
            float_value("planet_coverage", old.planet.coverage);
            float_value("elevation", old.elevation);
            float_value("rotation_limit", old.rotation.limit);
            bool_value("depth_enabled", old.depth.enabled);
            {
                const auto &entry = value("depth_seed");
                check(entry.type == ValueType::Int && entry.integer == old.depth.seed,
                    where + "shader int depth_seed differs");
            }
            bool_value("rotation_enabled", old.rotation.enabled);
            if (old.planet.layout != hyprimate::config::PlanetHopPlanetLayout::Focused) {
                float_value("solar_vertical_spread", old.planet.solarVerticalSpread);
                float_value("solar_background_scale", old.planet.backgroundScale);
                const auto &entry = value("planet_layout");
                check(entry.type == ValueType::Int &&
                          entry.integer == static_cast<int>(old.planet.layout),
                    where + "shader int planet_layout differs");
            }
        }
        return effects;
    }

    // Each preparation loads its packages again, so their addresses say nothing.
    bool same_effects(const PreparedEffects &a, const PreparedEffects &b) {
        return std::ranges::equal(a, b, [](const auto &x, const auto &y) {
            return x.enabled == y.enabled && x.path == y.path && x.values == y.values &&
                   x.host == y.host && x.duration_ms == y.duration_ms && x.natural == y.natural;
        });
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

        // Burn's version, Cube's variant, and Planet Hop's wide layout decide
        // which other settings apply.
        const auto selector = std::ranges::find_if(entries, [](const auto &entry) {
            return entry.first.ends_with(":burn:version") ||
                   entry.first.ends_with(":cube:variant") ||
                   entry.first.ends_with(":planet_hop:planet:layout");
        });
        std::vector<OptionValue> selections{{}};
        if (selector != entries.end()) {
            const auto [option, event] = option_for(*effect, setting_path(selector->first));
            selections = changes(*option, event);
        }
        std::set<std::string> changed;
        std::size_t checked = 0;
        for (const auto &selection : selections) {
            if (selector != entries.end()) assign(selector->second, selection);
            const auto defaults = run("defaults");
            for (const auto &[key, entry] : entries) {
                const auto path = setting_path(key);
                const auto [option, event] = option_for(*effect, path);
                const auto original = current(entry);
                const bool specified = entry->specified;
                for (const auto &value : changes(*option, event)) {
                    assign(entry, value);
                    if (!same_effects(run(path), defaults)) changed.insert(key);
                    ++checked;
                }
                assign(entry, original);
                entry->specified = specified;
            }
        }
        std::string unused;
        for (const auto &[key, entry] : entries)
            if (!changed.contains(key)) unused += ' ' + setting_path(key);
        check(unused.empty(), "settings change nothing:" + unused);
        return checked;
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
        std::size_t checked = 0;
        for (const auto &[name, style] : {std::pair{"liquid", Style::Liquid},
                 std::pair{"paper", Style::Paper},
                 std::pair{"cloth", Style::Cloth},
                 std::pair{"bubble", Style::Bubble},
                 std::pair{"smoke", Style::Smoke},
                 std::pair{"burn", Style::Burn},
                 std::pair{"swarm", Style::Swarm},
                 std::pair{"construction", Style::Construction}})
            checked += every_change(
                name, "plugin:hyprimate:window:", roots, [&](const std::string &label) {
                    return check_window(name, style, values, roots, label);
                });
        for (const auto &[name, style] : {std::pair{"rotation", WorkspaceStyle::Rotation},
                 std::pair{"planet_hop", WorkspaceStyle::PlanetHop},
                 std::pair{"cube", WorkspaceStyle::Cube},
                 std::pair{"page", WorkspaceStyle::Page},
                 std::pair{"lava", WorkspaceStyle::Lava}})
            checked += every_change(
                name, "plugin:hyprimate:workspace:", roots, [&](const std::string &label) {
                    return check_workspace(name, style, values, roots, label);
                });
        auto config = readConfig(values);
        check(std::ranges::none_of(prepare_effects(registered_effects(config, {}), roots),
                  [](const auto &effect) { return effect.enabled || effect.package; }),
            "no effect applies until one is selected");
        config.workspace.enabled = true;
        check(!prepare_effects(registered_effects(config, {}), roots)
                  .at(static_cast<std::size_t>(Event::Workspace))
                  .enabled,
            "enabling workspace effects selects none");
        {
            auto custom = config;
            custom.workspace.effect = (roots.shipped / "workspace/effect.json").string();
            custom.workspace.effectDuration = 850;
            custom.workspace.effectParameters = "{}";
            const auto selected = prepare_effects(registered_effects(custom, {}), roots);
            const auto &effect = selected[static_cast<std::size_t>(Event::Workspace)];
            check(effect.error.empty(), effect.error);
            auto request = workspace::prepare_workspace_request(custom.workspace, effect);
            check(request.settings.enabled && request.package,
                "custom workspace package is not enabled");
            check(request.settings.style == WorkspaceStyle::Rotation,
                "custom workspace package does not default to Rotation");
            check(request.path == custom.workspace.effect &&
                      request.settings.effect == custom.workspace.effect,
                "custom workspace package path differs");
            check(request.settings.effectDuration == 850,
                "custom workspace package duration differs");
            check(request.settings.effectParameters == "{}",
                "custom workspace package parameters differ");
            check(request.package == effect.package && request.values == effect.values,
                "custom workspace package preparation differs");
            auto cube = custom.workspace;
            cube.style = WorkspaceStyle::Cube;
            request = workspace::prepare_workspace_request(cube, effect);
            check(request.settings.style == WorkspaceStyle::Cube,
                "custom workspace package does not preserve Cube");
        }
        config.workspace.enabled = false;
        config.style = Style::Liquid;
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
        std::cout << "RegisteredEffectsTests passed: " << checked << " changed settings\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "RegisteredEffectsTests: " << error.what() << '\n';
        return 1;
    }
}
