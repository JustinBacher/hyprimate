#pragma once

#include <utility>

#include "IWindowPort.hpp"

namespace hyprimate::animation {

    // Upcast adapter: forwards every IWindowPort call to the typed native
    // host. Selected optional leaves are probed with a local `requires` so
    // hosts lacking them still satisfy the interface; no control policy
    // lives here. native() exposes the typed host at the adapter boundary
    // only (real leaf mesh buffers stay behind it).
    template <class Port>
    struct WindowPortModel : IWindowPort {
        explicit WindowPortModel(Port &port) noexcept : m_port(port) {
        }

        [[nodiscard]] Port &native() noexcept {
            return m_port;
        }
        [[nodiscard]] const Port &native() const noexcept {
            return m_port;
        }

        WindowId identity(const NativeWindowRef &window) const override {
            return m_port.identity(window.get<typename Port::WindowRef>());
        }
        bool window_alive(const NativeWindowRef &window) const override {
            return m_port.window_alive(window.get<typename Port::WindowRef>());
        }
        std::optional<Observation> observe(const NativeWindowRef &window) const override {
            return m_port.observe(window.get<typename Port::WindowRef>());
        }
        bool mapped_blur_required(const NativeWindowRef &window) const override {
            return m_port.mapped_blur_required(window.get<typename Port::WindowRef>());
        }
        bool session_unlocked() const override {
            return m_port.session_unlocked();
        }
        bool workspace_switch(MonitorId monitor) const override {
            return m_port.workspace_switch(monitor);
        }
        bool tail_source_allowed(
            const NativeWindowRef &window, WindowId expected, bool capture) const override {
            return m_port.tail_source_allowed(
                window.get<typename Port::WindowRef>(), expected, capture);
        }
        Neighbourhood neighbourhood(const NativeWindowRef &window) override {
            return m_port.neighbourhood(window.get<typename Port::WindowRef>());
        }
        void warp_body(
            const NativeWindowRef &window, const Box &box, BodyWarpGuard continuing) override {
            m_port.warp_body(window.get<typename Port::WindowRef>(), box, continuing);
        }
        void settle_open_alpha(const NativeWindowRef &window) override {
            m_port.settle_open_alpha(window.get<typename Port::WindowRef>());
        }
        void ensure_transformer(const NativeWindowRef &window, Handle handle) override {
            m_port.ensure_transformer(window.get<typename Port::WindowRef>(), handle);
        }
        void detach_transformer(const NativeWindowRef &window, Handle handle) override {
            m_port.detach_transformer(window.get<typename Port::WindowRef>(), handle);
        }
        void damage(const Box &box) override {
            m_port.damage(box);
        }
        void damage_profile(const Box &box) override {
            if constexpr (requires { m_port.damage_profile(Box{}); })
                m_port.damage_profile(box);
            else
                damage(box);
        }
        void damage_window(const NativeWindowRef &window) override {
            m_port.damage_window(window.get<typename Port::WindowRef>());
        }
        void schedule(MonitorId monitor) override {
            m_port.schedule(monitor);
        }
        void recheck_scanout(MonitorId monitor) override {
            m_port.recheck_scanout(monitor);
        }

        void acquire_visuals(Handle handle) override {
            m_port.acquire_visuals(handle);
        }
        void release_visuals(Handle handle) override {
            m_port.release_visuals(handle);
        }

        void capture_backdrop(
            Handle handle, const NativeWindowRef &window, WindowCanvas &canvas) override {
            m_port.capture_backdrop(handle,
                window.get<typename Port::WindowRef>(),
                canvas.get<typename Port::Canvas>());
        }
        void capture_backdrop(Handle handle,
            const NativeWindowRef &window,
            WindowCanvas &canvas,
            bool stock_lower_scene,
            FrameId stock_frame) override {
            if constexpr (requires {
                              m_port.capture_backdrop(handle,
                                  window.get<typename Port::WindowRef>(),
                                  canvas.get<typename Port::Canvas>(),
                                  stock_lower_scene,
                                  stock_frame);
                          }) {
                m_port.capture_backdrop(handle,
                    window.get<typename Port::WindowRef>(),
                    canvas.get<typename Port::Canvas>(),
                    stock_lower_scene,
                    stock_frame);
            } else {
                capture_backdrop(handle, window, canvas);
            }
        }
        WindowBackdropView backdrop(Handle handle, PassKind pass) const override {
            return WindowBackdropView::from(m_port.backdrop(handle, pass));
        }

        void retain_mapped_image(Handle handle,
            const WindowImageView &image,
            Vec2 origin,
            const Box &capture,
            FrameId frame) override {
            m_port.retain_mapped_image(
                handle, image.get<typename Port::Canvas::Image>(), origin, capture, frame);
        }
        void release_mapped_image(Handle handle) override {
            m_port.release_mapped_image(handle);
        }
        std::optional<WindowRetainedFrame> retained_mapped_image(Handle handle) const override {
            auto frame = m_port.retained_mapped_image(handle);
            if (!frame) return std::nullopt;
            return WindowRetainedFrame{.image = WindowImageView::from(frame->image),
                .image_origin = frame->image_origin,
                .image_size = frame->image_size,
                .capture = frame->capture,
                .frame = frame->frame};
        }
        void queue_tail(Handle handle,
            WindowCanvas &canvas,
            const WindowImageView &image,
            const TailDraw &draw) override {
            m_port.queue_tail(handle,
                canvas.get<typename Port::Canvas>(),
                image.get<typename Port::Canvas::Image>(),
                draw);
        }

