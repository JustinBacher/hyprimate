#pragma once

#include <array>
#include <chrono>
#include <optional>
#ifdef HYPRIMATE_DIAGNOSTICS
#include <atomic>
#include <memory>
#endif

#include <hyprland/src/desktop/view/WLSurface.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/render/transformer/Transformer.hpp>

#include "HyprWindowAnimations.hpp"
#include "WindowEffectHandoff.hpp"
#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "window/CloseBatch.hpp"
#include "window/WindowAnimationFacts.hpp"
#include "window/WindowAnimationHandle.hpp"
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
    // Windows we resized stay filled until their client has redrawn; call once per frame.
    static void settle_filled_surfaces() noexcept;
    static void release_filled_surfaces() noexcept;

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
        // Set when the image may be blended or kept for the next effect.
        std::optional<CWindowEffectHandoff::Output> handoff_output;
        bool blending = false, drawn = false, reusable = false;
    };
    // A growing client's first picture at its new size may still show the old content in one
    // corner. Its last picture at the old size stays up, stretched, until the next one arrives.
    class CGrowthBridge {
      public:
        CGrowthBridge() = default;
        ~CGrowthBridge();
        CGrowthBridge(const CGrowthBridge &) = delete;
        CGrowthBridge &operator=(const CGrowthBridge &) = delete;
        CGrowthBridge(CGrowthBridge &&) = delete;
        CGrowthBridge &operator=(CGrowthBridge &&) = delete;
        void apply(const PHLWINDOW &window,
            const Render::SWindowTransformBuffer &input,
            const CBox &source);

      private:
        void drop() noexcept;
        [[nodiscard]] bool keep(const SP<Render::IFramebuffer> &from, const CBox &area);
        SP<Render::IFramebuffer> m_picture;
        hyprimate::gl::CompositorContextOwner m_owner;
        const void *m_first = nullptr;
        unsigned m_shown = 0;
        std::chrono::steady_clock::time_point m_since;
    };
    // Pose resolved by validate_source and consumed by publish. Source and
    // privacy are revalidated there; publication consumes only this snapshot.
    struct SourcePose {
        double scale = 0;
        CBox canvas, source, output;
        bool paired_blur = false;
    };
    enum class SourceVerdict { PassThrough, Reject, Proceed };

    // Phase controllers. Each owns one cohesive slice of the transform:
    // source validation, blur-pair completion, the scene-composite
    // candidate, and (stock ABI) best-effort present registration. State
    // that a callback may reenter (the staged candidate and blur pair) is
    // moved out before any animation/port callback runs, exactly as the
    // former flat members were.
    class CSceneCandidateController {
      public:
        CSceneCandidateController(HyprWindowAnimations &animations,
            CHyprWindowPort &port,
            hyprimate::animation::Handle handle);
        void reset();
        void stage(std::optional<MappedSceneCandidate> candidate);
        void on_composite(
            Render::CRenderContext &ctx, const Render::SWindowTransformBuffer &result) noexcept;

      private:
        [[nodiscard]] bool matches(const MappedSceneCandidate &candidate,
            Render::CRenderContext &ctx,
            const Render::SWindowTransformBuffer &result,
            const PHLMONITOR &monitor) const;
        HyprWindowAnimations &m_animations;
        CHyprWindowPort &m_port;
        hyprimate::animation::Handle m_handle;
        std::optional<MappedSceneCandidate> m_candidate;
    };
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
    class CPresentController {
      public:
        CPresentController(HyprWindowAnimations &animations,
            CHyprWindowPort &port,
            hyprimate::animation::Handle handle,
            const bool &detached);
        ~CPresentController();
        CPresentController(const CPresentController &) = delete;
        CPresentController &operator=(const CPresentController &) = delete;
        CPresentController(CPresentController &&) = delete;
        CPresentController &operator=(CPresentController &&) = delete;
        void invalidate() noexcept;
        void draw(const PHLMONITOR &monitor, std::uint64_t serial, std::uint64_t frame);

      private:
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
        HyprWindowAnimations &m_animations;
        CHyprWindowPort &m_port;
        hyprimate::animation::Handle m_handle;
        const bool &m_detached;
    };
