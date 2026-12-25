#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>
#include <unistd.h>

#include "shader/EffectCatalog.hpp"

namespace fs = std::filesystem;
using namespace hyprimate::shader;
using Json = nlohmann::json;

namespace {
    void check(bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    }
    template <class T>
    void rejects(const std::expected<T, std::string> &result,
        std::initializer_list<std::string_view> details) {
        check(!result, "expected an error mentioning " + std::string(*details.begin()));
        for (const auto detail : details)
            check(result.error().contains(detail),
                "\"" + result.error() + "\" should mention \"" + std::string(detail) + "\"");
    }

    struct Fixture {
        fs::path directory;
        Fixture() {
            auto pattern = (fs::temp_directory_path() / "hyprimate-effect-XXXXXX").string();
            check(mkdtemp(pattern.data()) != nullptr, "mkdtemp");
            directory = fs::canonical(pattern);
        }
        ~Fixture() {
            std::error_code error;
            fs::remove_all(directory, error);
        }
        void file(const fs::path &name, const std::string &contents) const {
            fs::create_directories((directory / name).parent_path());
            std::ofstream stream(directory / name, std::ios::binary);
            stream << contents;
            check(bool(stream), "write fixture");
        }
        void manifest(const fs::path &name, const Json &json) const {
            file(name.parent_path() / "simple.frag",
                "layout(location=0) out vec4 color;\n"
                "void main() { color=hypr_sample_source(hypr_uv); }\n");
            file(name, json.dump());
        }
        std::expected<Effect, std::string> load(const std::string &name) const {
            const auto location = resolve_effect((directory / name).string(), {});
            if (!location) return std::unexpected(location.error());
            return load_effect(*location);
        }
    };

    Json parameter(const char *type, Json initial) {
        return {{"type", type}, {"default", std::move(initial)}};
    }
    Json bounded(const char *type, Json initial, double minimum, double maximum) {
        return {
            {"type", type}, {"default", std::move(initial)}, {"min", minimum}, {"max", maximum}};
    }
    Json simple(Json events, Json parameters) {
        return {{"version", 1},
            {"events", std::move(events)},
            {"fragment", "simple.frag"},
            {"parameters", std::move(parameters)}};
    }

    const Value &value(const ResolvedEffect &resolved, std::string_view name) {
        const auto &parameters = resolved.manifest->package.parameters;
        for (std::size_t i = 0; i < parameters.size(); ++i)
            if (parameters[i].name == name) return resolved.values[i];
        throw std::runtime_error("no parameter " + std::string(name));
    }
    float real(const std::expected<ResolvedEffect, std::string> &resolved, std::string_view name) {
        if (!resolved) throw std::runtime_error(resolved.error());
        return value(*resolved, name).numbers[0];
    }
    int integer(const std::expected<ResolvedEffect, std::string> &resolved, std::string_view name) {
        if (!resolved) throw std::runtime_error(resolved.error());
        return value(*resolved, name).integer;
    }
    OptionValues &event_options(EffectSettings &settings, Event event) {
        return settings.events[static_cast<std::size_t>(event)];
    }

