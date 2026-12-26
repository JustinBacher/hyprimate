#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <GLES3/gl32.h>
#include <aquamarine/output/Output.hpp>
#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowEffectsController.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/protocols/core/Subcompositor.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/gl/GLFramebuffer.hpp>
#include <hyprland/src/render/pass/ClearPassElement.hpp>
#include <hyprland/src/render/transformer/TransformerList.hpp>

#include "AnimationCloseRendererPrivate.hpp"
#include "AnimationTransformer.hpp"
#include "CornerRadiiCompat.hpp"
#include "HyprAnimationCanvas.hpp"
#include "HyprContinuationOutput.hpp"
#include "HyprWindowPort.hpp"
#include "StyleTypes.hpp"
#include "compositors/hyprland/CaptureScope.hpp"
#include "compositors/hyprland/gl/NativeFramebuffer.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/gl/RawGlBracket.hpp"
#include "compositors/hyprland/window/HyprWindowAnimationBinding.hpp"
#include "diagnostics/WindowEvidence.hpp"
#include "diagnostics/WindowResizeTrace.hpp"
#include "diagnostics/WorkerReceiptMarker.hpp"
#include "gl/GlScopes.hpp"
#include "perf/Diagnostics.hpp"
#include "perf/GpuTimer.hpp"
#include "shader/PresentationTracker.hpp"
#include "window/Profiling.hpp"

using namespace Render;
using namespace hyprimate::animation;

namespace {
    struct FilledSurface {
        WP<Desktop::View::CWLSurface> surface;
        std::chrono::steady_clock::time_point until;
    };
    std::vector<FilledSurface> filled_surfaces;

    // A client that has already redrawn for its next size does not cover the window it is still
    // drawn in. Hyprland then repeats the picture's last pixels, which leaves the content in the
    // corner. Turning that off makes it stretch the picture instead. Only held while one
    // animated window's own surfaces draw.
    class PictureStretch {
      public:
        void begin() {
            if (m_held) return;
            static const std::string NAME = "render:expand_undersized_textures";
            static const auto VALUE = CConfigValue<Config::INTEGER>(NAME);
            if (!VALUE.good() || !*VALUE) return;
            m_flag = local__configValueTypeIdx(NAME) == typeid(bool);
            m_value = VALUE.ptr();
            m_held = true;
            write(true);
        }

        void end() noexcept {
            if (!m_held) return;
            m_held = false;
            write(false);
        }

      private:
        void write(bool stretch) noexcept {
            if (m_flag)
                *static_cast<bool *>(m_value) = !stretch;
            else
                *static_cast<Config::INTEGER *>(m_value) = stretch ? 0 : 1;
        }
        void *m_value = nullptr;
        bool m_flag = false, m_held = false;
    };
    PictureStretch picture_stretch;
}  // namespace

// Only the actual nested window pass executes this marker. Hyprland's second
// transformer invocation renders a blur rectangle into a different framebuffer.
// Framebuffer identity distinguishes the two without reading client pixels or
// depending on call order, and remains valid through preceding transformers.
class CAnimationTransformer::CContentSourcePass final : public IPassElement {
  public:
    CContentSourcePass(ContentSource &source,
        CRenderPass &pass,
        bool requires_blur,
        PHLWINDOWREF owner,
        std::optional<Observation> queued_source,
        std::optional<BlurShape> shape)
        : m_source(source),
          m_pass(pass),
          m_next(source.passes),
          m_owner(std::move(owner)),
          M_REQUIRES_BLUR(requires_blur),
          M_QUEUED_SOURCE(std::move(queued_source)),
          M_SHAPE(std::move(shape)) {
        if (m_next) {
            m_next->m_previous = this;
        }
        source.passes = this;
    }
    ~CContentSourcePass() override {
        if (m_source.receipt == this) {
            m_source.receipt = nullptr;
            m_source.context = nullptr;
            m_source.framebuffer.reset();
        }
        if (m_previous) {
            m_previous->m_next = m_next;
        } else {
            m_source.passes = m_next;
        }
        if (m_next) {
            m_next->m_previous = m_previous;
        }
    }
    CContentSourcePass(const CContentSourcePass &) = delete;
    CContentSourcePass &operator=(const CContentSourcePass &) = delete;
    CContentSourcePass(CContentSourcePass &&) = delete;
    CContentSourcePass &operator=(CContentSourcePass &&) = delete;
    std::vector<UP<IPassElement>> draw(CRenderContext &ctx) override {
        m_source.framebuffer = ctx.m_data.currentFB;
        m_source.context = &ctx;
        m_source.receipt = this;
        m_source.requires_blur = M_REQUIRES_BLUR;
        m_source.shape = M_SHAPE;
        ++m_source.serial;
        picture_stretch.begin();
        return {};
    }
    bool needsLiveBlur(CRenderContext &) override {
        return false;
    }
    bool needsPrecomputeBlur(CRenderContext &) override {
        return false;
    }
    bool undiscardable(CRenderContext &) override {
        return true;
    }
    bool disableSimplification(CRenderContext &) override {
        return true;
    }
    ePassElementType type() override {
        return EK_CUSTOM;
    }
    const char *passName() override {
        return nested_name().c_str();
    }
    void remove() {
        m_pass.removeAllOfType(nested_name());
    }
    bool matches_owner(const PHLWINDOW &window) const {
        return window && m_owner.lock() == window;
    }
    const Observation *queued_source() const {
        return M_QUEUED_SOURCE ? &*M_QUEUED_SOURCE : nullptr;
    }

  private:
    static const std::string &nested_name() {
        static const std::string NAME = "hyprimate-window-source";
        return NAME;
    }
    ContentSource &m_source;
    CRenderPass &m_pass;
    CContentSourcePass *m_next = nullptr, *m_previous = nullptr;
    PHLWINDOWREF m_owner;
    const bool M_REQUIRES_BLUR;
    const std::optional<Observation> M_QUEUED_SOURCE;
    const std::optional<BlurShape> M_SHAPE;
};

#ifdef HYPRIMATE_DIAGNOSTICS
// Diagnostics-only identity stage for the mapped-blur witness. Registered
// once, on the exact window whose title matches
// HYPRIMATE_MAPPED_BLUR_SECOND_TRANSFORMER, so plan() reports a real second
// stage next to the owning package transformer. It copies nothing and
// changes no geometry; the paired-blur guard must reject the owner before
// any draw, pair, or receipt is staged.
class CDiagnosticsSecondTransformer final : public IWindowTransformer {
  public:
    explicit CDiagnosticsSecondTransformer(std::weak_ptr<std::atomic<bool>> state)
        : m_state(std::move(state)) {
    }
    SWindowTransformBuffer transform(CRenderContext &,
        const SWindowTransformBuffer &input,
        const SWindowTransformContext &) override {
        return input;
    }
    int priority() const override {
        return 20;
    }
    // Follows the owning container transformer's attach lifetime via weak
    // shared state: mark_detached()/destruction flips it false before stock
    // removeInactive() runs, so this vtable never reports active (or is
    // invoked) after the owner is gone or the plugin unloads.
    bool active() const override {
        const auto state = m_state.lock();
        return state && state->load();
    }
    bool blocksDirectScanout() const override {
        return false;
    }
    bool allocatesOutputBuffer() const override {
        return true;
    }
    CBox transformedExtents(const CBox &current_box) const override {
        return current_box;
    }
    CBox sourceBoxForOutput(const CBox &, const CBox &input_box) const override {
        return input_box;
    }

  private:
    std::weak_ptr<std::atomic<bool>> m_state;
};
#endif

CAnimationTransformer::CAnimationTransformer(
    PHLWINDOWREF window, HyprWindowAnimations &animations, CHyprWindowPort &port, Handle handle)
    : m_window(std::move(window)),
      m_animations(animations),
      m_port(port),
      m_handle(handle),
      m_scene(animations, port, handle),
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
      m_present(animations, port, handle, m_detached),
