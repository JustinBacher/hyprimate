#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "compositors/hyprland/shader/WindowRenderer.hpp"
#include "shader/BackendParameterValues.hpp"
#include "window/WindowStyle.hpp"
#include "window/shared/EdgeFrame.hpp"

struct SPackageWindowRequest {
    struct PackageSpec {
        std::string path;
        hyprimate::backend::NamedValues mapped;
        std::string asset_key;
        hyprimate::shader::WindowAssetHook asset_hook = nullptr;
        // As in the request itself.
        std::shared_ptr<const hyprimate::shader::Package> package{};
        hyprimate::shader::Values values{};
        std::string effect{};
        bool operator==(const PackageSpec &) const = default;
    };

    std::string path, parameters;
    double duration = 0;
    // Mapped from existing config for automatic bundles only; the explicit
    // JSON in parameters keeps per-key precedence at selection time.
    hyprimate::backend::NamedValues mapped;
    // Host-selected asset configuration; never read from the manifest.
    std::string asset_key;
    hyprimate::shader::WindowAssetHook asset_hook = nullptr;
    bool configured_style = false;
    // An independent configured Move for Resize observations that are only translations.
    std::optional<PackageSpec> translated_resize_move;
    // A package and complete values resolved from the effect configuration; when set,
    // path only identifies the manifest and parameters and mapped are unused.
    std::shared_ptr<const hyprimate::shader::Package> package{};
    hyprimate::shader::Values values{};
    // Identifies the effect the package belongs to; packages of one effect may hand over
    // their simulation state, others only the window.
    std::string effect{};
    // This Move also serves Resize observations that are only translations.
    bool translated_resize = false;

    bool same_primary(const SPackageWindowRequest &other) const {
        return path == other.path && parameters == other.parameters && duration == other.duration &&
               mapped == other.mapped && asset_key == other.asset_key &&
               asset_hook == other.asset_hook && configured_style == other.configured_style &&
               package == other.package && values == other.values && effect == other.effect &&
               translated_resize == other.translated_resize;
    }
    bool operator==(const SPackageWindowRequest &other) const {
        return same_primary(other) && translated_resize_move == other.translated_resize_move;
    }
};

struct SPackageWindowSelection {
    std::shared_ptr<hyprimate::shader::WindowProgram> program;
    hyprimate::shader::Values values;
    float duration = 0;
    bool selected = false;
    bool request_valid = true;
    hyprimate::shader::ShaderWallpaper *wallpaper = nullptr;
    bool configured_style = false;
    // See SPackageWindowRequest.
    std::string effect{};
    bool translated_resize = false;
    bool operator==(const SPackageWindowSelection &) const = default;
};

struct WorkerHandoffState {
    // Scene-accepted worker receipt: the exact predecessor a retained Close
    // may bridge to. Moved as one typed value across a begin() reset.
    struct Accepted {
        std::uint64_t serial = 0;
        hyprimate::Box source{};
        hyprimate::animation::MonitorId monitor = 0;
        hyprimate::animation::WorkspaceId workspace = 0;
        double scale = 0;
        std::uint32_t transform = 0;
    };
    Accepted accepted;
    std::unique_ptr<hyprimate::shader::WindowRenderer> close_bridge;
    std::uint64_t candidate_worker_serial = 0;
    hyprimate::animation::MappedWorkerRaster candidate_worker_raster{};
    std::array<hyprimate::animation::MappedWorkerRaster, 8> presentation_rasters{};
    std::size_t next_presentation_raster = 0;
    std::uint64_t drawn_worker_serial = 0;
    bool bridge_source_bound = false, worker_retired_for_close = false;
    hyprimate::shader::WindowHandoff close_handoff{};
    bool worker_close_continuation = false;
    bool worker_open_pending = false;
    double worker_capture_width = 0, worker_capture_height = 0;

    void accept(std::uint64_t serial,
        const hyprimate::Box &source,
        hyprimate::animation::MonitorId monitor,
        hyprimate::animation::WorkspaceId workspace,
        double scale,
        std::uint32_t transform) noexcept {
        accepted = {.serial = serial,
            .source = source,
            .monitor = monitor,
            .workspace = workspace,
            .scale = scale,
            .transform = transform};
    }
    void release_close_bridge() noexcept {
        close_bridge.reset();
        accepted.serial = 0;
        bridge_source_bound = false;
        worker_retired_for_close = false;
    }
};

