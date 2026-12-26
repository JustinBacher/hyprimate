#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <format>
#include <ranges>
#include <stdexcept>

#include "BackendParameterValues.hpp"
#include "EffectCatalog.hpp"
#include "PackageJson.hpp"

namespace hyprimate::shader {
    using namespace package_detail;
    namespace {
        constexpr std::array<std::string_view, EFFECT_EVENT_COUNT> EVENT_NAMES{
            "open", "close", "movement", "resize", "workspace"};
        constexpr std::size_t MAX_OPTIONS = 128, MAX_CHOICES = 31, MAX_ROUTES = 16,
                              MAX_BINDINGS = 16;
        constexpr double MAX_DURATION_MS = 60000.0;
        constexpr std::string_view ALL_CHOICES = "all";

        // Host-handled options that any effect may declare.
        constexpr std::array<std::pair<std::string_view, OptionType>, 19> HOST_OPTIONS{
            {{"sprite", OptionType::String},
                {"curve", OptionType::String},
                {"keep_overlays_static", OptionType::Bool},
                {"live_boundary", OptionType::Float},
                {"depth_image", OptionType::String},
                {"depth_enabled", OptionType::Bool},
                {"depth_strength", OptionType::Float},
                {"window_mode", OptionType::Choice},
                {"overlay_mode", OptionType::Choice},
                {"fade", OptionType::Float},
                {"planet_layout", OptionType::Choice},
                {"planet_size", OptionType::Float},
                {"planet_separation", OptionType::Float},
                {"planet_coverage", OptionType::Float},
                {"solar_vertical_spread", OptionType::Float},
                {"solar_background_scale", OptionType::Float},
                {"elevation", OptionType::Float},
                {"rotation_enabled", OptionType::Bool},
                {"rotation_limit", OptionType::Float}}};
        constexpr std::array<std::string_view, 4> WORKSPACE_HOSTS{
            "rotation", "planet_hop", "cube", "lava"};

        constexpr std::size_t index_of(Event event) noexcept {
            return static_cast<std::size_t>(event);
        }
        // Calls visit(event) for every event in the mask.
        template <class F>
        void for_events(EventMask events, F &&visit) {
            for (std::size_t i = 0; i < EFFECT_EVENT_COUNT; ++i)
                if (const auto event = static_cast<Event>(i); events & event_bit(event))
                    visit(event);
        }
        std::string event_list(EventMask events) {
            std::string result;
            for_events(events, [&](Event event) {
                if (!result.empty()) result += ", ";
                result += effect_event_name(event);
            });
            return result;
        }
        Event event_named(std::string_view name) {
            const auto found = std::ranges::find(EVENT_NAMES, name);
            if (found == EVENT_NAMES.end())
                fail("unknown event: " + std::string(name) + "; expected " +
                     event_list((1U << EFFECT_EVENT_COUNT) - 1U));
            return static_cast<Event>(found - EVENT_NAMES.begin());
        }

        constexpr bool numeric(OptionType type) noexcept {
            return type == OptionType::Float || type == OptionType::Int ||
                   (type >= OptionType::Vec2 && type <= OptionType::Vec4);
        }
        constexpr unsigned vector_size(OptionType type) noexcept {
            return 2 + static_cast<unsigned>(type) - static_cast<unsigned>(OptionType::Vec2);
        }

