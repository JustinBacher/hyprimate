#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <utility>

#include "CloseBatch.hpp"
#include "IWindowEffectBackend.hpp"
#include "IWindowPort.hpp"
#include "TrackedWindows.hpp"
#include "WindowAnimationCore.hpp"
#include "WindowAnimationFacts.hpp"
#include "WindowAnimationPort.hpp"
#include "WindowMappedAdmission.hpp"
#include "WindowNativeValues.hpp"
#include "WindowWarpLifetime.hpp"

namespace hyprimate::animation {
    namespace detail {
        bool finite_box(const Box &box) noexcept;
        bool current_output_matches(const IWindowPort &port, const Observation &observation);
    }  // namespace detail

    // Compiled (non-template) animation orchestrator. Style behavior arrives
    // through IWindowEffectBackend instances (one per style, in admission
    // order); native host services arrive through IWindowPort. The portable
    // core, callback tickets, and tracked-window registry are unchanged from
    // the former templated facade. Per-style settings forwarding stays with
    // the adapters that own the concrete backends.
    class WindowAnimationRuntime {
      public:
        using Canvas = WindowCanvas;
        WindowAnimationRuntime(IWindowPort &port,
            std::span<IWindowEffectBackend *const> backends,
            std::uint64_t initial_seed = 0)
            : m_port(port), m_backends(backends), m_seed(initial_seed) {
        }
        ~WindowAnimationRuntime() = default;
        WindowAnimationRuntime(const WindowAnimationRuntime &) = delete;
        WindowAnimationRuntime &operator=(const WindowAnimationRuntime &) = delete;
        WindowAnimationRuntime(WindowAnimationRuntime &&) = delete;
        WindowAnimationRuntime &operator=(WindowAnimationRuntime &&) = delete;

        void configure(const Policy &policy);
        void track(NativeWindowRef window);
        void unmap(WindowId window_id);
        void destroyed(WindowId window_id);
        void close(WindowId window_id, Clock::time_point now);
        void bind_fadeout(WindowId window_id, const FadeoutFacts &fadeout, OwnedWindowImage image);
        void frame(const FrameStamp &stamp);
        // Restore plugin-driven bodies before capturing either endpoint of a turn.
        bool prepare_workspace_capture(MonitorId monitor);
        void before_window(WindowId window_id,
            Canvas &canvas,
            MonitorId render_monitor = 0,
            FrameId render_frame = 0);
        void before_windows(MonitorId monitor, Canvas &canvas);
        void after_windows(MonitorId monitor, Canvas &canvas);
        bool needs_frame(MonitorId monitor) const;
        void monitor_changed(MonitorId monitor);
        void monitor_removed(MonitorId monitor);
        void reload();
        bool active(Handle handle) const;
        std::optional<Frame> view(Handle handle) const;
        std::optional<Frame> mapped_view(Handle handle) const;
        [[nodiscard]] bool mapped_blur_safe(Handle handle) const;
        std::optional<Handle> pending_for(WindowId window_id) const;
        // Frozen placement for checking the snapshot producer before retaining pixels.
        std::optional<PendingPublicClose> pending_public_close(Handle handle) const;
        std::optional<FadeoutFacts> continuation_close_facts(std::uint64_t fadeout) const;
        void interrupt_public_close(Handle handle);
        void confirm_public_close_presented(Handle handle, Clock::time_point now, bool submitted);
        // Fault a mapped owner without destroying the transformer executing the callback.
        void fail_mapped_lifecycle(Handle handle, MonitorId owner_monitor);
        bool confirm_lifecycle_close_presented(
            Handle handle, std::uint64_t fadeout, std::uint64_t revision, Clock::time_point now);
        bool lifecycle_close_receipt_valid(
            Handle handle, std::uint64_t fadeout, const ClosePoseReceipt &pose, bool owner);
        bool close_bridge_receipt_valid(
            Handle handle, std::uint64_t fadeout, const CloseBridgeReceipt &bridge);
        bool confirm_close_bridge_presented(
            Handle handle, std::uint64_t fadeout, const CloseBridgeReceipt &bridge);
        bool confirm_mapped_worker_presented(Handle handle, const Draw<Canvas> &draw);
        // Best-effort private draw checkpoint; never compositor acceptance.
        bool confirm_mapped_worker_drawn(Handle handle, const Draw<Canvas> &draw);
        bool confirm_mapped_worker_best_effort(
            Handle handle, std::uint64_t serial, MonitorId monitor, FrameId frame);
        void discard_mapped_worker_presentation(
            Handle handle, std::uint64_t serial, MonitorId monitor, FrameId frame);
        // Pass each view by value. Nested callbacks may retire or admit closes.
        void for_each_dying_view(std::function_ref<void(DyingView)> function) const;
        // Allocation-free value lookup for reentrant close-renderer collection.
        std::optional<DyingView> dying_view_for(std::uint64_t fadeout) const;
        bool suppresses(std::uint64_t fadeout) const;
        void native_finished(std::uint64_t fadeout);
        Box extents(Handle handle, const Box &capture) const;
        Box planned_extents(Handle handle, const Box &capture) const;
        [[nodiscard]] bool allows_draw(const Canvas &canvas) const {
            return m_core.policy().during_workspace_switch || !canvas.workspace_switch();
        }
        bool draw(Handle handle, const Draw<Canvas> &draw);
        bool tail_allowed(Handle handle, const Canvas &canvas, bool retained_no_screen_share) const;
        bool draw_tail(Handle handle, const Draw<Canvas> &draw, bool retained_no_screen_share);
        bool display_tail(Handle handle,
            const Draw<Canvas> &draw,
            bool retained_no_screen_share,
            std::function_ref<void()> display);
        void detach_transformers();
        void end_all();
        [[nodiscard]] CallbackLifetime::Ticket callback_ticket() const {
            return m_callbacks.ticket();
        }
        // A successful transform is only an offscreen receipt. A final, executed
        // native display pass consumes receipts; captures/snapshots must not call it.
        void profile_transformed(Handle handle, MonitorId monitor);
        void profile_frame_presented(MonitorId monitor);

