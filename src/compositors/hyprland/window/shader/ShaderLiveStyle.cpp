#include <array>
#include <cmath>
#include <exception>
#include <utility>

#include "compositors/hyprland/shader/HyprShaderProgram.hpp"
#include "compositors/hyprland/window/shader/ShaderStyle.hpp"
#include "shader/GlesRuntime.hpp"

namespace {
    namespace shader = hyprimate::shader;
    constexpr std::array LIVE_EVENTS{
        shader::Event::Open, shader::Event::Close, shader::Event::Move, shader::Event::Resize};
    constexpr auto LIVE_MOVE = static_cast<std::size_t>(shader::Event::Move);
    constexpr auto LIVE_RESIZE = static_cast<std::size_t>(shader::Event::Resize);

    SShaderModule::Selection prepare_selection(SShaderModule::ResourceData &resources,
        shader::Event event,
        const auto &spec,
        const std::string &parameters,
        double duration_ms,
        bool configured_style,
        std::string &error) {
        const bool selected = !spec.path.empty();
        if (!selected || duration_ms == 0)
            return {.selected = selected, .configured_style = configured_style};

        const bool naturalRequested = configured_style && duration_ms == -1.0;
        shader::WindowSelection candidate;
        try {
            if (!std::isfinite(duration_ms) || (duration_ms < 0 && !naturalRequested) ||
                duration_ms > 60000) {
                error = "invalid effect duration";
            } else {
                const auto prepare = [&] {
                    if (spec.package) {
                        auto package = *spec.package;
                        auto values = spec.values;
                        if (naturalRequested &&
                            package.window_timing != shader::WindowTiming::Natural) {
                            error = "invalid effect duration";
                            return shader::WindowSelection{};
                        }
                        if (spec.asset_hook &&
                            !spec.asset_hook(spec.asset_key, package, values, error))
                            return shader::WindowSelection{};
                        return shader::prepare_window_selection_from_package(
                            event, std::move(package), std::move(values), error);
                    }
                    return shader::prepare_window_selection(event,
                        spec.path,
                        parameters,
                        error,
                        spec.mapped,
                        spec.asset_key,
                        spec.asset_hook,
                        naturalRequested);
                };
                candidate = prepare();
                const auto *profile =
                    candidate.program && candidate.program->program.package().window_lifecycle
                        ? &*candidate.program->program.package().window_lifecycle
                        : nullptr;
                if (profile && profile->worker_version && !resources.workers) {
                    resources.workers = shader::make_window_worker_pool();
                    if (!resources.workers) {
                        candidate = {};
                        error = "window worker pool unavailable";
                    }
                }
            }
        } catch (const std::exception &exception) {
            candidate = {};
            error = exception.what();
        }
        if (!candidate.program) {
            // A failed request still claims its selection, but cannot reuse a different package.
            return {.selected = true, .request_valid = false, .configured_style = configured_style};
        }
        const bool natural = configured_style
                                 ? naturalRequested
                                 : candidate.program->program.package().window_timing ==
                                       shader::WindowTiming::Natural;
        return {.program = std::move(candidate.program),
            .values = std::move(candidate.values),
            .duration = natural ? SShaderModule::NATURAL_DURATION_S
                                : static_cast<float>(duration_ms * 0.001),
            .selected = true,
            .wallpaper = resources.wallpaper,
            .configured_style = configured_style,
            .effect = spec.effect};
    }
}  // namespace

std::array<std::string, SShaderModule::EVENT_COUNT> SShaderModule::refresh(
    ResourceData &resources, std::array<Request, EVENT_COUNT> requests, bool force) {
    auto next = resources.prepared;
    std::array<std::string, EVENT_COUNT> errors;
    for (std::size_t i = 0; i < requests.size(); ++i) {
        auto &request = requests[i];
        const auto &previous = resources.requested[i];
        const bool primaryChanged = force || !previous || !request.same_primary(*previous);
        const bool alternateChanged = i == LIVE_MOVE && (force || !previous ||
                                                            request.translated_resize_move !=
                                                                previous->translated_resize_move);
        if (!primaryChanged && !alternateChanged) continue;
        if (primaryChanged) {
            next[i] = prepare_selection(resources,
                LIVE_EVENTS[i],
                request,
                request.parameters,
                request.duration,
                request.configured_style,
                errors[i]);
            next[i].translated_resize = request.translated_resize;
        }
        if (alternateChanged) {
            if (const auto &spec = request.translated_resize_move) {
                auto &error = errors[LIVE_RESIZE];
                resources.configured_move =
                    prepare_selection(resources, shader::Event::Move, *spec, {}, -1, true, error);
                if (!error.empty()) error.insert(0, "translated resize move: ");
            } else {
                resources.configured_move = {};
            }
        }
        resources.requested[i] = std::move(request);
    }
    resources.update(next, SPackageWindowBackend::prepare_settings);
    return errors;
}