#endif
      m_blur_pair(m_window,
          animations,
          port,
          handle,
          m_content_source,
          m_scene
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
          ,
          m_present
#endif
          ),
      m_source(m_window, animations, port, handle, m_content_source) {
#if defined(HYPRIMATE_WORKER_RECEIPT_MARKER) && !defined(HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI)
    if (hyprimate::diagnostics::worker_receipt::enabled()) {
        static bool reported = false;
        if (!std::exchange(reported, true))
            std::fprintf(stderr,
                "[hyprimate] window worker scene receipt unavailable: stock transformer ABI\n");
    }
#endif
}

#ifdef HYPRIMATE_DIAGNOSTICS
void CAnimationTransformer::arm_diagnostics_second_stage() {
    const char *arm_title = std::getenv("HYPRIMATE_MAPPED_BLUR_SECOND_TRANSFORMER");
    if (!arm_title) return;
    const auto window = m_window.lock();
    if (!window || window->metadata().title() != arm_title) return;
    static std::atomic<bool> consumed{false};
    if (consumed.exchange(true)) return;
    m_second_stage_state = std::make_shared<std::atomic<bool>>(true);
    // Called from ensure_transformer after this transformer is stored: no
    // list iteration is active, so the emplace/sort cannot invalidate it.
    window->effects().transformers()->emplace<CDiagnosticsSecondTransformer>(m_second_stage_state);
}
#endif

CAnimationTransformer::~CAnimationTransformer() {
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
    // Invalidate before member teardown so an in-flight present callback
    // stops before touching members while this object is being destroyed.
    m_present.invalidate();
#endif
#ifdef HYPRIMATE_DIAGNOSTICS
    // Deactivate the inert stage without touching the stock list here:
    // when stock erase/removeInactive is already walking that list, the
    // flip alone makes the inert entry erase itself in the same pass (and
    // on list destruction no plugin vtable outlives this object).
    if (m_second_stage_state) m_second_stage_state->store(false);
#endif
    // Nested passes are host-owned and may outlive detachment. Remove their
    // plugin vtables before the transformer (or the plugin library) is destroyed.
    while (m_content_source.passes) {
        m_content_source.passes->remove();
    }
}

#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
CAnimationTransformer::CPresentController::CPresentController(HyprWindowAnimations &animations,
    CHyprWindowPort &port,
    hyprimate::animation::Handle handle,
    const bool &detached)
    : m_animations(animations), m_port(port), m_handle(handle), m_detached(detached) {
}

CAnimationTransformer::CPresentController::~CPresentController() {
    invalidate();
}

void CAnimationTransformer::CPresentController::invalidate() noexcept {
    m_present_lifetime.invalidate();
}

void CAnimationTransformer::CPresentController::draw(
    const PHLMONITOR &monitor, std::uint64_t serial, std::uint64_t frame) {
    if (!monitor || !monitor->m_output || !serial || !frame) return;
    if (m_present_monitor.lock() != monitor) {
        // The previous monitor observation is stale: invalidate its ticket
        // before unregistering so an in-flight callback cannot touch members.
        m_present_lifetime.invalidate();
        m_present_listener.reset();
        m_pending_present = {};
        m_present_monitor = monitor;
        const PHLMONITORREF weak{monitor};
        const auto ticket = m_present_lifetime.ticket();
        m_present_listener = monitor->m_output->events.present.listen(
            [this, weak, ticket](const Aquamarine::IOutput::SPresentEvent &event) {
                if (!ticket.valid()) return;
                const auto output = weak.lock();
                const auto pending = std::exchange(m_pending_present, {});
                const auto monitorId = output ? m_port.monitor_identity(output) : 0;
                for (const auto &draw : pending) {
                    if (!ticket.valid()) break;
                    if (!draw.serial) continue;
                    try {
                        const bool confirmed = output && event.presented && !m_detached &&
                                               draw.monitor == monitorId &&
                                               m_animations.confirm_mapped_worker_best_effort(
                                                   m_handle, draw.serial, draw.monitor, draw.frame);
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
                        if (confirmed && hyprimate::diagnostics::worker_receipt::enabled()) {
                            std::fprintf(stderr,
                                "[hyprimate] window worker best-effort-present serial=%llu "
                                "monitor=%llu frame=%llu handle=%u:%u\n",
                                static_cast<unsigned long long>(draw.serial),
                                static_cast<unsigned long long>(draw.monitor),
                                static_cast<unsigned long long>(draw.frame),
                                m_handle.index,
                                m_handle.generation);
                            if (draw.marker.valid) {
                                hyprimate::diagnostics::worker_receipt::staged = draw.marker;
                                hyprimate::diagnostics::worker_receipt::accept(
                                    m_handle.index, m_handle.generation, draw.monitor, 0, false);
                            }
                        }
#else
                        (void)confirmed;
#endif
                        m_animations.discard_mapped_worker_presentation(
                            m_handle, draw.serial, draw.monitor, draw.frame);
                    } catch (...) {
                    }
                }
            });
    }
    for (auto &pending : m_pending_present) {
        if (!pending.serial) {
            pending = {
                .serial = serial, .monitor = m_port.monitor_identity(monitor), .frame = frame};
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
            pending.marker = hyprimate::diagnostics::worker_receipt::staged;
#endif
            return;
        }
    }
}
#endif

void CAnimationTransformer::preWindowRender(
    CRenderContext &ctx, CSurfacePassElement::SRenderData *data) {
    if (!hyprimate::window::is_shader_backed_style(m_handle.style) ||
        !m_animations.allows_draw(CHyprAnimationCanvas{ctx, m_port.canvas_resources()})) {
        return;
    }
    // Until the client redraws at a new size, Hyprland shrinks its old picture into a corner of
    // the window. An effect prolongs that enough to see; cover the whole window instead.
    if (data && data->pWindow && data->pWindow == m_window.lock()) {
        const auto surface = data->pWindow->wlSurface();
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        const auto known = std::ranges::find_if(
            filled_surfaces, [&](const auto &entry) { return entry.surface.lock() == surface; });
        if (known != filled_surfaces.end()) {
            known->until = until;
        } else if (surface && !surface->m_fillIgnoreSmall) {
            filled_surfaces.push_back({surface, until});
            surface->m_fillIgnoreSmall = true;
        }
    }
    const bool requiresBlur =
        data && data->pWindow && data->pWindow->shouldBlur(data->workspacePresentation);
    const PHLWINDOWREF owner =
        data && data->pWindow == m_window.lock() ? PHLWINDOWREF{data->pWindow} : PHLWINDOWREF{};
    std::optional<BlurShape> shape;
    if (requiresBlur && data->pWindow == m_window.lock()) {
        const auto monitor = data->pMonitor.lock();
        if (monitor && std::isfinite(monitor->m_scale) && monitor->m_scale > 0 &&
            std::isfinite(data->roundingPower) && data->roundingPower >= 1) {
            CBox box{data->pos.x - monitor->m_position.x,
                data->pos.y - monitor->m_position.y,
                data->w,
                data->h};
            box.scale(monitor->m_scale).round();
            shape = BlurShape{.box = box,
                .rounding = data->dontRound
                                ? hyprimate::CornerRadii{}
                                : hyprimate::hyprland::corner_radii(data->rounding).inset(1),
                .rounding_power = data->roundingPower,
                .scale = monitor->m_scale,
                .owner = owner,
                .monitor = monitor};
        }
    }
    auto queued_source = data && data->pWindow && data->pWindow == m_window.lock()
                             ? m_port.observe(m_window)
                             : std::nullopt;
    IHyprRenderer::addPassElement(ctx,
        makeUnique<CContentSourcePass>(m_content_source,
            IHyprRenderer::currentPass(ctx),
            requiresBlur,
            owner,
            std::move(queued_source),
            std::move(shape)));
}

void CAnimationTransformer::settle_filled_surfaces() noexcept {
    picture_stretch.end();
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(filled_surfaces, [&](const FilledSurface &entry) {
        const auto surface = entry.surface.lock();
        if (!surface) return true;
        if (now < entry.until) return false;
        surface->m_fillIgnoreSmall = false;
        return true;
    });
}

