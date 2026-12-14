#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "GlesRuntime.hpp"

namespace hyprimate::shader {
    // Common core behind the three production instance owners. Each owner used
    // to embed a bare Instance and could call every Instance operation,
    // including ones that cannot work for its prepared profile. The facades
    // below wrap the same existing core (no new state, no new lifetime rules:
    // the caller still owns the GLES context, the Program generation and
    // release/abandon) and expose only the operations valid for their mode:
    //
    //   EffectInstance         stock scene/wallpaper effects (SceneShader)
    //   ContinuationInstance   declaration-scoped continuations
    //                          (ContinuationConsumer)
    //   WindowLifecycleInstance window lifecycle/worker/capture
    //                          (WindowRenderer)
    //
    // The legacy Instance method names are kept on the facades where an
    // existing caller in this wave still uses them; window observe/project
    // routes go through the typed WindowObserveRequest/WindowProjectRequest
    // entry points on WindowLifecycleInstance.
    class GlesInstanceCore {
        // Typed-route reference: all facades own the same core and preserve
        // release/abandon GLES context semantics.
      public:
        GlesInstanceCore() = default;
        ~GlesInstanceCore() = default;
        GlesInstanceCore(const GlesInstanceCore &) = delete;
        GlesInstanceCore &operator=(const GlesInstanceCore &) = delete;

        // Valid in every mode: teardown, budget admission and accounting
        // describe the prepared instance itself, not a render route.
        void release() noexcept {
            m_core.release();
        }
        void abandon() noexcept {
            m_core.abandon();
        }
        const Statistics &statistics() const noexcept {
            return m_core.statistics();
        }
        compute::Statistics compute_statistics() const noexcept {
            return m_core.compute_statistics();
        }
        bool fits_ancillary(std::uint64_t retained, std::uint64_t additional = 0) const noexcept {
            return m_core.fits_ancillary(retained, additional);
        }
#ifdef HYPRIMATE_COMPUTE_BENCH_ADAPTER
        std::uint64_t benchmark_cpu_dispatches() const noexcept {
            return m_core.benchmark_cpu_dispatches();
        }
#endif

      protected:
        Instance m_core;
    };

    // Stock effect mode: a Program prepared without the window or continuation
    // profiles. No window observation/projection, worker, capture or
    // continuation operation is exposed, because none can work here.
    class EffectInstance : public GlesInstanceCore {
      public:
        bool initialize(Program &program,
            unsigned width,
            unsigned height,
            std::string &error,
            std::size_t ancillary_bytes = 0) {
            return m_core.initialize(program, width, height, error, ancillary_bytes);
        }
        // CPU timing only; older/repeated ticks are ignored by the core.
        void advance(const Frame &frame) noexcept {
            m_core.advance(frame);
        }
        bool render(const Source &source,
            const Target &target,
            bool advance_simulation,
            std::string &error) {
            return m_core.render(source, target, advance_simulation, error);
        }
        // Explicit private rendering without borrowed source images; only
        // eligible prepared packages use this route (enforced by the core).
        bool render_source_free(const Target &target, bool advance_simulation, std::string &error) {
            return m_core.render_source_free(target, advance_simulation, error);
        }
        GLuint exported_texture(Ref resource) const noexcept {
            return m_core.exported_texture(resource);
        }
    };

