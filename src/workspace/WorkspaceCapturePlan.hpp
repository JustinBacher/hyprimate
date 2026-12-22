#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

namespace hyprimate::workspace {

    struct CaptureFeatures {
        bool wallpaper = false;
        bool layered = false;
        bool individual = false;
        bool native_hud = false;
        bool strict_boundaries = false;
        bool verify_boundary_copies = false;
    };

    struct CaptureSafetyFacts {
        bool session_available = true;
        bool locked = false;
        bool input_available = true;
        bool exclusive_input = false;
        bool input_method = false;
        bool non_window_focus = false;
        bool protected_content = false;
        bool invalid_fadeout = false;
    };

    constexpr bool capture_scene_safe(const CaptureSafetyFacts &facts) {
        return facts.session_available && !facts.locked && facts.input_available &&
               !facts.exclusive_input && !facts.input_method && !facts.non_window_focus &&
               !facts.protected_content && !facts.invalid_fadeout;
    }

    struct InputMethodFacts {
        bool preedit_active = false;  // Non-empty preedit on the active input method.
        bool popup_mapped = false;  // At least one input method popup is mapped.
    };

    // An input method only collides with a captured-and-replayed scene while it shows
    // on-screen UI: a live preedit or a mapped popup. A connected idle IME (e.g. a
    // passthrough engine) exposes no surfaces and must not block capture.
    constexpr bool input_method_composing(const InputMethodFacts &facts) {
        return facts.preedit_active || facts.popup_mapped;
    }

    // True only when the input method is the sole fact blocking an otherwise safe
    // scene: used to surface IME-caused declines at WARN rather than DEBUG.
    constexpr bool input_method_blocking(const CaptureSafetyFacts &facts) {
        return facts.input_method && facts.session_available && !facts.locked &&
               facts.input_available && !facts.exclusive_input && !facts.non_window_focus &&
               !facts.protected_content && !facts.invalid_fadeout;
    }

    struct WindowPlaneCaptureFacts {
        bool required = false;
        bool active_special = false;
        bool special_rendering = false;  // A special surface can paint across output boundaries.
        float dim_value = 0.F;
        float dim_goal = 0.F;
        float blur_value = 0.F;
        float blur_goal = 0.F;
        bool special_request = false;
    };
    constexpr bool special_workspace_in_native_scene(float alpha, bool animating) {
        return alpha > 0.F || animating;
    }
    constexpr bool window_plane_capture_allowed(const WindowPlaneCaptureFacts &facts) {
        return !facts.required ||
               !(facts.active_special || facts.special_rendering || facts.dim_value != 0.F ||
                   facts.dim_goal != 0.F || facts.blur_value != 0.F || facts.blur_goal != 0.F ||
                   facts.special_request);
    }

    // beginRender has transferred a full-fake session to us. Native callbacks
    // may invalidate it: never submit or abort a replacement on the reusable context.
    template <class Owns, class Build, class Submit, class Abort>
    bool run_capture_pass(
        const Owns &owns, const Build &build_authorized, const Submit &submit, const Abort &abort) {
        if (!owns()) {
            return false;
        }
        try {
            if (build_authorized() && owns() && submit()) {
                return true;
            }
        } catch (...) {
            if (owns()) {
                abort();
            }
            throw;
        }
        if (owns()) {
            abort();
        }
        return false;
    }

    constexpr bool capture_hud_safe(bool retiring_shell) {
        return !retiring_shell;
    }

    enum class CaptureBufferAction { Reject, Allocate, Reuse };
    struct CaptureBufferFacts {
        bool native_ready = false;
        bool compatible = true;
        bool scene_safe = false;
        bool hud_safe = true;
        bool active = false;
        std::array<bool, 6> base{};
        std::array<bool, 6> planes{};
    };

    inline bool capture_base_ready(const CaptureBufferFacts &facts, CaptureFeatures features) {
        const auto baseValue = std::span{facts.base}.first(features.wallpaper ? 6U : 3U);
        return std::ranges::all_of(baseValue, [](bool usable) { return usable; });
    }

