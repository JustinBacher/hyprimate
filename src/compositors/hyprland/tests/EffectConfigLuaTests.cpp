#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#include <lua.hpp>
#include <nlohmann/json.hpp>
#include <unistd.h>

#include "compositors/hyprland/EffectConfigLua.hpp"
#include "shader/PackageSelection.hpp"

namespace fs = std::filesystem;
using namespace hyprimate::shader;
using Json = nlohmann::json;

namespace {
    void check(bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    }

    // Runs a script the way a user's config would, with configure() reading its table.
    std::expected<EffectConfig, std::string> run(const std::string &script) {
        static std::expected<EffectConfig, std::string> result;
        result = std::unexpected("configure was not called");
        const std::unique_ptr<lua_State, decltype(&lua_close)> state{luaL_newstate(), lua_close};
        luaL_openlibs(state.get());
        lua_pushcfunction(state.get(), [](lua_State *lua) -> int {
            const int top = lua_gettop(lua);
            result = hyprimate::config::read_effect_config(lua);
            check(lua_gettop(lua) == top, "the reader keeps the Lua stack balanced");
            return 0;
        });
        lua_setglobal(state.get(), "configure");
        if (luaL_dostring(state.get(), script.c_str()) != LUA_OK)
            throw std::runtime_error(lua_tostring(state.get(), -1));
        return result;
    }
    void rejects(const std::string &script, std::string_view path, std::string_view detail) {
        const auto result = run(script);
        check(!result, "expected an error for " + script);
        check(result.error().contains(path) && result.error().contains(detail),
            "\"" + result.error() + "\" should mention " + std::string(path) + " and " +
                std::string(detail));
    }

    struct Fixture {
        fs::path directory;
        EffectRoots roots;
        Fixture() {
            auto pattern = (fs::temp_directory_path() / "hyprimate-configure-XXXXXX").string();
            check(mkdtemp(pattern.data()) != nullptr, "mkdtemp");
            directory = fs::canonical(pattern);
            roots = {directory / "shipped", directory / "user"};
        }
        ~Fixture() {
            std::error_code error;
            fs::remove_all(directory, error);
        }
        void effect(const fs::path &name, const Json &events, double strength = 0.5) const {
            fs::create_directories(directory / name);
            std::ofstream(directory / name / "simple.frag")
                << "layout(location=0) out vec4 color;\n"
                   "void main() { color=hypr_sample_source(hypr_uv); }\n";
            const Json manifest = {{"version", 1},
                {"events", events},
                {"fragment", "simple.frag"},
                {"parameters",
                    {{"strength",
                         {{"type", "float"}, {"default", strength}, {"min", 0}, {"max", 1}}},
                        {"tint", {{"type", "vec3"}, {"default", {0, 0, 0}}}}}}};
            std::ofstream(directory / name / "effect.json") << manifest.dump();
        }
    };
    const PreparedEffect &of(const PreparedEffects &effects, Event event) {
        return effects[static_cast<std::size_t>(event)];
    }
    float strength(const PreparedEffects &effects, Event event) {
        const auto &prepared = of(effects, event);
        check(prepared.package != nullptr,
            std::string(effect_event_name(event)) + " has no package: " + prepared.error);
        return prepared.values.at(0).numbers[0];
    }

    void reads_tables() {
        const auto config = run(R"(
            local size, accent = 1.25, { 0.25, 0.5, 1 }
            configure({
                window = {
                    effect = "paper",
                    options = {
                        paper = { size = size, count = 3, fire = { color = 0xff000000 } },
                        ["my-ripple"] = { tint = accent, soft = true, edge = "top" },
                    },
                    during_workspace_switch = true,
                    open = { options = { paper = { size = size * 2 } } },
                    movement = { enabled = false, workspace_movement = false },
                },
                workspace = {
                    enabled = true,
                    effect = "planet_hop",
                    options = {
                        planet_hop = {
                            atmosphere = {
                                enabled = false,
                                intensity = accent[2],
                            },
                            lighting = {
                                direction = { x = -0.25 },
                            },
                        },
                    },
                },
            }))");
        if (!config) throw std::runtime_error(config.error());
        check(config->window.effect == "paper" && !config->window.enabled &&
                  config->during_workspace_switch && !config->workspace_movement &&
                  config->events[2].enabled == false && config->workspace.enabled == true &&
                  config->workspace.effect == "planet_hop",
            "selection and host settings");
        const auto value = [&](const EffectChoice &choice,
                               std::string_view effect,
                               std::string_view name) -> OptionValue {
            for (const auto &[selected, values] : choice.options)
                if (selected == effect)
                    for (const auto &[option, stored] : values)
                        if (option == name) return stored;
            throw std::runtime_error("missing option " + std::string(name));
        };
        check(value(config->window, "paper", "size") == OptionValue{1.25} &&
                  value(config->window, "paper", "count") == OptionValue{std::int64_t{3}} &&
                  value(config->window, "paper", "fire.color") ==
                      OptionValue{std::int64_t{0xff000000}} &&
                  value(config->window, "my-ripple", "soft") == OptionValue{true} &&
                  value(config->window, "my-ripple", "edge") == OptionValue{std::string("top")} &&
                  value(config->window, "my-ripple", "tint") ==
                      OptionValue{std::vector{0.25, 0.5, 1.0}} &&
                  value(config->events[0], "paper", "size") == OptionValue{2.5} &&
                  value(config->workspace, "planet_hop", "atmosphere.enabled") ==
                      OptionValue{false} &&
                  value(config->workspace, "planet_hop", "atmosphere.intensity") ==
                      OptionValue{0.5} &&
                  value(config->workspace, "planet_hop", "lighting.direction.x") ==
                      OptionValue{-0.25},
            "Lua variables keep their types");
        check(bool(run("configure({})")), "an empty table uses the defaults");
    }