void CAnimationTransformer::release_filled_surfaces() noexcept {
    picture_stretch.end();
    for (const auto &entry : filled_surfaces)
        if (const auto surface = entry.surface.lock()) surface->m_fillIgnoreSmall = false;
    filled_surfaces.clear();
}

bool CAnimationTransformer::active() const {
    if (m_blur_pair.has_pair()) return true;
    if (m_detached) {
        return false;
    }
    const auto windowValue = m_window.lock();
    const auto frame = m_animations.mapped_view(m_handle);
    return windowValue && frame && frame->running && !frame->native_presentation &&
           (hyprimate::window::is_shader_backed_style(m_handle.style) ||
               !m_port.mapped_blur_required(m_window) || m_animations.mapped_blur_safe(m_handle));
}

int CAnimationTransformer::priority() const {
    return 10;
}
bool CAnimationTransformer::blocksDirectScanout() const {
    return active();
}

CBox CAnimationTransformer::transformedExtents(const CBox &current_box) const {
    if (!active()) return current_box;
    auto output = to_cbox(m_animations.planned_extents(m_handle, to_box(current_box)));
    if (m_animations.mapped_blur_safe(m_handle)) {
        // Preserve the native raster domain for failure-only restoration.
        const auto left = std::min(output.x, current_box.x);
        const auto top = std::min(output.y, current_box.y);
        const auto right = std::max(output.x + output.w, current_box.x + current_box.w);
        const auto bottom = std::max(output.y + output.h, current_box.y + current_box.h);
        output = CBox{left, top, right - left, bottom - top};
    }
    if (const auto *outgoing = m_port.effect_handoff().outgoing(m_handle)) {
        const auto window = m_window.lock();
        const auto monitor = window ? window->m_monitor.lock() : nullptr;
        if (monitor && monitor->m_scale > 0) {
            const auto old = to_cbox(outgoing->box).scale(1.0 / monitor->m_scale);
            const auto left = std::min(output.x, old.x);
            const auto top = std::min(output.y, old.y);
            const auto right = std::max(output.x + output.w, old.x + old.w);
            const auto bottom = std::max(output.y + output.h, old.y + old.h);
            output = CBox{left, top, right - left, bottom - top};
        }
    }
    // The output images are created at this size. A window that is moving or resizing would
    // need new ones every frame, which stalls the GPU, so only grow in coarse steps.
    constexpr double step = 128;
    const auto left = std::floor(output.x / step) * step;
    const auto top = std::floor(output.y / step) * step;
    const auto right = std::ceil((output.x + output.w) / step) * step;
    const auto bottom = std::ceil((output.y + output.h) / step) * step;
    return CBox{left, top, right - left, bottom - top};
}

CBox CAnimationTransformer::sourceBoxForOutput(
    const CBox &output_box, const CBox &input_box) const {
    return active() ? input_box : output_box.intersection(input_box);
}
void CAnimationTransformer::onSceneComposite(
    CRenderContext &ctx, const SWindowTransformBuffer &result) noexcept {
    m_scene.on_composite(ctx, result);
}

CAnimationTransformer::CSceneCandidateController::CSceneCandidateController(
    HyprWindowAnimations &animations, CHyprWindowPort &port, hyprimate::animation::Handle handle)
    : m_animations(animations), m_port(port), m_handle(handle) {
}

void CAnimationTransformer::CSceneCandidateController::reset() {
    m_candidate.reset();
}

void CAnimationTransformer::CSceneCandidateController::stage(
    std::optional<MappedSceneCandidate> candidate) {
    m_candidate = std::move(candidate);
}

bool CAnimationTransformer::CSceneCandidateController::matches(
    const MappedSceneCandidate &candidate,
    CRenderContext &ctx,
    const SWindowTransformBuffer &result,
    const PHLMONITOR &monitor) const {
    return !(candidate.context != &ctx || !result.success || !result.framebuffer ||
             !result.framebuffer->getTexture() || candidate.output.lock() != result.framebuffer ||
             result.framebuffer->getTexture()->m_texID != candidate.output_texture ||
             to_cbox(candidate.canvas_box) != result.box ||
             !hyprimate::animation::close_detail::bridge_physical_monitor(ctx, monitor) ||
             m_port.monitor_identity(monitor) != candidate.monitor ||
             static_cast<std::uint32_t>(monitor->m_transform) != candidate.transform ||
             monitor->m_scale != candidate.scale ||
             monitor->m_transformedSize.x != candidate.output_extent.x ||
             monitor->m_transformedSize.y != candidate.output_extent.y ||
             !m_port.session_unlocked());
}

void CAnimationTransformer::CSceneCandidateController::on_composite(
    CRenderContext &ctx, const SWindowTransformBuffer &result) noexcept {
    const auto candidate = std::exchange(m_candidate, std::nullopt);
    const auto monitor = ctx.m_data.pMonitor.lock();
    if (!candidate || !monitor || !matches(*candidate, ctx, result, monitor)) return;
    const auto input = candidate->input.lock();
    if (!input || !input->getTexture() || input->getTexture()->m_texID != candidate->input_texture)
        return;
    CHyprAnimationCanvas canvas{ctx, m_port.canvas_resources()};
    const Draw<CHyprAnimationCanvas> draw{.canvas = &canvas,
        .image = &input,
        .source = candidate->source,
        .output = candidate->output_box,
        .canvas_box = candidate->canvas_box,
        .image_origin = candidate->image_origin,
        .image_size = candidate->image_size,
        .scale = candidate->scale,
        .real_pass = true,
        .monitor = candidate->monitor,
        .window = candidate->raster.window,
        .frame = candidate->raster.frame,
        .worker_raster_serial = candidate->raster.serial,
        .output_transform = candidate->transform};
    try {
        const bool promoted = m_animations.confirm_mapped_worker_presented(m_handle, draw);
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
        if (promoted && candidate->marker.valid) {
            hyprimate::diagnostics::worker_receipt::staged = candidate->marker;
            hyprimate::diagnostics::worker_receipt::accept(
                m_handle.index, m_handle.generation, draw.monitor, 0, false);
        }
#endif
#ifndef HYPRIMATE_WORKER_RECEIPT_MARKER
        (void)promoted;
#endif
    } catch (...) {
        // A receipt is optional; never propagate through the native render pass.
    }
}

CAnimationTransformer::CBlurPairController::CBlurPairController(PHLWINDOWREF &window,
    HyprWindowAnimations &animations,
    CHyprWindowPort &port,
    hyprimate::animation::Handle handle,
    ContentSource &content_source,
    CSceneCandidateController &scene
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
    ,
    CPresentController &present
#endif
    )
    : m_window(window),
      m_animations(animations),
      m_port(port),
      m_handle(handle),
      m_content_source(content_source),
      m_scene(scene)
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
      ,
      m_present(present)
#endif
{
}

void CAnimationTransformer::CBlurPairController::stage(MappedBlurPair pair) {
    m_pair = std::move(pair);
}

CAnimationTransformer::MappedBlurPair CAnimationTransformer::CBlurPairController::take() {
    auto pair = std::move(*m_pair);
    m_pair.reset();
    return pair;
}

