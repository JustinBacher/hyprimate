#pragma once

#include <cstdint>
#include <optional>
#include <span>

#include "WindowNativeValues.hpp"

namespace hyprimate::animation {

    // Retained mapped-image facts in native-independent values. `image` is a
    // borrowed view, valid only for the synchronous call that produced it.
    struct WindowRetainedFrame {
        WindowImageView image;
        Vec2 image_origin{};
        Vec2 image_size{};
        Box capture{};
        FrameId frame = 0;
    };

    // Virtual receiver for every host call the window-animation controllers
    // make, mirroring the native WindowPort signatures with erased values:
    // windows arrive as `const NativeWindowRef &`, owned images as
    // `OwnedWindowImage` values, canvases as `WindowCanvas &`, and borrowed
    // images/backdrops as `WindowImageView`/`WindowBackdropView` values.
    // Leaf mesh buffers stay in the native adapter behind acquire_visuals /
    // release_visuals (both void here); no per-frame allocation is implied.
    struct IWindowPort {
        virtual ~IWindowPort() = default;

        virtual WindowId identity(const NativeWindowRef &window) const = 0;
        virtual bool window_alive(const NativeWindowRef &window) const = 0;
        virtual std::optional<Observation> observe(const NativeWindowRef &window) const = 0;
        virtual bool mapped_blur_required(const NativeWindowRef &window) const = 0;
        virtual bool session_unlocked() const = 0;
        virtual bool workspace_switch(MonitorId monitor) const = 0;
        virtual bool tail_source_allowed(
            const NativeWindowRef &window, WindowId expected, bool capture) const = 0;
        virtual Neighbourhood neighbourhood(const NativeWindowRef &window) = 0;
        virtual void warp_body(
            const NativeWindowRef &window, const Box &box, BodyWarpGuard continuing) = 0;
        virtual void settle_open_alpha(const NativeWindowRef &window) = 0;
        virtual void ensure_transformer(const NativeWindowRef &window, Handle handle) = 0;
        virtual void detach_transformer(const NativeWindowRef &window, Handle handle) = 0;
        virtual void damage(const Box &box) = 0;
        // Profile damage falls back to plain damage where a host has no leaf.
        virtual void damage_profile(const Box &box) {
            damage(box);
        }
        virtual void damage_window(const NativeWindowRef &window) = 0;
        virtual void schedule(MonitorId monitor) = 0;
        virtual void recheck_scanout(MonitorId monitor) = 0;

        // Visual lifetime, keyed by the complete handle. Leaf mesh buffers
        // remain in the native adapter; both calls are void here.
        virtual void acquire_visuals(Handle handle) = 0;
        virtual void release_visuals(Handle handle) = 0;

        // Backdrop capture: both the 3-arg and 5-arg (lifecycle) forms.
        virtual void capture_backdrop(
            Handle handle, const NativeWindowRef &window, WindowCanvas &canvas) = 0;
        virtual void capture_backdrop(Handle handle,
            const NativeWindowRef &window,
            WindowCanvas &canvas,
            bool stock_lower_scene,
            FrameId stock_frame) {
            (void)stock_lower_scene;
            (void)stock_frame;
            capture_backdrop(handle, window, canvas);
        }
        virtual WindowBackdropView backdrop(Handle handle, PassKind pass) const = 0;

        virtual void retain_mapped_image(Handle handle,
            const WindowImageView &image,
            Vec2 origin,
            const Box &capture,
            FrameId frame) = 0;
        virtual void release_mapped_image(Handle handle) = 0;
        virtual std::optional<WindowRetainedFrame> retained_mapped_image(Handle handle) const = 0;
        virtual void queue_tail(Handle handle,
            WindowCanvas &canvas,
            const WindowImageView &image,
            const TailDraw &draw) = 0;

        virtual bool bind_fadeout(Handle handle, std::uint64_t fadeout, OwnedWindowImage image) = 0;
        virtual std::optional<FadeoutFacts> fadeout_facts(std::uint64_t fadeout_id) const = 0;
        virtual void suppress_native(std::uint64_t fadeout_id, bool suppress) = 0;
        virtual void forget_window_reference(WindowId window) = 0;
        virtual std::optional<ScreenFacts> monitor_facts(MonitorId monitor_id) const = 0;
        virtual std::span<const MonitorId> monitors_overlapping(const Box &box) = 0;
        virtual std::optional<Box> drive_restore_goal(const NativeWindowRef &window) const = 0;

        // Optional leaves. Absence is reported by the has_* probes (or an
        // empty optional); the defaults are the no-capability behavior the
        // controllers previously selected with `requires` checks.

        virtual std::span<const Box> visible_outputs(Vec2 presentation_offset) {
            (void)presentation_offset;
            return {};
        }
        virtual bool has_visible_outputs() const noexcept {
            return false;
        }

        virtual bool has_continuation() const noexcept {
            return false;
        }
        virtual shader::ContinuationHost *continuation_host() const {
            return nullptr;
        }
        virtual bool has_continuation_stamp() const noexcept {
            return false;
        }
        virtual std::optional<FrameStamp> continuation_stamp(MonitorId monitor) const {
            (void)monitor;
            return std::nullopt;
        }

        virtual bool has_continuation_observation_approval() const noexcept {
            return false;
        }
        virtual void approve_continuation_observation(Handle handle,
            const Observation &observation,
            const FrameStamp &stamp,
            const ContinuationObservationGeometry &geometry) {
            (void)handle;
            (void)observation;
            (void)stamp;
            (void)geometry;
        }
        virtual bool has_continuation_close_observation_approval() const noexcept {
            return false;
        }
        virtual void approve_continuation_close_observation(Handle handle,
            const FadeoutFacts &facts,
            const FrameStamp &stamp,
            const ContinuationObservationGeometry &geometry) {
            (void)handle;
            (void)facts;
            (void)stamp;
            (void)geometry;
        }

        virtual bool has_owner_privacy() const noexcept {
            return false;
        }
        virtual std::optional<OwnerPrivacy> owner_privacy(WindowId origin) const {
            (void)origin;
            return std::nullopt;
        }

        // Matches the controller call sites: no dedicated facts means the
        // plain fadeout facts.
        virtual bool has_continuation_close_facts() const noexcept {
            return false;
        }
        virtual std::optional<FadeoutFacts> continuation_close_facts(std::uint64_t fadeout) const {
            return fadeout_facts(fadeout);
        }

        // nullopt: the host has no fadeout_image leaf; callers fall back to
        // FadeoutFacts::image_available.
        virtual std::optional<bool> fadeout_image_available(Handle handle) const {
            (void)handle;
            return std::nullopt;
        }

        virtual bool supports_drawn_worker_close() const {
            return false;
        }
        virtual void report_required_close_blur_denied() const {
        }
        virtual void revoke_continuation(Handle handle) {
            (void)handle;
        }
        virtual void interrupt_continuation(Handle handle) {
            (void)handle;
        }
        // Another effect takes this window over: called just before the outgoing one ends, then
        // once with the effect that started or with nullopt if none did.
        virtual void stage_effect_handoff(WindowId window, Handle outgoing) noexcept {
            (void)window;
            (void)outgoing;
        }
        virtual void finish_effect_handoff(
            WindowId window, std::optional<Handle> incoming) noexcept {
            (void)window;
            (void)incoming;
        }
    };

}  // namespace hyprimate::animation