    void rejects_mistakes() {
        rejects("configure()", "configure", "one table");
        rejects("configure('paper')", "configure", "must be a table");
        rejects("configure({ wallpaper = {} })", "wallpaper", "expected window or workspace");
        rejects("configure({ window = { style = 'paper' } })", "window.style", "not a setting");
        rejects("configure({ window = { open = { duration = 5 } } })",
            "window.open.duration",
            "not a setting");
        rejects("configure({ window = { effect = 5 } })", "window.effect", "must be a string");
        rejects("configure({ window = { enabled = 1 } })", "window.enabled", "true or false");
        rejects("configure({ window = { options = { 'paper' } } })", "window.options", "names");
        rejects("configure({ window = { options = { paper = { f = print } } } })",
            "window.options.paper.f",
            "must be a number");
        rejects("configure({ window = { options = { paper = { v = { 1, 'x' } } } } })",
            "window.options.paper.v",
            "only numbers");
        rejects("configure({ window = { options = { paper = { v = { 1, x = 2 } } } } })",
            "window.options.paper.v",
            "mixes a list");
        rejects("local t = {}; t.t = t; configure({ window = { options = { paper = t } } })",
            "window.options.paper",
            "too deeply");
    }

    // The same call selects a shipped effect, an installed one and one by path.
    void prepares_effects() {
        const Fixture fixture;
        fixture.effect("shipped/liquid", {"open", "close", "move"});
        fixture.effect("shipped/rotation", {"workspace"});
        fixture.effect("user/my-ripple", {"close", "resize"});
        fixture.effect("dev/draft", {"move"});
        const auto prepare = [&](const std::string &table) {
            const auto config = run("local draft = '" + (fixture.directory / "dev/draft").string() +
                                    "'\nconfigure(" + table + ")");
            if (!config) throw std::runtime_error(config.error());
            return prepare_effects(*config, fixture.roots);
        };

        const auto none = prepare("{ workspace = { enabled = true } }");
        check(std::ranges::none_of(
                  none, [](const auto &effect) { return effect.enabled || effect.package; }),
            "no effect applies until one is selected");
        const auto defaults = prepare("{ window = { effect = 'liquid' } }");
        check(strength(defaults, Event::Open) == 0.5F && !of(defaults, Event::Workspace).enabled,
            "one effect serves every window event and workspace effects start off");
        check(of(defaults, Event::Resize).enabled && !of(defaults, Event::Resize).package &&
                  of(defaults, Event::Resize).error.empty(),
            "an inherited effect leaves an event it lacks to the compositor");

        const auto mixed = prepare(R"({
            window = {
                effect = "liquid",
                options = { liquid = { strength = 0.75 }, ["my-ripple"] = { strength = 0.25 } },
                open = { options = { liquid = { strength = 1, duration = 700 } } },
                close = { effect = "my-ripple", options = { ["my-ripple"] = { duration = 300 } } },
                movement = { effect = draft, options = { [draft] = { strength = 0.125 } } },
                resize = { effect = "liquid" },
            },
            workspace = { enabled = true, effect = "rotation" },
        })");
        check(strength(mixed, Event::Open) == 1.0F && of(mixed, Event::Open).duration_ms == 700 &&
                  strength(mixed, Event::Close) == 0.25F &&
                  of(mixed, Event::Close).duration_ms == 300 &&
                  strength(mixed, Event::Move) == 0.125F &&
                  strength(mixed, Event::Workspace) == 0.5F,
            "every event can use a different effect with its own options");
        check(of(mixed, Event::Close).path == fixture.roots.user / "my-ripple/effect.json" &&
                  of(mixed, Event::Move).path == fixture.directory / "dev/draft/effect.json",
            "effects come from the user directory and a path");
        check(of(mixed, Event::Resize).error.contains("does not support"),
            "naming an effect for an event it lacks is an error");

        const auto broken = prepare(R"({
            window = {
                effect = "liquid",
                options = { liquid = { strength = 0.5 } },
                open = { options = { liquid = { strength = 4 } } },
                close = { effect = "missing" },
            },
        })");
        check(of(broken, Event::Open).error.contains("strength") &&
                  of(broken, Event::Close).error.contains("not found") &&
                  strength(broken, Event::Move) == 0.5F,
            "one event's mistake does not affect the others");

        const auto enabled = prepare(
            "{ window = { effect = 'liquid', enabled = false, close = { enabled = true } } }");
        check(!of(enabled, Event::Open).enabled && of(enabled, Event::Close).enabled &&
                  of(enabled, Event::Close).package && !of(enabled, Event::Move).enabled,
            "one event can opt in while windows are off");

        fixture.effect("shipped/liquid", {"open"}, 0.375);
        const auto reloaded = prepare("{ window = { effect = 'liquid' } }");
        check(strength(reloaded, Event::Open) == 0.375F && strength(defaults, Event::Open) == 0.5F,
            "a reload reads new package data while earlier results keep theirs");
    }
}  // namespace

int main() {
    try {
        reads_tables();
        rejects_mistakes();
        prepares_effects();
        std::cout << "EffectConfigLuaTests passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "EffectConfigLuaTests: " << error.what() << '\n';
        return 1;
    }
}