        // Float bounds come from manifests at single precision, so compare there.
        void check_number(double number, const OptionLimits &limits, bool integer) {
            const auto round = [&](double value) {
                return integer ? value : static_cast<double>(static_cast<float>(value));
            };
            const double minimum = round(limits.minimum), maximum = round(limits.maximum);
            require(std::isfinite(number) && std::abs(number) <= std::numeric_limits<float>::max(),
                "must be a finite number");
            if (round(number) >= minimum && round(number) <= maximum) return;
            const auto show = [&](double value) {
                return integer ? std::format("{}", value)
                               : std::format("{}", static_cast<float>(value));
            };
            const auto bounded = [](double value) {
                return std::abs(value) < std::numeric_limits<float>::max();
            };
            if (bounded(minimum) && bounded(maximum))
                fail("must be between " + show(minimum) + " and " + show(maximum));
            fail(number < minimum ? "must be at least " + show(minimum)
                                  : "must be at most " + show(maximum));
        }
        std::int64_t color(const OptionValue &value) {
            constexpr std::int64_t maximum = 0xffffffff;
            if (const auto *integer = std::get_if<std::int64_t>(&value);
                integer && *integer >= 0 && *integer <= maximum)
                return *integer;
            if (const auto *string = std::get_if<std::string>(&value);
                string && string->size() == 10 && string->starts_with("0x")) {
                std::int64_t result = 0;
                const auto *end = string->data() + string->size();
                const auto [rest, error] = std::from_chars(string->data() + 2, end, result, 16);
                if (error == std::errc{} && rest == end && result >= 0) return result;
            }
            fail("must be a color such as 0xff3366cc (alpha, red, green, blue)");
        }
        std::string choice_list(const EffectOption &option) {
            std::string result;
            for (const auto &choice : option.choices) {
                if (!result.empty()) result += ", ";
                result += choice.name;
            }
            return result;
        }
        std::int64_t choice_set(const EffectOption &option, std::string_view names) {
            std::int64_t result = 0;
            for (const auto part : std::views::split(names, ',')) {
                std::string_view name(part.begin(), part.end());
                const auto begin = name.find_first_not_of(" \t");
                name = begin == std::string_view::npos
                           ? std::string_view{}
                           : name.substr(begin, name.find_last_not_of(" \t") - begin + 1);
                if (name == ALL_CHOICES) {
                    result |= (std::int64_t{1} << option.choices.size()) - 1;
                    continue;
                }
                const auto found = std::ranges::find(option.choices, name, &OptionChoice::name);
                require(found != option.choices.end(),
                    "must list " + std::string(ALL_CHOICES) + " or any of " + choice_list(option));
                result |= std::int64_t{1} << (found - option.choices.begin());
            }
            return result;
        }
        // Checks a value and gives it the one representation its type uses:
        // double, int64 (Int, Color, Set bits), bool, choice name or vector.
        OptionValue normalized(
            const EffectOption &option, const OptionValue &value, const OptionLimits &limits) {
            const auto *integer = std::get_if<std::int64_t>(&value);
            const auto *real = std::get_if<double>(&value);
            const auto *string = std::get_if<std::string>(&value);
            switch (option.type) {
                case OptionType::Float: {
                    require(integer || real, "must be a number");
                    const double number = real ? *real : static_cast<double>(*integer);
                    check_number(number, limits, false);
                    return number;
                }
                case OptionType::Int: {
                    const double number = real      ? *real
                                          : integer ? static_cast<double>(*integer)
                                                    : 0.5;
                    require(number == std::trunc(number) &&
                                number >= std::numeric_limits<int>::min() &&
                                number <= std::numeric_limits<int>::max(),
                        "must be a whole number");
                    check_number(number, limits, true);
                    return static_cast<std::int64_t>(number);
                }
                case OptionType::Bool:
                    require(std::holds_alternative<bool>(value), "must be true or false");
                    return value;
                case OptionType::Vec2:
                case OptionType::Vec3:
                case OptionType::Vec4: {
                    const auto *vector = std::get_if<std::vector<double>>(&value);
                    const auto size = vector_size(option.type);
                    require(vector && vector->size() == size,
                        "must be a list of " + std::to_string(size) + " numbers");
                    for (const double number : *vector) check_number(number, limits, false);
                    return value;
                }
                case OptionType::Color:
                    return color(value);
                case OptionType::Choice:
                    require(string &&
                                std::ranges::contains(option.choices, *string, &OptionChoice::name),
                        "must be one of " + choice_list(option));
                    return value;
                case OptionType::Set:
                    require(string != nullptr, "must be a comma-separated list of names");
                    return choice_set(option, *string);
                case OptionType::String:
                    require(string && !string->contains('\0'), "must be text");
                    return value;
            }
            fail("has an unknown type");
        }
        OptionValue user_value(
            const EffectOption &option, const OptionValue &value, const OptionLimits &limits) {
            try {
                return normalized(option, value, limits);
            } catch (const std::runtime_error &error) {
                fail("option \"" + option.name + "\" " + error.what());
            }
        }
        // A global value may be valid for one event and outside another's range.
        OptionLimits global_limits(const EffectOption &option) {
            OptionLimits result;
            std::swap(result.minimum, result.maximum);
            for_events(option.events, [&](Event event) {
                const auto &limits = option.limits[index_of(event)];
                result.minimum = std::min(result.minimum, limits.minimum);
                result.maximum = std::max(result.maximum, limits.maximum);
            });
            return result;
        }
        OptionValue clamped(OptionValue value, const OptionLimits &limits) {
            if (auto *real = std::get_if<double>(&value))
                *real = std::clamp(*real, limits.minimum, limits.maximum);
            else if (auto *vector = std::get_if<std::vector<double>>(&value))
                for (auto &number : *vector)
                    number = std::clamp(number, limits.minimum, limits.maximum);
            return value;
        }
        OptionValue global_value(const EffectOption &source,
            const OptionValue &value,
            const EffectOption &option,
            const OptionLimits &limits) {
            auto result = user_value(source, value, global_limits(source));
            // Only Int bounds an integer; colors and sets share its representation.
            if (option.type == OptionType::Int)
                return static_cast<std::int64_t>(
                    std::clamp(static_cast<double>(std::get<std::int64_t>(result)),
                        std::ceil(limits.minimum),
                        std::floor(limits.maximum)));
            return clamped(std::move(result), limits);
        }
        const OptionValue *find_value(const OptionValues &values, std::string_view name) {
            const auto found = std::ranges::find(values, name, &OptionValues::value_type::first);
            return found == values.end() ? nullptr : &found->second;
        }
        std::optional<OptionValue> resolve_option(const Effect &effect,
            const EffectOption &option,
            Event event,
            const EffectSettings &settings) {
            const auto &limits = option.limits[index_of(event)];
            if (option.scope != OptionScope::Global)
                if (const auto *value = find_value(settings.events[index_of(event)], option.name))
                    return user_value(option, *value, limits);
            if (option.scope != OptionScope::Event)
                if (const auto *value = find_value(settings.global, option.name))
                    return global_value(option, *value, option, limits);
            if (option.fallback) {
                const auto &source = effect.options[*option.fallback];
                if (const auto *value = find_value(settings.global, source.name))
                    return global_value(source, *value, option, limits);
            }
            return limits.initial;
        }
        // The event whose settings supply an option: an explicit source, this event,
        // or the only event that has the option.
        std::optional<Event> source_event(
            const EffectOption &option, Event event, std::optional<Event> from) {
            if (from) return from;
            if (option.events & event_bit(event)) return event;
            if (std::has_single_bit(option.events))
                return static_cast<Event>(std::countr_zero(option.events));
            return std::nullopt;
        }
        bool matches(const Effect &effect,
            const std::vector<OptionCondition> &conditions,
            Event event,
            const EffectSettings &settings) {
            return std::ranges::all_of(conditions, [&](const OptionCondition &condition) {
                const auto &option = effect.options[condition.option];
                const auto value = resolve_option(
                    effect, option, source_event(option, event, {}).value(), settings);
                return value && std::ranges::contains(condition.values, *value);
            });
        }
        void check_names(
            const Effect &effect, const std::optional<Event> event, const OptionValues &values) {
            for (const auto &[name, unused] : values) {
                (void)unused;
                const auto quoted = "option \"" + name + '"';
                const auto option = std::ranges::find(effect.options, name, &EffectOption::name);
                require(option != effect.options.end(), "unknown " + quoted);
                if (!event) {
                    require(option->scope != OptionScope::Event,
                        quoted + " can only be set for " + event_list(option->events));
                    continue;
                }
                require(option->scope != OptionScope::Global,
                    quoted + " can only be set in the global options");
                require(option->events & event_bit(*event),
                    quoted + " is not available for " + std::string(effect_event_name(*event)) +
                        "; it applies to " + event_list(option->events));
            }
        }

