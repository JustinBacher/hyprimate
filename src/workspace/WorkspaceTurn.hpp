#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "shared/Core.hpp"
#include "workspace/WorkspaceCapturePolicy.hpp"
#include "workspace/WorkspaceDirection.hpp"
#include "workspace/WorkspaceInventory.hpp"
#include "workspace/WorkspaceJourney.hpp"

namespace hyprimate::workspace {
    template <class Texture>
    struct WallpaperIdentity {
        Texture texture;
        std::uint64_t generation = 0;
        bool operator==(const WallpaperIdentity &) const = default;
    };

    template <class Texture>
    bool wallpaper_matches(std::span<const WallpaperIdentity<Texture>> source,
        std::span<const WallpaperIdentity<Texture>> destination) {
        return std::ranges::equal(source, destination);
    }

    // A turn endpoint snapshot. `workspace` is an opaque association minted by
    // the compositor bridge (see WorkspaceAssociation); the compiled turn core
    // stores and echoes it back to the port but never resolves it. The template
    // parameter survives only so bridges that still carry a concrete workspace
    // handle keep compiling; the compiled core always uses WorkspaceAssociation.
    template <class Workspace = WorkspaceAssociation>
    struct TurnComposition {
        std::int64_t identity = 0;
        Workspace workspace{};
        std::optional<std::uint32_t> numbered;
        bool special = false;
        std::uint32_t logical_order = 0;
        std::uint64_t placement = 0;
        std::uint64_t owner = 0;
        double monitor_x = 0;
        double monitor_y = 0;
        double monitor_width = 1;
        double monitor_height = 1;
        [[nodiscard]] JourneyEndpoint endpoint() const {
            return {.identity = identity,
                .numbered = numbered,
                .special = special,
                .logical_order = logical_order,
                .placement = placement,
                .owner = owner,
                .monitor_x = monitor_x,
                .monitor_y = monitor_y,
                .monitor_width = monitor_width,
                .monitor_height = monitor_height};
        }
    };

    enum class HudReplay { Bottom, Blur, Top, Overlay, Popups, RestoreBlur };
    struct InactiveSourceFacts {
        bool monitor = true;
        bool source = true;
        bool active_special = false;
        bool popup = false;
        bool shell_matches = true;
    };
    struct MutationFacts {
        bool enabled = false;
        int capture_depth = 0;
        int mutation_depth = 0;
    };

    struct StagedMutationFacts {
        bool ready = false;
        bool same_lifecycle = false;
        bool same_turn = false;
        bool same_revision = false;
    };
    constexpr bool staged_mutation_current(const StagedMutationFacts &facts) {
        return facts.ready && facts.same_lifecycle && facts.same_turn && facts.same_revision;
    }
    // Bundled-style timing replaces the same built-in journey. Explicit
    // authored packages retain the standard stall limit, even when selecting it.
    constexpr double configured_frame_gap(
        double style_gap, bool authored, bool bundled_style_timing) {
        return !authored || bundled_style_timing ? std::max(STALL_SECONDS, style_gap)
                                                 : STALL_SECONDS;
    }

    struct LatchedShaderFacts {
        bool active = false;
        bool has_program = false;
        bool usable = false;
    };
    constexpr bool preserve_latched_shader_pair(const LatchedShaderFacts &facts) {
        return facts.active && facts.has_program && facts.usable;
    }

    struct DestinationAdmissionFacts {
        bool new_pair_admitted = false;
        bool active_pair = false;
        std::int64_t requested = 0;
        std::int64_t source = 0;
        std::int64_t destination = 0;
    };
    constexpr bool transition_destination_allowed(const DestinationAdmissionFacts &facts) {
        return facts.new_pair_admitted ||
               (facts.active_pair &&
                   (facts.requested == facts.source || facts.requested == facts.destination));
    }
    struct QueueFacts {
        bool monitor = false;
        int capture_depth = 0;
        bool capture = false;
        bool snapshot = false;
        bool read_only = false;
    };
    struct NativePrimeFacts {
        bool enabled = false;
        bool output_configured = false;
        bool presented = false;
    };
    struct FloatingFacts {
        std::int64_t identity = 0;
        std::array<double, 4> rect{};
        float opacity = 1.F;
        double order = 0.0;
    };
    struct FloatingPresentation {
        std::size_t index = 0;
        bool stale = false;
        std::optional<std::size_t> previous = std::nullopt;
        FloatingFacts facts;
        float live_mix = 1.F;
    };