      private:
        struct Tracked {
            NativeWindowRef window;
            WindowId id = 0;
            std::uint64_t incarnation = 0;
            std::optional<Observation> previous;
            Clock::time_point previous_sample{};
            std::optional<Handle> handle;
            TrackedAdmissionState admission{};
            bool expired = false;
            bool driven = false;
            std::optional<config::Style> interrupted_drawn_open{};
            bool workspace_movement = false;
            bool tail_capture_valid = false;
            Box tail_capture{};
            Box goal{}, last_warp{};
        };
        using Record = WindowAnimationCore::Record;
        using MappedPhase = WindowAnimationCore::MappedPhase;
        using OpenPresentation = WindowAnimationCore::OpenPresentation;
        using CaptureTarget = WindowAnimationCore::CaptureTarget;
        using DyingState = WindowAnimationCore::DyingState;
        // Backend lookup by handle style; invokes only when the backend owns
        // the slot. selected() invokes for the backend registered under kind.
        bool visit(Handle handle, std::function_ref<void(IWindowEffectBackend &)> function);
        bool visit(
            Handle handle, std::function_ref<void(const IWindowEffectBackend &)> function) const;
        bool selected(config::Style kind, std::function_ref<void(IWindowEffectBackend &)> function);
        Tracked *tracked(WindowId window_id);
        const Tracked *tracked(WindowId window_id) const;
        void for_each_entry_reverse(std::function_ref<void(Record &)> function) {
            m_core.for_each_reverse(callback_ticket(), function);
        }
        const Record *record_including_ending(Handle handle) const {
            return m_core.record_including_ending(handle);
        }
        Record *record(Handle handle) {
            return m_core.record(handle);
        }
        const Record *record(Handle handle) const {
            return m_core.record(handle);
        }
        Record *mapped_record(Handle handle) {
            return m_core.mapped_record(handle);
        }
        const Record *mapped_record(Handle handle) const {
            return m_core.mapped_record(handle);
        }
        void abort_capture(Handle handle);
        // True when any registered backend reports a needed screen frame.
        bool screen_needs_frame(MonitorId monitor) const;
        DyingView dying_view(const Record &entry) const {
            return WindowAnimationCore::dying_view(entry);
        }
        struct InFlightDraw {
            InFlightDraw(WindowAnimationRuntime &module,
                Handle draw_handle,
                WindowAnimationCore::DrawUse use = WindowAnimationCore::DrawUse::Pin)
                : lease(module.m_core.borrow_draw(draw_handle,
                      module.callback_ticket(),
                      {&module,
                          [](void *context,
                              Handle handle,
                              End why,
                              const CallbackLifetime::Ticket &ticket) {
                              auto &owner = *static_cast<WindowAnimationRuntime *>(context);
                              owner.end_style(handle, why);
                              if (ticket.alive()) owner.m_port.release_visuals(handle);
                          }},
                      use)) {
            }
            WindowAnimationCore::DrawLease lease;
        };
        void end_style(Handle handle, End why);
        void warp_body(
            const NativeWindowRef &window, WindowId id, std::uint64_t incarnation, const Box &box);
        void detach_transformer(const NativeWindowRef &window, Handle handle);
        std::optional<Handle> acquire(Tracked &tracked,
            const Observation &observation,
            std::uint64_t seed,
            config::Style kind);
        void end(Handle handle, End why);
        void finish_retirement(const Record &item, End why);
        void reset(bool preserve_pinned);
        bool public_mapped_source_allowed(
            const Tracked &window, const Observation &observation) const;
        bool supports_output_geometry_changes(Handle handle) const;
        std::optional<Observation> mapped_worker_source(Handle handle) const;
        bool mapped_worker_draw_valid(
            Handle handle, const Draw<Canvas> &draw, Observation *observation = nullptr) const;
        void release_drive(Tracked &tracked);
        void interrupt_mapped(Handle handle);
        bool apply(Tracked &tracked, const Observation &observation, const Effects &effects);
        void tick_screens(const FrameStamp &stamp);
        void tick_screen(IWindowEffectBackend &backend, ScreenFacts &facts, MonitorId monitor);
        bool usable_observation(Tracked &window, const std::optional<Observation> &observation);
        std::optional<Observation> sample_window(Tracked &window, const FrameStamp &stamp);
        // Native or exclusive Open interpolation toward the opening goal; not a move/resize
        // request.
        bool open_interpolation(
            const Tracked &window, const Observation &observation, const Motion &motion) const;
        std::optional<MotionKind> motion_kind(const Tracked &window,
            const Observation &observation,
            const std::optional<Motion> &motion) const;
        // A move or resize of a window its effect drives. It shows no motion, because the
        // effect replaces the compositor's position every frame.
        static std::optional<MotionKind> retargeted_motion(
            const Tracked &window, const Observation &observation) noexcept;
        void begin_mapped(Tracked &window,
            std::optional<Observation> &observation,
            const std::optional<Motion> &motion,
            std::optional<MotionKind> active_motion,
            std::optional<config::Style> motion_style_override,
            bool open_interpolation);
        void present_mapped(Tracked &window, Record &entry, const Observation &observation);
        void frame_mapped(Tracked &window, const FrameStamp &stamp);
        bool lifecycle_close_geometry_allowed(const Record &entry, const DyingView &view) const;
        void damage_dying(Record &entry, const DyingView &view);
        void damage_native_close_blur(Record &entry, const FadeoutFacts *fadeout);
        bool public_close_revoked(Record &entry);
        void frame_dying(Record &entry, const FrameStamp &stamp);
        std::uint64_t next_seed() noexcept;
        IWindowPort &m_port;
        std::span<IWindowEffectBackend *const> m_backends;
        TrackedWindows<Tracked> m_tracked;
        WindowAnimationCore m_core;
        // Continuation authority is revoked even when reload preserves a
        // pinned animation and its general callback ticket remains valid.
        std::uint64_t m_continuation_revision = 0;
        std::uint64_t m_seed = 0;
        CallbackLifetime m_callbacks;
        using NativeWarp = WindowWarpLifetime<NativeWindowRef>;
        NativeWarp m_warps;
    };
}  // namespace hyprimate::animation