    void lookup() {
        const Fixture fixture;
        const EffectRoots roots{fixture.directory / "shipped", fixture.directory / "user"};
        fs::create_directories(roots.shipped / "paper");
        const auto shipped = resolve_effect("paper", roots);
        check(shipped && *shipped == EffectLocation{"paper", roots.shipped / "paper", {}},
            "a missing user directory still finds shipped effects");

        fs::create_directories(roots.user / "my_ripple-2");
        const auto user = resolve_effect("my_ripple-2", roots);
        check(user && user->directory == roots.user / "my_ripple-2", "user effect by name");
        rejects(resolve_effect("missing", roots),
            {"missing", roots.shipped.string(), roots.user.string()});
        fs::create_directories(roots.user / "paper");
        rejects(resolve_effect("paper", roots),
            {"exists in both", roots.shipped.string(), roots.user.string()});
        check(bool(resolve_effect((roots.user / "paper").string(), roots)),
            "a path is unaffected by a duplicate name");
        const auto same = resolve_effect("paper", {roots.shipped, roots.shipped});
        check(bool(same), "one directory used for both roots is not a duplicate");

        fs::create_directories(fixture.directory / "checkout");
        fs::create_directory_symlink(fixture.directory / "checkout", roots.user / "linked");
        const auto linked = resolve_effect("linked", roots);
        check(linked && linked->directory == fixture.directory / "checkout",
            "users may link an effect from a checkout");
        fs::create_directory_symlink(fixture.directory / "checkout", roots.shipped / "escape");
        check(!resolve_effect("escape", roots), "shipped effects stay inside their directory");

        for (const auto *invalid :
            {"", "./paper", "../paper", "paper/effect", "Paper", "bundled:paper"})
            rejects(resolve_effect(invalid, roots), {"not a valid name"});

        fixture.file("checkout/effect.json", "{}");
        fixture.file("checkout/config.json", "{}");
        const auto manifest =
            resolve_effect((fixture.directory / "checkout/effect.json").string(), roots);
        check(manifest && manifest->manifest == "effect.json" &&
                  manifest->directory == fixture.directory / "checkout" &&
                  manifest->id == manifest->directory.string(),
            "a manifest path names its file and directory");
        rejects(resolve_effect((fixture.directory / "checkout/config.json").string(), roots),
            {"select the directory"});
        check(!resolve_effect((fixture.directory / "absent").string(), roots), "missing path");

        check(setenv("HOME", fixture.directory.c_str(), 1) == 0, "set HOME");
        const auto home = resolve_effect("~/checkout", roots);
        check(home && home->directory == fixture.directory / "checkout", "~/ expansion");
        check(unsetenv("XDG_DATA_HOME") == 0, "unset XDG_DATA_HOME");
        const auto fallback = fixture.directory / ".local/share/hyprimate/shaders";
        check(effect_roots().user == fallback, "default user directory");
        check(setenv("XDG_DATA_HOME", "relative", 1) == 0, "set XDG_DATA_HOME");
        check(effect_roots().user == fallback, "a relative XDG_DATA_HOME is ignored");
        check(setenv("XDG_DATA_HOME", "/data", 1) == 0, "set XDG_DATA_HOME");
        check(effect_roots().user == "/data/hyprimate/shaders", "XDG user directory");
    }

    void without_config() {
        const Fixture fixture;
        fixture.manifest("ripple/effect.json",
            simple({"close", "move"},
                {{"tint", bounded("vec3", {0.1, 0.2, 0.3}, 0, 1)},
                    {"count", bounded("int", 3, 1, 8)},
                    {"soft", parameter("bool", false)}}));
        const auto effect = fixture.load("ripple");
        if (!effect) throw std::runtime_error(effect.error());
        check(effect->supports(Event::Close) && effect->supports(Event::Move) &&
                  !effect->supports(Event::Open) && !effect->supports(Event::Workspace),
            "events come from the manifest");
        EffectSettings settings;
        settings.global = {{"tint", std::vector{0.25, 0.5, 0.75}}, {"soft", true}};
        event_options(settings, Event::Close) = {
            {"count", std::int64_t{5}}, {"duration", std::int64_t{450}}};
        const auto close = resolve_effect_event(*effect, Event::Close, settings);
        check(integer(close, "count") == 5 && integer(close, "soft") == 1 &&
                  value(*close, "tint").numbers == std::array<float, 4>{0.25F, 0.5F, 0.75F, 0},
            "global and event values reach the manifest");
        check(close->duration_ms == 450.0, "fixed timing exposes a duration");
        const auto move = resolve_effect_event(*effect, Event::Move, settings);
        check(integer(move, "count") == 3 && move->duration_ms == 350.0,
            "another event keeps the defaults");

        rejects(resolve_effect_event(*effect, Event::Open, settings), {"open", "does not support"});
        const auto reject = [&](OptionValue bad, const char *name, std::string_view detail) {
            EffectSettings invalid;
            invalid.global = {{name, std::move(bad)}};
            rejects(resolve_effect_event(*effect, Event::Close, invalid), {"close", name, detail});
        };
        reject(std::int64_t{9}, "count", "between 1 and 8");
        reject(2.5, "count", "whole number");
        reject(std::vector{0.1, 0.2}, "tint", "list of 3 numbers");
        reject(std::vector{0.1, 0.2, 1.5}, "tint", "between 0 and 1");
        reject(std::string("yes"), "soft", "true or false");
        reject(1.0, "colour", "unknown option");
        reject(-1.0, "duration", "between 0 and 60000");

        fixture.manifest("wall/effect.json", simple({"wallpaper"}, Json::object()));
        rejects(fixture.load("wall"), {"no window or workspace event"});
        fs::create_directories(fixture.directory / "empty");
        rejects(fixture.load("empty"), {"config.json", "effect.json"});
    }