    inline CaptureBufferAction capture_buffer_plan(
        const CaptureBufferFacts &facts, CaptureFeatures features) {
        if (!facts.native_ready || !facts.compatible || !facts.scene_safe ||
            (features.native_hud && !facts.hud_safe)) {
            return CaptureBufferAction::Reject;
        }
        if (!capture_base_ready(facts, features)) {
            return facts.active ? CaptureBufferAction::Reject : CaptureBufferAction::Allocate;
        }
        if (features.layered &&
            !std::ranges::all_of(facts.planes, [](bool usable) { return usable; })) {
            return CaptureBufferAction::Reject;
        }
        return CaptureBufferAction::Reuse;
    }
    // Hyprland-side callers derive wide_color from
    // hyprimate::shader::hyprland::drm_bytes_per_pixel().
    inline constexpr std::uint64_t CAPTURE_BYTES_PER_PIXEL_WIDE = 8;
    inline constexpr std::uint64_t CAPTURE_BYTES_PER_PIXEL_NARROW = 4;
    inline std::optional<std::uint64_t> capture_extent_bytes(
        double width, double height, bool wide_color) {
        constexpr double maxSize = std::numeric_limits<int>::max();
        if (!std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0 ||
            width > maxSize || height > maxSize || std::trunc(width) != width ||
            std::trunc(height) != height) {
            return std::nullopt;
        }
        const auto pixels = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
        const std::uint64_t bytesPerPixel =
            wide_color ? CAPTURE_BYTES_PER_PIXEL_WIDE : CAPTURE_BYTES_PER_PIXEL_NARROW;
        if (pixels > std::numeric_limits<std::uint64_t>::max() / bytesPerPixel) {
            return std::nullopt;
        }
        return pixels * bytesPerPixel;
    }

    struct CaptureAllocationFacts {
        std::uint64_t bytes = 0;
        std::uint64_t monitor_bytes = 0;
        std::uint64_t total_bytes = 0;
        bool wide_color = false;
    };

    constexpr bool capture_allocation_allowed(const CaptureAllocationFacts &facts) {
        const std::uint64_t monitorLimit = (facts.wide_color ? 1024ULL : 512ULL) * 1024 * 1024;
        constexpr std::uint64_t globalLimit = 2048ULL * 1024 * 1024;
        return facts.bytes != 0 && facts.bytes <= monitorLimit &&
               facts.monitor_bytes <= monitorLimit - facts.bytes &&
               facts.total_bytes <= globalLimit - facts.bytes;
    }
    struct CaptureTargetFacts {
        bool present = false;
        bool matching_extent = false;
    };
    struct CaptureTargetPlan {
        bool release = false;
        bool allocate = false;
    };
    constexpr CaptureTargetPlan capture_target_plan(CaptureTargetFacts facts) {
        return {.release = facts.present && !facts.matching_extent,
            .allocate = !facts.present || !facts.matching_extent};
    }

    struct CaptureLayout {
        bool layered = false;
        bool separate_windows = false;
        bool separate_top_backdrop = false;
    };

    constexpr CaptureLayout capture_plane_layout(CaptureFeatures features) {
        return {.layered = features.layered,
            .separate_windows =
                features.layered && (!features.individual || features.verify_boundary_copies),
            .separate_top_backdrop =
                features.layered && features.individual && !features.verify_boundary_copies};
    }

    enum class CaptureBoundary { Wallpaper, BeforeWindows, AfterWindows };
    enum class CapturePlane { Wallpaper, Bottom, Windows, TopBackdrop };
    struct CaptureBoundaryPlan {
        std::array<CapturePlane, 2> planes{};
        std::size_t count = 0;
    };
    struct CaptureRect {
        double x = 0;
        double y = 0;
        double width = 0;
        double height = 0;
    };
    struct CapturePixelBounds {
        double left = 0;
        double top = 0;
        double right = 0;
        double bottom = 0;
    };
    struct CaptureWindowFacts {
        bool present = false;
        bool mapped = false;
        bool hidden = false;
        bool visible = false;
        bool popup_pass = false;
        bool visible_popup = false;
        bool overlay = false;
        CapturePixelBounds bounds;
        double output_width = 0;
        double output_height = 0;
    };
    struct CaptureWindowPlan {
        std::optional<CaptureRect> crop;
    };
    struct CaptureLayerFacts {
        bool background = false;
        bool popup = false;
    };
    struct CaptureCompletionFacts {
        bool native_captured = false;
        bool wallpaper_captured = false;
    };

    // This state follows the native scene's ordered callbacks. Failure invalidates
    // the retained capture, but never suppresses the remainder of native drawing.
    class CaptureSession {
      public:
        explicit CaptureSession(CaptureFeatures features = {}) : m_features(features) {
        }

