#pragma once

#include <array>
#include <optional>
#ifdef HYPRIMATE_DIAGNOSTICS
#include <atomic>
#include <memory>
#endif

#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/render/transformer/Transformer.hpp>

#include "HyprWindowAnimations.hpp"
#include "window/CloseBatch.hpp"
#include "window/WindowAnimationEntry.hpp"
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
#include "diagnostics/WorkerReceiptMarker.hpp"
#endif

inline hyprimate::Box to_box(const CBox &box) {
    return {.x = box.x, .y = box.y, .w = box.w, .h = box.h};
}
inline CBox to_cbox(const hyprimate::Box &box) {
    return CBox{box.x, box.y, box.w, box.h};
}

class CHyprAnimationCanvas;

class CAnimationTransformer final : public Render::IWindowTransformer {
  public:
    CAnimationTransformer(PHLWINDOWREF window,
        HyprWindowAnimations &animations,
        CHyprWindowPort &port,
        hyprimate::animation::Handle handle);
    ~CAnimationTransformer() override;
    CAnimationTransformer(const CAnimationTransformer &) = delete;
    CAnimationTransformer &operator=(const CAnimationTransformer &) = delete;
    CAnimationTransformer(CAnimationTransformer &&) = delete;
    CAnimationTransformer &operator=(CAnimationTransformer &&) = delete;

    Render::SWindowTransformBuffer transform(Render::CRenderContext &ctx,
        const Render::SWindowTransformBuffer &input,
        const Render::SWindowTransformContext &context) override;
#ifdef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
    // The private native receipt SDK declares this virtual; override it.
    void onSceneComposite(
        Render::CRenderContext &, const Render::SWindowTransformBuffer &) noexcept override;
#else
    // The stock transformer ABI has no matching virtual; this is a plain member.
    void onSceneComposite(
        Render::CRenderContext &, const Render::SWindowTransformBuffer &) noexcept;
#endif
    [[nodiscard]] int priority() const override;
    [[nodiscard]] bool active() const override;
    [[nodiscard]] bool blocksDirectScanout() const override;
    [[nodiscard]] CBox transformedExtents(const CBox &current_box) const override;
    [[nodiscard]] CBox sourceBoxForOutput(
        const CBox &output_box, const CBox &input_box) const override;
    void preWindowRender(Render::CRenderContext &ctx, CSurfacePassElement::SRenderData *) override;
    [[nodiscard]] hyprimate::animation::Handle handle() const noexcept {
        return m_handle;
    }
    void mark_detached() noexcept {
        m_detached = true;
#ifdef HYPRIMATE_DIAGNOSTICS
        // Flip before any caller runs stock removeInactive(), so the inert
        // diagnostics stage reports inactive and is erased in the same pass.
        if (m_second_stage_state) m_second_stage_state->store(false);
#endif
    }
#ifdef HYPRIMATE_DIAGNOSTICS
    void arm_diagnostics_second_stage();
#endif

  private:
    class CContentSourcePass;
    struct BlurShape {
        CBox box;
        hyprimate::CornerRadii rounding{};
        float rounding_power = 2;
        double scale = 0;
        PHLWINDOWREF owner;
        PHLMONITORREF monitor;
    };
    struct ContentSource {
        WP<Render::IFramebuffer> framebuffer;
        Render::CRenderContext *context = nullptr;
        CContentSourcePass *passes = nullptr;
        CContentSourcePass *receipt = nullptr;
        bool requires_blur = false;
        std::optional<BlurShape> shape;
        std::uint64_t serial = 0;
    };
    ContentSource m_content_source;
    struct MappedPresentationState {
        struct MappedSceneCandidate {
            WP<Render::IFramebuffer> input, output;
            Render::CRenderContext *context = nullptr;
            hyprimate::Box source, output_box, canvas_box;
            hyprimate::Vec2 image_origin, image_size;
            hyprimate::animation::MonitorId monitor = 0;
            double scale = 0;
            hyprimate::animation::MappedWorkerRaster raster;
            std::uint32_t transform = 0;
            hyprimate::Vec2 output_extent{};
            std::uint32_t input_texture = 0, output_texture = 0;
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
            hyprimate::diagnostics::worker_receipt::Receipt marker;
#endif
        };
        struct MappedBlurPair {
            Render::CRenderContext *context = nullptr;
            CContentSourcePass *receipt = nullptr;
            std::uint64_t serial = 0, tick = 0, worker_serial = 0;
            unsigned event = 0;
            Render::SWindowTransformContext placement;
            CBox input_box, output_box;
            SP<Render::IFramebuffer> native_color, native_shape, color, matte;
            double scale = 0;
            std::uint32_t transform = 0;
            std::optional<MappedSceneCandidate> candidate;
            bool drawn_eligible = false, owner_drew = false;
        };
        std::optional<MappedSceneCandidate> scene_candidate;
        std::optional<MappedBlurPair> blur_pair;
    };
    MappedPresentationState m_mapped_presentation_state;
    // Pose resolved by validate_source and consumed by publish. Source and
    // privacy are revalidated there; publication consumes only this snapshot.
    struct SourcePose {
        double scale = 0;
        CBox canvas, source, output;
        bool paired_blur = false;
    };
    enum class SourceVerdict { PassThrough, Reject, Proceed };
    [[nodiscard]] std::optional<Render::SWindowTransformBuffer> complete_blur_pair(
        Render::CRenderContext &ctx,
        const Render::SWindowTransformBuffer &input,
        const Render::SWindowTransformContext &context,
        bool shader_matte);
    void discard_blur_pair(Render::CRenderContext &ctx);
    const BlurShape &content_shape() const noexcept {
        return m_content_source.shape.value();
    }
    void fail_owned_source(Render::CRenderContext &ctx,
        const Render::SWindowTransformContext &context,
        bool shader,
        const CHyprAnimationCanvas &eligibility);
    [[nodiscard]] SourceVerdict validate_source(Render::CRenderContext &ctx,
        const Render::SWindowTransformBuffer &input,
        const Render::SWindowTransformContext &context,
        bool shader,
        const CHyprAnimationCanvas &eligibility,
        SourcePose &pose);
    Render::SWindowTransformBuffer publish(Render::CRenderContext &ctx,
        const Render::SWindowTransformBuffer &input,
        const Render::SWindowTransformContext &context,
        bool shader,
        const CHyprAnimationCanvas &eligibility,
        const SourcePose &pose);
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
    struct PendingPresent {
        std::uint64_t serial = 0, monitor = 0, frame = 0;
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
        hyprimate::diagnostics::worker_receipt::Receipt marker{};
#endif
    };
    std::array<PendingPresent, 8> m_pending_present{};
    PHLMONITORREF m_present_monitor;
    hyprimate::animation::CallbackLifetime m_present_lifetime;
    CHyprSignalListener m_present_listener;
    void stock_best_effort_draw(
        const PHLMONITOR &monitor, std::uint64_t serial, std::uint64_t frame);
#endif
#ifdef HYPRIMATE_DIAGNOSTICS
    // Shared with the inert diagnostics stage (weakly) so its active()
    // never borrows this object after detach/destruction.
    std::shared_ptr<std::atomic<bool>> m_second_stage_state;
#endif
    PHLWINDOWREF m_window;
    HyprWindowAnimations &m_animations;
    CHyprWindowPort &m_port;
    hyprimate::animation::Handle m_handle;
    bool m_detached = false;
};