    // Narrow, typed boundary between the compiled WorkspaceTurn core and a
    // compositor. Workspaces cross it only as TurnComposition snapshots whose
    // `workspace` member is an opaque WorkspaceAssociation minted and resolved
    // by the bridge; the core never sees a compositor workspace type.
    class IWorkspaceTurnPort {
      public:
        using Workspace = WorkspaceAssociation;
        using Composition = TurnComposition<WorkspaceAssociation>;

        virtual ~IWorkspaceTurnPort() = default;
        IWorkspaceTurnPort(const IWorkspaceTurnPort &) = delete;
        IWorkspaceTurnPort &operator=(const IWorkspaceTurnPort &) = delete;

        [[nodiscard]] virtual bool buffers(bool active) = 0;
        [[nodiscard]] virtual double duration(
            const JourneyEndpoint &from, const JourneyEndpoint &destination, double base) = 0;
        // Timing for the queued pair after a landing, if the bridge supplies one.
        [[nodiscard]] virtual std::optional<std::pair<double, Transition::Curve>> next_pair(
            const JourneyEndpoint &from, const JourneyEndpoint &destination) = 0;
        [[nodiscard]] virtual WorkspaceTravel travel() const = 0;
        [[nodiscard]] virtual double live_boundary() const = 0;
        [[nodiscard]] virtual bool reuse_captures() const = 0;
        [[nodiscard]] virtual double max_frame_gap() const = 0;
        [[nodiscard]] virtual bool layered() const = 0;
        [[nodiscard]] virtual bool native_hud() const = 0;
        [[nodiscard]] virtual double now() const = 0;
        [[nodiscard]] virtual bool scene_safe() = 0;
        [[nodiscard]] virtual bool hud_safe() = 0;
        [[nodiscard]] virtual InactiveSourceFacts inactive_source_facts(
            const Composition &composition) = 0;
        [[nodiscard]] virtual bool clone_capture(CaptureKind kind) = 0;
        virtual void release_blend(CaptureKind kind) = 0;
        [[nodiscard]] virtual bool capture_inactive_source(const Composition &composition) = 0;
        [[nodiscard]] virtual bool capture(CaptureKind kind, const Composition &composition) = 0;
        virtual void swap_slots() = 0;
        virtual void damage() = 0;
        virtual void diagnostic(std::string_view reason) = 0;
        virtual void landed() = 0;

      protected:
        IWorkspaceTurnPort() = default;
    };

    // Narrow port for floating-window presentation during a capture blend.
    class IFloatingPresentationPort {
      public:
        virtual ~IFloatingPresentationPort() = default;
        IFloatingPresentationPort(const IFloatingPresentationPort &) = delete;
        IFloatingPresentationPort &operator=(const IFloatingPresentationPort &) = delete;

        [[nodiscard]] virtual std::size_t old_count() const = 0;
        [[nodiscard]] virtual std::size_t live_count() const = 0;
        [[nodiscard]] virtual FloatingFacts old_window(std::size_t index) const = 0;
        [[nodiscard]] virtual FloatingFacts live_window(std::size_t index) const = 0;
        virtual void begin(std::size_t count) = 0;
        virtual void emit(const FloatingPresentation &command) = 0;

      protected:
        IFloatingPresentationPort() = default;
    };