    // Declaration-scoped continuation mode: fresh mutable resources and Store
    // per consumer, updated into a private candidate and painted per draw.
    // No window-lifecycle or stock-effect operation is exposed.
    class ContinuationInstance : public GlesInstanceCore {
      public:
        bool initialize_continuation(Program &program,
            unsigned declaration,
            unsigned width,
            unsigned height,
            std::string &error,
            std::size_t ancillary_bytes = 0) {
            return m_core.initialize_continuation(
                program, declaration, width, height, error, ancillary_bytes);
        }
        bool update_continuation(const HyprimateContinuationScreenV1 &screen,
            const HyprimateContinuationOutputV1 &output,
            std::span<const ContinuationInput> inputs,
            const Target &scratch,
            HyprimateContinuationFrameResultV1 &result,
            std::span<HyprimateContinuationDrawV1> draws,
            std::string &error,
            std::span<const HyprimateContinuationNoticeV1> notices = {}) {
            return m_core.update_continuation(
                screen, output, inputs, scratch, result, draws, error, notices);
        }
        bool can_update_continuation_buffers() const noexcept {
            return m_core.can_update_continuation_buffers();
        }
        bool update_continuation_buffers(const HyprimateContinuationScreenV1 &screen,
            const HyprimateContinuationOutputV1 &output,
            std::span<const ContinuationInput> inputs,
            HyprimateContinuationFrameResultV1 &result,
            std::span<HyprimateContinuationDrawV1> draws,
            std::string &error,
            std::span<const HyprimateContinuationNoticeV1> notices = {}) {
            return m_core.update_continuation_buffers(
                screen, output, inputs, result, draws, error, notices);
        }
        bool render_continuation(unsigned draw,
            const Target &target,
            const EnvironmentInputs *borrowed_environment,
            std::string &error) {
            return m_core.render_continuation(draw, target, borrowed_environment, error);
        }
        bool render_continuation(unsigned draw, const Target &target, std::string &error) {
            return m_core.render_continuation(draw, target, nullptr, error);
        }
        bool skip_continuation_draw(unsigned draw) noexcept {
            return m_core.skip_continuation_draw(draw);
        }
        bool accept_continuation(std::uint64_t tick) noexcept {
            return m_core.accept_continuation(tick);
        }
        void reject_continuation() noexcept {
            m_core.reject_continuation();
        }
    };

    // Window lifecycle mode: observation/projection, worker authorization and
    // handoff, capture replay, retired close rendering and paired owner
    // draws. No declaration-scoped continuation update is exposed.
    class WindowLifecycleInstance : public GlesInstanceCore {
      public:
        bool initialize(Program &program,
            unsigned width,
            unsigned height,
            std::string &error,
            std::size_t ancillary_bytes = 0) {
            return m_core.initialize(program, width, height, error, ancillary_bytes);
        }
        void advance(const Frame &frame) noexcept {
            m_core.advance(frame);
        }
        // Stock render remains the route for non-lifecycle shape/matte and
        // direct draws inside a window transition.
        bool render(const Source &source,
            const Target &target,
            bool advance_simulation,
            std::string &error) {
            return m_core.render(source, target, advance_simulation, error);
        }
        bool fits_window_output(unsigned backing_width,
            unsigned backing_height,
            std::uint64_t ancillary_bytes) const noexcept {
            return m_core.fits_window_output(backing_width, backing_height, ancillary_bytes);
        }
        GLuint exported_texture(Ref resource) const noexcept {
            return m_core.exported_texture(resource);
        }

        // Typed observe: layout, ingress and edge sides stay distinct.
        // Ingress selects the continuation route (which still carries the
        // optional layout and the verbatim edge-side qualification); layout
        // without ingress selects the output-layout route; neither selects
        // the plain route.
        bool observe(const WindowObserveRequest &request) {
            if (request.ingress)
                return m_core.observe_window_with_continuations(request.input,
                    request.event_values,
                    request.result,
                    *request.ingress,
                    request.error,
                    request.edge_sides,
                    request.layout);
            if (request.layout)
                return m_core.observe_window_with_output_layout(request.input,
                    request.event_values,
                    request.result,
                    request.error,
                    *request.layout,
                    request.edge_sides);
            return m_core.observe_window(request.input,
                request.event_values,
                request.result,
                request.error,
                request.edge_sides);
        }

        // Typed project: ingress selects the continuation projection; capture
        // and worker projections are separate routes that accept no ingress
        // and say so instead of silently dropping it.
        bool project(const WindowProjectRequest &request) {
            if (request.ingress)
                return m_core.project_window_with_continuations(
                    request.input, request.frame, *request.ingress, request.error);
            return m_core.project_window(request.input, request.frame, request.error);
        }
        bool project_capture(const WindowProjectRequest &request) {
            if (request.ingress) {
                request.error = "capture projection does not accept continuation ingress";
                return false;
            }
            return m_core.project_capture(request.input, request.frame, request.error);
        }
        WindowProjectStatus project_worker(const WindowProjectRequest &request) {
            if (request.ingress) {
                request.error = "worker projection does not accept continuation ingress";
                return WindowProjectStatus::Error;
            }
            return m_core.project_worker_window(request.input, request.frame, request.error);
        }

