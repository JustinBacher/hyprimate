#pragma once

#include <cstdint>
#include <variant>

#include "WindowLifecycle.hpp"

namespace hyprimate::shader::gles_detail {
    // Per-draw execution routing, passed explicitly to Instance::render_impl
    // instead of mutable Impl side channels. capture_lane_role remains the
    // persistent identity of a capture lane; this context only declares the
    // responsibility of an individual draw.
    struct RenderExecutionContext {
        enum class Route {
            // Ordinary single-target draw. Never replays a pair matte, never
            // holds owner promotion, and never publishes a capture pose.
            Normal,
            // First (color) draw of an owner pair. Promotion is deferred
            // until the matte draw publishes the pair atomically.
            PairFirst,
            // Read-only replay that renders the pair's blur matte. May select
            // the staged pose instead of the committed one.
            PairMatte,
            // Private capture-lane draw: consumes the staged pose without
            // stepping simulation or promoting the parent instance.
            CaptureLane,
        };

        Route route = Route::Normal;
        // PairMatte only: replay the staged pose rather than the committed one.
        bool staged = false;
        // Pair draws only: hold owner promotion (and its worker receipt)
        // until the matte has published. Mirrors the pair's owner mode.
        bool defer_promotion = false;
        // Out parameter of a PairFirst draw: the window Update phase wrote
        // stateful outputs, so a failed matte must fault the instance rather
        // than expose the previous pose over the reused buffers.
        bool pair_stateful_update = false;

        bool pair_replay_active() const noexcept {
            return route == Route::PairMatte;
        }
        bool pair_replay_staged() const noexcept {
            return route == Route::PairMatte && staged;
        }
        bool defer_pair_promotion() const noexcept {
            return defer_promotion;
        }
        bool capture_lane() const noexcept {
            return route == Route::CaptureLane;
        }

        static RenderExecutionContext normal() noexcept {
            return {};
        }
        static RenderExecutionContext pair_first(bool owner) noexcept {
            RenderExecutionContext context;
            context.route = Route::PairFirst;
            context.defer_promotion = owner;
            return context;
        }
        static RenderExecutionContext pair_matte(bool staged_pose, bool owner) noexcept {
            RenderExecutionContext context;
            context.route = Route::PairMatte;
            context.staged = staged_pose;
            context.defer_promotion = owner;
            return context;
        }
        static RenderExecutionContext capture() noexcept {
            RenderExecutionContext context;
            context.route = Route::CaptureLane;
            return context;
        }
    };

    // Typed per-draw requests replacing the legacy mutable flag combinations
    // passed to render_impl. Each alternative carries only the fields valid
    // for that draw, so invalid combinations are impossible by construction.
    // OrdinaryRequest replaces the legacy normal-draw flags (no source-free,
    // continuation, lifecycle, capture, retired or diagnostic flag set);
    // only simulation advancement remains variable.
    struct OrdinaryRequest {
        bool advance_simulation = false;
    };
    // SourceFreeRequest replaces the legacy source-free draw (source-free
    // flag only); only simulation advancement remains variable.
    struct SourceFreeRequest {
        bool advance_simulation = false;
    };
    // ContinuationUpdateRequest replaces the legacy continuation-update flag
    // alone (no continuation-draw or other mode flag set).
    struct ContinuationUpdateRequest {};
    // ContinuationDrawRequest replaces the legacy continuation-draw flag
    // alone (no continuation-update or other mode flag set).
    struct ContinuationDrawRequest {};
    // LifecycleRequest replaces the legacy lifecycle mode, expected-tick and
    // execution-context flag combination. execution is a reference because a
    // PairFirst draw reports pair_stateful_update back to the caller.
    struct LifecycleRequest {
        WindowDrawMode mode;
        std::uint64_t expected_tick;
        RenderExecutionContext &execution;
    };
    // CaptureRequest replaces the legacy capture-lane flag alone (no
    // simulation advancement, promotion or other mode flag set).
    struct CaptureRequest {
        RenderExecutionContext execution = RenderExecutionContext::capture();
    };
    // RetiredRequest replaces the legacy retired flag plus its serial and
    // presentation-size fields, which are meaningless for any other draw.
    struct RetiredRequest {
        std::uint64_t serial;
        unsigned presentation_width;
        unsigned presentation_height;
    };
    // DiagnosticSolverRequest replaces the legacy diagnostic-solver flag
    // plus its expected tick, which is meaningless for any other draw.
    struct DiagnosticSolverRequest {
        std::uint64_t expected_tick;
    };
    using RenderRequest = std::variant<OrdinaryRequest,
        SourceFreeRequest,
        ContinuationUpdateRequest,
        ContinuationDrawRequest,
        LifecycleRequest,
        CaptureRequest,
        RetiredRequest,
        DiagnosticSolverRequest>;
}  // namespace hyprimate::shader::gles_detail
