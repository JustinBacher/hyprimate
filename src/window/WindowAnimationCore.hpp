#pragma once

#include <array>
#include <cassert>
#include <functional>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "CloseBatch.hpp"
#include "SlotPool.hpp"
#include "WindowAnimationPort.hpp"

namespace hyprimate::animation {
    class WindowAnimationCore {
      public:
        enum class OpenPresentation { Native, Pending, Visible };
        struct MappedPhase {
            std::optional<Observation> drawn_worker_place{};
            FrameId publication_frame = 0;
            MonitorId profile_monitor = 0;
            std::uint64_t profile_generation = 0;
            std::optional<MotionKind> mapped_motion{};
            std::optional<MotionKind> pending_lifecycle_motion{};
            std::optional<End> warp_end{};
            OpenPresentation open_presentation = OpenPresentation::Native;
            bool tracks_mapped_publication = false;
            bool public_mapped_only = false;
            bool allows_mapped_blur = true;
            bool mapped_failed = false;
            bool open_alpha_settled = false;
            bool retained_no_screen_share = false;

            void claim_open() {
                if (open_presentation == OpenPresentation::Native)
                    open_presentation = OpenPresentation::Pending;
            }
        };
        struct CloseState {
            Place place{};
            bool public_close_only = false;
            bool allows_close_blur = false;
            bool allows_close_pre_blur = true;
            bool requires_posed_close_blur = false;
            bool native_close_blur = false;
            bool recenter_close = false;
        };
        enum class CaptureTarget { Owned, Native, BlankOpen };
        struct PendingCapturePhase {
            CloseState close;
            Clock::time_point since;
            CaptureTarget target;
            // A rejected tentative bind still reserves this ID until teardown.
            std::uint64_t rollback_fadeout = 0;
            RetainedCloseRecenter retained_close_recenter = RetainedCloseRecenter::None;
            bool centered_close_supported = true;
            bool drawn_worker_close = false;

            bool owns() const {
                return target != CaptureTarget::Native;
            }
            bool blank_open() const {
                return target == CaptureTarget::BlankOpen;
            }
        };
        struct DyingState {
            CloseState close;
            const std::uint64_t fadeout;
            FadeoutFacts fadeout_info;
            std::optional<ClosePreBlur> close_blur_source;
            std::optional<ContinuationCloseIdentity> continuation_close_owner;
            Box native_blur_footprint{};
            std::optional<ClosePoseReceipt> committed_close;
            std::uint64_t close_revision = 0;
            bool awaiting_close_presentation = false;
            bool centered_close = false;
            bool centered_close_presented = false;
            bool close_interior_only = false;
        };
        struct DyingOwnedPhase {
            DyingState state;
            float captured_alpha;
            bool blank_open;
            bool defer_native_suppression = false;
            FrameId close_bridge_presented_frame = 0;
        };
        struct DyingNativePhase {
            DyingState state;
        };
        struct Record {
            const WindowId origin;
            MonitorId monitor = 0;
            WorkspaceId workspace = 0;
            Clock::time_point last_step{};
            FrameId last_frame = 0;
            std::size_t stall_count = 0;
            std::uint64_t continuation_event_seed = 0;
            double captured_scale = 1;
            std::array<Clock::time_point, STALL_LIMIT> stalls{};
            Box source_device{};
            Box footprint{};
            Frame current{};
            const Handle handle;
            std::variant<MappedPhase, PendingCapturePhase, DyingOwnedPhase, DyingNativePhase> phase;
            bool stepped = false;
            bool no_screen_share = false;
            bool preserve_on_reload = false;
            bool window_lifecycle = false;
            bool ending = false;
            bool fixed_close_placement = false;

            bool is_mapped() const {
                return std::holds_alternative<MappedPhase>(phase);
            }
            bool is_pending() const {
                return std::holds_alternative<PendingCapturePhase>(phase);
            }
            bool is_owned() const {
                return std::holds_alternative<DyingOwnedPhase>(phase);
            }
            bool is_native() const {
                return std::holds_alternative<DyingNativePhase>(phase);
            }
            bool is_dying() const {
                return is_owned() || is_native();
            }
            MappedPhase &mapped() {
                return std::get<MappedPhase>(phase);
            }
            const MappedPhase &mapped() const {
                return std::get<MappedPhase>(phase);
            }
            PendingCapturePhase &pending() {
                return std::get<PendingCapturePhase>(phase);
            }
            const PendingCapturePhase &pending() const {
                return std::get<PendingCapturePhase>(phase);
            }
            DyingOwnedPhase &owned() {
                return std::get<DyingOwnedPhase>(phase);
            }
            const DyingOwnedPhase &owned() const {
                return std::get<DyingOwnedPhase>(phase);
            }
            DyingState &dying() {
                return is_owned() ? owned().state : std::get<DyingNativePhase>(phase).state;
            }
            const DyingState &dying() const {
                return is_owned() ? owned().state : std::get<DyingNativePhase>(phase).state;
            }
            const CloseState &closing() const {
                return is_pending() ? pending().close : dying().close;
            }
            std::uint64_t fadeout() const {
                if (is_pending()) return pending().rollback_fadeout;
                return is_mapped() ? 0 : dying().fadeout;
            }
            bool blank_open() const {
                return is_pending() ? pending().blank_open() : is_owned() && owned().blank_open;
            }
            void begin_capture(PendingCapturePhase &&capture);
            void bind_owned(DyingOwnedPhase &&owned_phase);
            void bind_native(DyingNativePhase &&native_phase);
            void rollback_capture(PendingCapturePhase &&capture);
        };
        struct DeferredWarpEnd {
            Handle handle;
            End why;
            WindowId origin;
        };
        // Type-erased synchronous disposal callback. The context is borrowed only
        // while the owner's lifetime ticket is alive; invalidation alone must not
        // leak the resources of a retired generation.
        struct DrawCleanup {
            void *context;
            void (*release)(void *, Handle, End, const CallbackLifetime::Ticket &);
        };
        enum class DrawUse { Pin, Mesh };
        // Pins the style and visual storage for a handle across native callbacks.
        // Nested operations on the same handle defer teardown to its oldest lease.
        class DrawLease {
            friend class WindowAnimationCore;