    void natural_timing() {
        const Fixture fixture;
        fixture.manifest("settle/effect.json",
            {{"version", 2},
                {"events", {"move"}},
                {"timing", "natural"},
                {"wasm", {{"path", "simulation.wasm"}, {"abi", 1}}},
                {"buffers", {{"geometry", {{"bytes", 48}}}}},
                {"window_lifecycle", {{"version", 1}}},
                {"passes",
                    Json::array(
                        {{{"name", "first"}, {"phase", "initialize"}, {"cpu", "initialize"}},
                            {{"name", "second"}, {"phase", "update"}, {"cpu", "observe"}},
                            {{"name", "third"},
                                {"phase", "update"},
                                {"cpu", "project"},
                                {"outputs", Json::array({"geometry"})}},
                            {{"name", "draw"},
                                {"phase", "render"},
                                {"fragment", "simple.frag"},
                                {"outputs", Json::array({"output"})}}})}});
        fixture.file("settle/simulation.wasm", std::string("\0asm\1\0\0\0", 8));
        const auto effect = fixture.load("settle");
        if (!effect) throw std::runtime_error(effect.error());
        const auto plain = resolve_effect_event(*effect, Event::Move, {});
        check(plain && !plain->duration_ms, "a movement that settles needs no duration");
        EffectSettings settings;
        event_options(settings, Event::Move) = {{"duration", 200.0}};
        rejects(resolve_effect_event(*effect, Event::Move, settings),
            {"movement", "unknown option \"duration\""});
    }