struct PlainTimingState {
    std::uint64_t tick = 0, seed = 0;
    float elapsed = 0, duration = 0, settle_elapsed = 0;
    float pointer_x = 0.5F, pointer_y = 0.5F;
    bool pointer_valid = false;
};

struct RouteState {
    hyprimate::animation::MonitorId monitor = 0;
    double scale = 1;
    hyprimate::animation::WorkspaceId workspace = 0;
    std::optional<hyprimate::Edge> opening_edge{};
};

struct SourceState {
    HyprimateWindowObservationV1 observation{};
    std::optional<hyprimate::animation::Step> capture_close_step{};
};

struct SPackageWindowState {
    std::unique_ptr<hyprimate::shader::WindowRenderer> renderer;
    WorkerHandoffState worker_handoff;
    PlainTimingState plain_timing;
    RouteState route;
    SourceState source;
    hyprimate::shader::Event event = hyprimate::shader::Event::Open;
    bool failed = false;
    bool using_configured_move = false;
    std::array<SPackageWindowSelection, 4> banks{};
    HyprimateWindowWorkerObstaclesV3 worker_obstacles{};
    std::optional<hyprimate::EdgeFrame> edge_frame{};
    double window_elapsed = 0;
    std::uint64_t event_seed = 0, continuation_epoch = 0;
    std::uint32_t previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
    std::uint32_t edge_sides = 0;
    bool event_entry = false, retained_entry = false;
    bool rebind_pending = false;
    // Worker Opens restarted because the layout resized the window mid-Open.
    std::uint32_t open_restarts = 0;
    bool blank_close = false;
};

struct SPackageWindowBackend {
    using State = SPackageWindowState;
    using Selection = SPackageWindowSelection;
    using Request = SPackageWindowRequest;
    static constexpr std::size_t EVENT_COUNT = 4;
    static constexpr float NATURAL_DURATION_S = -0.001F;
    using Settings = std::array<Selection, EVENT_COUNT>;
    using Prepared = Settings;

    struct ResourceData : hyprimate::animation::ResourcesData<Settings, Prepared> {
        std::shared_ptr<hyprimate::wasm::WindowWorkerPool> workers;
        std::array<std::optional<Request>, EVENT_COUNT> requested{};
        Selection configured_move;
        hyprimate::shader::ShaderWallpaper *wallpaper = nullptr;
    };

    static constexpr bool FIXED_CLOSE_PLACEMENT = true;
    static constexpr bool DRAWS_UNDER_BLUR = false;
    static constexpr bool DRAWS_MAPPED_UNDER_BLUR = false;
    static constexpr bool EXCLUSIVE_OPEN = true;
    static constexpr bool PUBLIC_CLOSE_ONLY = true;
    static constexpr bool PUBLIC_MAPPED_ONLY = true;
    static constexpr bool PRESERVE_ON_RELOAD = true;