bool CAnimationTransformer::CBlurPairController::matches(const MappedBlurPair &pair,
    CRenderContext &ctx,
    const SWindowTransformBuffer &input,
    const SWindowTransformContext &context,
    const PHLMONITOR &monitor) const {
    const auto window = m_window.lock();
    // NOLINTNEXTLINE(misc-const-correctness): set by diagnostics
    bool matched =
        input.success && input.framebuffer == ctx.m_data.currentFB && input.framebuffer &&
        input.framebuffer->getTexture() && input.box == pair.input_box &&
        input.framebuffer->getTexture()->m_size == pair.native_color->getTexture()->m_size &&
        m_content_source.receipt == pair.receipt && m_content_source.serial == pair.serial &&
        m_content_source.framebuffer.lock() == pair.native_color &&
        context.currentBox == pair.placement.currentBox &&
        context.inputBox == pair.placement.inputBox &&
        context.outputBox == pair.placement.outputBox && monitor == pair.placement.monitor.lock() &&
        monitor && monitor->m_scale == pair.scale &&
        static_cast<std::uint32_t>(monitor->m_transform) == pair.transform && !context.standalone &&
        !context.renderingSnapshot && m_port.session_unlocked() && window && window->mapped() &&
        window->m_ruleApplicator && !window->m_ruleApplicator->noScreenShare().valueOrDefault();
#ifdef HYPRIMATE_DIAGNOSTICS
    static bool rejected = false;
    if (matched && !rejected && std::getenv("HYPRIMATE_MAPPED_BLUR_REJECT_MATTE")) {
        rejected = true;
        matched = false;
    }
#endif
    return matched;
}

void CAnimationTransformer::CBlurPairController::restore_native(
    CRenderContext &ctx, const MappedBlurPair &pair) {
    if (pair.candidate)
        m_animations.discard_mapped_worker_presentation(
            m_handle, pair.worker_serial, pair.candidate->monitor, pair.candidate->raster.frame);
    CHyprAnimationCanvas fallback{ctx, m_port.canvas_resources()};
    fallback.copy_native_layer(pair.color, pair.native_color, pair.input_box, pair.output_box);
    fallback.copy_native_layer(pair.matte, pair.native_shape, pair.input_box, pair.output_box);
    if (pair.owner_drew)
        m_animations.fail_mapped_lifecycle(
            m_handle, m_port.monitor_identity(pair.placement.monitor.lock()));
}

void CAnimationTransformer::CBlurPairController::promote(
    CRenderContext &ctx, MappedBlurPair &pair, [[maybe_unused]] const PHLMONITOR &monitor) {
    if (pair.owner_drew) m_port.continuation_owner_drew(m_handle, m_window, ctx);
    if (pair.candidate) {
        const auto &c = *pair.candidate;
        if (pair.drawn_eligible) {
            CHyprAnimationCanvas canvas{ctx, m_port.canvas_resources()};
            const Draw<CHyprAnimationCanvas> draw{.canvas = &canvas,
                .image = &pair.native_color,
                .source = c.source,
                .output = c.output_box,
                .canvas_box = c.canvas_box,
                .image_origin = c.image_origin,
                .image_size = c.image_size,
                .scale = c.scale,
                .real_pass = true,
                .monitor = c.monitor,
                .window = c.raster.window,
                .frame = c.raster.frame,
                .worker_raster_serial = c.raster.serial,
                .output_transform = c.transform};
            try {
                if (m_animations.confirm_mapped_worker_drawn(m_handle, draw)) {
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
                    hyprimate::diagnostics::worker_receipt::staged = c.marker;
#endif
                    m_present.draw(monitor, c.raster.serial, c.raster.frame);
#endif
                }
            } catch (...) {
            }
        }
        m_scene.stage(std::move(pair.candidate));
    }
}

std::optional<SWindowTransformBuffer> CAnimationTransformer::CBlurPairController::complete(
    CRenderContext &ctx,
    const SWindowTransformBuffer &input,
    const SWindowTransformContext &context,
    bool shader_matte) {
    if (!shader_matte || !m_pair || m_pair->context != &ctx) return std::nullopt;
    auto pair = take();
    const auto monitor = context.monitor.lock();
    const bool matched = matches(pair, ctx, input, context, monitor);
    if (!matched) {
        restore_native(ctx, pair);
    } else {
        promote(ctx, pair, monitor);
        if (pair.handoff_output) {
            auto &handoff = m_port.effect_handoff();
            const CWindowEffectHandoff::Layer layer{
                .color = pair.color, .matte = pair.matte, .box = to_box(pair.output_box)};
            if (!pair.blending) {
                if (pair.reusable)
                    handoff.show(m_port.identity(m_window), m_handle, *pair.handoff_output, layer);
                else
                    handoff.forget(m_port.identity(m_window));
            } else if (const auto mixed = handoff.mix(m_handle,
                           *pair.handoff_output,
                           layer,
                           layer.box,
                           1,
                           pair.drawn,
                           pair.reusable)) {
                // The compositor already holds the color image and reads it after this call.
                const hyprimate::Box all{0, 0, layer.box.w, layer.box.h};
                if (CWindowEffectHandoff::copy(mixed->color, all, pair.color, all))
                    pair.matte = mixed->matte;
            }
        }
    }
#ifdef HYPRIMATE_DIAGNOSTICS
    if (std::getenv("HYPRIMATE_MAPPED_BLUR_TRACE"))
        LOG(Log::INFO,
            "[hyprimate] mapped-blur phase={} handle={}:{} receipt={} event={} tick={} "
            "worker_serial={}",
            matched ? "matte" : "fallback",
            m_handle.index,
            m_handle.generation,
            pair.serial,
            pair.event,
            pair.tick,
            pair.worker_serial);
#endif
    return SWindowTransformBuffer{.framebuffer = pair.matte, .box = pair.output_box};
}

void CAnimationTransformer::CBlurPairController::discard(CRenderContext &ctx) {
    if (!m_pair) return;
    auto pair = take();
    if (pair.candidate)
        m_animations.discard_mapped_worker_presentation(
            m_handle, pair.worker_serial, pair.candidate->monitor, pair.candidate->raster.frame);
    if (pair.context == &ctx) {
        CHyprAnimationCanvas fallback{ctx, m_port.canvas_resources()};
        fallback.copy_native_layer(pair.color, pair.native_color, pair.input_box, pair.output_box);
        fallback.copy_native_layer(pair.matte, pair.native_shape, pair.input_box, pair.output_box);
        if (pair.owner_drew)
            m_animations.fail_mapped_lifecycle(
                m_handle, m_port.monitor_identity(pair.placement.monitor.lock()));
    }
}

CAnimationTransformer::CSourceController::CSourceController(PHLWINDOWREF &window,
    HyprWindowAnimations &animations,
    CHyprWindowPort &port,
    hyprimate::animation::Handle handle,
    ContentSource &content_source)
    : m_window(window),
      m_animations(animations),
      m_port(port),
      m_handle(handle),
      m_content_source(content_source) {
}

void CAnimationTransformer::CSourceController::fail_owned(CRenderContext &ctx,
    const SWindowTransformContext &context,
    bool shader,
    const CHyprAnimationCanvas &eligibility) {
    // A missing or replaced physical color source retires only the
    // owning instance, never a mirror, capture, or matte attempt.
    if (shader && eligibility.pass() == PassKind::Live && !eligibility.captures_pixels() &&
        !eligibility.workspace_switch() && ctx.m_data.currentFB &&
        m_content_source.context == &ctx && m_content_source.receipt &&
        m_content_source.receipt->matches_owner(m_window.lock()) &&
        m_content_source.framebuffer.lock() == ctx.m_data.currentFB) {
        m_animations.fail_mapped_lifecycle(
            m_handle, m_port.monitor_identity(context.monitor.lock()));
    }
}