        bool bind_fadeout(Handle handle, std::uint64_t fadeout, OwnedWindowImage image) override {
            return m_port.bind_fadeout(
                handle, fadeout, std::move(image.get<typename Port::RetainedImage>()));
        }
        std::optional<FadeoutFacts> fadeout_facts(std::uint64_t fadeout_id) const override {
            return m_port.fadeout_facts(fadeout_id);
        }
        void suppress_native(std::uint64_t fadeout_id, bool suppress) override {
            m_port.suppress_native(fadeout_id, suppress);
        }
        void forget_window_reference(WindowId window) override {
            m_port.forget_window_reference(window);
        }
        std::optional<ScreenFacts> monitor_facts(MonitorId monitor_id) const override {
            return m_port.monitor_facts(monitor_id);
        }
        std::span<const MonitorId> monitors_overlapping(const Box &box) override {
            return m_port.monitors_overlapping(box);
        }
        std::optional<Box> drive_restore_goal(const NativeWindowRef &window) const override {
            return m_port.drive_restore_goal(window.get<typename Port::WindowRef>());
        }

        std::span<const Box> visible_outputs(Vec2 presentation_offset) override {
            if constexpr (requires { m_port.visible_outputs(Vec2{}); })
                return m_port.visible_outputs(presentation_offset);
            return {};
        }
        bool has_visible_outputs() const noexcept override {
            return requires { m_port.visible_outputs(Vec2{}); };
        }

        bool has_continuation() const noexcept override {
            return requires { m_port.continuation_host(); };
        }
        shader::ContinuationHost *continuation_host() const override {
            if constexpr (requires { m_port.continuation_host(); })
                return m_port.continuation_host();
            return nullptr;
        }
        bool has_continuation_stamp() const noexcept override {
            return requires { m_port.continuation_stamp(MonitorId{}); };
        }
        std::optional<FrameStamp> continuation_stamp(MonitorId monitor) const override {
            if constexpr (requires { m_port.continuation_stamp(monitor); })
                return m_port.continuation_stamp(monitor);
            return std::nullopt;
        }

        bool has_continuation_observation_approval() const noexcept override {
            return requires {
                m_port.approve_continuation_observation(
                    Handle{}, Observation{}, FrameStamp{}, ContinuationObservationGeometry{});
            };
        }
        void approve_continuation_observation(Handle handle,
            const Observation &observation,
            const FrameStamp &stamp,
            const ContinuationObservationGeometry &geometry) override {
            if constexpr (requires {
                              m_port.approve_continuation_observation(
                                  handle, observation, stamp, geometry);
                          })
                m_port.approve_continuation_observation(handle, observation, stamp, geometry);
        }
        bool has_continuation_close_observation_approval() const noexcept override {
            return requires {
                m_port.approve_continuation_close_observation(
                    Handle{}, FadeoutFacts{}, FrameStamp{}, ContinuationObservationGeometry{});
            };
        }
        void approve_continuation_close_observation(Handle handle,
            const FadeoutFacts &facts,
            const FrameStamp &stamp,
            const ContinuationObservationGeometry &geometry) override {
            if constexpr (requires {
                              m_port.approve_continuation_close_observation(
                                  handle, facts, stamp, geometry);
                          })
                m_port.approve_continuation_close_observation(handle, facts, stamp, geometry);
        }

        bool has_owner_privacy() const noexcept override {
            return requires { m_port.owner_privacy(WindowId{}); };
        }
        std::optional<OwnerPrivacy> owner_privacy(WindowId origin) const override {
            if constexpr (requires { m_port.owner_privacy(origin); })
                return std::optional<OwnerPrivacy>{m_port.owner_privacy(origin)};
            return std::nullopt;
        }

        bool has_continuation_close_facts() const noexcept override {
            return requires { m_port.continuation_close_facts(std::uint64_t{}); };
        }
        std::optional<FadeoutFacts> continuation_close_facts(std::uint64_t fadeout) const override {
            if constexpr (requires { m_port.continuation_close_facts(fadeout); })
                return m_port.continuation_close_facts(fadeout);
            return fadeout_facts(fadeout);
        }

        std::optional<bool> fadeout_image_available(Handle handle) const override {
            if constexpr (requires { m_port.fadeout_image(handle); })
                return std::optional<bool>{static_cast<bool>(m_port.fadeout_image(handle))};
            return std::nullopt;
        }

        bool supports_drawn_worker_close() const override {
            if constexpr (requires { m_port.supports_drawn_worker_close(); })
                return m_port.supports_drawn_worker_close();
            return false;
        }
        void report_required_close_blur_denied() const override {
            if constexpr (requires { m_port.report_required_close_blur_denied(); })
                m_port.report_required_close_blur_denied();
        }
        void revoke_continuation(Handle handle) override {
            if constexpr (requires { m_port.revoke_continuation(handle); })
                m_port.revoke_continuation(handle);
        }
        void interrupt_continuation(Handle handle) override {
            if constexpr (requires { m_port.interrupt_continuation(handle); })
                m_port.interrupt_continuation(handle);
        }
        void stage_effect_handoff(WindowId window, Handle outgoing) noexcept override {
            if constexpr (requires { m_port.stage_effect_handoff(window, outgoing); })
                m_port.stage_effect_handoff(window, outgoing);
        }
        void finish_effect_handoff(
            WindowId window, std::optional<Handle> incoming) noexcept override {
            if constexpr (requires { m_port.finish_effect_handoff(window, incoming); })
                m_port.finish_effect_handoff(window, incoming);
        }

      private:
        Port &m_port;
    };

}  // namespace hyprimate::animation