        const Parameter *find_parameter(const Package &package, std::string_view name) {
            const auto found = std::ranges::find(package.parameters, name, &Parameter::name);
            return found == package.parameters.end() ? nullptr : &*found;
        }
        bool convertible(const EffectOption &option, const OptionBinding &binding, ValueType type) {
            if (binding.unset) return type == ValueType::Bool;
            if (binding.component)
                return (option.type == OptionType::Float || option.type == OptionType::Int) &&
                       type >= ValueType::Vec2 && *binding.component < components(type);
            switch (option.type) {
                case OptionType::Float:
                    return type == ValueType::Float;
                case OptionType::Int:
                    return type == ValueType::Int || type == ValueType::Float;
                case OptionType::Bool:
                case OptionType::Choice:
                    return type == ValueType::Bool || type == ValueType::Int;
                case OptionType::Vec2:
                    return type == ValueType::Vec2;
                case OptionType::Vec3:
                    return type == ValueType::Vec3;
                case OptionType::Vec4:
                case OptionType::Color:
                    return type == ValueType::Vec4;
                case OptionType::Set:
                    return type == ValueType::Int;
                case OptionType::String:
                    return false;
            }
            return false;
        }
        double as_number(const OptionValue &value) {
            const auto *real = std::get_if<double>(&value);
            return real ? *real : static_cast<double>(std::get<std::int64_t>(value));
        }
        // The value is normalized and the binding was checked with convertible().
        void assign(const EffectOption &option,
            const OptionBinding &binding,
            const std::optional<OptionValue> &value,
            Value &target) {
            if (binding.unset) {
                target.integer = value ? 0 : 1;
                return;
            }
            if (!value) return;
            if (binding.component) {
                target.numbers[*binding.component] = static_cast<float>(as_number(*value));
                return;
            }
            switch (option.type) {
                case OptionType::Float:
                    target = backend::real_value(std::get<double>(*value));
                    return;
                case OptionType::Int:
                case OptionType::Set:
                    if (target.type == ValueType::Float)
                        target = backend::real_value(as_number(*value));
                    else
                        target.integer = static_cast<int>(std::get<std::int64_t>(*value));
                    return;
                case OptionType::Bool:
                    target.integer = std::get<bool>(*value) ? 1 : 0;
                    return;
                case OptionType::Choice: {
                    const auto choice = std::ranges::find(
                        option.choices, std::get<std::string>(*value), &OptionChoice::name);
                    if (choice->code)
                        target.integer =
                            target.type == ValueType::Bool ? *choice->code != 0 : *choice->code;
                    return;
                }
                case OptionType::Color:
                    target = backend::color_value(
                        static_cast<std::uint32_t>(std::get<std::int64_t>(*value)));
                    return;
                case OptionType::Vec2:
                case OptionType::Vec3:
                case OptionType::Vec4:
                    std::ranges::transform(std::get<std::vector<double>>(*value),
                        target.numbers.begin(),
                        [](double number) { return static_cast<float>(number); });
                    return;
                case OptionType::String:
                    return;
            }
        }