          public:
            ~DrawLease();
            DrawLease(const DrawLease &) = delete;
            DrawLease &operator=(const DrawLease &) = delete;
            [[nodiscard]] bool mesh_access(Handle handle) const {
                return m_linked && m_use == DrawUse::Mesh && m_handle == handle && m_ticket.valid();
            }

          private:
            DrawLease(WindowAnimationCore &core,
                Handle handle,
                CallbackLifetime::Ticket ticket,
                DrawCleanup cleanup,
                DrawUse use);
            WindowAnimationCore &m_core;
            const Handle m_handle;
            const CallbackLifetime::Ticket m_ticket;
            const DrawCleanup m_cleanup;
            const DrawUse m_use;
            DrawLease *const m_previous;
            bool m_linked = false;
            std::optional<End> m_deferred;
        };
        enum class MappedSample { Skip, Ready, Migrated };
        using SuppressNative = std::function_ref<void(std::uint64_t, bool)>;

        struct ConfigureScreen {
            config::Style kind;
            std::function_ref<bool(MonitorId)> needs_frame;
            std::function_ref<void(ScreenFacts &)> tick;
        };

        struct ConfigurePort {
            std::function_ref<std::optional<ScreenFacts>(MonitorId)> monitor_facts;
            std::function_ref<void(const Box &)> damage;
            std::function_ref<void(MonitorId)> schedule;
            std::function_ref<void(MonitorId)> recheck_scanout;
            SuppressNative suppress_native;
        };

        struct ConfigureBackend {
            std::span<const ConfigureScreen> screens;
            std::function_ref<void(Handle)> retire;
        };
        // Synchronous frame/reset ports: function_refs are borrowed only for
        // the call, so facade aggregates must bind named locals or inline
        // lambdas in the full expression that consumes them.
        struct FramePort {
            std::function_ref<bool()> warp_active;
            std::function_ref<std::optional<WindowId>()> take_expired;
            std::function_ref<void(WindowId)> forget;
        };
        struct FrameBackend {
            std::function_ref<void()> tick_screens;
            std::function_ref<void(const CallbackLifetime::Ticket &)> step_mapped;
            std::function_ref<void(Record &)> step_dying;
        };
        struct ResetPort {
            std::function_ref<std::optional<ScreenFacts>(MonitorId)> monitor_facts;
            std::function_ref<void(const Box &)> damage;
            std::function_ref<void(MonitorId)> schedule;
            SuppressNative suppress_native;
        };
        struct ResetBackend {
            std::function_ref<bool(MonitorId)> needs_frame;
            std::function_ref<void(const Record &)> retire;
            std::span<const std::function_ref<void()>> clear_screens;
        };
        void frame(
            CallbackLifetime::Ticket ticket, const FramePort &port, const FrameBackend &backend);
        void reset(bool preserve_pinned,
            CallbackLifetime &lifetime,
            const ResetPort &port,
            const ResetBackend &backend);
        bool refresh_fadeout(Handle handle,
            const std::optional<FadeoutFacts> &fadeout,
            const CallbackLifetime::Ticket &ticket,
            std::function_ref<std::optional<ScreenFacts>(MonitorId)> read_output,
            SuppressNative suppress_native);
        struct ClosePresentationHooks {
            std::function_ref<bool(Record &)> revoked;
            SuppressNative suppress_native;
            std::function_ref<void(Handle)> release_bridge;
        };
        // Borrowed retained-close receipt hooks: revoked consulted first;
        // allowed_workspace and geometry_supported are bridge-only, never invoked by pose check;
        // every hook followed by ticket/record revalidation in compiled core.
        struct RetainedCloseReceiptHooks {
            std::function_ref<bool(Record &)> revoked;
            std::function_ref<bool(MonitorId)> allowed_workspace;
            std::function_ref<bool(const Record &, const DyingView &)> geometry_supported;
            std::function_ref<std::optional<FadeoutFacts>(std::uint64_t)> read_fadeout;
        };
        bool close_bridge_receipt_valid(Handle handle,
            std::uint64_t fadeout,
            const CloseBridgeReceipt &bridge,
            const CallbackLifetime::Ticket &ticket,
            const RetainedCloseReceiptHooks &hooks);
        bool lifecycle_close_receipt_valid(Handle handle,
            std::uint64_t fadeout,
            const ClosePoseReceipt &pose,
            bool owner,
            const CallbackLifetime::Ticket &ticket,
            const RetainedCloseReceiptHooks &hooks);

