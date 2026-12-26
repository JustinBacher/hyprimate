#pragma once

// The user's effect choices, and the manifest and values each event resolves to.

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EffectOptions.hpp"

namespace hyprimate::shader {
    struct EffectRoots;
    struct Package;

    inline constexpr std::size_t WINDOW_EVENT_COUNT = 4;  // Open, Close, Move, Resize.

    struct EffectChoice {
        std::optional<bool> enabled{};
        std::optional<std::string> effect{};
        // Keyed by the name used to select the effect, so several can be configured at once.
        std::vector<std::pair<std::string, OptionValues>> options{};
        // From the registered settings only: the time for an effect selected there by
        // manifest, and why its parameters could not be read.
        std::optional<double> duration_ms{};
        std::string error{};
        bool operator==(const EffectChoice &) const = default;
    };
    struct EffectConfig {
        // Events inherit whatever they do not set from the window.
        EffectChoice window;
        std::array<EffectChoice, WINDOW_EVENT_COUNT> events;
        bool during_workspace_switch = false, workspace_movement = true;
        EffectChoice workspace;
        // Translated from the registered settings, which have one movement table for both events
        // and select manifests by bundled: name or any path.
        bool registered = false;
        bool operator==(const EffectConfig &) const = default;
    };

    // Asset preparation is deferred until the window package is compiled.
    struct WindowPackageAssets {
        std::string key{};
        bool (*prepare)(std::string_view, Package &, Values &, std::string &) = nullptr;
        bool operator==(const WindowPackageAssets &) const = default;
    };
    struct PreparedEffect {
        bool enabled = false;
        // Null leaves an enabled event to the compositor.
        std::shared_ptr<const Package> package;
        std::string path;
        // The effect's directory, which identifies it however it was selected.
        std::string effect;
        Values values;
        double duration_ms = 0;
        // The effect decides when it has finished; duration_ms is unused.
        bool natural = false;
        // See EffectRoute::translation_only.
        bool translation_only = false;
        // See ResolvedEffect::host.
        OptionValues host;
        WindowPackageAssets window_assets{};
        // See Effect::workspace_host.
        std::string workspace_host;
        std::string error;
    };
    using PreparedEffects = std::array<PreparedEffect, EFFECT_EVENT_COUNT>;

    // Reads every selected effect once. An error affects only the events that hit it.
    PreparedEffects prepare_effects(const EffectConfig &config, const EffectRoots &roots);

    // Adds an option from the registered settings, named by its path there, such as
    // "window.open.options.paper.shading".
    void add_registered_option(EffectConfig &config, std::string_view path, OptionValue value);
}  // namespace hyprimate::shader