        [[nodiscard]] bool include_layer(CaptureLayerFacts facts) const {
            return !m_features.native_hud || (facts.background && !facts.popup);
        }
        [[nodiscard]] bool needs_window_details(const CaptureWindowFacts &facts) const {
            return m_features.layered && m_features.individual && facts.present && facts.mapped &&
                   !facts.hidden && facts.visible && !m_failed;
        }
        [[nodiscard]] bool accepts_fadeout(bool selected_window_fadeout) const {
            return !m_features.individual || !selected_window_fadeout;
        }
        CaptureBoundaryPlan boundary(CaptureBoundary boundary) {
            // A view receipt may authorize separate coverage channels. Do not
            // treat a duplicated or out-of-order native boundary as complete.
            if (m_features.strict_boundaries && bad_view_boundary(boundary)) {
                m_failed = true;
                return {};
            }
            CaptureBoundaryPlan result;
            const auto add = [&](CapturePlane plane) { result.planes[result.count++] = plane; };
            if (boundary == CaptureBoundary::Wallpaper) {
                add(CapturePlane::Wallpaper);
                m_wallpaper_seen = true;
            } else if (m_features.layered && boundary == CaptureBoundary::BeforeWindows) {
                if (!m_pre_windows_seen) {
                    add(CapturePlane::Bottom);
                    m_pre_windows_seen = true;
                } else if (m_features.individual) {
                    m_failed = true;
                }
            } else if (m_features.layered && boundary == CaptureBoundary::AfterWindows) {
                if (!m_features.individual || m_features.verify_boundary_copies) {
                    add(CapturePlane::Windows);
                }
                if (m_features.individual && !m_features.verify_boundary_copies) {
                    add(CapturePlane::TopBackdrop);
                }
                m_post_windows_seen = true;
            }
            return result;
        }
        // Called by the copy pass, not by the event that enqueued it. A missing,
        // failed or reordered copy cannot authorize an accumulated scene stack.
        void copied(CaptureBoundary boundary, bool success) {
            constexpr std::array order{CaptureBoundary::Wallpaper,
                CaptureBoundary::BeforeWindows,
                CaptureBoundary::AfterWindows};
            if (!success || m_copies == order.size() || order[m_copies] != boundary) {
                m_failed = true;
                return;
            }
            ++m_copies;
        }
        CaptureWindowPlan window(const CaptureWindowFacts &facts) {
            CaptureWindowPlan result;
            if (!needs_window_details(facts) ||
                (facts.popup_pass && !facts.visible_popup && !facts.overlay)) {
                return result;
            }
            if (!m_pre_windows_seen || m_post_windows_seen) {
                m_failed = true;
                return result;
            }
            const auto &bounds = facts.bounds;
            // Integral output dimensions bound both GL coordinates and their sums.
            if (!capture_extent_bytes(facts.output_width, facts.output_height, false) ||
                !std::isfinite(bounds.left) || !std::isfinite(bounds.top) ||
                !std::isfinite(bounds.right) || !std::isfinite(bounds.bottom) ||
                bounds.right < bounds.left || bounds.bottom < bounds.top) {
                m_failed = true;
                return result;
            }
            // Check the source before rounding: a fractional empty rectangle must
            // not turn into a one-pixel capture.
            if (bounds.right == bounds.left || bounds.bottom == bounds.top) {
                return result;
            }
            const double leftValue =
                std::clamp(std::floor(facts.bounds.left), 0.0, facts.output_width);
            const double topValue =
                std::clamp(std::floor(facts.bounds.top), 0.0, facts.output_height);
            const double rightValue =
                std::clamp(std::ceil(facts.bounds.right), 0.0, facts.output_width);
            const double bottomValue =
                std::clamp(std::ceil(facts.bounds.bottom), 0.0, facts.output_height);
            if (rightValue <= leftValue || bottomValue <= topValue) {
                return result;
            }
            const double widthValue = rightValue - leftValue;
            const double heightValue = bottomValue - topValue;
            if (!capture_extent_bytes(widthValue, heightValue, true)) {
                m_failed = true;
                return result;
            }
            result.crop = CaptureRect{
                .x = leftValue, .y = topValue, .width = widthValue, .height = heightValue};
            return result;
        }
        [[nodiscard]] bool complete(CaptureCompletionFacts facts) const {
            return facts.native_captured && !m_failed &&
                   (!m_features.verify_boundary_copies || m_copies == 3) &&
                   (!m_features.wallpaper || (m_wallpaper_seen && facts.wallpaper_captured)) &&
                   (!m_features.layered || (m_pre_windows_seen && m_post_windows_seen));
        }

      private:
        [[nodiscard]] bool bad_view_boundary(CaptureBoundary boundary) const {
            switch (boundary) {
                case CaptureBoundary::Wallpaper:
                    return m_wallpaper_seen || m_pre_windows_seen || m_post_windows_seen;
                case CaptureBoundary::BeforeWindows:
                    return !m_wallpaper_seen || m_pre_windows_seen || m_post_windows_seen;
                case CaptureBoundary::AfterWindows:
                    return !m_pre_windows_seen || m_post_windows_seen;
            }
            return true;
        }
        bool m_failed = false;
        CaptureFeatures m_features;
        std::size_t m_copies = 0;
        bool m_wallpaper_seen = false;
        bool m_pre_windows_seen = false;
        bool m_post_windows_seen = false;
    };

}  // namespace hyprimate::workspace
