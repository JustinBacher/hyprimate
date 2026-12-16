#pragma once

#include <cstdint>
#include <optional>

#include "WindowAnimationFacts.hpp"
#include "WindowAnimationPort.hpp"
#include "WindowNativeValues.hpp"

namespace hyprimate::animation {
    class IWindowCloseEffects {
      public:
        virtual ~IWindowCloseEffects() = default;
        virtual bool requests_drawn_open_close() = 0;
        virtual std::uint64_t select_mapped_worker_continuation(Handle handle) = 0;
        virtual bool prepare_drawn_mapped_close(Handle handle, std::uint64_t serial) = 0;
        virtual bool supports_prepare_mapped_close() const = 0;
        virtual void prepare_mapped_close(Handle handle) = 0;
        virtual bool can_retain_close(Handle handle) = 0;
        virtual std::optional<double> close_duration() const = 0;
        virtual bool supports_prepare_continuation() const = 0;
        virtual void prepare_continuation(Handle handle) = 0;
        virtual bool recenter_close(Handle handle) = 0;
        virtual RetainedCloseRecenter retained_close_recenter(Handle handle) = 0;
        virtual bool retained_close_recenter_available(Handle handle) = 0;
        virtual bool close_blur_safe(Handle handle) = 0;
        virtual bool requires_posed_close_blur(Handle handle) = 0;
        virtual bool close_uses_native_blur(Handle handle) = 0;
        virtual bool accepts_partial_close_source(Handle handle) = 0;
        virtual bool accepts_close_crop(
            Handle handle, const Box &crop, const Box &source, double scale) = 0;
        virtual bool supports_close_source() const = 0;
        virtual bool supports_recentered_close_source() const = 0;
        virtual bool bind_close_source(Handle handle, Box &source, OwnedWindowImage &image) = 0;
        virtual bool bind_recentered_close_source(Handle handle,
            Box &source,
            const Box &paint,
            const Vec2 &size,
            OwnedWindowImage &image) = 0;
        virtual bool bind_interior_close_source(
            Handle handle, Box &source, const Vec2 &size, OwnedWindowImage &image) = 0;
        virtual Frame initial_close_frame(Handle handle, Step &step) = 0;
        virtual void release_close_bridge(Handle handle) = 0;
    };

    template <class Style, class Port, class Base>
    class WindowCloseEffectModel : public Base {
        using NativeImage = typename Port::RetainedImage;

      public:
        using Base::Base;