bool CAnimationTransformer::CSourceController::paired_blur_rejected(CRenderContext &ctx,
    const SWindowTransformBuffer &input,
    const SWindowTransformContext &context,
    bool shader,
    const CHyprAnimationCanvas &eligibility,
    const SourcePose &pose) {
    const double scaleValue = pose.scale;
    const CBox canvasValue = pose.canvas;
    const auto sizeValue = input.framebuffer->getTexture()->m_size;
    const auto &shape = m_content_source.shape;
    const auto window = m_window.lock();
    const auto plan = window->effects().transformers()->plan(context.currentBox, context.outputBox);
    // The output box is clipped to the monitor, so only the window's on-monitor part can lie
    // inside it; a window partly past an edge is still fully paired.
    const auto &extent = context.monitor->m_transformedSize;
    const CBox visible = input.box.copy().intersection(CBox{0, 0, extent.x, extent.y});
    const bool containsNative = !visible.empty() && canvasValue.x <= visible.x &&
                                canvasValue.y <= visible.y &&
                                canvasValue.x + canvasValue.w >= visible.x + visible.w &&
                                canvasValue.y + canvasValue.h >= visible.y + visible.h;
    // Native open/resize animation yields fractional boxes that can differ by a float ulp.
    const auto sameStageBox = [](const CBox &a, const CBox &b) {
        constexpr double epsilon = 1e-4;
        return std::abs(a.x - b.x) < epsilon && std::abs(a.y - b.y) < epsilon &&
               std::abs(a.w - b.w) < epsilon && std::abs(a.h - b.h) < epsilon;
    };
    if (!input.success || !m_animations.mapped_blur_safe(m_handle) ||
        eligibility.captures_pixels() || eligibility.pass() != PassKind::Live ||
        eligibility.workspace_switch() || !sameStageBox(context.inputBox, context.currentBox) ||
        plan.stages.size() != 1 || !containsNative || input.box.size() != sizeValue || !shape ||
        shape->owner.lock() != window || shape->monitor.lock() != context.monitor.lock() ||
        shape->scale != scaleValue) {
#ifdef HYPRIMATE_DIAGNOSTICS
        if (plan.stages.size() > 1 && std::getenv("HYPRIMATE_MAPPED_BLUR_TRACE") &&
            eligibility.pass() == PassKind::Live && !eligibility.captures_pixels() &&
            !eligibility.workspace_switch())
            LOG(Log::INFO,
                "[hyprimate] mapped-blur phase=second-stage handle={}:{} receipt={} "
                "stage_count={} worker_serial=0",
                m_handle.index,
                m_handle.generation,
                m_content_source.serial,
                plan.stages.size());
#endif
        fail_owned(ctx, context, shader, eligibility);
        return true;
    }
    return false;
}

CAnimationTransformer::SourceVerdict CAnimationTransformer::CSourceController::validate(
    CRenderContext &ctx,
    const SWindowTransformBuffer &input,
    const SWindowTransformContext &context,
    bool shader,
    const CHyprAnimationCanvas &eligibility,
    SourcePose &pose) {
    if (!input.framebuffer || !input.framebuffer->getTexture()) {
        fail_owned(ctx, context, shader, eligibility);
        return SourceVerdict::PassThrough;
    }
    if (shader) {
        const auto window = m_window.lock();
        if (!m_port.session_unlocked() || !window || !window->mapped() ||
            !window->m_ruleApplicator ||
            window->m_ruleApplicator->noScreenShare().valueOrDefault()) {
            fail_owned(ctx, context, shader, eligibility);
            return SourceVerdict::Reject;
        }
    }
    if (shader && input.framebuffer != ctx.m_data.currentFB) {
        // Only expose the host's isolated window raster, never an unverified
        // output supplied by a preceding transformer.
        fail_owned(ctx, context, shader, eligibility);
        return SourceVerdict::Reject;
    }
    const double scaleValue = context.monitor->m_scale;
    if (!std::isfinite(scaleValue) || scaleValue <= 0.0 || context.currentBox.empty()) {
        fail_owned(ctx, context, shader, eligibility);
        return SourceVerdict::PassThrough;
    }
    const CBox canvasValue =
        pixelBoxForLogical(context.outputBox.copy().expand(1.0 / scaleValue), scaleValue);
    const CBox sourceValue = context.currentBox.copy().scale(scaleValue);
    const CBox outputValue =
        to_cbox(m_animations.extents(m_handle, to_box(context.currentBox))).scale(scaleValue);
    const auto size = input.framebuffer->getTexture()->m_size;
    if (canvasValue.empty() || sourceValue.empty() || size.x <= 0 || size.y <= 0) {
        fail_owned(ctx, context, shader, eligibility);
        return SourceVerdict::PassThrough;
    }
    pose.scale = scaleValue;
    pose.canvas = canvasValue;
    pose.source = sourceValue;
    pose.output = outputValue;
    pose.paired_blur = shader && m_content_source.requires_blur;
    if (pose.paired_blur && paired_blur_rejected(ctx, input, context, shader, eligibility, pose))
        return SourceVerdict::Reject;
    return SourceVerdict::Proceed;
}

class CAnimationTransformer::CPublishController {
  public:
    CPublishController(PHLWINDOWREF &window,
        HyprWindowAnimations &animations,
        CHyprWindowPort &port,
        hyprimate::animation::Handle handle,
        ContentSource &content_source,
        CSceneCandidateController &scene,
        CBlurPairController &blur_pair,
        CSourceController &source
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
        ,
        CPresentController &present
#endif
        )
        : m_window(window),
          m_animations(animations),
          m_port(port),
          m_handle(handle),
          m_content_source(content_source),
          m_scene(scene),
          m_blur_pair(blur_pair),
          m_source(source)
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
          ,
          m_present(present)
#endif
    {
    }

    Render::SWindowTransformBuffer run(CRenderContext &ctx,
        const Render::SWindowTransformBuffer &input,
        const Render::SWindowTransformContext &context,
        bool shader,
        const CHyprAnimationCanvas &eligibility,
        const SourcePose &pose) {
        m_scene.reset();
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
        if (shader) hyprimate::diagnostics::worker_receipt::staged = {};
#endif
        Frame frame{ctx, input, context, shader, eligibility, pose};
        frame.size = input.framebuffer->getTexture()->m_size;
        prepare(frame);
        if (!draw(frame)) return rejected(frame);
        if (!materialize(frame)) return rejected(frame);
        prepare_handoff(frame);
        if (!frame.blending) {
            confirm_drawn(frame);
            build_candidate(frame);
        }
        stage_and_report(frame);
        return finish(frame);
    }

  private:
    struct Frame {
        Frame(CRenderContext &ctx_value,
            const Render::SWindowTransformBuffer &input_value,
            const Render::SWindowTransformContext &context_value,
            bool shader_value,
            const CHyprAnimationCanvas &eligibility_value,
            const SourcePose &pose_value)
            : ctx(ctx_value),
              input(input_value),
              context(context_value),
              shader(shader_value),
              eligibility(eligibility_value),
              pose(pose_value) {
        }
        CRenderContext &ctx;
        const Render::SWindowTransformBuffer &input;
        const Render::SWindowTransformContext &context;
        bool shader;
        const CHyprAnimationCanvas &eligibility;
        const SourcePose &pose;
        Vector2D size{};
        std::optional<CHyprAnimationCanvas> canvas;
        bool profile_live = false;
        std::optional<hyprimate::perf::FrameScope> frame_profile;
        std::optional<hyprimate::perf::GpuScope> gpu_profile;
        hyprimate::animation::MappedWorkerRaster worker_raster;
        std::optional<Draw<CHyprAnimationCanvas>> draw;
        bool owner_output = false;
        bool owner_drew = false;
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
        hyprimate::diagnostics::worker_receipt::Receipt worker_marker;
#endif
        bool transformed = false;
        bool drawn_eligible = false;
        // Shown on the output as is, so its image can be kept for the next effect.
        bool physical = false;
        // The previous effect's last image is still fading out.
        bool blending = false;
        CWindowEffectHandoff::Output handoff_output;
        std::optional<MappedSceneCandidate> candidate;
#ifdef HYPRIMATE_DIAGNOSTICS
        std::optional<hyprimate::window_evidence::Scope> evidence_scope;
#endif
    };

    static Render::SWindowTransformBuffer rejected(const Frame &frame) {
        return {.framebuffer = frame.input.framebuffer, .box = frame.input.box, .success = false};
    }
    void prepare(Frame &frame);
    bool draw(Frame &frame);
    bool materialize(Frame &frame);
    void prepare_handoff(Frame &frame);
    void confirm_drawn(Frame &frame);
    void build_candidate(Frame &frame);
    void stage_and_report(Frame &frame);
    Render::SWindowTransformBuffer finish(Frame &frame);

