#pragma once

#include <array>
#include <utility>

#include "Profiling.hpp"
#include "WindowAnimationRuntime.hpp"
#include "WindowPortModel.hpp"
#include "WindowStyle.hpp"
#include "shared/WindowStyleList.hpp"

namespace hyprimate::animation {
    namespace detail {
        template <class Port, class Style>
        struct WindowEffectBindingSlot {
            WindowEffectBackendModel<Style, Port> backend;
        };

        template <class Port, class... Styles>
        struct WindowBindingStorage : private WindowEffectBindingSlot<Port, Styles>... {
            using Resources = StyleResources<StyleList<Styles...>>;

            WindowBindingStorage(Port &port, Resources &resources)
                : WindowEffectBindingSlot<Port, Styles>{
                      {port, resources.template get<Styles>()}}...,
                  port_model(port),
                  backends{&backend<Styles>()...} {
            }

            template <class Style>
            WindowEffectBackendModel<Style, Port> &backend() {
                return WindowEffectBindingSlot<Port, Style>::backend;
            }

            WindowPortModel<Port> port_model;
            std::array<IWindowEffectBackend *, sizeof...(Styles)> backends;
        };
    }  // namespace detail

    template <class Port, class List>
    class WindowAnimationBinding;

    template <class... Styles>
    constexpr bool has_distinct_style_kinds() {
        constexpr std::array<config::Style, sizeof...(Styles)> kinds{Styles::KIND...};
        for (std::size_t left = 0; left < kinds.size(); ++left) {
            for (std::size_t right = left + 1; right < kinds.size(); ++right) {
                if (kinds[left] == kinds[right]) return false;
            }
        }
        return true;
    }

    // Native types and concrete styles are adapted at this boundary. The
    // storage base keeps the port and ordered backend instances alive for the
    // entire lifetime of the compiled runtime base.
    template <class Port, class... Styles>
    class WindowAnimationBinding<Port, StyleList<Styles...>>
        : private detail::WindowBindingStorage<Port, Styles...>, public WindowAnimationRuntime {
        using Storage = detail::WindowBindingStorage<Port, Styles...>;
        using Runtime = WindowAnimationRuntime;
        static_assert(WindowPort<Port>);
        static_assert((WindowStyle<Styles, typename Port::Canvas> && ...));
        static_assert(
            has_distinct_style_kinds<Styles...>(), "Window styles must have distinct IDs");

      public:
        using Canvas = Port::Canvas;
        using Resources = Storage::Resources;

        WindowAnimationBinding(Port &port, Resources &resources, std::uint64_t initial_seed = 0)
            : Storage(port, resources),
              Runtime(Storage::port_model, Storage::backends, initial_seed) {
        }

        template <class Style>
        void update_settings(const Style::Settings &settings) {
            const perf::CpuScope profile{profile_key(Style::KIND), perf::Phase::Setup};
            Storage::template backend<Style>().update_settings(settings);
        }

        void track(Port::WindowRef window) {
            Runtime::track(NativeWindowRef::from(std::move(window)));
        }

        void bind_fadeout(WindowId window, const FadeoutFacts &fadeout, Port::RetainedImage image) {
            Runtime::bind_fadeout(window, fadeout, OwnedWindowImage::from(std::move(image)));
        }

        void before_window(
            WindowId window, Canvas &native, MonitorId monitor = 0, FrameId frame = 0) {
            WindowCanvas canvas{native};
            Runtime::before_window(window, canvas, monitor, frame);
        }

        void before_windows(MonitorId monitor, Canvas &native) {
            WindowCanvas canvas{native};
            Runtime::before_windows(monitor, canvas);
        }

        void after_windows(MonitorId monitor, Canvas &native) {
            WindowCanvas canvas{native};
            Runtime::after_windows(monitor, canvas);
        }

        [[nodiscard]] bool allows_draw(const Canvas &canvas) const {
            return Runtime::allows_draw(WindowCanvas{canvas});
        }

        bool draw(Handle handle, const Draw<Canvas> &draw) {
            return with_window_draw(draw,
                [&](const Draw<WindowCanvas> &request) { return Runtime::draw(handle, request); });
        }

        bool tail_allowed(
            Handle handle, const Canvas &canvas, bool retained_no_screen_share) const {
            return Runtime::tail_allowed(handle, WindowCanvas{canvas}, retained_no_screen_share);
        }

        bool draw_tail(Handle handle, const Draw<Canvas> &draw, bool retained_no_screen_share) {
            return with_window_draw(draw, [&](const Draw<WindowCanvas> &request) {
                return Runtime::draw_tail(handle, request, retained_no_screen_share);
            });
        }

        bool display_tail(Handle handle,
            const Draw<Canvas> &draw,
            bool retained_no_screen_share,
            std::function_ref<void()> display) {
            return with_window_draw(draw, [&](const Draw<WindowCanvas> &request) {
                return Runtime::display_tail(handle, request, retained_no_screen_share, display);
            });
        }

        bool confirm_mapped_worker_presented(Handle handle, const Draw<Canvas> &draw) {
            return with_window_draw(draw, [&](const Draw<WindowCanvas> &request) {
                return Runtime::confirm_mapped_worker_presented(handle, request);
            });
        }

        bool confirm_mapped_worker_drawn(Handle handle, const Draw<Canvas> &draw) {
            return with_window_draw(draw, [&](const Draw<WindowCanvas> &request) {
                return Runtime::confirm_mapped_worker_drawn(handle, request);
            });
        }
    };
}  // namespace hyprimate::animation