    // Explicit successful queue result: the issued ticket together with the turn
    // revision at issue time. std::nullopt from queue() means no ticket exists;
    // a ticket whose revision no longer matches the turn is stale and rejected.
    struct TurnTicket {
        std::uint64_t ticket = 0;
        std::uint64_t revision = 0;
    };

    class WorkspaceTurn {
      public:
        using Composition = TurnComposition<WorkspaceAssociation>;
        explicit WorkspaceTurn(IWorkspaceTurnPort &port);
        WorkspaceTurn(const WorkspaceTurn &) = delete;
        WorkspaceTurn &operator=(const WorkspaceTurn &) = delete;

        [[nodiscard]] static bool intercept_mutation(const MutationFacts &facts);
        [[nodiscard]] static bool queue_context(const QueueFacts &facts);
        [[nodiscard]] static bool prime_native(const NativePrimeFacts &facts);

        struct StageReceipt {
            bool ready = false;
            std::uint64_t revision = 0;
            operator bool() const noexcept {
                return ready;
            }
        };
        StageReceipt stage(const Composition &current);
        void release_gesture();
        std::optional<std::uint64_t> begin(Composition before,
            Composition after,
            double base_duration,
            Transition::Curve curve,
            std::optional<Direction> native_direction = std::nullopt);

        enum class FrameOutcome { Continued, Finished, Superseded };
        // A slow completed render is not an idle frame gap.
        FrameOutcome frame(
            const Composition &current, double elapsed, double completed_render = 0.0);

        enum class Presentation { Skipped, Cancelled, Displayed, FirstDisplay };
        struct PresentationSample {
            std::uint64_t generation;
            std::uint64_t tick;
            double progress;
            double elapsed;
            double delta;
            double duration;
            Direction direction;

            bool operator==(const PresentationSample &) const = default;
        };
        // Inspect an issued frame without consuming its ticket or advancing presentation time.
        [[nodiscard]] std::optional<PresentationSample> queued_sample(TurnTicket ticket) const;
        using TurnResolver = std::function_ref<WorkspaceTurn *()>;
        using FrameDraw = std::function_ref<bool(
            const PresentationSample &, std::function_ref<bool()> may_present)>;
        // Draw once. The callback must recheck authorization before submitting output;
        // re-resolve after it returns to avoid updating a replacement turn.
        static Presentation draw_queued(
            std::optional<TurnTicket> ticket, TurnResolver resolve, FrameDraw draw);

        template <class History, class Observation, class Copy>
        static void observe_wallpaper(
            History &history, const Observation &observation, Copy &&copy) {
            history.remember(observation.workspace,
                observation.monitor,
                observation.signature,
                std::forward<Copy>(copy));
        }

        void prepare_inventory(IWorkspaceInventoryPort &port);

        void presented(bool success);
        void cancel(std::string_view reason = {});

        // On success returns the issued ticket paired with the revision it was
        // issued at; on any gate, prepare or reentrant-invalidation failure
        // returns std::nullopt and no ticket is live.
        std::optional<TurnTicket> queue(bool resources_ready, std::function_ref<bool()> prepare);
        void replay_hud(std::function_ref<void(HudReplay)> replay) const;
        [[nodiscard]] double blend_mix(CaptureKind kind);
        // SceneStack starts fading history only after the first mix-zero draw succeeds.
        void start_presented_blend(CaptureKind kind);

        bool present_floating(CaptureKind kind, IFloatingPresentationPort &port, double mix);
        [[nodiscard]] bool active() const {
            return m_active;
        }
        [[nodiscard]] std::uint64_t revision() const {
            return m_revision;
        }
        [[nodiscard]] bool drawable() const {
            return m_active && m_destination_ready;
        }
        [[nodiscard]] bool previews_current(std::uint64_t revision,
            std::function_ref<bool(WorkspaceAssociation, std::uint64_t)> owns) const;
        [[nodiscard]] double progress() const;
        [[nodiscard]] Direction direction() const;
        [[nodiscard]] const Composition &source() const {
            return m_source;
        }
        [[nodiscard]] const Composition &destination() const {
            return m_destination;
        }
        [[nodiscard]] bool presented_once() const {
            return m_presented;
        }
        void invalidate_callbacks();