        bool set_window_obstacles(const HyprimateWindowWorkerObstaclesV3 &obstacles) {
            return m_core.set_window_obstacles(obstacles);
        }
        const HyprimateWindowObservationV1 *capture_model_observation() const noexcept {
            return m_core.capture_model_observation();
        }
        const WindowPose *capture_pose() const noexcept {
            return m_core.capture_pose();
        }
        bool render_capture(const Source &source, const Target &target, std::string &error) {
            return m_core.render_capture(source, target, error);
        }
        void discard_capture() noexcept {
            m_core.discard_capture();
        }
        bool authorize_worker_window(std::uint64_t expected_tick,
            wasm::WindowWorkerPool &pool,
            std::string &error,
            std::uint64_t source_token = 0,
            std::uint8_t source_declarations = 0,
            bool *source_queued = nullptr) {
            return m_core.authorize_worker_window(
                expected_tick, pool, error, source_token, source_declarations, source_queued);
        }
        bool stage_worker_continuations(ContinuationIngress &ingress, std::string &error) {
            return m_core.stage_worker_continuations(ingress, error);
        }
        void revoke_window_worker() noexcept {
            m_core.revoke_window_worker();
        }
        void note_owner_frame(std::uint64_t monitor, std::uint64_t frame) noexcept {
            m_core.note_owner_frame(monitor, frame);
        }
        bool note_owner_draw(
            std::uint64_t serial, std::uint64_t monitor, std::uint64_t frame) noexcept {
            return m_core.note_owner_draw(serial, monitor, frame);
        }
        bool confirm_presented(std::uint64_t serial,
            std::uint64_t monitor,
            std::uint64_t frame,
            PresentationProvenance provenance) noexcept {
            return m_core.confirm_presented(serial, monitor, frame, provenance);
        }
        void discard_pending_presentation(
            std::uint64_t serial, std::uint64_t monitor, std::uint64_t frame) noexcept {
            m_core.discard_pending_presentation(serial, monitor, frame);
        }
        std::uint64_t select_continuation() const noexcept {
            return m_core.select_continuation();
        }
        std::uint64_t pending_drawn_serial() const noexcept {
            return m_core.pending_drawn_serial();
        }
        bool accept_window_worker_raster(std::uint64_t serial) noexcept {
            return m_core.accept_window_worker_raster(serial);
        }
        bool suspend_window_worker_for_close() noexcept {
            return m_core.suspend_window_worker_for_close();
        }
        bool suspend_window_worker_for_drawn_close(std::uint64_t serial) noexcept {
            return m_core.suspend_window_worker_for_drawn_close(serial);
        }
        WindowHandoff retire_window_worker_for_close(std::uint64_t accepted_serial) noexcept {
            return m_core.retire_window_worker_for_close(accepted_serial);
        }
        const WindowPose *retired_window_pose(std::uint64_t serial) const noexcept {
            return m_core.retired_window_pose(serial);
        }
        bool render_retired_window(const Source &source,
            const Target &target,
            std::uint64_t serial,
            unsigned presentation_width,
            unsigned presentation_height,
            std::string &error) {
            return m_core.render_retired_window(
                source, target, serial, presentation_width, presentation_height, error);
        }
        bool set_window_handoff(std::span<const std::byte> bytes, std::uint64_t producer_serial) {
            return m_core.set_window_handoff(bytes, producer_serial);
        }
        WindowHandoff take_window_handoff() noexcept {
            return m_core.take_window_handoff();
        }
        const WindowPose *window_pose(WindowPoseSelection selection) const noexcept {
            return m_core.window_pose(selection);
        }
        std::uint64_t window_worker_serial(bool staged) const noexcept {
            return m_core.window_worker_serial(staged);
        }
        bool render_window(const Source &source,
            const Target &target,
            WindowDrawMode mode,
            std::uint64_t expected_tick,
            std::string &error) {
            return m_core.render_window(source, target, mode, expected_tick, error);
        }
        bool render_window_pair(const Source &source,
            const Target &color,
            WindowDrawMode mode,
            std::uint64_t expected_tick,
            const WindowMatteTarget *matte,
            std::string &error) {
            return m_core.render_window_pair(source, color, mode, expected_tick, matte, error);
        }
    };
}  // namespace hyprimate::shader
