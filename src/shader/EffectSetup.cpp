#include <algorithm>
#include <map>

#include "EffectCatalog.hpp"
#include "EffectSetup.hpp"
#include "window/swarm/SwarmPackageAssets.hpp"

namespace hyprimate::shader {
    namespace {
        constexpr auto WORKSPACE = static_cast<std::size_t>(Event::Workspace);
        constexpr auto MOVE = static_cast<std::size_t>(Event::Move);
        using LoadedEffect = std::expected<std::shared_ptr<const Effect>, std::string>;

        LoadedEffect load(const std::string &selection, const EffectRoots &roots, bool registered) {
            std::string name = selection;
            if (registered && name.starts_with("bundled:")) {
                auto manifest = resolve_package_selection(name, roots.shipped);
                if (!manifest) return std::unexpected(std::move(manifest.error()));
                name = std::move(*manifest);
            } else if (registered && name.find('/') != std::string::npos && !name.starts_with('~'))
                name = std::filesystem::absolute(name).string();
            const auto location = resolve_effect(name, roots);
            if (!location) return std::unexpected(location.error());
            auto effect = load_effect(*location);
            if (!effect) return std::unexpected(std::move(effect.error()));
            return std::make_shared<const Effect>(std::move(*effect));
        }
        OptionValues options_for(const EffectChoice &choice, const std::string &selection) {
            const auto found = std::ranges::find(
                choice.options, selection, &std::pair<std::string, OptionValues>::first);
            return found == choice.options.end() ? OptionValues{} : found->second;
        }
        // Only the runtime sees this time when an effect has no duration option.
        double internal_duration_ms(Event event) noexcept {
            return event == Event::Move || event == Event::Resize ? 350.0 : 600.0;
        }
    }  // namespace

    PreparedEffects prepare_effects(const EffectConfig &config, const EffectRoots &roots) {
        PreparedEffects result;
        std::map<std::string, LoadedEffect> loaded;
        for (std::size_t i = 0; i < EFFECT_EVENT_COUNT; ++i) {
            const auto event = static_cast<Event>(i);
            const bool workspace = i == WORKSPACE;
            const auto &shared = workspace ? config.workspace : config.window;
            const auto &own = workspace ? config.workspace : config.events[i];
            auto &prepared = result[i];
            // Selecting a window effect turns it on; a workspace effect must also be enabled.
            prepared.enabled = own.enabled.value_or(shared.enabled.value_or(!workspace));
            if (!prepared.enabled) continue;

            if (!own.error.empty()) {
                prepared.error = own.error;
                continue;
            }

            const std::string selection = own.effect.value_or(shared.effect.value_or(""));
            if (selection.empty()) {
                prepared.enabled = false;
                continue;
            }
            auto found = loaded.find(selection);
            if (found == loaded.end())
                found = loaded.emplace(selection, load(selection, roots, config.registered)).first;
            if (!found->second) {
                prepared.error = found->second.error();
                continue;
            }
            const auto &effect = *found->second;
            // An inherited effect may leave events it does not have to the compositor.
            if (!effect->supports(event) && !own.effect) continue;

            EffectSettings settings{.global = options_for(shared, selection), .events = {}};
            if (!workspace)
                for (std::size_t other = 0; other < WINDOW_EVENT_COUNT; ++other)
                    settings.events[other] = options_for(config.events[other], selection);
            if (config.registered && event == Event::Resize)
                for (const auto &[name, value] : settings.events[MOVE]) {
                    const auto option =
                        std::ranges::find(effect->options, name, &EffectOption::name);
                    if (option != effect->options.end() &&
                        (option->events & event_bit(Event::Resize)))
                        settings.events[i].emplace_back(name, value);
                }
            auto resolved = resolve_effect_event(*effect, event, settings);
            if (!resolved) {
                prepared.error = std::move(resolved.error());
                continue;
            }
            if (!resolved->manifest) continue;
            prepared.package = {effect, &resolved->manifest->package};
            prepared.path = (effect->directory / resolved->manifest->file).string();
            prepared.effect = effect->directory.string();
            prepared.values = std::move(resolved->values);
            prepared.host = std::move(resolved->host);
            if (!workspace) {
                for (const auto &[name, value] : prepared.host) {
                    if (name == "sprite") {
                        prepared.window_assets = {
                            .key = std::get<std::string>(value), .prepare = prepare_swarm_asset};
                    }
                }
            }
            prepared.workspace_host = effect->workspace_host;
            prepared.duration_ms = resolved->duration_ms.value_or(internal_duration_ms(event));
            prepared.natural =
                !resolved->duration_ms && prepared.package->window_timing == WindowTiming::Natural;
            if (own.duration_ms && !prepared.natural) prepared.duration_ms = *own.duration_ms;
            prepared.translation_only = resolved->translation_only;
        }
        return result;
    }

    void add_registered_option(EffectConfig &config, std::string_view path, OptionValue value) {
        constexpr std::string_view window = "window.", options = "options.";
        config.registered = true;
        auto *choice = &config.workspace;
        if (path.starts_with(window)) {
            path.remove_prefix(window.size());
            choice = &config.window;
            for (std::size_t i = 0; i < WINDOW_EVENT_COUNT; ++i) {
                const auto event = effect_event_name(static_cast<Event>(i));
                if (path.starts_with(event) && path.substr(event.size()).starts_with('.')) {
                    path.remove_prefix(event.size() + 1);
                    choice = &config.events[i];
                }
            }
        } else
            path.remove_prefix(path.find('.') + 1);
        path.remove_prefix(options.size());
        const auto dot = path.find('.');
        const std::string effect{path.substr(0, dot)};
        auto name = path.substr(dot + 1);
        // Paper's resize options were a group of its global options.
        if (constexpr std::string_view resize = "resize."; name.starts_with(resize)) {
            name.remove_prefix(resize.size());
            choice = &config.events[static_cast<std::size_t>(Event::Resize)];
        }
        auto found = std::ranges::find(
            choice->options, effect, &std::pair<std::string, OptionValues>::first);
        if (found == choice->options.end()) {
            choice->options.emplace_back(effect, OptionValues{});
            found = choice->options.end() - 1;
        }
        found->second.emplace_back(name, std::move(value));
    }
}  // namespace hyprimate::shader