      private:
        [[nodiscard]] PresentationSample presentation_sample() const;
        void start_presentation_clock(double duration);
        void cancel_impl(std::string_view reason, bool invalidate);
        bool sample_transition(
            std::uint64_t revision, std::function_ref<void(Transition &)> sample);
        void invalidate_frame();
        struct BlendState {
            double started = 0.0;
            double start_distance = 0.0;
            double mix = 0.0;
            bool active = false;
            bool cached = false;
            bool indexed = false;
            std::vector<std::pair<std::int64_t, std::size_t>> old_order;
            std::vector<std::uint8_t> matched;
            std::vector<FloatingPresentation> commands;
        };
        using Blend = BlendState;
        static void index_floating(BlendState &blend, const IFloatingPresentationPort &port);
        static void append_retired_floating(
            BlendState &blend, const IFloatingPresentationPort &port, double mix);
        static void preserve_logical_hop(Composition &before, Composition &after);

        Blend &blend_state(CaptureKind kind);
        void reset_blend(CaptureKind kind);
        bool should_refresh(CaptureKind kind);
        bool begin_refresh(CaptureKind kind);
        bool capture(CaptureKind kind, const Composition &composition);
        bool refresh_inactive_source();

        WorkspaceInventory m_inventory;
        BlendState m_source_blend;
        BlendState m_destination_blend;
        IWorkspaceTurnPort *m_port;
        std::uint64_t m_queued = 0;
        std::uint64_t m_drawing = 0;
        std::uint64_t m_revision = 0;
        Composition m_source{};
        Composition m_destination{};
        std::optional<Composition> m_pending;
        Direction m_pending_direction = Direction::Forward;
        Transition m_transition;
        WorkspaceMotion m_last_presented;
        std::optional<double> m_retarget_time;
        Transition::Curve m_curve;
        double m_duration = 0.0;
        std::uint64_t m_generation = 0;
        std::uint64_t m_presented_frames = 0;
        double m_elapsed = 0.0;
        double m_presented_elapsed = 0.0;
        double m_pair_duration = 0.0;
        std::int64_t m_staged_identity = 0;
        bool m_active = false;
        bool m_presented = false;
        bool m_destination_ready = false;
        bool m_staged = false;
    };

    // Per-monitor registry of turns. The monitor key is an opaque token supplied
    // by the bridge (e.g. a monitor id or a hashed handle); the registry only
    // compares and stores it.
    class WorkspaceTurns {
      public:
        using Turn = WorkspaceTurn;
        std::shared_ptr<Turn> get(std::uint64_t monitor, IWorkspaceTurnPort &port);
        Turn *find(std::uint64_t monitor);
        // A renderer callback may remove the registry entry while a capture is on the stack.
        [[nodiscard]] std::shared_ptr<Turn> pin(std::uint64_t monitor) const;
        void remove(std::uint64_t monitor);
        void clear();
        void configure(bool enabled,
            std::uint64_t style,
            double duration,
            std::string_view curve_name,
            bool settings_changed,
            std::function_ref<std::optional<Transition::Curve>(std::string_view)> resolve);
        void reload();
        [[nodiscard]] bool enabled() const {
            return m_enabled && static_cast<bool>(m_curve);
        }
        [[nodiscard]] double duration() const {
            return m_duration;
        }
        [[nodiscard]] const Transition::Curve &curve() const {
            return m_curve;
        }

      private:
        std::unordered_map<std::uint64_t, std::shared_ptr<Turn>> m_turns;
        std::uint64_t m_configuration_revision = 0;
        std::uint64_t m_style = 0;
        double m_duration = 0.0;
        std::string m_curve_name;
        Transition::Curve m_curve;
        bool m_enabled = false;
        bool m_curve_dirty = true;
    };

}  // namespace hyprimate::workspace