        bool requests_drawn_open_close() override {
            if constexpr (requires { Style::requests_drawn_open_close(this->m_resources); })
                return Style::requests_drawn_open_close(this->m_resources);
            return true;
        }
        std::uint64_t select_mapped_worker_continuation(Handle handle) override {
            if constexpr (requires {
                              Style::select_mapped_worker_continuation(this->state(handle));
                          })
                return Style::select_mapped_worker_continuation(this->state(handle));
            return 0;
        }
        bool prepare_drawn_mapped_close(Handle handle, std::uint64_t serial) override {
            if constexpr (requires {
                              Style::prepare_drawn_mapped_close(
                                  this->state(handle), this->m_resources, serial);
                          })
                return Style::prepare_drawn_mapped_close(
                    this->state(handle), this->m_resources, serial);
            return false;
        }
        bool supports_prepare_mapped_close() const override {
            return HAS_PREPARE_MAPPED_CLOSE;
        }
        void prepare_mapped_close(Handle handle) override {
            if constexpr (HAS_PREPARE_MAPPED_CLOSE)
                Style::prepare_mapped_close(this->state(handle), this->m_resources);
        }
        bool can_retain_close(Handle handle) override {
            if constexpr (requires {
                              Style::can_retain_close(this->state(handle), this->m_resources);
                          }) {
                auto &state = this->state(handle);
                static_assert(noexcept(Style::can_retain_close(state, this->m_resources)));
                return Style::can_retain_close(state, this->m_resources);
            }
            return true;
        }
        std::optional<double> close_duration() const override {
            if constexpr (requires { this->m_resources.prepared.close_duration; })
                return static_cast<double>(this->m_resources.prepared.close_duration);
            return std::nullopt;
        }
        bool supports_prepare_continuation() const override {
            return HAS_PREPARE_CONTINUATION;
        }
        void prepare_continuation(Handle handle) override {
            if constexpr (HAS_PREPARE_CONTINUATION) {
                auto &state = this->state(handle);
                Style::prepare_continuation(state, this->m_native.continuation_host(), handle);
            }
        }
        bool recenter_close(Handle handle) override {
            if constexpr (requires { Style::recenter_close(this->state(handle)); }) {
                auto &state = this->state(handle);
                static_assert(noexcept(Style::recenter_close(state)));
                return Style::recenter_close(state);
            }
            return false;
        }
        RetainedCloseRecenter retained_close_recenter(Handle handle) override {
            if constexpr (requires { Style::retained_close_recenter(this->state(handle)); }) {
                auto &state = this->state(handle);
                static_assert(noexcept(Style::retained_close_recenter(state)));
                return Style::retained_close_recenter(state);
            }
            return RetainedCloseRecenter::None;
        }
        bool retained_close_recenter_available(Handle handle) override {
            if constexpr (requires {
                              Style::retained_close_recenter_available(this->state(handle));
                          }) {
                auto &state = this->state(handle);
                static_assert(noexcept(Style::retained_close_recenter_available(state)));
                return Style::retained_close_recenter_available(state);
            }
            return true;
        }
        bool close_blur_safe(Handle handle) override {
            if constexpr (requires { Style::close_blur_safe(this->state(handle)); })
                return Style::close_blur_safe(this->state(handle));
            return true;
        }
        bool requires_posed_close_blur(Handle handle) override {
            if constexpr (requires { Style::requires_posed_close_blur(this->state(handle)); }) {
                auto &state = this->state(handle);
                static_assert(noexcept(Style::requires_posed_close_blur(state)));
                return Style::requires_posed_close_blur(state);
            }
            return false;
        }
        bool close_uses_native_blur(Handle handle) override {
            if constexpr (requires { Style::close_uses_native_blur(this->state(handle)); }) {
                auto &state = this->state(handle);
                static_assert(noexcept(Style::close_uses_native_blur(state)));
                return Style::close_uses_native_blur(state);
            }
            return false;
        }
        bool accepts_partial_close_source(Handle handle) override {
            if constexpr (requires { Style::accepts_partial_close_source(this->state(handle)); })
                return Style::accepts_partial_close_source(this->state(handle));
            return false;
        }
        bool accepts_close_crop(
            Handle handle, const Box &crop, const Box &source, double scale) override {
            if constexpr (requires {
                              Style::accepts_close_crop(this->state(handle), Box{}, Box{}, 1.0);
                          }) {
                auto &state = this->state(handle);
                static_assert(noexcept(Style::accepts_close_crop(state, crop, source, scale)));
                return Style::accepts_close_crop(state, crop, source, scale);
            }
            return true;
        }
        bool supports_close_source() const override {
            return HAS_CLOSE_SOURCE;
        }
        bool supports_recentered_close_source() const override {
            return HAS_RECENTERED_CLOSE_SOURCE;
        }
        bool bind_close_source(Handle handle, Box &source, OwnedWindowImage &image) override {
            if constexpr (HAS_CLOSE_SOURCE) {
                auto &state = this->state(handle);
                auto &native = image.get<NativeImage>();
                static_assert(noexcept(Style::bind_close_source(state, source, native)));
                return Style::bind_close_source(state, source, native);
            }
            return false;
        }
        bool bind_recentered_close_source(Handle handle,
            Box &source,
            const Box &paint,
            const Vec2 &size,
            OwnedWindowImage &image) override {
            if constexpr (HAS_RECENTERED_CLOSE_SOURCE) {
                auto &state = this->state(handle);
                auto &native = image.get<NativeImage>();
                static_assert(noexcept(
                    Style::bind_recentered_close_source(state, source, paint, size, native)));
                return Style::bind_recentered_close_source(state, source, paint, size, native);
            }
            return false;
        }
        bool bind_interior_close_source(
            Handle handle, Box &source, const Vec2 &size, OwnedWindowImage &image) override {
            if constexpr (requires {
                              Style::bind_interior_close_source(
                                  this->state(handle), source, size, image.get<NativeImage>());
                          }) {
                auto &state = this->state(handle);
                auto &native = image.get<NativeImage>();
                static_assert(
                    noexcept(Style::bind_interior_close_source(state, source, size, native)));
                return Style::bind_interior_close_source(state, source, size, native);
            }
            return false;
        }
        Frame initial_close_frame(Handle handle, Step &step) override {
            if constexpr (requires { Style::PUBLIC_CLOSE_ONLY; }) {
                if constexpr (Style::PUBLIC_CLOSE_ONLY) {
                    auto &state = this->state(handle);
                    static_assert(
                        noexcept(Style::initial_close_frame(state, step, this->m_resources)));
                    return Style::initial_close_frame(state, step, this->m_resources);
                }
            }
            return {};
        }
        void release_close_bridge(Handle handle) override {
            if constexpr (requires { Style::release_close_bridge(this->state(handle)); }) {
                auto &state = this->state(handle);
                static_assert(noexcept(Style::release_close_bridge(state)));
                Style::release_close_bridge(state);
            }
        }

      private:
        static constexpr bool HAS_PREPARE_MAPPED_CLOSE = requires(WindowCloseEffectModel &model,
            Handle handle) { Style::prepare_mapped_close(model.state(handle), model.m_resources); };
        static constexpr bool HAS_PREPARE_CONTINUATION =
            requires(WindowCloseEffectModel &model, Handle handle) {
                Style::prepare_continuation(
                    model.state(handle), model.m_native.continuation_host(), handle);
            };
        static constexpr bool HAS_CLOSE_SOURCE = requires(
            WindowCloseEffectModel &model, Handle handle, Box &source, NativeImage &image) {
            Style::bind_close_source(model.state(handle), source, image);
        };
        static constexpr bool HAS_RECENTERED_CLOSE_SOURCE = requires(WindowCloseEffectModel &model,
            Handle handle,
            Box &source,
            const Box &paint,
            const Vec2 &size,
            NativeImage &image) {
            Style::bind_recentered_close_source(model.state(handle), source, paint, size, image);
        };
    };
}  // namespace hyprimate::animation
