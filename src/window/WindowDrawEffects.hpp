#pragma once

#include "WindowDrawVisualBorrow.hpp"
#include "WindowNativeValues.hpp"
#include "WindowStyle.hpp"

namespace hyprimate::animation {
    class IWindowDrawEffects {
      public:
        virtual ~IWindowDrawEffects() = default;
        virtual bool supports_mapped_capture(Handle handle) = 0;
        virtual bool self_drawn() const noexcept = 0;
        virtual bool draw_self(Handle handle, const Draw<WindowCanvas> &request) = 0;
        virtual bool draw_mesh(Handle handle,
            const WindowAnimationCore::DrawLease &lease,
            const Draw<WindowCanvas> &request,
            perf::Key profile,
            std::function_ref<bool()> current) = 0;
        virtual bool supports_native_publication() const noexcept = 0;
        virtual void publish_native_mapped(Handle handle,
            const Box &body,
            const Box &capture,
            const Box &source,
            double scale) noexcept = 0;
        virtual bool confirm_worker_presented(Handle handle, const Draw<WindowCanvas> &request) = 0;
        virtual bool confirm_worker_drawn(Handle handle, const Draw<WindowCanvas> &request) = 0;
        virtual bool confirm_worker_best_effort(
            Handle handle, std::uint64_t serial, MonitorId monitor, FrameId frame) = 0;
        virtual void discard_worker_presentation(
            Handle handle, std::uint64_t serial, MonitorId monitor, FrameId frame) = 0;
    };

    template <class Style, class Port, class Base>
    class WindowDrawEffectModel : public Base {
        using Canvas = typename Port::Canvas;
        static constexpr bool SELF_DRAWN = SelfDrawn<Style, Canvas>;
        static_assert(SELF_DRAWN || MeshWindowPort<Port>,
            "Mesh-drawn window styles require a mesh window port");

      public:
        using Base::Base;

        bool supports_mapped_capture(Handle handle) override {
            if constexpr (requires {
                              Style::supports_mapped_capture(
                                  this->state(handle), this->m_resources);
                          })
                return Style::supports_mapped_capture(this->state(handle), this->m_resources);
            return false;
        }

        bool self_drawn() const noexcept override {
            return SELF_DRAWN;
        }

        bool draw_self(Handle handle, const Draw<WindowCanvas> &request) override {
            if constexpr (SELF_DRAWN) {
                return with_native_draw<Canvas>(request, [&](const Draw<Canvas> &draw) {
                    return Style::draw(this->state(handle), draw, this->m_resources);
                });
            }
            return false;
        }

        bool draw_mesh(Handle handle,
            const WindowAnimationCore::DrawLease &lease,
            const Draw<WindowCanvas> &request,
            perf::Key profile,
            std::function_ref<bool()> current) override {
            if constexpr (!SELF_DRAWN) {
                return with_native_draw<Canvas>(request, [&](const Draw<Canvas> &draw) {
                    return submit_borrowed_window_mesh<Style>(this->m_native,
                        handle,
                        lease,
                        this->state(handle),
                        this->m_resources,
                        draw,
                        profile,
                        current);
                });
            }
            return false;
        }

        bool supports_native_publication() const noexcept override {
            return NATIVE_PUBLICATION;
        }

        void publish_native_mapped(Handle handle,
            const Box &body,
            const Box &capture,
            const Box &source,
            double scale) noexcept override {
            if constexpr (NATIVE_PUBLICATION) {
                auto &state = this->state(handle);
                static_assert(noexcept(Style::mapped_native_publication(
                    state, body, capture, source, scale, this->m_resources)));
                Style::mapped_native_publication(
                    state, body, capture, source, scale, this->m_resources);
            }
        }

        bool confirm_worker_presented(Handle handle, const Draw<WindowCanvas> &request) override {
            return with_native_draw<Canvas>(request, [&](const Draw<Canvas> &draw) {
                if constexpr (requires {
                                  Style::confirm_mapped_worker_presented(this->state(handle), draw);
                              })
                    return Style::confirm_mapped_worker_presented(this->state(handle), draw);
                else
                    return false;
            });
        }

        bool confirm_worker_drawn(Handle handle, const Draw<WindowCanvas> &request) override {
            return with_native_draw<Canvas>(request, [&](const Draw<Canvas> &draw) {
                if constexpr (requires {
                                  Style::confirm_mapped_worker_drawn(this->state(handle), draw);
                              })
                    return Style::confirm_mapped_worker_drawn(this->state(handle), draw);
                else
                    return false;
            });
        }

        bool confirm_worker_best_effort(
            Handle handle, std::uint64_t serial, MonitorId monitor, FrameId frame) override {
            if constexpr (requires {
                              Style::confirm_mapped_worker_best_effort(
                                  this->state(handle), serial, monitor, frame);
                          })
                return Style::confirm_mapped_worker_best_effort(
                    this->state(handle), serial, monitor, frame);
            return false;
        }

        void discard_worker_presentation(
            Handle handle, std::uint64_t serial, MonitorId monitor, FrameId frame) override {
            if constexpr (requires {
                              Style::discard_mapped_worker_presentation(
                                  this->state(handle), serial, monitor, frame);
                          })
                Style::discard_mapped_worker_presentation(
                    this->state(handle), serial, monitor, frame);
        }

      private:
        static constexpr bool NATIVE_PUBLICATION =
            requires(typename Style::State &state, typename Style::Resources &resources) {
                Style::mapped_native_publication(state, Box{}, Box{}, Box{}, 1.0, resources);
            };
    };
}  // namespace hyprimate::animation