        std::size_t add_manifest(Effect &effect, const std::string &file) {
            const auto found = std::ranges::find(effect.manifests, file, &EffectManifest::file);
            if (found != effect.manifests.end())
                return static_cast<std::size_t>(found - effect.manifests.begin());
            const std::filesystem::path name(file);
            require(name.is_relative() &&
                        std::ranges::none_of(name, [](const auto &part) { return part == ".."; }) &&
                        name.filename() != EFFECT_CONFIG_FILE,
                "a manifest must be a file in the effect directory: " + file);
            std::error_code error;
            const auto path = std::filesystem::canonical(effect.directory / name, error);
            require(!error, "cannot open manifest: " + file);
            const auto inside = path.lexically_relative(effect.directory);
            require(!inside.empty() && *inside.begin() != "..",
                "manifest is outside the effect directory: " + file);
            auto package = load_package(path.string());
            if (!package) fail(package.error());
            effect.manifests.push_back({file, std::move(*package)});
            return effect.manifests.size() - 1;
        }

        // Without config.json, every manifest parameter is an option of the same name.
        void describe_manifest(Effect &effect, const std::string &file) {
            add_manifest(effect, file);
            const auto &package = effect.manifests.front().package;
            EventMask events = 0;
            for (const auto event : package.events) {
                if (event == Event::Wallpaper || (events & event_bit(event))) continue;
                events |= event_bit(event);
                effect.routes[index_of(event)].push_back({{}, 0});
            }
            require(events != 0, "declares no window or workspace event");
            for (const auto &parameter : package.parameters) {
                EffectOption option{.name = parameter.name, .events = events};
                switch (parameter.initial.type) {
                    case ValueType::Float:
                        option.type = OptionType::Float;
                        break;
                    case ValueType::Int:
                        option.type = OptionType::Int;
                        break;
                    case ValueType::Bool:
                        option.type = OptionType::Bool;
                        break;
                    case ValueType::Vec2:
                        option.type = OptionType::Vec2;
                        break;
                    case ValueType::Vec3:
                        option.type = OptionType::Vec3;
                        break;
                    case ValueType::Vec4:
                        option.type = OptionType::Vec4;
                        break;
                }
                option.limits.fill({{}, parameter.minimum, parameter.maximum});
                option.bindings.push_back({.parameter = parameter.name, .events = events});
                effect.options.push_back(std::move(option));
            }
            // The host runs a fixed-timing manifest for a set time, so that time is an option.
            auto timed = events;
            if (package.window_timing == WindowTiming::Natural) timed = 0;
            if (package.workspace_capture.timing == WorkspaceCaptureTiming::Native)
                timed &= static_cast<EventMask>(~event_bit(Event::Workspace));
            if (timed == 0 || find_parameter(package, "duration")) return;
            EffectOption duration{.name = "duration", .events = timed, .duration = true};
            for_events(timed, [&](Event event) {
                const bool motion = event == Event::Move || event == Event::Resize;
                duration.limits[index_of(event)] = {motion ? 350.0 : 600.0, 0.0, MAX_DURATION_MS};
            });
            effect.options.push_back(std::move(duration));
        }

