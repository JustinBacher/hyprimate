#pragma once

#include <hyprland/src/render/pass/PassElement.hpp>
#include <hyprutils/math/Region.hpp>

#include "CloseRenderGuard.hpp"
#include "HyprAnimationCanvas.hpp"
#include "HyprWindowAnimations.hpp"
#include "WindowEffectHandoff.hpp"
#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "window/WindowAnimationFacts.hpp"
#include "window/WindowAnimationHandle.hpp"

class CWindowAnimationPass final : public IPassElement {
  public:
    struct SData {
        CHyprAnimationCanvas::Resources *resources = nullptr;
        HyprWindowAnimations *animations = nullptr;
        hyprimate::animation::Handle handle{};
        CHyprAnimationCanvas::Image image;
        // Copied from the snapshot's verified producer/retention boundary, not
        // inferred from whichever context happens to queue or destroy this pass.
        hyprimate::gl::CompositorContextOwner image_owner;
        hyprimate::Box source, output, canvas_box;
        hyprimate::Vec2 image_origin, image_size;
        double scale = 1;
        hyprimate::CornerRadii window_rounding{};
        float window_rounding_power = 2;
        float alpha = 1;
        hyprimate::animation::FrameId frame = 0;
        hyprimate::animation::MonitorId monitor = 0;
        PHLMONITORREF native_monitor;
        CRegion damage;
        bool retained_tail = false;
        bool no_screen_share = false;
        bool posed_blur = false;
        // Set while the window's previous effect may still be fading out; the box is where.
        CWindowEffectHandoff *handoff = nullptr;
        CWindowEffectHandoff::Output handoff_output;
        hyprimate::Box handoff_box{};
        std::optional<CloseRenderGuard> close_guard;
    };
    explicit CWindowAnimationPass(SData data);
    ~CWindowAnimationPass() override;
    static void remove_queued();
    std::vector<UP<IPassElement>> draw(Render::CRenderContext &ctx) override;
    bool needsLiveBlur(Render::CRenderContext &ctx) override;
    bool needsPrecomputeBlur(Render::CRenderContext &ctx) override;
    const char *passName() override;
    ePassElementType type() override;
    std::optional<CBox> boundingBox(Render::CRenderContext &ctx) override;
    CRegion opaqueRegion(Render::CRenderContext &ctx) override;

  private:
    [[nodiscard]] hyprimate::Box draw_box() const;
    SData m_data;
};
