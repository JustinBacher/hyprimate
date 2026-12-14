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
        if (!selected || request.duration == 0) {
            next[i] = {.selected = selected};
        } else {
            shader::WindowSelection candidate;
            try {
                if (!std::isfinite(request.duration) || request.duration < 0 ||
                    request.duration > 60000) {
                    errors[i] = "invalid effect duration";
                } else {
                    candidate = shader::prepare_window_selection(
                        EVENTS[i], request.path, request.parameters, errors[i], request.mapped);
                    const auto *profile =
                        candidate.program && candidate.program->program.package().window_lifecycle
                            ? &*candidate.program->program.package().window_lifecycle
                            : nullptr;
                    if (request.fixed_close_only && profile &&
                        profile->close_placement == shader::WindowClosePlacement::Recenter) {
                        candidate = {};
                        errors[i] =
                            "recentered Liquid Close is unsupported; select a fixed Close package";
                    } else if (candidate.program && !resources.workers) {
                        if (profile && profile->worker_version) {
                            resources.workers = shader::make_window_worker_pool();
                            if (!resources.workers) {
                                candidate = {};
                                errors[i] = "window worker pool unavailable";
                            }
                        }
                    }
                }
            } catch (const std::exception &error) {
                candidate = {};
                errors[i] = error.what();
            }
            if (candidate.program) {
                next[i] = {.program = std::move(candidate.program),
                    .values = std::move(candidate.values),
                    .duration = static_cast<float>(request.duration * 0.001),
                    .selected = true,
                    .wallpaper = resources.wallpaper};
            } else {
                // Keep the explicit event selected, but never reuse a different
                // prepared package when this request cannot be prepared.
                next[i] = {.selected = true, .request_valid = false};
            }
        }
        resources.requested[i] = std::move(request);
    }
    resources.update(next, SPackageWindowBackend::prepare_settings);
    return errors;
}