#endif
    class CBlurPairController {
      public:
        CBlurPairController(PHLWINDOWREF &window,
            HyprWindowAnimations &animations,
            CHyprWindowPort &port,
            hyprimate::animation::Handle handle,
            ContentSource &content_source,
            CSceneCandidateController &scene
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
            ,
            CPresentController &present
#endif
        );
        [[nodiscard]] bool has_pair() const noexcept {
            return m_pair.has_value();
        }
        void stage(MappedBlurPair pair);
        [[nodiscard]] std::optional<Render::SWindowTransformBuffer> complete(
            Render::CRenderContext &ctx,
            const Render::SWindowTransformBuffer &input,
            const Render::SWindowTransformContext &context,
            bool shader_matte);
        void discard(Render::CRenderContext &ctx);

      private:
        MappedBlurPair take();
        [[nodiscard]] bool matches(const MappedBlurPair &pair,
            Render::CRenderContext &ctx,
            const Render::SWindowTransformBuffer &input,
            const Render::SWindowTransformContext &context,
            const PHLMONITOR &monitor) const;
        void restore_native(Render::CRenderContext &ctx, const MappedBlurPair &pair);
        void promote(Render::CRenderContext &ctx, MappedBlurPair &pair, const PHLMONITOR &monitor);
        PHLWINDOWREF &m_window;
        HyprWindowAnimations &m_animations;
        CHyprWindowPort &m_port;
        hyprimate::animation::Handle m_handle;
        ContentSource &m_content_source;
        CSceneCandidateController &m_scene;
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
        CPresentController &m_present;
#endif
        std::optional<MappedBlurPair> m_pair;
    };
    class CSourceController {
      public:
        CSourceController(PHLWINDOWREF &window,
            HyprWindowAnimations &animations,
            CHyprWindowPort &port,
            hyprimate::animation::Handle handle,
            ContentSource &content_source);
        void fail_owned(Render::CRenderContext &ctx,
            const Render::SWindowTransformContext &context,
            bool shader,
            const CHyprAnimationCanvas &eligibility);
        [[nodiscard]] SourceVerdict validate(Render::CRenderContext &ctx,
            const Render::SWindowTransformBuffer &input,
            const Render::SWindowTransformContext &context,
            bool shader,
            const CHyprAnimationCanvas &eligibility,
            SourcePose &pose);

      private:
        [[nodiscard]] bool paired_blur_rejected(Render::CRenderContext &ctx,
            const Render::SWindowTransformBuffer &input,
            const Render::SWindowTransformContext &context,
            bool shader,
            const CHyprAnimationCanvas &eligibility,
            const SourcePose &pose);
        PHLWINDOWREF &m_window;
        HyprWindowAnimations &m_animations;
        CHyprWindowPort &m_port;
        hyprimate::animation::Handle m_handle;
        ContentSource &m_content_source;
    };
    // Defined in the .cpp: the publish phases carry canvas-typed frames
    // that are only complete there. Instantiated per publish call.
    class CPublishController;
    Render::SWindowTransformBuffer publish(Render::CRenderContext &ctx,
        const Render::SWindowTransformBuffer &input,
        const Render::SWindowTransformContext &context,
        bool shader,
        const CHyprAnimationCanvas &eligibility,
        const SourcePose &pose);

    ContentSource m_content_source;
    CGrowthBridge m_growth;
    PHLWINDOWREF m_window;
    HyprWindowAnimations &m_animations;
    CHyprWindowPort &m_port;
    hyprimate::animation::Handle m_handle;
    bool m_detached = false;
#ifdef HYPRIMATE_DIAGNOSTICS
    // Shared with the inert diagnostics stage (weakly) so its active()
    // never borrows this object after detach/destruction.
    std::shared_ptr<std::atomic<bool>> m_second_stage_state;
#endif
    CSceneCandidateController m_scene;
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
    CPresentController m_present;
#endif
    CBlurPairController m_blur_pair;
    CSourceController m_source;
};