    // One effect with separate manifests, modelled on what the shipped effects need.
    struct Described {
        Fixture fixture;
        Json config;
        Described() {
            fixture.manifest("sheet/transition.json",
                simple({"open", "close"},
                    {{"open_strength", bounded("float", 0.5, 0, 2)},
                        {"close_strength", bounded("float", 0.5, 0, 1)},
                        {"sheet_stiffness", bounded("float", 0.7, 0, 1)},
                        {"tint", parameter("vec4", {0, 0, 0, 0})},
                        {"edge", bounded("int", 9, 0, 9)},
                        {"sides", bounded("int", 0, 0, 15)},
                        {"light", parameter("vec3", {1, 2, 3})},
                        {"natural", parameter("bool", false)},
                        {"zoom", bounded("float", 0, 0, 1)},
                        {"drag", bounded("float", 0, 0, 1)}}));
            fixture.manifest("sheet/second.json",
                simple({"open", "close"}, {{"open_strength", bounded("float", 0.5, 0, 2)}}));
            fixture.manifest("sheet/motion.json",
                simple({"move"},
                    {{"stiffness", bounded("float", 0.75, 0, 1)},
                        {"drag", bounded("float", 0, 0, 1)}}));
            const Json real = {{"type", "float"}};
            config = {{"version", 1},
                {"events",
                    {{"open",
                         Json::array({{{"when", {{"version", 2}}}, {"manifest", "second.json"}},
                             {{"when", {{"mode", {"off", "hidden"}}}}, {"manifest", nullptr}},
                             {{"manifest", "transition.json"}}})},
                        {"close", "transition.json"},
                        {"movement", "motion.json"}}},
                {"options",
                    {{"version",
                         {{"type", "int"},
                             {"scope", "global"},
                             {"default", 1},
                             {"min", 1},
                             {"max", 2}}},
                        {"mode",
                            {{"type", "choice"},
                                {"choices", {"on", "off", "hidden"}},
                                {"events", {"open"}},
                                {"default", "on"}}},
                        {"duration",
                            {{"type", "float"},
                                {"duration", true},
                                {"events", {"open", "close"}},
                                {"per_event",
                                    {{"open", {{"default", 600}}},
                                        {"close", {{"default", nullptr}, {"max", 1000}}}}},
                                {"bind", {{"parameter", "natural"}, {"unset", true}}}}},
                        {"strength",
                            {{"type", "float"},
                                {"events", {"open", "close"}},
                                {"per_event",
                                    {{"open", {{"default", 0.6}}}, {"close", {{"default", 0.4}}}}},
                                {"bind",
                                    Json::array(
                                        {{{"parameter", "open_strength"}, {"events", {"open"}}},
                                            {{"parameter", "close_strength"},
                                                {"events", {"close"}}}})}}},
                        {"stiffness",
                            {{"type", "float"}, {"scope", "global"}, {"events", {"movement"}}}},
                        {"sheet_stiffness",
                            {{"type", "float"},
                                {"events", {"open", "close"}},
                                {"default", 0.72},
                                {"fallback", "stiffness"}}},
                        {"fire.color",
                            {{"type", "color"},
                                {"scope", "event"},
                                {"events", {"close"}},
                                {"default", "0xff000000"},
                                {"bind", "tint"}}},
                        {"edge",
                            {{"type", "choice"},
                                {"events", {"open", "close"}},
                                {"choices", {{"top", 0}, {"left", 2}, {"adaptive", nullptr}}},
                                {"default", "top"}}},
                        {"sides",
                            {{"type", "set"},
                                {"events", {"open", "close"}},
                                {"choices", {"top", "bottom", "left", "right"}},
                                {"default", "all"}}},
                        {"light_y",
                            {{"type", "float"},
                                {"events", {"close"}},
                                {"bind", {{"parameter", "light"}, {"component", 1}}}}},
                        {"solid.zoom",
                            {{"type", "float"},
                                {"events", {"open"}},
                                {"default", 0.25},
                                {"bind", {{"parameter", "zoom"}, {"when", {{"mode", "on"}}}}}}},
                        {"sheet_name",
                            {{"type", "string"},
                                {"events", {"close"}},
                                {"default", "plain"},
                                {"host", "sprite"}}},
                        // One instance keeps this movement setting from open to close.
                        {"drag",
                            {{"type", "float"},
                                {"scope", "event"},
                                {"events", {"movement"}},
                                {"default", 0.3},
                                {"bind",
                                    {{"parameter", "drag"},
                                        {"events", {"open", "close", "movement"}}}}}}}}};
        }
        std::expected<Effect, std::string> load() const {
            fixture.file("sheet/config.json", config.dump());
            return fixture.load("sheet");
        }
    };