    PHLWINDOWREF &m_window;
    HyprWindowAnimations &m_animations;
    CHyprWindowPort &m_port;
    hyprimate::animation::Handle m_handle;
    ContentSource &m_content_source;
    CSceneCandidateController &m_scene;
    CBlurPairController &m_blur_pair;
    CSourceController &m_source;
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
    CPresentController &m_present;
#endif
};

void CAnimationTransformer::CPublishController::prepare(Frame &frame) {
    CRenderContext &ctx = frame.ctx;
    const SWindowTransformBuffer &input = frame.input;
    const SWindowTransformContext &context = frame.context;
    const bool shader = frame.shader;
    const double scaleValue = frame.pose.scale;
    const CBox canvasValue = frame.pose.canvas;
    const CBox sourceValue = frame.pose.source;
    const CBox outputValue = frame.pose.output;
    const bool pairedBlur = frame.pose.paired_blur;
    const auto sizeValue = frame.size;
    auto &worker_raster = frame.worker_raster;
    frame.canvas.emplace(ctx, m_port.canvas_resources());
    auto &canvas = *frame.canvas;
    if (pairedBlur) {
        const auto &shape = m_content_source.shape.value();
        canvas.request_mapped_blur(
            input.box, shape.box, sizeValue, shape.rounding, shape.rounding_power);
    }
    canvas.set_lower_scene_provider(m_port.continuation_binding(), m_window);
    frame.profile_live = hyprimate::perf::enabled() && ctx.m_mode == Render::RENDER_MODE_NORMAL &&
                         !ctx.m_renderingSnapshot && !ctx.m_renderingCapture &&
                         !ctx.readOnlyEffects() && !WorkspaceCaptureScope::for_context(ctx) &&
                         !WorkspaceCaptureScope::is_destination_live(ctx);
    const bool profileLive = frame.profile_live;
    frame.frame_profile.emplace(profile_key(m_handle.style),
        profileLive ? m_port.monitor_identity(context.monitor.lock()) : 0);
    const auto &frame_profile_value = *frame.frame_profile;
    auto &gpu_profile_value = frame.gpu_profile;
    if (profileLive)
        gpu_profile_value.emplace(profile_key(m_handle.style),
            frame_profile_value.token(),
            frame_profile_value.session());
    const auto roundingWindow = m_window.lock();
    const hyprimate::CornerRadii windowRounding =
        roundingWindow
            ? hyprimate::hyprland::corner_radii(roundingWindow->presentation().rounding()) *
                  context.monitor->m_scale
            : hyprimate::CornerRadii{};
    const float windowRoundingPower =
        roundingWindow ? roundingWindow->presentation().roundingPower() : 2.F;
    frame.draw.emplace(Draw<CHyprAnimationCanvas>{.canvas = &canvas,
        .image = &input.framebuffer,
        .source = to_box(sourceValue),
        .output = to_box(outputValue),
        .canvas_box = to_box(canvasValue),
        .image_origin = {.x = input.box.x, .y = input.box.y},
        .image_size = {.x = sizeValue.x, .y = sizeValue.y},
        .scale = scaleValue,
        .window_rounding = windowRounding,
        .window_rounding_power = windowRoundingPower,
        .real_pass = true,
        .monitor = m_port.monitor_identity(context.monitor.lock()),
        .window = m_port.identity(m_window),
        .worker_raster = &worker_raster,
        .output_transform = static_cast<std::uint32_t>(context.monitor->m_transform),
        .queued_source = m_content_source.receipt &&
                                 m_content_source.receipt->matches_owner(m_window.lock()) &&
                                 m_content_source.context == &ctx &&
                                 m_content_source.framebuffer.lock() == input.framebuffer
                             ? m_content_source.receipt->queued_source()
                             : nullptr,
        .mapped_blur_pair = pairedBlur});
    frame.owner_output =
        !frame.draw->queued_source || frame.draw->queued_source->monitor == frame.draw->monitor;
    // Reserve before attempting the private worker raster. A newly admitted
    // worker may not have a raster yet, while Hyprland still composites the
    // owner's native body in this submission. Only OWNER_ACCEPTED, after the
    // native body-scope and coverage checks, can turn this into proof.
    if (shader && input.success && !canvas.captures_pixels() && frame.owner_output)
        m_port.stage_continuation_owner(m_handle, m_window, ctx);
#ifdef HYPRIMATE_DIAGNOSTICS
    auto &evidence_scope = frame.evidence_scope;
    if (shader && hyprimate::window_evidence::enabled() &&
        ctx.m_mode == Render::RENDER_MODE_NORMAL && !ctx.m_renderingSnapshot &&
        !ctx.m_renderingCapture && !ctx.readOnlyEffects() &&
        !WorkspaceCaptureScope::for_context(ctx) &&
        !WorkspaceCaptureScope::is_destination_live(ctx) &&
        hyprimate::window_evidence::frame(frame.draw->monitor, &ctx))
        evidence_scope.emplace();
#endif
}

bool CAnimationTransformer::CPublishController::draw(Frame &frame) {
    CRenderContext &ctx = frame.ctx;
    const SWindowTransformBuffer &input = frame.input;
    const bool shader = frame.shader;
    const bool pairedBlur = frame.pose.paired_blur;
    const auto &canvas = *frame.canvas;
    const auto &draw_value = *frame.draw;
    if (!m_animations.draw(m_handle, draw_value)) return false;
    // Stock continuation owner proof: the live real draw just succeeded.
    frame.owner_drew = shader && input.success && !canvas.captures_pixels() && frame.owner_output;
    if (frame.owner_drew && !pairedBlur) m_port.continuation_owner_drew(m_handle, m_window, ctx);
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
    frame.worker_marker = hyprimate::diagnostics::worker_receipt::staged;
#endif
    return true;
}

bool CAnimationTransformer::CPublishController::materialize(Frame &frame) {
    CRenderContext &ctx = frame.ctx;
    const CBox canvasValue = frame.pose.canvas;
    auto &canvas = *frame.canvas;
    frame.transformed = canvas.layer() != nullptr;
    if (!canvas.layer()) {
        canvas.layer() = hyprimate::gl::get_work_buffer(ctx, canvasValue.size());
        if (!canvas.layer()) {
            return false;
        }
        const Render::GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
        const auto state = ctx.saveDrawState();
        g_pHyprRenderer->bindFB(ctx, canvas.layer());
        ctx.m_data.damage = CRegion{0.0, 0.0, canvasValue.w, canvasValue.h};
        ctx.m_data.fbSize = canvasValue.size();
        g_pHyprRenderer->setProjectionType(ctx, Render::RPT_EXPORT);
        g_pHyprRenderer->draw(ctx, CClearPassElement::SClearData{CHyprColor(0, 0, 0, 0)});
    }
    return true;
}

void CAnimationTransformer::CPublishController::prepare_handoff(Frame &frame) {
    const auto &handoff = m_port.effect_handoff();
    const auto monitor = frame.context.monitor.lock();
    const auto &ctx = frame.ctx;
    const auto &canvas = *frame.canvas;
    frame.physical = handoff.enabled() && frame.shader && frame.input.success &&
                     frame.owner_output &&
                     hyprimate::animation::close_detail::physical_monitor(ctx, monitor) &&
                     !monitor->isMirror() && ctx.m_data.mouseZoomFactor == 1.F &&
                     !(ctx.m_data.renderModif.enabled && !ctx.m_data.renderModif.modifs.empty()) &&
                     !canvas.captures_pixels() && !CHyprAnimationCanvas::exports_output(ctx) &&
                     !canvas.workspace_switch() && m_port.session_unlocked();
    if (!frame.physical) return;
    frame.handoff_output = CWindowEffectHandoff::output_of(monitor, frame.draw->monitor);
    frame.blending = handoff.outgoing(m_handle, frame.handoff_output) != nullptr;
    // A blended image proves nothing about the worker's own raster.
    if (frame.blending && frame.worker_raster.serial)
        m_animations.discard_mapped_worker_presentation(
            m_handle, frame.worker_raster.serial, frame.draw->monitor, frame.worker_raster.frame);
}

