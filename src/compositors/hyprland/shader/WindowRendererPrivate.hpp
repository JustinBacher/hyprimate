#pragma once

// Private implementation details of WindowRenderer: the draw request and the
// preparation / routing / finalization steps that make up WindowRenderer::draw.
// Included only by WindowRenderer.cpp; not part of the public API.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/OpenGL.hpp>

#include "compositors/hyprland/shader/HyprEnvironment.hpp"
#include "compositors/hyprland/shader/HyprShaderTarget.hpp"
#include "compositors/hyprland/shader/WindowRenderer.hpp"
#include "shader/GlesInstances.hpp"

namespace hyprimate::shader {
    class ShaderWallpaper;

    // Everything one WindowRenderer::draw call borrows, resolves and lends,
    // carried between the draw steps. The lending members are declared in the
    // same relative order the monolithic draw acquired them, so destruction
    // releases the color and matte leases first, then restores the draw state,
    // the framebuffer bindings and finally discards a still-staged capture.
    struct WindowDrawRequest {
        struct CaptureGuard {
            WindowLifecycleInstance &instance;
            bool staged = false;
            ~CaptureGuard() {
                if (staged) instance.discard_capture();
            }
        };

        // Borrowed for the duration of the draw; assigned by WindowRenderer::draw.
        const animation::Draw<CHyprAnimationCanvas> *draw = nullptr;
        bool closing = false;
        WindowRenderer *predecessor = nullptr;
        const HyprimateWindowObservationV1 *capture_input = nullptr;
        const Frame *capture_frame = nullptr;
        WindowRenderer *renderer = nullptr;

        Render::CRenderContext *ctx = nullptr;
        PHLMONITOR monitor;
        hyprland::Image input;
        SP<Render::ITexture> image;
        hyprland::Image mapped_shape;

        // Engaged by the preparation step at the historical lending points.
        std::optional<CaptureGuard> capture_guard;
        std::optional<Render::GL::CFramebufferBindingGuard> bindings;
        std::optional<Render::CRenderDataScope> draw_state;

        bool mapped_pair = false;
        bool alpha_coverage = false;
        bool profile = false;
        bool live = false;
        bool physical_owner = false;
        bool bridge = false;
        bool capture = false;
        bool normalized = false;
        bool staged = false;
        // Set by the direct route when it completes the draw by itself.
        bool direct_completed = false;
        WindowDrawMode mode = WindowDrawMode::Replay;
        unsigned worker_version = 0;
        const WindowPose *pose = nullptr;

        Source source;
        Box pose_source;
        std::optional<hyprland::Extent> output_size;
        std::array<float, 4> domain{0, 0, 1, 1};
        std::optional<Clip> viewport;
        WindowEnvironment environment;
        bool continuation_original = false;
        const Environment *environment_request = nullptr;

        hyprland::Image matte_layer;
        std::optional<Target> matte_target;
        std::optional<Source> shape_source;

        hyprland::Image layer;
        std::optional<Target> target;
        WindowMatteTarget matte_request{};
        std::uint64_t receipt_tick = 0;
    };

    // Ties the borrowed backing identity, optional owned crop, and the
    // sampling proof to one lifetime. Clear them together on mapped rebind.
    struct WindowCloseSnapshot {
        void reset(bool context_current, std::uint64_t seed, std::uint64_t owner) noexcept;

        const Render::IFramebuffer *image = nullptr;
        GLuint texture = 0, copy = 0;
        std::optional<hyprland::Extent> backing_size;
        Box box{};
        Source source{};
        bool interior_only = false;
        std::uint64_t bytes = 0, allocation = 0;
    };

    struct WindowRenderer::Impl {
        explicit Impl(std::shared_ptr<WindowProgram> prepared,
            std::uint64_t seed,
            ShaderWallpaper *wallpaper);

        // Draw pipeline steps, in execution order. Each fails closed via error.
        bool prepare_window_draw(WindowDrawRequest &request, std::string &error);
        bool prepare_window_targets(WindowDrawRequest &request, std::string &error);
        bool route_window_draw(WindowDrawRequest &request, std::string &error);
        bool finalize_window_draw(WindowDrawRequest &request, std::string &error);
        void emit_window_environment(WindowDrawRequest &request);

        std::shared_ptr<WindowProgram> program;
        ShaderWallpaper *const wallpaper;
        WindowLifecycleInstance instance;
        const std::uint64_t receipt_id;
        std::uint64_t diagnostic_seed = 0, diagnostic_owner = 0;
        bool diagnostic_tracked = false;
        std::optional<hyprland::Extent> size;
        double initial_scale = 0;
        std::uint64_t minimum_pose_tick = 0;
        Box worker_source{};
        std::uint64_t worker_source_tick = 0;
        double worker_capture_width = 0, worker_capture_height = 0;
        double worker_capture_x = 0, worker_capture_y = 0;
        Event worker_event = Event::Open;
        WindowCloseSnapshot close_snapshot;
        WindowHandoff pending_handoff;
        bool direct_reported = false;
    };
}  // namespace hyprimate::shader