    static bool prepare_package_selection(ResourceData &resources,
        hyprimate::shader::Event event,
        hyprimate::shader::Package package,
        hyprimate::shader::Values values,
        float duration_ms,
        std::string &error);
    static void refresh_selection_values(hyprimate::shader::Values &target,
        const hyprimate::shader::Values &source,
        std::uint64_t mask = UINT64_MAX) noexcept;
    static bool rebind_window_lifecycle(
        State &state, const hyprimate::animation::Step &step) noexcept;
    static bool can_begin_motion(const ResourceData &resources,
        hyprimate::animation::MotionKind kind,
        bool blurred) noexcept;
    static bool requests_large_sweep(
        const ResourceData &, hyprimate::animation::MotionKind) noexcept;
    static bool supports_mapped_capture(const State &state, ResourceData &resources) noexcept;
    static bool needs_visible_outputs(const ResourceData &resources) noexcept;
    static bool uses_window_lifecycle(const State &state) noexcept;
    static bool accepts_partial_close_source(const State &state) noexcept;
    static bool settles_open_alpha(const State &state, const ResourceData &resources) noexcept;
    static bool accepts_mapped_capture(const hyprimate::Box &capture, double scale) noexcept;
    static bool accepts_motion_sample(const ResourceData &resources,
        hyprimate::animation::MotionKind kind,
        const std::optional<hyprimate::animation::Motion> &motion) noexcept;
    static bool is_window_lifecycle_selection(
        const ResourceData &resources, hyprimate::animation::MotionKind kind) noexcept;
    static bool can_handoff_motion(const State &state,
        hyprimate::animation::MotionKind kind,
        const std::optional<hyprimate::animation::Motion> &motion,
        const ResourceData &resources,
        bool require_sample) noexcept;
    // Whether the selected event belongs to another effect than the running one.
    static bool switches_motion_effect(const State &state,
        const ResourceData &resources,
        hyprimate::animation::MotionKind kind) noexcept;
    static bool switches_close_effect(const State &state, const ResourceData &resources) noexcept;
    static bool retain_move_during_resize(
        const State &state, const ResourceData &resources) noexcept;
    static bool retain_during_motion(const State &state,
        const ResourceData &resources,
        hyprimate::animation::MotionKind kind) noexcept;
    static bool can_retain_close(const State &state, const ResourceData &resources) noexcept;
    static bool recenter_close(const State &state) noexcept;
    static hyprimate::animation::RetainedCloseRecenter retained_close_recenter(
        const State &state) noexcept;
    static bool retained_close_recenter_available(const State &state) noexcept;
    static bool supports_open_blur(const ResourceData &resources) noexcept;
    static bool mapped_blur_safe(const State &state) noexcept;
    static bool close_blur_safe(const State &state) noexcept;
    static bool requires_posed_close_blur(const State &state) noexcept;
    static bool close_uses_native_blur(const State &state) noexcept;
    static Prepared prepare_settings(const Settings &settings);
    static State start(const ResourceData &resources, std::uint64_t seed);
    static bool open(State &state,
        const hyprimate::animation::Place &place,
        ResourceData &resources,
        hyprimate::animation::Effects &effects);
    static bool begin_motion(State &state,
        const hyprimate::animation::Place &place,
        ResourceData &resources,
        hyprimate::animation::MotionKind kind);
    static hyprimate::animation::CloseStart close(
        State &state, const hyprimate::animation::Place &place, ResourceData &resources);
    static bool bind_close_source(State &state,
        const hyprimate::Box &source,
        const CHyprAnimationCanvas::Image &image) noexcept;
    static bool bind_recentered_close_source(State &state,
        const hyprimate::Box &snapshot_device,
        const hyprimate::Box &paint_device,
        hyprimate::Vec2 backing_size,
        const CHyprAnimationCanvas::Image &image) noexcept;
    static bool bind_interior_close_source(State &state,
        const hyprimate::Box &snapshot_device,
        hyprimate::Vec2 backing_size,
        const CHyprAnimationCanvas::Image &image) noexcept;
    static hyprimate::animation::Frame initial_close_frame(
        State &state, const hyprimate::animation::Step &step, ResourceData &resources) noexcept;
    static hyprimate::animation::Frame advance(State &state,
        const hyprimate::animation::Step &step,
        ResourceData &resources,
        hyprimate::animation::Effects &effects);
    static hyprimate::animation::Frame project_mapped(
        State &state, const hyprimate::animation::Step &actual, ResourceData &resources);
    static void revoke_mapped_worker(State &state, ResourceData &resources) noexcept;
    static void prepare_mapped_close(State &state, ResourceData &resources) noexcept;
    static bool uses_drawn_open_close(const State &state) noexcept;
    static bool requests_drawn_open_close(const ResourceData &resources) noexcept;
    static bool confirm_mapped_worker_drawn(
        State &state, const hyprimate::animation::Draw<CHyprAnimationCanvas> &draw) noexcept;
    static bool confirm_mapped_worker_best_effort(State &state,
        std::uint64_t serial,
        hyprimate::animation::MonitorId monitor,
        hyprimate::animation::FrameId frame) noexcept;
    static void discard_mapped_worker_presentation(State &state,
        std::uint64_t serial,
        hyprimate::animation::MonitorId monitor,
        hyprimate::animation::FrameId frame) noexcept;
    static std::uint64_t select_mapped_worker_continuation(const State &state) noexcept;
    static bool prepare_drawn_mapped_close(
        State &state, ResourceData &resources, std::uint64_t serial) noexcept;
    static bool confirm_mapped_worker_presented(
        State &state, const hyprimate::animation::Draw<CHyprAnimationCanvas> &draw) noexcept;
    static void release_close_bridge(State &state) noexcept;
    static bool authorize_projected_mapped(State &state,
        ResourceData &resources,
        const hyprimate::Box &source_device,
        const hyprimate::animation::Step &step);
    static bool stage_approved_mapped(State &state, const hyprimate::animation::Step &step);
    static bool draw(State &state,
        const hyprimate::animation::Draw<CHyprAnimationCanvas> &draw,
        ResourceData &resources);
    static void end(State &state, ResourceData &, hyprimate::animation::End why) noexcept;
};