void CAnimationTransformer::CPublishController::confirm_drawn(Frame &frame) {
    CRenderContext &ctx = frame.ctx;
    const SWindowTransformBuffer &input = frame.input;
    const SWindowTransformContext &context = frame.context;
    const bool shader = frame.shader;
    const auto sizeValue = frame.size;
    const bool transformedValue = frame.transformed;
    const auto &canvas = *frame.canvas;
    const auto &draw_value = *frame.draw;
    const auto &worker_raster = frame.worker_raster;
    // Stock invokes this inside the nested source pass: renderingTransformedSource
    // is intentionally true here. The private draw neither proves the later scene
    // composite/output commit nor pixel parity with the eventual close snapshot.
    const auto monitor = context.monitor.lock();
    frame.drawn_eligible =
        shader && transformedValue && input.success && worker_raster.serial &&
        m_content_source.receipt && m_content_source.context == &ctx &&
        m_content_source.receipt->matches_owner(m_window.lock()) &&
        m_content_source.framebuffer.lock() == ctx.m_data.currentFB &&
        input.framebuffer == ctx.m_data.currentFB && context.inputBox == context.currentBox &&
        input.box.size() == sizeValue &&
        hyprimate::animation::close_detail::physical_monitor(ctx, monitor) &&
        !monitor->isMirror() && ctx.m_swapchainAcquired && !ctx.m_gl.fakeFrame &&
        !ctx.m_gl.applyFinalShader && ctx.m_data.mouseZoomFactor == 1.F &&
        !(ctx.m_data.renderModif.enabled && !ctx.m_data.renderModif.modifs.empty()) &&
        hyprimate::shader::PresentationTracker::monitor_draw_eligible(
            canvas.captures_pixels(), CHyprAnimationCanvas::exports_output(ctx)) &&
        !canvas.workspace_switch() && m_port.session_unlocked();
    if (frame.drawn_eligible && !frame.pose.paired_blur) {
        auto drawn = draw_value;
        drawn.window = worker_raster.window;
        drawn.frame = worker_raster.frame;
        drawn.worker_raster_serial = worker_raster.serial;
        try {
            if (m_animations.confirm_mapped_worker_drawn(m_handle, drawn)) {
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
                m_present.draw(monitor, drawn.worker_raster_serial, drawn.frame);
#endif
            }
        } catch (...) {
        }
    }
}

void CAnimationTransformer::CPublishController::build_candidate(Frame &frame) {
    CRenderContext &ctx = frame.ctx;
    const SWindowTransformBuffer &input = frame.input;
    const SWindowTransformContext &context = frame.context;
    const bool shader = frame.shader;
    const bool transformedValue = frame.transformed;
    auto &canvas = *frame.canvas;
    const auto &draw_value = *frame.draw;
    const auto &worker_raster = frame.worker_raster;
    auto &candidate = frame.candidate;
    // This is only a candidate. Native Hyprland must report the final color
    // composite; a successful transformed work buffer is not scene acceptance.
    if (shader && transformedValue && worker_raster.serial &&
        hyprimate::animation::close_detail::physical_monitor(ctx, context.monitor.lock()) &&
        m_port.session_unlocked()) {
        candidate = MappedSceneCandidate{.input = input.framebuffer,
            .output = canvas.layer(),
            .context = &ctx,
            .source = draw_value.source,
            .output_box = draw_value.output,
            .canvas_box = draw_value.canvas_box,
            .image_origin = draw_value.image_origin,
            .image_size = draw_value.image_size,
            .monitor = draw_value.monitor,
            .scale = draw_value.scale,
            .raster = worker_raster,
            .transform = draw_value.output_transform,
            .output_extent = {.x = context.monitor->m_transformedSize.x,
                .y = context.monitor->m_transformedSize.y},
            .input_texture = input.framebuffer->getTexture()->m_texID,
            .output_texture = canvas.layer()->getTexture()->m_texID
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
            ,
            .marker = frame.worker_marker
#endif
        };
    }
}

void CAnimationTransformer::CPublishController::stage_and_report(Frame &frame) {
    const bool shader = frame.shader;
    const CBox sourceValue = frame.pose.source;
    const bool pairedBlur = frame.pose.paired_blur;
    const bool transformedValue = frame.transformed;
    const auto &canvas = *frame.canvas;
    const auto &draw_value = *frame.draw;
    if (!pairedBlur) m_scene.stage(std::move(frame.candidate));
    if (transformedValue && !canvas.captures_pixels()) {
        m_animations.profile_transformed(m_handle, draw_value.monitor);
#ifdef HYPRIMATE_DIAGNOSTICS
        auto &evidence_scope = frame.evidence_scope;
        if (evidence_scope && evidence_scope->raster.valid) {
            const auto &r = evidence_scope->raster;
            const auto window = m_window.lock();
            std::fprintf(stderr,
                "[hyprimate] window-evidence mapped window=%llu address=%p handle=%u:%u "
                "renderer=%p "
                "context=%p monitor=%llu frame=%llu output=%llu event=%u tick=%llu "
                "acquisition=%llu source=%.17g,%.17g,%.17g,%.17g bounds=%.17g,%.17g,%.17g,%.17g\n",
                static_cast<unsigned long long>(r.window),
                window ? static_cast<void *>(window.get()) : nullptr,
                m_handle.index,
                m_handle.generation,
                const_cast<void *>(r.renderer),
                static_cast<void *>(&frame.ctx),
                static_cast<unsigned long long>(r.monitor),
                static_cast<unsigned long long>(r.model_frame),
                static_cast<unsigned long long>(
                    hyprimate::window_evidence::frame(r.monitor, &frame.ctx)),
                r.event,
                static_cast<unsigned long long>(r.tick),
                static_cast<unsigned long long>(r.acquisition),
                r.source.x,
                r.source.y,
                r.source.w,
                r.source.h,
                r.bounds.x,
                r.bounds.y,
                r.bounds.w,
                r.bounds.h);
        }
#endif
    }
    if (shader && transformedValue && !canvas.captures_pixels() &&
        hyprimate::diagnostics::window_resize_trace_enabled())
        LOG(Log::INFO,
            "[hyprimate] window resize outer handle={}:{} source={},{},{},{}",
            m_handle.index,
            m_handle.generation,
            sourceValue.x,
            sourceValue.y,
            sourceValue.w,
            sourceValue.h);
}

