#pragma once

#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/Framebuffer.hpp>

#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "window/WindowAnimationFacts.hpp"

// A GPU scene capture retained by the animation while it needs a backdrop.
struct SBubbleWallpaper {
    ~SBubbleWallpaper() {
        hyprimate::gl::release_native(framebuffer, owner);
    }
    // A capture can outlive the backend that created it; reject stale exposure.
    mutable hyprimate::gl::CompositorContextOwner owner;
    SP<Render::IFramebuffer> framebuffer;
    PHLMONITORREF stock_monitor;
    WP<Render::IFramebuffer> stock_target;
    Vector2D stock_extent;
    CBox stock_screen;
    double stock_scale = 0;
    hyprimate::Box stock_crop;
    bool stock_ready = false;
    std::uint64_t stock_generation = 0;
    hyprimate::animation::FrameId stock_frame = 0;
};

void queue_bubble_wallpaper(Render::CRenderContext &ctx,
    const SP<SBubbleWallpaper> &wallpaper,
    const CBox &source,
    const CBox &bounds,
    hyprimate::animation::PassKind pass,
    hyprimate::animation::FrameId stock_frame);

void remove_queued_bubble_wallpaper();

// Recheck at the point of use; the framebuffer is an isolated bounded copy.
[[nodiscard]] bool stock_bubble_wallpaper_valid(const SBubbleWallpaper &wallpaper,
    const Render::CRenderContext &ctx,
    hyprimate::animation::FrameId frame);
