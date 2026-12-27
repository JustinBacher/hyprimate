#include <array>
#include <string>
#include <string_view>

#include "PackageJson.hpp"
#include "RegisteredEffects.hpp"

namespace hyprimate::shader {
    namespace {
        using package_detail::Json;

        std::string style_effect(config::Style style) {
            switch (style) {
                case config::Style::Liquid:
                    return "liquid";
                case config::Style::Paper:
                    return "paper";
                case config::Style::Cloth:
                    return "cloth";
                case config::Style::Swarm:
                    return "swarm";
                case config::Style::Bubble:
                    return "bubble";
                case config::Style::Smoke:
                    return "smoke";
                case config::Style::Burn:
                    return "burn";
                case config::Style::Construction:
                    return "construction";
                case config::Style::None:
                    break;
                case config::Style::Shader:
                    break;  // Internal; never a setting.
            }
            return {};
        }
        std::string style_effect(config::WorkspaceStyle style) {
            switch (style) {
                case config::WorkspaceStyle::Rotation:
                    return "rotation";
                case config::WorkspaceStyle::PlanetHop:
                    return "planet_hop";
                case config::WorkspaceStyle::Cube:
                    return "cube";
                case config::WorkspaceStyle::Page:
                    return "page";
                case config::WorkspaceStyle::Lava:
                    return "lava";
                case config::WorkspaceStyle::None:
                    break;
            }
            return {};
        }

        OptionValue parameter(const Json &json) {
            if (json.is_boolean()) return json.get<bool>();
            if (json.is_number_integer()) return json.get<std::int64_t>();
            if (json.is_number()) return json.get<double>();
            if (json.is_string()) return json.get<std::string>();
            package_detail::array(json, 4);
            std::vector<double> numbers;
            for (std::size_t i = 0; i < json.size(); ++i)
                numbers.push_back(package_detail::element(json, i, package_detail::number));
            return numbers;
        }
        // An effect selected by manifest takes its own parameters and ignores style options.
        void select_manifest(EffectChoice &choice,
            const std::string &manifest,
            const std::string &parameters,
            double duration_ms) {
            choice.effect = manifest;
            choice.duration_ms = duration_ms;
            try {
                const auto json = package_detail::parse(parameters);
                package_detail::require(json.is_object(), "parameter overrides must be an object");
                OptionValues values;
                for (const auto &[name, value] : json.items()) {
                    const package_detail::PathGuard guard(name);
                    values.emplace_back(name, parameter(value));
                }
                choice.options.emplace_back(manifest, std::move(values));
            } catch (const std::exception &error) {
                choice.error = "effect_parameters: " + std::string(error.what());
            }
        }
        // These effects have always treated a zero duration as unset.
        bool unset_duration(std::string_view path, const OptionValue &value) {
            const auto *number = std::get_if<double>(&value);
            return number && *number == 0.0 && path.ends_with(".duration") &&
                   (path.contains(".paper.") || path.contains(".bubble.") ||
                       path.contains(".smoke."));
        }
    }  // namespace

    EffectConfig registered_effects(const config::SConfig &config, const OptionValues &options) {
        EffectConfig result;
        result.registered = true;
        result.during_workspace_switch = config.duringWorkspaceSwitch;
        result.workspace_movement = config.movement.workspaceMovement;
        result.window.enabled = config.enabled;
        result.window.effect = style_effect(config.style);
        result.workspace.enabled = config.workspace.enabled;
        result.workspace.effect = style_effect(config.workspace.style);
        for (const auto &[path, value] : options)
            if (!unset_duration(path, value)) add_registered_option(result, path, value);

        const std::array enabled{config.open.enabled,
            config.close.enabled,
            config.movement.enabled,
            config.movement.enabled};
        const auto window = [&](std::size_t event, const auto &selected) {
            auto &choice = result.events[event];
            choice.enabled = config.enabled && enabled[event];
            if (selected.effect.empty()) return;
            if (selected.effectDuration != 0)
                select_manifest(
                    choice, selected.effect, selected.effectParameters, selected.effectDuration);
            else if (config.style != config::Style::Swarm)
                // A zero duration turns the event off, except that Swarm keeps its own.
                choice.enabled = false;
        };
        window(0, config.open);
        window(1, config.close);
        window(2, config.move.shared);
        window(3, config.resize.shared);
        if (const auto &workspace = config.workspace;
            !workspace.effect.empty() && workspace.effectDuration > 0)
            select_manifest(result.workspace,
                workspace.effect,
                workspace.effectParameters,
                workspace.effectDuration);
        return result;
    }
}  // namespace hyprimate::shader
