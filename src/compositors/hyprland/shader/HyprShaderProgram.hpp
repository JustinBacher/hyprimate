#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "compute/Compute.hpp"
#include "shader/BackendParameterValues.hpp"
#include "shader/GlesRuntime.hpp"

namespace hyprimate::shader {
    // Shared prepared generation for window and scene instances. The existing
    // window-facing type name is also part of the style selection interface.
    class WindowProgram {
      public:
        WindowProgram() = default;
        ~WindowProgram();

        std::shared_ptr<gl::CompositorContextOwner> owner =
            std::make_shared<gl::CompositorContextOwner>();
        Program program;
        Values values;
        compute::Backend compute_backend = compute::Backend::Auto;
        bool has_compute = false;

        void log_compute_instance_retirement(std::uint64_t instance_id,
            const compute::Statistics &stats,
            const char *kind) const noexcept;
    };
    std::uint64_t next_compute_instance_id() noexcept;

    std::shared_ptr<WindowProgram> prepare_window_program(Event event,
        const std::string &path,
        const std::string &parameters,
        std::string &error,
        std::span<const backend::NamedValue> mapped = {});
    // Window profiles share a structural generation, while each selection keeps
    // its own immutable resolved parameter bank.
    struct WindowSelection {
        std::shared_ptr<WindowProgram> program;
        Values values;
    };
    using WindowAssetHook = bool (*)(std::string_view, Package &, Values &, std::string &);
    WindowSelection prepare_window_selection(Event event,
        const std::string &path,
        const std::string &parameters,
        std::string &error,
        std::span<const backend::NamedValue> mapped = {},
        std::string_view asset_key = {},
        WindowAssetHook asset_hook = nullptr,
        bool require_natural_timing = false);
    WindowSelection prepare_window_selection_from_package(
        Event event, Package package, Values values, std::string &error);
}  // namespace hyprimate::shader