    void described_options() {
        const Described described;
        const auto effect = described.load();
        if (!effect) throw std::runtime_error(effect.error());
        const auto resolve = [&](Event event, const EffectSettings &settings) {
            return resolve_effect_event(*effect, event, settings);
        };

        const auto open = resolve(Event::Open, {});
        const auto close = resolve(Event::Close, {});
        check(real(open, "open_strength") == 0.6F && real(close, "close_strength") == 0.4F,
            "defaults differ by event");
        check(open->duration_ms == 600.0 && integer(open, "natural") == 0 && !close->duration_ms &&
                  integer(close, "natural") == 1,
            "a duration without a default leaves natural timing");
        check(integer(open, "edge") == 0 && integer(open, "sides") == 15 &&
                  real(open, "zoom") == 0.25F && real(open, "drag") == 0.3F &&
                  real(close, "drag") == 0.3F,
            "choices, sets, conditions and movement settings bind to parameters");
        check(value(*close, "tint").numbers == std::array<float, 4>{0, 0, 0, 1} &&
                  value(*open, "tint").numbers == std::array<float, 4>{},
            "an event-only default does not leak into another event");

        EffectSettings settings;
        settings.global = {{"strength", 1.5}, {"stiffness", 0.2}, {"duration", 5000.0}};
        check(real(resolve(Event::Open, settings), "open_strength") == 1.5F &&
                  real(resolve(Event::Close, settings), "close_strength") == 1.0F,
            "a global value is limited to each event's range");
        check(resolve(Event::Close, settings)->duration_ms == 1000.0, "global duration limit");
        check(real(resolve(Event::Open, settings), "sheet_stiffness") == 0.2F &&
                  real(resolve(Event::Move, settings), "stiffness") == 0.2F,
            "a linked option uses the other global value");
        settings.global.emplace_back("sheet_stiffness", 0.4);
        event_options(settings, Event::Close) = {{"sheet_stiffness", 0.9}, {"strength", 0.1}};
        check(real(resolve(Event::Open, settings), "sheet_stiffness") == 0.4F &&
                  real(resolve(Event::Close, settings), "sheet_stiffness") == 0.9F &&
                  real(resolve(Event::Close, settings), "close_strength") == 0.1F &&
                  real(resolve(Event::Open, settings), "open_strength") == 1.5F,
            "event value, then global value, then linked value");

        settings = {};
        event_options(settings, Event::Close) = {{"fire.color", std::int64_t{0x80ff0000}},
            {"edge", std::string("adaptive")},
            {"sides", std::string("top, right")},
            {"light_y", 7.0}};
        const auto styled = resolve(Event::Close, settings);
        check(value(*styled, "tint").numbers[0] == 1.0F &&
                  value(*styled, "tint").numbers[3] == 128.0F / 255.0F &&
                  integer(styled, "edge") == 9 && integer(styled, "sides") == 0b1001 &&
                  value(*styled, "light").numbers == std::array<float, 4>{1, 7, 3, 0},
            "colors, omitted choices, sets and vector components");

        settings = {};
        settings.global = {{"version", std::int64_t{2}}};
        check(resolve(Event::Open, settings)->manifest->file == "second.json" &&
                  resolve(Event::Close, settings)->manifest->file == "transition.json",
            "an option can choose the manifest");
        settings.global = {{"mode", std::string("hidden")}};
        const auto native = resolve(Event::Open, settings);
        check(native && !native->manifest, "an option can keep the compositor's behavior");

        settings = {};
        check(resolve(Event::Open, settings)->host.empty() &&
                  resolve(Event::Close, settings)->host ==
                      OptionValues{{"sprite", std::string("plain")}},
            "a host option is reported only for its events");

        const auto rejected = [&](Event event, bool global, const char *name, OptionValue bad) {
            EffectSettings invalid;
            (global ? invalid.global : event_options(invalid, event))
                .emplace_back(name, std::move(bad));
            return resolve(event, invalid);
        };
        rejects(rejected(Event::Close, true, "fire.color", std::string("0xffffffff")),
            {"can only be set for close"});
        rejects(rejected(Event::Open, false, "version", std::int64_t{2}), {"global options"});
        rejects(rejected(Event::Move, false, "duration", 100.0),
            {"movement", "not available", "open, close"});
        rejects(rejected(Event::Close, false, "strength", 1.5), {"strength", "between 0 and 1"});
        rejects(rejected(Event::Close, false, "edge", std::string("bottom")),
            {"must be one of", "adaptive"});
        rejects(
            rejected(Event::Close, false, "sides", std::string("top,middle")), {"all or any of"});
        rejects(rejected(Event::Close, false, "fire.color", std::string("red")), {"0xff3366cc"});
    }