        EventMask read_events(const Json &json) {
            array(json, EFFECT_EVENT_COUNT);
            EventMask result = 0;
            for (std::size_t i = 0; i < json.size(); ++i) {
                const IndexGuard guard(i);
                const auto bit = event_bit(event_named(text(json[i])));
                require_json(!(result & bit), "duplicate event");
                result |= bit;
            }
            require_json(result != 0, "expected at least one event");
            return result;
        }
        OptionValue read_value(const Json &json) {
            if (json.is_boolean()) return json.get<bool>();
            if (json.is_number_integer()) {
                require_json(
                    !json.is_number_unsigned() ||
                        json.get<std::uint64_t>() <=
                            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()),
                    "integer overflow");
                return json.get<std::int64_t>();
            }
            if (json.is_number()) return json.get<double>();
            if (json.is_string()) return json.get<std::string>();
            require_json(json.is_array() && json.size() <= 4,
                "expected a number, boolean, string or list of numbers");
            std::vector<double> numbers;
            for (std::size_t i = 0; i < json.size(); ++i)
                numbers.push_back(element(json, i, [](const Json &item) {
                    require_json(item.is_number(), "expected a number");
                    return item.get<double>();
                }));
            return numbers;
        }
        void read_limits(const Json &json, OptionType type, OptionLimits &limits) {
            require_json(numeric(type) || (!json.contains("min") && !json.contains("max")),
                "only number and vector options accept a range");
            const auto bound = [](const Json &item) {
                require_json(item.is_number(), "expected a number");
                return item.get<double>();
            };
            if (json.contains("min")) limits.minimum = field(json, "min", bound);
            if (json.contains("max")) limits.maximum = field(json, "max", bound);
            if (json.contains("default"))
                limits.initial =
                    field(json, "default", [](const Json &item) -> std::optional<OptionValue> {
                        if (item.is_null()) return std::nullopt;
                        return read_value(item);
                    });
        }
        std::vector<OptionChoice> read_choices(const Json &json, bool set) {
            std::vector<OptionChoice> result;
            const auto add = [&](std::string name, std::optional<int> code) {
                require_json(name.find_first_of(", \t") == std::string::npos &&
                                 (!set || name != ALL_CHOICES),
                    "invalid choice name");
                require_json(
                    !std::ranges::contains(result, name, &OptionChoice::name), "duplicate choice");
                result.push_back({std::move(name), code});
            };
            if (json.is_object() && !set) {
                for (const auto &[name, code] : json.items()) {
                    const PathGuard guard(name);
                    require_json(code.is_null() || code.is_number_integer(),
                        "expected a whole number or null");
                    add(name, code.is_null() ? std::nullopt : std::optional{code.get<int>()});
                }
            } else {
                array(json, MAX_CHOICES);
                for (std::size_t i = 0; i < json.size(); ++i) {
                    const IndexGuard guard(i);
                    add(text(json[i]), static_cast<int>(i));
                }
            }
            require_json(!result.empty() && result.size() <= MAX_CHOICES, "invalid choices");
            return result;
        }
        void check_option_name(std::string_view name) {
            const auto valid = [](std::string_view part) {
                return !part.empty() && std::ranges::all_of(part, [](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
                });
            };
            for (const auto part : std::views::split(name, '.'))
                require_json(valid(std::string_view(part.begin(), part.end())),
                    "option names use lowercase letters, digits and _, with dots between groups");
        }
        // Everything that does not depend on manifests or on other options.
        EffectOption read_option(const std::string &name, const Json &json, EventMask supported) {
            check_option_name(name);
            fields(json,
                {"type",
                    "scope",
                    "events",
                    "default",
                    "min",
                    "max",
                    "choices",
                    "per_event",
                    "duration",
                    "fallback",
                    "host",
                    "bind"});
            EffectOption option{.name = name, .events = supported};
            option.type = field(json, "type", [](const Json &item) {
                return choice<OptionType>(item,
                    {{"float", OptionType::Float},
                        {"int", OptionType::Int},
                        {"bool", OptionType::Bool},
                        {"vec2", OptionType::Vec2},
                        {"vec3", OptionType::Vec3},
                        {"vec4", OptionType::Vec4},
                        {"color", OptionType::Color},
                        {"choice", OptionType::Choice},
                        {"set", OptionType::Set},
                        {"string", OptionType::String}});
            });
            if (json.contains("scope"))
                option.scope = field(json, "scope", [](const Json &item) {
                    return choice<OptionScope>(item,
                        {{"any", OptionScope::Any},
                            {"global", OptionScope::Global},
                            {"event", OptionScope::Event}});
                });
            if (json.contains("events")) {
                option.events = field(json, "events", read_events);
                require_json(!(option.events & ~supported),
                    "option lists an event the effect does not support");
            }
            const bool named = option.type == OptionType::Choice || option.type == OptionType::Set;
            require_json(named == json.contains("choices"),
                "choice and set options, and no others, need choices");
            if (named)
                option.choices = field(json, "choices", [&](const Json &item) {
                    return read_choices(item, option.type == OptionType::Set);
                });
            if (json.contains("duration")) option.duration = field(json, "duration", boolean);
            require_json(!option.duration || option.type == OptionType::Float,
                "a duration must be a float option");
            if (json.contains("host")) {
                option.host = field(json, "host", text);
                const auto known = std::ranges::find(
                    HOST_OPTIONS, option.host, &std::pair<std::string_view, OptionType>::first);
                require_json(known != HOST_OPTIONS.end() && known->second == option.type,
                    "unknown host option, or the wrong type for it: " + option.host);
            }

            OptionLimits shared;
            if (option.duration) {
                shared.minimum = 0.0;
                shared.maximum = MAX_DURATION_MS;
            }
            read_limits(json, option.type, shared);
            option.limits.fill(shared);
            if (json.contains("per_event")) {
                const PathGuard guard("per_event");
                const auto &overrides = json.at("per_event");
                require_json(overrides.is_object(), "expected an object");
                for (const auto &[event_name, limits] : overrides.items()) {
                    const PathGuard event_guard(event_name);
                    const auto event = event_named(event_name);
                    require_json(option.events & event_bit(event),
                        "the option is not available for this event");
                    fields(limits, {"default", "min", "max"});
                    read_limits(limits, option.type, option.limits[index_of(event)]);
                }
            }
            return option;
        }

