#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "config_settings_generated.hpp"
#include "window/WindowStyle.hpp"
#include "window/shader/ShaderRenderer.hpp"
#include "window/shared/EdgeFrame.hpp"

struct SSharedStyleResources;

struct SShaderSelection {
    std::shared_ptr<hyprimate::shader::WindowProgram> program;
    hyprimate::shader::Values values;
    float duration = 0;
    bool selected = false;
    bool bundled_paper_crumple = false;
    bool request_valid = true;
    bool operator==(const SShaderSelection &) const = default;
};

struct SShaderStyle {
    std::unique_ptr<hyprimate::shader::WindowRenderer> renderer;
    std::unique_ptr<hyprimate::shader::WindowRenderer> close_bridge;
    std::uint64_t accepted_worker_serial = 0;
    std::uint64_t candidate_worker_serial = 0;
    hyprimate::animation::MappedWorkerRaster candidate_worker_raster{};
    std::array<hyprimate::animation::MappedWorkerRaster, 8> presentation_rasters{};
    std::size_t next_presentation_raster = 0;
    std::uint64_t drawn_worker_serial = 0;
    hyprimate::Box accepted_worker_source{};
    hyprimate::animation::MonitorId accepted_worker_monitor = 0;
    hyprimate::animation::WorkspaceId accepted_worker_workspace = 0;
    double accepted_worker_scale = 0;
    std::uint32_t accepted_worker_transform = 0;
    bool bridge_source_bound = false, worker_retired_for_close = false;
    std::uint64_t tick = 0, seed = 0;
    float elapsed = 0, duration = 0, settle_elapsed = 0;
    float pointer_x = 0.5F, pointer_y = 0.5F;
    bool pointer_valid = false;
    hyprimate::shader::Event event = hyprimate::shader::Event::Open;
    bool failed = false;
    std::array<SShaderSelection, 4> banks{};
    HyprimateWindowObservationV1 observation{};
    HyprimateWindowWorkerObstaclesV3 worker_obstacles{};
    std::optional<hyprimate::EdgeFrame> edge_frame{};
    std::optional<hyprimate::Edge> opening_edge{};
    hyprimate::animation::MonitorId monitor = 0;
    double scale = 1;
    hyprimate::animation::WorkspaceId workspace = 0;
    double window_elapsed = 0;
    std::uint64_t event_seed = 0;
    std::uint32_t previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
    std::uint32_t edge_sides = 0;
    bool event_entry = false, retained_entry = false;
    bool worker_open_pending = false;
    double worker_capture_width = 0, worker_capture_height = 0;
    hyprimate::shader::WindowHandoff close_handoff{};
    bool worker_close_continuation = false, blank_close = false;
};

struct SShaderModule {
    using State = SShaderStyle;
    using Selection = SShaderSelection;
    static constexpr std::size_t EVENT_COUNT = 4;
    using Settings = std::array<Selection, EVENT_COUNT>;
    using Prepared = Settings;
    struct Request {
        std::string path, parameters;
        double duration = 0;
        bool operator==(const Request &) const = default;
    };
    struct Resources : hyprimate::animation::ResourcesBase<State, Settings, Prepared> {
        Resources() = default;
        explicit Resources(SSharedStyleResources & /*shared*/) {}
        std::shared_ptr<hyprimate::wasm::WindowWorkerPool> workers;
        AnimationPool animations;
        std::array<std::optional<Request>, EVENT_COUNT> requested;
    };

    static constexpr auto KIND = hyprimate::config::Style::Shader;
    static constexpr bool FIXED_CLOSE_PLACEMENT = true;
    static constexpr bool DRAWS_UNDER_BLUR = false;
    static constexpr bool DRAWS_MAPPED_UNDER_BLUR = false;
    static constexpr bool EXCLUSIVE_OPEN = true;
    static constexpr bool PUBLIC_CLOSE_ONLY = true;
    static constexpr bool PUBLIC_MAPPED_ONLY = true;
    static constexpr bool PRESERVE_ON_RELOAD = true;

