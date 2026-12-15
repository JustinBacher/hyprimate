#pragma once

#include <cstdint>
#include <functional>
#include <optional>

#include "WindowAnimationCore.hpp"
#include "WindowAnimationFacts.hpp"
#include "WindowAnimationGeometry.hpp"

namespace hyprimate::animation {
    // Borrowed identity of the tracked window behind a mapped worker source.
    // The port window reference and callback ticket stay in the façade adapter
    // that builds the hooks; reborrow hooks re-resolve the tracked entry from
    // these facts on every call.
    struct MappedWorkerSourceBorrow {
        WindowId origin = 0;
        std::uint64_t incarnation = 0;
    };

    // Synchronous source hooks, invoked by worker_source in the original
    // observe/reborrow order. Every hook is required and has no default:
    // an absent source is a denial, never a permissive fallback.
    struct MappedWorkerSourceHooks {
        // Mapped record origin, or nothing when no mapped record exists.
        std::function_ref<std::optional<WindowId>()> origin;
        // Tracked window for `origin` owned by this handle, or nothing.
        std::function_ref<std::optional<MappedWorkerSourceBorrow>(WindowId)> borrow;
        std::function_ref<std::optional<Observation>(const MappedWorkerSourceBorrow &)> observe;
        // Ticket still valid, mapped record present, tracked incarnation current.
        std::function_ref<bool(const MappedWorkerSourceBorrow &)> still_mapped;
        // A recorded previous observation exists for the borrowed window.
        std::function_ref<bool(const MappedWorkerSourceBorrow &)> has_previous;
        std::function_ref<bool(const MappedWorkerSourceBorrow &, const Observation &)>
            source_allowed;
        std::function_ref<bool(const MappedWorkerSourceBorrow &)> blur_required;
    };

    // Canvas-free facts copied from a worker draw pass. Reading them has no
    // side effects; every canvas or port query stays behind a lazy hook below
    // so the admission short-circuit order is unchanged.
    struct MappedWorkerDrawFacts {
        bool has_canvas = false;
        bool has_image = false;
        bool real_pass = false;
        bool includes_desktop_pixels = false;
        Box source{};
        double scale = 1;
        std::uint32_t output_transform = 0;
        MonitorId monitor = 0;
        WindowId window = 0;
        FrameId frame = 0;
        std::uint64_t close_bridge_serial = 0;
        std::uint64_t worker_raster_serial = 0;
    };

    struct MappedWorkerDrawHooks {
        std::function_ref<bool()> canvas_is_live;
        std::function_ref<bool()> canvas_captures_pixels;
        std::function_ref<bool()> draw_allowed;
        std::function_ref<bool()> canvas_blur_mask;
        std::function_ref<std::optional<Observation>()> worker_source;
        // Recorded previous observation for `origin`, or nullptr. The
        // observation is borrowed only for the following comparisons,
        // never across a host or style callback.
        std::function_ref<const Observation *(WindowId)> recorded_previous;
    };

    struct MappedWorkerDrawnHooks {
        std::function_ref<bool()> drawn_close_supported;
        std::function_ref<bool()> workspace_switch;
        // Validates the draw and writes the admitted observation to the out.
        std::function_ref<bool(Observation &)> draw_valid;
        // Recorded previous observation for `origin`, or nullptr. The
        // observation is borrowed only for the following comparisons,
        // never across a host or style callback.
        std::function_ref<const Observation *(WindowId)> recorded_previous;
        // Style-specific confirmation dispatch, owned by the façade.
        std::function_ref<bool()> confirm_by_style;
    };

    struct MappedWorkerBestEffortHooks {
        std::function_ref<bool()> workspace_switch;
        std::function_ref<bool()> session_unlocked;
        std::function_ref<std::optional<Observation>()> worker_source;
        // Style-specific confirmation dispatch, owned by the façade.
        std::function_ref<bool()> confirm_by_style;
    };

    // Compiled sequencing for mapped worker source admission, draw admission,
    // and confirmation. Canvas queries and style dispatch stay in the façade
    // behind the hooks above; this controller owns only gate order, the
    // recorded-vs-fresh geometry comparisons, and placement recording.
    class WindowMappedPublication {
      public:
        static std::optional<Observation> worker_source(const MappedWorkerSourceHooks &hooks);
        static bool draw_valid(const MappedWorkerDrawFacts &facts,
            const MappedWorkerDrawHooks &hooks,
            Observation *validated,
            const WindowAnimationCore &core,
            Handle handle);
        static bool confirm_drawn(
            const MappedWorkerDrawnHooks &hooks, WindowAnimationCore &core, Handle handle);
        static bool confirm_best_effort(std::uint64_t serial,
            MonitorId monitor,
            FrameId frame,
            const MappedWorkerBestEffortHooks &hooks,
            const WindowAnimationCore &core,
            Handle handle);
    };
}  // namespace hyprimate::animation
