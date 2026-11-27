#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <span>
#include <optional>
#include <vector>

#include <GLES3/gl3.h>

#include "../compute/Compute.hpp"
#include "../wasm/WasmRuntime.hpp"
#include "Package.hpp"
#include "WindowLifecycle.hpp"

namespace hyprimate::wasm { class WindowWorkerPool; }

namespace hyprimate::shader {
    struct Frame {
        std::uint64_t tick = 0, seed = 0;
        Event event = Event::Open;
        float progress = 0, elapsed = 0, delta = 0, duration = 0;
        float width = 1, height = 1, scale = 1;
        float pointer_x = 0.5F, pointer_y = 0.5F;
        bool pointer_valid = false, fullscreen = false;
        std::array<float, 4> geometry{}, previous_geometry{}, velocity{};
        float direction = 0;
        bool held = false, settling = false;
    };
    struct WindowPose {
        std::uint64_t tick = 0;
        HyprimateWindowPoseResultV1 pose{};
        Frame frame;
    };
    struct WindowHandoff {
        std::vector<std::byte> bytes;
        std::uint64_t serial{};
    };
    using Interaction = std::array<std::array<float, 4>, 4>;
    struct EnvironmentInputs {
        GLuint original = 0, processed = 0, state = 0, disturbances = 0;
        std::array<float, 2> output_size{}, output_origin{};
        std::array<float, 4> output_rect{0, 0, 1, 1}, original_uv{0, 0, 1, 1};
        std::span<const Interaction> interactions{};
    };
    struct IsolatedSnapshotSampling {
        std::array<GLint, 2> backing_size{}, crop_origin{};
        std::array<float, 4> presentation{};
    };
    struct Source {
        GLuint texture = 0;
        unsigned width = 0, height = 0;
        // Physical dimensions of the backing texture, not of the captured rectangle.
        // Normalized source rectangle in the borrowed texture; top-first.
        std::array<float, 4> uv{0, 0, 1, 1};
        GLuint destination_texture = 0;
        std::array<float, 4> destination_uv{0, 0, 1, 1};
        EnvironmentInputs environment{};
        // Borrowed only for the duration of render; never retained by the runtime.
        std::span<const GLuint> workspace_views{};
        std::array<float, 2> workspace_view_mix{1.F, 1.F};
        bool workspace_same_wallpaper = false;
        std::optional<IsolatedSnapshotSampling> snapshot_sampling{};
    };
    struct Clip {
        GLint x, y;
        GLsizei width, height;
    };
    struct WindowScratch {
        // Actual level-zero color texture allocation from an isolated work lease,
        // not the viewport or rendered subregion. Supplied only by the trusted host.
        unsigned width, height;
        // Live host storage charged to the instance, including this color lease.
        std::uint64_t ancillary_bytes;
    };
    struct Target {
        GLuint framebuffer = 0, texture = 0;
        unsigned width = 0, height = 0;
        // Window-normalized coordinates covered by this target.
        std::array<float, 4> domain{0, 0, 1, 1};
        // Pixel origin in color attachment zero. The caller guarantees this
        // region is inside the backing framebuffer. Clears are clipped to it.
        GLint origin_x = 0, origin_y = 0;
        // Private pooled targets must not retain another draw's pixels. Clear
        // once before the first final pass unless that pass already clears.
        bool clear_before_render = false;
        // In-place presentation of a single final pass over host pixels. Clips
        // are disjoint physical framebuffer rectangles within the viewport.
        std::span<const Clip> clips{};
        bool composite = false;
        bool blur_mask = false;
        // Absolute framebuffer pixels, applied to submissions after the full clear.
        // A mapped receipt with a visible viewport can have an empty clipped region.
        std::optional<Clip> private_clip{};
        // Mapped window receipts may project a larger or offset viewport into this
        // region. Clearing and all writes remain clipped to the physical target.
        std::optional<Clip> final_viewport{};
        // Set before any host-visible submission. A false return afterward
        // must not cause replay over potentially modified compositor pixels.
        bool *submitted = nullptr;
        // Required for window lifecycle output depth. No host attachment is changed.
        std::optional<WindowScratch> window_scratch{};
    };
    struct Statistics {
        std::uint64_t allocations = 0, allocated_bytes = 0;
        std::uint64_t update_passes = 0, render_passes = 0, draws = 0;
        std::uint64_t initialize_passes = 0;
        std::uint64_t upload_bytes = 0, copy_bytes = 0;
    };
    using GlProc = void (GL_APIENTRYP)();
    using GlResolver = GlProc (*)(const char *);

    // The compositor owns one pool and creates it only for selected worker packages.
    std::shared_ptr<wasm::WindowWorkerPool> make_window_worker_pool();