        ~WindowAnimationCore();
        void admit(Record &&record);
        const Record *record_including_ending(Handle handle) const;
        const Record *record(Handle handle) const;
        Record *record(Handle handle);
        const Record *mapped_record(Handle handle) const;
        Record *mapped_record(Handle handle);
        const Record *find_pending(WindowId origin) const;
        Record *find_pending(WindowId origin);
        const Record *find_dying(std::uint64_t fadeout) const;
        static MappedSample sample_mapped(Record &entry, const FrameStamp &stamp);
        bool has_retained_style(config::Style style) const;
        bool has_pinned_record() const;
        bool needs_frame(MonitorId monitor) const;
        std::vector<Handle> reconfigure_handles(
            const Policy &current, const Policy &requested) const;

        // Only synchronous callbacks; registry cursors are recovered by admission serial.
        void retire(Handle handle,
            End why,
            bool warp_in_progress,
            std::function_ref<void(const Record &, End)> cleanup);
        std::optional<DeferredWarpEnd> take_deferred_warp_end();
        void for_each_reverse(
            const CallbackLifetime::Ticket &ticket, std::function_ref<void(Record &)> visit);
        [[nodiscard]] DrawLease borrow_draw(Handle handle,
            CallbackLifetime::Ticket ticket,
            DrawCleanup cleanup,
            DrawUse use = DrawUse::Pin);
        [[nodiscard]] bool mesh_busy(Handle handle) const;
        bool defer_draw_retirement(Handle handle, End why);

        std::size_t dying_count() const;
        bool reserves_fadeout(std::uint64_t fadeout) const;
        void add_tombstone(std::uint64_t fadeout, bool blank_open);
        void forget_tombstones(std::uint64_t fadeout);
        void clear_tombstones(
            bool preserve_blank, std::function_ref<bool(std::uint64_t)> unsuppress);
        bool suppresses(std::uint64_t fadeout) const;
        std::optional<PendingPublicClose> pending_public_close(Handle handle) const;
        static bool close_blur_allowed(const Record &entry, const FadeoutFacts &fadeout);
        static std::optional<ClosePreBlur> close_pose_blur(
            const Record &entry, const FadeoutFacts &fadeout);
        static std::optional<Box> lifecycle_close_canvas(
            const Record &entry, const DyingView &view);
        static DyingView dying_view(const Record &entry);
        void for_each_dying_view(
            const CallbackLifetime::Ticket &ticket, std::function_ref<void(DyingView)> visit) const;
        std::optional<DyingView> dying_view_for(std::uint64_t fadeout) const;

        const Policy &policy() const noexcept;
        std::uint64_t configure_revision() const noexcept;
        void configure(Policy policy, const ConfigurePort &port, const ConfigureBackend &backend);
        void confirm_public_close_presented(Handle handle,
            Clock::time_point now,
            bool submitted,
            std::function_ref<void(Handle)> interrupt);
        bool confirm_close_bridge_presented(
            Handle handle, std::uint64_t fadeout, FrameId frame, SuppressNative suppress_native);
        bool confirm_lifecycle_close_presented(Handle handle,
            std::uint64_t fadeout,
            std::uint64_t revision,
            Clock::time_point now,
            const ClosePresentationHooks &hooks);

        // Screen-frame admission preserves stable monitor iteration order.
        bool screen_frame_seen(MonitorId monitor, FrameId frame);
        std::size_t screen_frame_count() const;
        MonitorId screen_monitor_at(std::size_t index) const;
        bool screen_active(std::function_ref<bool(MonitorId)> needs_frame) const;
        void clear_screen_frame(MonitorId monitor);
        void clear_screen_frames();

      private:
        using RecordPool = CSlotPool<Record>;
        struct OrderedRecord {
            std::uint64_t serial;
            Handle handle;
            RecordPool::SHandle slot;
        };
        struct FadeoutTombstone {
            std::uint64_t fadeout;
            bool blank_open;
        };
        struct ScreenFrame {
            MonitorId monitor;
            FrameId frame;
        };
        Record *suppress_for_receipt(Record &entry, SuppressNative suppress_native);

        RecordPool m_records;
        // Admission order, including retiring records until teardown completes.
        std::vector<OrderedRecord> m_entry_order;
        std::vector<FadeoutTombstone> m_tombstones;
        std::uint64_t m_next_record = 0;
        DrawLease *m_draws = nullptr;
        std::vector<ScreenFrame> m_screen_frames;
        Policy m_policy{};
        std::uint64_t m_configure_revision = 0;
    };
}  // namespace hyprimate::animation