    void invalid_configs() {
        const auto rejected = [](std::string_view detail, std::string_view path, auto &&change) {
            Described described;
            change(described.config);
            rejects(described.load(), {detail, path});
        };
        rejected("unsupported field", "at options.edge", [](Json &config) {
            config["options"]["edge"]["defualt"] = "top";
        });
        rejected("unknown event: move", "at events", [](Json &config) {
            config["events"]["move"] = "motion.json";
        });
        rejected("does not declare this event", "at events.resize", [](Json &config) {
            config["events"]["resize"] = "motion.json";
        });
        rejected("last has none", "at events.open", [](Json &config) {
            config["events"]["open"].erase(2);
        });
        rejected("declares parameter missing", "at options.drag.bind", [](Json &config) {
            config["options"]["drag"]["bind"] = "missing";
        });
        rejected("does not fit parameter", "at options.edge.bind", [](Json &config) {
            config["options"]["edge"]["bind"] = "tint";
        });
        rejected("\"from\"", "at options.strength.bind", [](Json &config) {
            config["options"]["strength"]["bind"] = {
                {"parameter", "drag"}, {"events", {"movement"}}};
        });
        rejected("has no effect", "at options.unused", [](Json &config) {
            config["options"]["unused"] = {{"type", "float"}};
        });
        rejected("also a group", "at options.solid", [](Json &config) {
            config["options"]["solid"] = {
                {"type", "float"}, {"bind", "drag"}, {"events", {"movement"}}};
        });
        rejected("must be one of", "at options.edge.default", [](Json &config) {
            config["options"]["edge"]["default"] = "middle";
        });
        rejected("two duration options", "at options.second_time", [](Json &config) {
            config["options"]["second_time"] = {
                {"type", "float"}, {"duration", true}, {"events", {"open"}}};
        });
        rejected("needs a condition", "at events.open", [](Json &config) {
            config["events"]["open"][0].erase("when");
        });
        rejected("must be a file in the effect directory", "at events.close", [](Json &config) {
            config["events"]["close"] = "../sheet/transition.json";
        });

        rejected("unknown host option", "at options.sheet_name", [](Json &config) {
            config["options"]["sheet_name"]["host"] = "teleport";
        });
        rejected("needs natural timing", "at events.resize", [](Json &config) {
            config["events"]["resize"] =
                Json::array({{{"manifest", "motion.json"}, {"translation_only", true}}});
        });
        rejected("only a resize manifest", "at events.movement", [](Json &config) {
            config["events"]["movement"] =
                Json::array({{{"manifest", "motion.json"}, {"translation_only", true}}});
        });

        const Described described;
        described.fixture.manifest("outside/effect.json", simple({"close"}, Json::object()));
        fs::create_symlink(described.fixture.directory / "outside/effect.json",
            described.fixture.directory / "sheet/escape.json");
        auto config = described.config;
        config["events"]["close"] = "escape.json";
        described.fixture.file("sheet/config.json", config.dump());
        rejects(described.fixture.load("sheet"), {"outside the effect directory"});
        const auto direct = described.fixture.load("sheet/motion.json");
        check(direct && direct->supports(Event::Move) && !direct->supports(Event::Open),
            "a manifest path ignores config.json");
    }
}  // namespace

int main() {
    try {
        lookup();
        without_config();
        natural_timing();
        described_options();
        invalid_configs();
        std::cout << "EffectCatalogTests passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "EffectCatalogTests: " << error.what() << '\n';
        return 1;
    }
}