    // All GPU operations, including destruction/release, require the caller's
    // owning GLES context current and a clean GL error flag. Abandon instead on
    // context loss. An initialized Instance pins its prepared Program generation.
    class Program {
      public:
        Program();
        ~Program();
        Program(const Program &) = delete;
        Program &operator=(const Program &) = delete;
        // Transfer a package into the immutable prepared generation. The resolver
        // is required when the host exposes indexed draw-buffer state.
        bool initialize(Package package, const Values &values, std::string &error,
            GlResolver resolver = nullptr, compute::GlResolver compute_resolver = {},
            compute::Backend backend = compute::Backend::Auto,
            std::shared_ptr<void> compute_owner = {});
        bool initialize_window(Package package, const Values &values, std::string &error,
            GlResolver resolver = nullptr, compute::GlResolver compute_resolver = {},
            compute::Backend backend = compute::Backend::Auto,
            std::shared_ptr<void> compute_owner = {});
        void release() noexcept;
        void abandon() noexcept;
        const Package &package() const;
        bool can_composite_direct() const noexcept;
        // Counters describe preparation of the current generation. Allocations
        // include short-lived one-texel format probes; upload_bytes counts data
        // transferred from the CPU, not probe storage.
        const Statistics &statistics() const noexcept;
        compute::Statistics compute_statistics() const noexcept;
        const compute::Capabilities *compute_capabilities() const noexcept;
      private:
        friend class Instance;
        struct Impl;
        std::shared_ptr<Impl> m_impl;
        bool initialize_profile(Package package, const Values &values, std::string &error,
            GlResolver resolver, compute::GlResolver compute_resolver, compute::Backend backend,
            std::shared_ptr<void> compute_owner, bool window);
    };
    class Instance {
      public:
        Instance();
        ~Instance();
        Instance(const Instance &) = delete;
        Instance &operator=(const Instance &) = delete;
        // Matching resolved attachment dimensions preserve simulation. Otherwise
        // allocate transactionally and replay initialization. ancillary_bytes
        // reserves the shared instance budget for retained host-owned targets.
        bool initialize(Program &program, unsigned width, unsigned height, std::string &error,
            std::size_t ancillary_bytes = 0);
        // Admission for host targets, including private instance storage
        // and any reserved CPU or shared asset capacity.
        bool fits_ancillary(std::uint64_t retained, std::uint64_t additional = 0) const noexcept;
        // Checks a proposed window color lease against the live instance budget,
        // including the attachment needed for any opted-in output depth pass.
        bool fits_window_output(unsigned backing_width, unsigned backing_height,
            std::uint64_t ancillary_bytes) const noexcept;
        // CPU timing only. Older/repeated tick IDs are ignored; pending delta accumulates.
        void advance(const Frame &frame) noexcept;
        // Initializes/updates only on an authorized live execution. Read-only
        // capture rendering never consumes a pending tick or mutates persistent state.
        // Capture uses the last committed frame's uniforms and simulation state.
        bool render(const Source &source, const Target &target, bool advance_simulation,
            std::string &error);
        // Explicit private rendering without any borrowed source images. Only
        // eligible prepared packages can use this route.
        bool render_source_free(const Target &target, bool advance_simulation, std::string &error);
        bool observe_window(const HyprimateWindowObservationV1 &input, const Values &event_values,
            HyprimateWindowStepResultV1 &result, std::string &error, std::uint32_t edge_sides = 0);
        bool project_window(const HyprimateWindowObservationV1 &input, const Frame &frame,
            std::string &error);
        WindowProjectStatus project_worker_window(const HyprimateWindowObservationV1 &input,
            const Frame &frame, std::string &error);
        bool authorize_worker_window(std::uint64_t expected_tick, wasm::WindowWorkerPool &pool,
            std::string &error);
        void revoke_window_worker() noexcept;
        bool suspend_window_worker_for_close() noexcept;
        bool set_window_handoff(std::span<const std::byte> bytes, std::uint64_t producer_serial);
        WindowHandoff take_window_handoff() noexcept;
        const WindowPose *window_pose(WindowPoseSelection selection) const noexcept;
        // Worker packet serial associated with the selected staged or committed pose.
        std::uint64_t window_worker_serial(bool staged) const noexcept;
        bool render_window(const Source &source, const Target &target, WindowDrawMode mode,
            std::uint64_t expected_tick, std::string &error);
        // Borrowed until this instance is advanced, resized, or destroyed.
        GLuint exported_texture(Ref resource) const noexcept;
        void release() noexcept;
        void abandon() noexcept;
        const Statistics &statistics() const noexcept;
        compute::Statistics compute_statistics() const noexcept;
        // Applies only to the current initialized WASM instance. Toggling does
        // not reset counters; replacement, release or abandon resets both.
        // Calls before initialization or on GLSL-only instances have no effect.
        void profile_wasm(bool enabled) noexcept;
        wasm::ExecutionStatistics wasm_statistics() const noexcept;
#ifdef HYPRIMATE_COMPUTE_BENCH_ADAPTER
        std::uint64_t benchmark_cpu_dispatches() const noexcept;
#endif
      private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
        bool render_impl(const Source &source, const Target &target, bool advance_simulation,
            std::string &error, bool window, WindowDrawMode mode, std::uint64_t expected_tick,
            bool source_free = false);
    };
}  // namespace hyprimate::shader
