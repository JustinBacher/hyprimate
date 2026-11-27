#pragma once

#include <memory>
#include <string>

#include "shader/Package.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/hyprland/HyprShaderProgram.hpp"

#include "window/hyprland/HyprAnimationCanvas.hpp"

namespace hyprimate::shader {
    bool window_program_supports_blur(const std::shared_ptr<WindowProgram> &program) noexcept;

    // One instance per window transition. The render callback borrows the mapped
    // framebuffer or an isolated copy of the authorized native close snapshot.
    class WindowRenderer {
      public:
        explicit WindowRenderer(std::shared_ptr<WindowProgram> program);
        ~WindowRenderer();
        WindowRenderer(const WindowRenderer &) = delete;
        WindowRenderer &operator=(const WindowRenderer &) = delete;

        Box bounds(const Box &capture) const noexcept;
        bool supports_blur() const noexcept;
        bool uses_window_lifecycle() const noexcept;
        bool uses_window_worker() const noexcept;
        bool uses_normalized_worker() const noexcept;
        bool settles_open_alpha() const noexcept;
        static bool accepts_mapped_capture(const Box &capture, double scale) noexcept;
        bool validate_window_capture(const Box &capture, double scale, std::string &error) const;
        bool observe_window(const HyprimateWindowObservationV1 &observation, const Values &values,
            HyprimateWindowStepResultV1 &result, std::string &error, std::uint32_t edge_sides);
        bool project_window(const HyprimateWindowObservationV1 &observation, const Frame &frame,
            std::string &error);
        WindowProjectStatus project_worker_window(const HyprimateWindowObservationV1 &observation,
            const Frame &frame, std::string &error);
        bool authorize_worker_window(std::uint64_t tick, wasm::WindowWorkerPool &pool,
            const Box &source_device, std::string &error);
        void revoke_window_worker() noexcept;
        bool suspend_window_worker_for_close() noexcept;
        WindowHandoff take_window_handoff() noexcept;
        bool set_window_handoff(WindowHandoff handoff) noexcept;
        const WindowPose *window_pose(WindowPoseSelection selection) const noexcept;
        Box window_bounds(const Box &capture) const noexcept;
        bool resize(const Box &capture, double scale, std::string &error);
        bool bind_close_source(const Box &source, const CHyprAnimationCanvas::Image &image,
            std::string &error);
        bool bind_recentered_close_source(const Box &source, const Box &paint, Vec2 backing_size,
            const CHyprAnimationCanvas::Image &image, std::string &error);
        bool bind_interior_close_source(const Box &source, Vec2 backing_size,
            const CHyprAnimationCanvas::Image &image, std::string &error);
        void advance(const Frame &frame) noexcept;
        bool draw(const animation::Draw<CHyprAnimationCanvas> &draw, bool closing, std::string &error);

      private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };
}  // namespace hyprimate::shader