Render::SWindowTransformBuffer CAnimationTransformer::CPublishController::finish(Frame &frame) {
    CRenderContext &ctx = frame.ctx;
    const SWindowTransformContext &context = frame.context;
    const bool shader = frame.shader;
    const CHyprAnimationCanvas &eligibility = frame.eligibility;
    const CBox canvasValue = frame.pose.canvas;
    const bool transformedValue = frame.transformed;
    auto &canvas = *frame.canvas;
    const auto &worker_raster = frame.worker_raster;
    auto &candidate = frame.candidate;
    if (frame.pose.paired_blur) {
        // A worker that has no pose yet hides its window. The cleared layer
        // then serves as color and matte, so neither body nor blur shows.
        const auto view = m_animations.mapped_view(m_handle);
        const bool hidden = !transformedValue && view && view->owner_pending;
        if (!hidden && (!transformedValue || !canvas.matte_layer())) {
            if (frame.owner_output) m_source.fail_owned(ctx, context, shader, eligibility);
            return rejected(frame);
        }
        m_blur_pair.stage(MappedBlurPair{.context = &ctx,
            .receipt = m_content_source.receipt,
            .serial = m_content_source.serial,
            .tick = canvas.paired_tick(),
            .worker_serial = worker_raster.serial,
            .event = canvas.paired_event(),
            .placement = context,
            .input_box = frame.input.box,
            .output_box = canvasValue,
            .native_color = frame.input.framebuffer,
            .native_shape = canvas.mapped_blur_shape(),
            .color = canvas.layer(),
            .matte = hidden ? canvas.layer() : canvas.matte_layer(),
            .scale = frame.pose.scale,
            .transform = static_cast<std::uint32_t>(context.monitor->m_transform),
            .candidate = std::move(candidate),
            .drawn_eligible = frame.drawn_eligible,
            .owner_drew = frame.owner_drew && !hidden,
            .handoff_output = frame.physical ? std::optional{frame.handoff_output} : std::nullopt,
            .blending = frame.blending,
            .drawn = transformedValue,
            .reusable = transformedValue && !canvas.contains_external_pixels()});
#ifdef HYPRIMATE_DIAGNOSTICS
        if (std::getenv("HYPRIMATE_MAPPED_BLUR_TRACE"))
            LOG(Log::INFO,
                "[hyprimate] mapped-blur phase=prepared handle={}:{} receipt={} event={} tick={} "
                "worker_serial={}",
                m_handle.index,
                m_handle.generation,
                m_content_source.serial,
                canvas.paired_event(),
                canvas.paired_tick(),
                worker_raster.serial);
#endif
    }
    if (frame.physical && !frame.pose.paired_blur) {
        auto &handoff = m_port.effect_handoff();
        const CWindowEffectHandoff::Layer layer{
            .color = canvas.layer(), .matte = {}, .box = to_box(canvasValue)};
        const bool reusable = transformedValue && !canvas.contains_external_pixels();
        if (frame.blending) {
            if (const auto mixed = handoff.mix(m_handle,
                    frame.handoff_output,
                    layer,
                    layer.box,
                    1,
                    transformedValue,
                    reusable))
                return {.framebuffer = mixed->color, .box = canvasValue};
        } else if (reusable)
            handoff.show(m_port.identity(m_window), m_handle, frame.handoff_output, layer);
        else
            handoff.forget(m_port.identity(m_window));
    }
    return {.framebuffer = canvas.layer(), .box = canvasValue};
}

Render::SWindowTransformBuffer CAnimationTransformer::publish(CRenderContext &ctx,
    const SWindowTransformBuffer &input,
    const SWindowTransformContext &context,
    bool shader,
    const CHyprAnimationCanvas &eligibility,
    const SourcePose &pose) {
    CPublishController phase{m_window,
        m_animations,
        m_port,
        m_handle,
        m_content_source,
        m_scene,
        m_blur_pair,
        m_source
#ifndef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI
        ,
        m_present
#endif
    };
    return phase.run(ctx, input, context, shader, eligibility, pose);
}

namespace {
    bool copy_picture(const SP<IFramebuffer> &from,
        const CBox &from_area,
        const SP<IFramebuffer> &to,
        const CBox &to_area) {
        // NOLINTBEGIN(cppcoreguidelines-pro-type-static-cast-downcast)
        const auto source = static_cast<GL::CGLFramebuffer *>(from.get())->getFBID();
        const auto target = static_cast<GL::CGLFramebuffer *>(to.get())->getFBID();
        // NOLINTEND(cppcoreguidelines-pro-type-static-cast-downcast)
        if (!source || !target || source == target) return false;
        hyprimate::gl::detail::SHyprlandRawGlShadow shadow;
        const hyprimate::gl::FramebufferScissorScope framebuffers{shadow, source, target};
        const hyprimate::gl::ReadBufferScope read;
        glBlitFramebuffer(static_cast<GLint>(from_area.x),
            static_cast<GLint>(from_area.y),
            static_cast<GLint>(from_area.x + from_area.w),
            static_cast<GLint>(from_area.y + from_area.h),
            static_cast<GLint>(to_area.x),
            static_cast<GLint>(to_area.y),
            static_cast<GLint>(to_area.x + to_area.w),
            static_cast<GLint>(to_area.y + to_area.h),
            GL_COLOR_BUFFER_BIT,
            from_area.size() == to_area.size() ? GL_NEAREST : GL_LINEAR);
        return true;
    }
}  // namespace

CAnimationTransformer::CGrowthBridge::~CGrowthBridge() {
    drop();
}

void CAnimationTransformer::CGrowthBridge::drop() noexcept {
    hyprimate::gl::release_native(m_picture, m_owner);
    m_owner.reset();
    m_first = nullptr;
}

bool CAnimationTransformer::CGrowthBridge::keep(const SP<IFramebuffer> &from, const CBox &area) {
    const bool fits = m_picture && hyprimate::gl::native_current(m_picture) &&
                      m_picture->m_size == area.size() &&
                      m_picture->m_drmFormat == from->m_drmFormat;
    if (!fits) {
        drop();
        if (!m_owner.ensure_current()) return false;
        m_picture = hyprimate::gl::retain_native(
            g_pHyprRenderer->createFB("hyprimate growing window picture"));
        if (!m_picture ||
            !hyprimate::gl::allocate_framebuffer(
                *m_picture, static_cast<int>(area.w), static_cast<int>(area.h), from->m_drmFormat))
            return false;
    }
    return copy_picture(from, area, m_picture, CBox{{}, area.size()});
}

void CAnimationTransformer::CGrowthBridge::apply(
    const PHLWINDOW &window, const SWindowTransformBuffer &input, const CBox &source) {
    const auto surface = window && window->wlSurface() ? window->wlSurface()->resource() : nullptr;
    if (!surface || !surface->m_current.texture) return drop();
    const auto size = surface->m_current.size;
    const auto goal = window->size(Desktop::View::IGeometric::GEOMETRIC_GOAL);
    const CBox area = source.copy()
                          .translate(-input.box.pos())
                          .round()
                          .intersection(CBox{{}, input.framebuffer->m_size});
    if (area.empty()) return drop();
    if (goal.x > size.x + 1 || goal.y > size.y + 1) {
        // Still the old size: this picture is complete.
        m_first = nullptr;
        if (!keep(input.framebuffer, area)) drop();
        return;
    }
    if (!m_picture) return;
    const auto now = std::chrono::steady_clock::now();
    const void *current = surface->m_current.texture.get();
    if (!m_first) {
        m_first = current;
        m_shown = 0;
        m_since = now;
    }
    // A client that drew correctly at once may not draw again, so do not wait for long. On a
    // busy GPU both sides are slow, hence the minimum number of frames.
    const bool expired = now - m_since > std::chrono::milliseconds(100) && m_shown >= 4;
    if (current != m_first || expired || !hyprimate::gl::native_current(m_picture)) return drop();
    ++m_shown;
    if (!copy_picture(m_picture, CBox{{}, m_picture->m_size}, input.framebuffer, area)) drop();
}

SWindowTransformBuffer CAnimationTransformer::transform(CRenderContext &ctx,
    const SWindowTransformBuffer &input,
    const SWindowTransformContext &context) {
    picture_stretch.end();
    const bool shader = hyprimate::window::is_shader_backed_style(m_handle.style);
    const bool shaderMatte =
        shader && (m_content_source.context != &ctx ||
                      m_content_source.framebuffer.lock() != ctx.m_data.currentFB);
    // Stock consumes color only after this second callback. Keep the already
    // returned attachment mutable until then so rejection restores BOTH rasters.
    if (auto completed = m_blur_pair.complete(ctx, input, context, shaderMatte)) return *completed;
    if (shaderMatte) return {.framebuffer = input.framebuffer, .box = input.box, .success = false};
    m_blur_pair.discard(ctx);
    if (!active() || context.standalone || context.renderingSnapshot || !context.monitor) {
        return input;
    }
    const CHyprAnimationCanvas eligibility{ctx, m_port.canvas_resources()};
    if (!m_animations.allows_draw(eligibility)) {
        return input;
    }
    SourcePose pose;
    switch (m_source.validate(ctx, input, context, shader, eligibility, pose)) {
        case SourceVerdict::PassThrough:
            return input;
        case SourceVerdict::Reject:
            return {.framebuffer = input.framebuffer, .box = input.box, .success = false};
        case SourceVerdict::Proceed:
            break;
    }
    if (shader && !eligibility.captures_pixels())
        m_growth.apply(m_window.lock(), input, pose.source);
    return publish(ctx, input, context, shader, eligibility, pose);
}