        std::size_t option_named(const Effect &effect, std::string_view name) {
            const auto found = std::ranges::find(effect.options, name, &EffectOption::name);
            if (found == effect.options.end()) fail("unknown option: " + std::string(name));
            return static_cast<std::size_t>(found - effect.options.begin());
        }
        std::vector<OptionCondition> read_conditions(
            const Effect &effect, const Json &json, EventMask events, std::vector<bool> &used) {
            require_json(json.is_object() && !json.empty(), "expected an object of option values");
            std::vector<OptionCondition> result;
            for (const auto &[name, expected] : json.items()) {
                const PathGuard guard(name);
                OptionCondition condition{.option = option_named(effect, name), .values = {}};
                const auto &option = effect.options[condition.option];
                require_json(option.type == OptionType::Bool || option.type == OptionType::Int ||
                                 option.type == OptionType::Choice,
                    "conditions need a bool, int or choice option");
                for_events(events, [&](Event event) {
                    const auto source = source_event(option, event, {});
                    require_json(source && option.limits[index_of(*source)].initial,
                        "conditions need an option with a default for each event");
                });
                const auto add = [&](const Json &item) {
                    condition.values.push_back(normalized(option, read_value(item), {}));
                };
                if (expected.is_array()) {
                    array(expected, MAX_CHOICES);
                    for (const auto &item : expected) add(item);
                } else
                    add(expected);
                require_json(!condition.values.empty(), "expected at least one value");
                used[condition.option] = true;
                result.push_back(std::move(condition));
            }
            return result;
        }
        void read_routes(Effect &effect, const Json &events, std::vector<bool> &used) {
            const PathGuard events_guard("events");
            for (const auto &[name, json] : events.items()) {
                const PathGuard guard(name);
                const auto event = event_named(name);
                auto &routes = effect.routes[index_of(event)];
                if (json.is_string())
                    routes.push_back({{}, add_manifest(effect, text(json))});
                else {
                    array(json, MAX_ROUTES);
                    for (std::size_t i = 0; i < json.size(); ++i) {
                        const IndexGuard route_guard(i);
                        fields(json[i], {"when", "manifest", "translation_only"});
                        EffectRoute route;
                        if (json[i].contains("when"))
                            route.when = field(json[i], "when", [&](const Json &item) {
                                return read_conditions(effect, item, event_bit(event), used);
                            });
                        require_json(route.when.empty() == (i + 1 == json.size()),
                            "every route but the last needs a condition, and the last has none");
                        route.manifest = field(json[i],
                            "manifest",
                            [&](const Json &item) -> std::optional<std::size_t> {
                                if (item.is_null()) return std::nullopt;
                                return add_manifest(effect, text(item));
                            });
                        if (json[i].contains("translation_only"))
                            route.translation_only = field(json[i], "translation_only", boolean);
                        require_json(
                            !route.translation_only || (event == Event::Resize && route.manifest),
                            "only a resize manifest can be translation_only");
                        routes.push_back(std::move(route));
                    }
                    require_json(!routes.empty(), "expected at least one route");
                }
                for (const auto &route : routes) {
                    if (!route.manifest) continue;
                    const auto &manifest = effect.manifests[*route.manifest];
                    require_json(
                        manifest.package.supports(route.translation_only ? Event::Move : event),
                        "manifest does not declare this event: " + manifest.file);
                    require_json(!route.translation_only ||
                                     manifest.package.window_timing == WindowTiming::Natural,
                        "a translation_only manifest needs natural timing: " + manifest.file);
                }
            }
        }
        // Calls visit(event, parameter) wherever a routed manifest declares the parameter.
        template <class F>
        bool visit_parameters(
            const Effect &effect, std::string_view name, EventMask events, F &&visit) {
            bool found = false;
            for_events(events, [&](Event event) {
                for (const auto &route : effect.routes[index_of(event)]) {
                    if (!route.manifest) continue;
                    const auto *parameter =
                        find_parameter(effect.manifests[*route.manifest].package, name);
                    if (!parameter) continue;
                    found = true;
                    visit(event, *parameter);
                }
            });
            return found;
        }
        void add_binding(const Effect &effect, EffectOption &option, OptionBinding binding) {
            const bool found = visit_parameters(effect,
                binding.parameter,
                binding.events,
                [&](Event event, const Parameter &parameter) {
                    const auto source = source_event(option, event, binding.from);
                    require_json(source.has_value(),
                        "set \"from\" to choose which event's value to use for " +
                            std::string(effect_event_name(event)));
                    require_json(convertible(option, binding, parameter.initial.type),
                        "the option's type does not fit parameter " + parameter.name);
                    if (!numeric(option.type) || binding.component || binding.unset) return;
                    auto &limits = option.limits[index_of(*source)];
                    limits.minimum = std::max(limits.minimum, parameter.minimum);
                    limits.maximum = std::min(limits.maximum, parameter.maximum);
                });
            if (!found)
                fail("no manifest for these events declares parameter " + binding.parameter);
            option.bindings.push_back(std::move(binding));
        }
        void read_binding(
            Effect &effect, EffectOption &option, const Json &json, std::vector<bool> &used) {
            if (json.is_string()) {
                add_binding(effect, option, {.parameter = text(json), .events = option.events});
                return;
            }
            fields(json, {"parameter", "events", "from", "component", "unset", "when"});
            OptionBinding binding{
                .parameter = field(json, "parameter", text), .events = option.events};
            if (json.contains("events")) binding.events = field(json, "events", read_events);
            if (json.contains("from")) {
                binding.from =
                    field(json, "from", [](const Json &item) { return event_named(text(item)); });
                require_json(option.events & event_bit(*binding.from),
                    "the option is not available for the \"from\" event");
            }
            if (json.contains("component"))
                binding.component = static_cast<unsigned>(
                    field(json, "component", [](const Json &item) { return natural(item, 0, 3); }));
            if (json.contains("unset")) binding.unset = field(json, "unset", boolean);
            if (json.contains("when"))
                binding.when = field(json, "when", [&](const Json &item) {
                    return read_conditions(effect, item, binding.events, used);
                });
            add_binding(effect, option, std::move(binding));
        }
        void read_links(
            Effect &effect, EffectOption &option, const Json &json, std::vector<bool> &used) {
            if (json.contains("fallback"))
                option.fallback = field(json, "fallback", [&](const Json &item) {
                    const auto index = option_named(effect, text(item));
                    const auto &source = effect.options[index];
                    require_json(&source != &option && source.type == option.type &&
                                     source.choices.size() == option.choices.size() &&
                                     source.scope != OptionScope::Event,
                        "a fallback must be another option of the same type that can be set "
                        "globally");
                    used[index] = true;
                    return index;
                });
            if (json.contains("bind")) {
                const PathGuard guard("bind");
                const auto &bind = json.at("bind");
                if (!bind.is_array()) {
                    read_binding(effect, option, bind, used);
                    return;
                }
                array(bind, MAX_BINDINGS);
                for (std::size_t i = 0; i < bind.size(); ++i) {
                    const IndexGuard index_guard(i);
                    read_binding(effect, option, bind[i], used);
                }
            } else if (visit_parameters(
                           effect, option.name, option.events, [](Event, const Parameter &) {}))
                add_binding(effect, option, {.parameter = option.name, .events = option.events});
        }
        void finish_option(EffectOption &option) {
            for_events(option.events, [&](Event event) {
                auto &limits = option.limits[index_of(event)];
                require_json(limits.minimum <= limits.maximum,
                    "the range is empty for " + std::string(effect_event_name(event)));
                if (limits.initial) {
                    const PathGuard guard("default");
                    limits.initial = normalized(option, *limits.initial, limits);
                }
            });
        }
        void read_config(Effect &effect, const Json &root) {
            fields(root, {"version", "workspace_host", "events", "options"});
            field(root, "version", [](const Json &item) { return natural(item, 1, 1); });
            EventMask supported = 0;
            field(root, "events", [&](const Json &events) {
                require_json(events.is_object() && !events.empty(),
                    "expected an object with at least one event");
                for (const auto &[name, unused] : events.items()) {
                    (void)unused;
                    supported |= event_bit(event_named(name));
                }
            });
            if (root.contains("workspace_host")) {
                effect.workspace_host = field(root, "workspace_host", text);
                require_json(std::ranges::contains(WORKSPACE_HOSTS, effect.workspace_host) &&
                                 (supported & event_bit(Event::Workspace)),
                    "unknown workspace_host, or no workspace event: " + effect.workspace_host);
            }
            const Json options = root.value("options", Json::object());
            const auto for_options = [&](auto &&visit) {
                const PathGuard options_guard("options");
                for (auto &option : effect.options) {
                    const PathGuard guard(option.name);
                    visit(option);
                }
            };
            {
                const PathGuard options_guard("options");
                require_json(options.is_object() && options.size() <= MAX_OPTIONS,
                    "expected an object with at most " + std::to_string(MAX_OPTIONS) + " options");
                for (const auto &[name, json] : options.items()) {
                    const PathGuard guard(name);
                    effect.options.push_back(read_option(name, json, supported));
                }
            }
            std::vector<bool> used(effect.options.size());
            read_routes(effect, root.at("events"), used);
            for_options([&](EffectOption &option) {
                read_links(effect, option, options.at(option.name), used);
            });
            EventMask timed = 0;
            std::size_t index = 0;
            for_options([&](EffectOption &option) {
                finish_option(option);
                const bool referenced = used[index++];
                require_json(option.duration || !option.bindings.empty() || referenced ||
                                 !option.host.empty(),
                    "the option has no effect; bind it to a manifest parameter");
                for (const auto &other : effect.options)
                    require_json(!other.name.starts_with(option.name + '.'),
                        "the option is also a group containing " + other.name);
                if (!option.duration) return;
                require_json(!(timed & option.events), "an event has two duration options");
                timed |= option.events;
            });
        }
    }  // namespace

    std::string_view effect_event_name(Event event) noexcept {
        return index_of(event) < EVENT_NAMES.size() ? EVENT_NAMES[index_of(event)] : "wallpaper";
    }

    bool Effect::supports(Event event) const noexcept {
        return index_of(event) < routes.size() && !routes[index_of(event)].empty();
    }

    std::expected<Effect, std::string> load_effect(const EffectLocation &location) {
        constexpr auto default_manifest = "effect.json";
        try {
            Effect effect;
            effect.id = location.id;
            effect.directory = location.directory;
            const auto config = location.directory / EFFECT_CONFIG_FILE;
            if (!location.manifest.empty())
                describe_manifest(effect, location.manifest);
            else if (std::filesystem::exists(config))
                read_config(effect, parse(read_manifest(config, 65536)));
            else {
                require(std::filesystem::exists(location.directory / default_manifest),
                    "contains neither " + std::string(EFFECT_CONFIG_FILE) + " nor " +
                        default_manifest);
                describe_manifest(effect, default_manifest);
            }
            return effect;
        } catch (const std::exception &error) {
            return std::unexpected("effect " + location.directory.string() + ": " + error.what());
        }
    }

    std::expected<ResolvedEffect, std::string> resolve_effect_event(
        const Effect &effect, Event event, const EffectSettings &settings) {
        const std::string event_name{effect_event_name(event)};
        try {
            require(effect.supports(event), "the effect does not support this event");
            check_names(effect, std::nullopt, settings.global);
            check_names(effect, event, settings.events[index_of(event)]);
            ResolvedEffect result;
            const auto &routes = effect.routes[index_of(event)];
            const auto route = std::ranges::find_if(routes, [&](const EffectRoute &candidate) {
                return matches(effect, candidate.when, event, settings);
            });
            if (!route->manifest) return result;
            result.manifest = &effect.manifests[*route->manifest];
            result.translation_only = route->translation_only;
            const auto &parameters = result.manifest->package.parameters;
            result.values.reserve(parameters.size());
            for (const auto &parameter : parameters) result.values.push_back(parameter.initial);
            for (const auto &option : effect.options) {
                if (option.duration && (option.events & event_bit(event)))
                    if (const auto value = resolve_option(effect, option, event, settings))
                        result.duration_ms = std::get<double>(*value);
                if (!option.host.empty() && (option.events & event_bit(event)))
                    if (const auto value = resolve_option(effect, option, event, settings))
                        result.host.emplace_back(option.host, *value);
                for (const auto &binding : option.bindings) {
                    if (!(binding.events & event_bit(event))) continue;
                    const auto *parameter =
                        find_parameter(result.manifest->package, binding.parameter);
                    if (!parameter || !matches(effect, binding.when, event, settings)) continue;
                    const auto source = source_event(option, event, binding.from).value();
                    assign(option,
                        binding,
                        resolve_option(effect, option, source, settings),
                        result.values[static_cast<std::size_t>(parameter - parameters.data())]);
                }
            }
            for (std::size_t i = 0; i < parameters.size(); ++i)
                range(parameters[i], result.values[i]);
            return result;
        } catch (const std::exception &error) {
            return std::unexpected(
                "effect \"" + effect.id + "\", " + event_name + ": " + error.what());
        }
    }
}  // namespace hyprimate::shader