    static std::array<Request, EVENT_COUNT> requests(const auto &config) {
        return {Request{config.open.effect, config.open.effectParameters, config.open.effectDuration},
            Request{config.close.effect, config.close.effectParameters, config.close.effectDuration},
            Request{config.move.shared.effect, config.move.shared.effectParameters, config.move.shared.effectDuration},
            Request{config.resize.shared.effect, config.resize.shared.effectParameters, config.resize.shared.effectDuration}};
    }
    static std::array<bool, EVENT_COUNT> event_overrides(const Resources &resources) noexcept {
        std::array<bool, EVENT_COUNT> overrides{};
        for (std::size_t i = 0; i < overrides.size(); ++i) overrides[i] = resources.prepared[i].selected;
        return overrides;
    }
    static std::array<std::string, EVENT_COUNT> refresh(Resources &resources,
        std::array<Request, EVENT_COUNT> requests, bool force);
    static bool can_begin_motion(const Resources &resources, hyprimate::animation::MotionKind kind,
        bool blurred) noexcept;
    static bool requests_large_sweep(const Resources &, hyprimate::animation::MotionKind) noexcept;
    static bool needs_visible_outputs(const Resources &resources) noexcept;
    static bool uses_window_lifecycle(const State &state) noexcept;
    static bool settles_open_alpha(const State &state, const Resources &resources) noexcept;
    static bool accepts_mapped_capture(const hyprimate::Box &capture, double scale) noexcept;
    static bool accepts_motion_sample(const Resources &resources, hyprimate::animation::MotionKind kind,
        const std::optional<hyprimate::animation::Motion> &motion) noexcept;
    static bool is_window_lifecycle_selection(const Resources &resources,
        hyprimate::animation::MotionKind kind) noexcept;
    static bool can_handoff_motion(const State &state, hyprimate::animation::MotionKind kind,
        const std::optional<hyprimate::animation::Motion> &motion, const Resources &resources,
        bool require_sample) noexcept;
    static bool retain_move_during_resize(const State &state, const Resources &resources) noexcept;
    static bool retain_open_during_motion(const State &state, const Resources &resources) noexcept;
    static bool can_retain_close(const State &state, const Resources &resources) noexcept;
    static bool recenter_close(const State &state) noexcept;
    static bool supports_open_blur(const Resources &resources) noexcept;
    static bool mapped_blur_safe(const State &state) noexcept;
    static bool close_blur_safe(const State &state) noexcept;
    static bool close_uses_native_blur(const State &state) noexcept;
    static Prepared prepare_settings(const Settings &settings);
    static void prepare_continuation(State &, hyprimate::shader::ContinuationHost *,
        hyprimate::animation::Handle) noexcept;
    static State start(const Resources &resources, std::uint64_t seed);
    static bool open(State &state, const hyprimate::animation::Place &place, Resources &resources,
        hyprimate::animation::Effects &effects);
    static bool begin_motion(State &state, const hyprimate::animation::Place &place,
        Resources &resources, hyprimate::animation::MotionKind kind);
    static hyprimate::animation::CloseStart close(State &state, const hyprimate::animation::Place &place,
        Resources &resources);
    static bool bind_close_source(State &state, const hyprimate::Box &source,
        const CHyprAnimationCanvas::Image &image) noexcept;
    static bool bind_recentered_close_source(State &state, const hyprimate::Box &snapshot_device,
        const hyprimate::Box &paint_device, hyprimate::Vec2 backing_size,
        const CHyprAnimationCanvas::Image &image) noexcept;
    static bool bind_interior_close_source(State &state, const hyprimate::Box &snapshot_device,
        hyprimate::Vec2 backing_size, const CHyprAnimationCanvas::Image &image) noexcept;
    static hyprimate::animation::Frame initial_close_frame(State &state,
        const hyprimate::animation::Step &step, Resources &resources) noexcept;
    static hyprimate::animation::Frame advance(State &state, const hyprimate::animation::Step &step,
        Resources &resources, hyprimate::animation::Effects &effects);
    static hyprimate::animation::Frame project_mapped(State &state,
        const hyprimate::animation::Step &actual, Resources &resources);
    static void revoke_mapped_worker(State &state, Resources &resources) noexcept;
    static void prepare_mapped_close(State &state, Resources &resources) noexcept;
    static bool uses_drawn_open_close(const State &state) noexcept;
    static bool requests_drawn_open_close(const Resources &resources) noexcept;
    static bool confirm_mapped_worker_drawn(State &state,
        const hyprimate::animation::Draw<CHyprAnimationCanvas> &draw) noexcept;
    static bool confirm_mapped_worker_best_effort(State &state, std::uint64_t serial,
        hyprimate::animation::MonitorId monitor, hyprimate::animation::FrameId frame) noexcept;
    static void discard_mapped_worker_presentation(State &state, std::uint64_t serial,
        hyprimate::animation::MonitorId monitor, hyprimate::animation::FrameId frame) noexcept;
    static std::uint64_t select_mapped_worker_continuation(const State &state) noexcept;
    static bool prepare_drawn_mapped_close(State &state, Resources &resources, std::uint64_t serial) noexcept;
    static bool confirm_mapped_worker_presented(State &state,
        const hyprimate::animation::Draw<CHyprAnimationCanvas> &draw) noexcept;
    static void release_close_bridge(State &state) noexcept;
    static bool authorize_projected_mapped(State &state, Resources &resources, const hyprimate::Box &source_device,
        const hyprimate::animation::Step &step);
    static bool stage_approved_mapped(State &state, const hyprimate::animation::Step &step);
    static bool draw(State &state, const hyprimate::animation::Draw<CHyprAnimationCanvas> &draw,
        Resources &resources);
    static void end(State &state, Resources &resources, hyprimate::animation::End why) noexcept;
};
