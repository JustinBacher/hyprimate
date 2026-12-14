#include <array>
#include <cmath>
#include <exception>
#include <utility>

#include "compositors/hyprland/shader/HyprShaderProgram.hpp"
#include "compositors/hyprland/window/shader/ShaderStyle.hpp"
#include "shader/GlesRuntime.hpp"

namespace {
    namespace shader = hyprimate::shader;
    constexpr std::array EVENTS{
        shader::Event::Open, shader::Event::Close, shader::Event::Move, shader::Event::Resize};
}  // namespace

std::array<std::string, SShaderModule::EVENT_COUNT> SShaderModule::refresh(
    ResourceData &resources, std::array<Request, EVENT_COUNT> requests, bool force) {
    auto next = resources.prepared;
    std::array<std::string, EVENT_COUNT> errors;
    for (std::size_t i = 0; i < requests.size(); ++i) {
        auto &request = requests[i];
        if (!force && resources.requested[i] == request) continue;
        const bool selected = !request.path.empty();
        const bool natural_requested = request.configured_style && request.duration == -1.0;
        if (!selected || request.duration == 0) {
            next[i] = {.selected = selected};
        } else {
            shader::WindowSelection candidate;
            try {
                if (!std::isfinite(request.duration) ||
                    (request.duration < 0 && !natural_requested) || request.duration > 60000) {
                    errors[i] = "invalid effect duration";
                } else {
                    candidate = shader::prepare_window_selection(EVENTS[i],
                        request.path,
                        request.parameters,
                        errors[i],
                        request.mapped,
                        request.asset_key,
                        request.asset_hook,
                        natural_requested);
                    const auto *profile =
                        candidate.program && candidate.program->program.package().window_lifecycle
                            ? &*candidate.program->program.package().window_lifecycle
                            : nullptr;
                    if (profile && profile->worker_version && !resources.workers) {
                        resources.workers = shader::make_window_worker_pool();
                        if (!resources.workers) {
                            candidate = {};
                            errors[i] = "window worker pool unavailable";
                        }
                    }
                }
            } catch (const std::exception &error) {
                candidate = {};
                errors[i] = error.what();
            }
            if (candidate.program) {
                const bool natural = request.configured_style
                                         ? natural_requested
                                         : candidate.program->program.package().window_timing ==
                                               shader::WindowTiming::Natural;
                const auto duration =
                    natural ? NATURAL_DURATION_S : static_cast<float>(request.duration * 0.001);
                next[i] = {.program = std::move(candidate.program),
                    .values = std::move(candidate.values),
                    .duration = duration,
                    .selected = true,
                    .wallpaper = resources.wallpaper};
            } else {
                // Keep the event selected, but never reuse a different
                // prepared package when this request cannot be prepared.
                next[i] = {.selected = true, .request_valid = false};
            }
        }
        next[i].configured_style = request.configured_style;
        resources.requested[i] = std::move(request);
    }
    resources.update(next, SPackageWindowBackend::prepare_settings);
    return errors;
}
