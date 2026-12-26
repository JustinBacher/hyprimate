#pragma once

// An effect is one package directory: its manifests plus the options users set.
// config.json describes both; without one, the manifest's parameters are the options.
// Loading reads files, so do it on configuration reload and never while rendering.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "EffectOptions.hpp"
#include "Package.hpp"
#include "PackageSelection.hpp"

namespace hyprimate::shader {
    using EventMask = std::uint8_t;
    constexpr EventMask event_bit(Event event) noexcept {
        return static_cast<EventMask>(1U << static_cast<unsigned>(event));
    }

    enum class OptionType : std::uint8_t {
        Float,
        Int,
        Bool,
        Vec2,
        Vec3,
        Vec4,
        Color,
        Choice,
        Set,
        String
    };
    enum class OptionScope : std::uint8_t { Any, Global, Event };

    struct OptionLimits {
        // Unset leaves the manifest default, or natural timing for a duration.
        std::optional<OptionValue> initial;
        double minimum = -std::numeric_limits<double>::infinity();
        double maximum = std::numeric_limits<double>::infinity();
    };
    struct OptionChoice {
        std::string name;
        // Unset leaves the manifest default in place.
        std::optional<int> code;
    };
    struct OptionCondition {
        std::size_t option = 0;
        std::vector<OptionValue> values;
    };
    struct OptionBinding {
        std::string parameter;
        EventMask events = 0;
        // Reads another event's value, for a parameter that one instance keeps
        // across events.
        std::optional<Event> from{};
        std::optional<unsigned> component{};
        // The parameter is true while the option has no value.
        bool unset = false;
        std::vector<OptionCondition> when{};
    };
    struct EffectOption {
        std::string name;
        OptionType type = OptionType::Float;
        OptionScope scope = OptionScope::Any;
        EventMask events = 0;
        // Milliseconds the host runs the event for.
        bool duration = false;
        // Names a value the compositor side handles itself, such as a sprite sheet to load.
        std::string host{};
        // A global option used when this one is not set.
        std::optional<std::size_t> fallback{};
        std::vector<OptionChoice> choices{};
        std::array<OptionLimits, EFFECT_EVENT_COUNT> limits{};
        std::vector<OptionBinding> bindings{};
    };
    struct EffectManifest {
        std::string file;
        Package package;
    };
    struct EffectRoute {
        std::vector<OptionCondition> when;
        // Unset keeps the compositor's own behavior.
        std::optional<std::size_t> manifest;
        // For Resize: the manifest animates movement and runs only while a resize moves
        // the window without changing its size.
        bool translation_only = false;
    };
    struct Effect {
        std::string id;
        std::filesystem::path directory;
        // The compositor behavior that captures and times a workspace switch for this
        // effect, such as "planet_hop". Empty gives the package full endpoint images.
        std::string workspace_host;
        std::vector<EffectManifest> manifests;
        // The first matching route wins; the last one is unconditional.
        std::array<std::vector<EffectRoute>, EFFECT_EVENT_COUNT> routes;
        std::vector<EffectOption> options;
        bool supports(Event event) const noexcept;
    };

    // What the user set for one effect.
    struct EffectSettings {
        OptionValues global;
        std::array<OptionValues, EFFECT_EVENT_COUNT> events;
    };
    struct ResolvedEffect {
        // Null keeps the compositor's own behavior.
        const EffectManifest *manifest = nullptr;
        // One value per manifest parameter.
        Values values;
        std::optional<double> duration_ms;
        // Values for the compositor side, keyed by EffectOption::host.
        OptionValues host;
        bool translation_only = false;
    };

    std::expected<Effect, std::string> load_effect(const EffectLocation &location);
    // The event's value wins, then the global value, then the fallback option,
    // then the event's default. The effect must outlive the result.
    std::expected<ResolvedEffect, std::string> resolve_effect_event(
        const Effect &effect, Event event, const EffectSettings &settings);
}  // namespace hyprimate::shader
