#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#ifdef HYPRIMATE_DIAGNOSTICS
#include <tuple>
#include <type_traits>

#include <hyprland/src/desktop/state/Fadeout.hpp>
#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/render/scene/SceneSelection.hpp>

#include "AnimationCloseRendererPrivate.hpp"
#include "compositors/hyprland/gl/NativeFramebuffer.hpp"

namespace {
    // Diagnostics only. Forming &Derived::m_framebuffer inside this derived
    // helper is legal protected access and yields a pointer-to-member of the
    // declaring base (Desktop::IFadeout::*), which is then applied to the
    // original base object. The IFadeout object itself is never cast.
    struct CProducerFramebufferAccess final : Desktop::IFadeout {
        static auto framebufferSlot() {
            return &CProducerFramebufferAccess::m_framebuffer;
        }
    };
    static_assert(std::is_same_v<decltype(CProducerFramebufferAccess::framebufferSlot()),
        SP<Render::IFramebuffer> Desktop::IFadeout::*>);

    struct CProducerFramebufferRestore {
        SP<Desktop::IFadeout> native;
        SP<Render::IFramebuffer> original;
        SP<Render::IFramebuffer> replacement;
        std::uint64_t fadeout = 0;
        bool denied = false;
        bool active = false;
        // Non-copyable/non-movable: the holder lives in the optional for the
        // whole deferred draw. A copied/moved temporary would restore the
        // producer from its destructor before the real draw ever ran.
        CProducerFramebufferRestore() = default;
        CProducerFramebufferRestore(const CProducerFramebufferRestore &) = delete;
        CProducerFramebufferRestore(CProducerFramebufferRestore &&) = delete;
        CProducerFramebufferRestore &operator=(const CProducerFramebufferRestore &) = delete;
        CProducerFramebufferRestore &operator=(CProducerFramebufferRestore &&) = delete;
        void restoreProducer() {
            if (!active) {
                return;
            }
            native.get()->*CProducerFramebufferAccess::framebufferSlot() = original;
            active = false;
        }
        void finish() {
            if (!active) {
                return;
            }
            restoreProducer();
            const bool restored = native->framebuffer(Render::eSceneMode::MONITOR) == original;
            std::fprintf(stderr,
                "[hyprimate] close-guard-probe kind=producer-framebuffer fadeout=%llu denied=%d "
                "restored=%d replacement=1\n",
                static_cast<unsigned long long>(fadeout),
                denied ? 1 : 0,
                restored ? 1 : 0);
        }
        ~CProducerFramebufferRestore() {
            restoreProducer();
        }
    };
}  // namespace
#endif

#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>

#include "HyprWindowPort.hpp"
#include "StyleTypes.hpp"
#include "WindowAnimationPass.hpp"
#include "compositors/hyprland/RenderPassCleanup.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/perf/MonitorIdentity.hpp"
#include "compositors/hyprland/workspace/WorkspaceCaptureScope.hpp"
#include "gl/CloseSourceCrop.hpp"
#include "gl/Storage.hpp"
#include "perf/Diagnostics.hpp"
#include "perf/GpuTimer.hpp"
#include "perf/SmokeEvidence.hpp"
#include "window/Profiling.hpp"
#include "window/WindowAnimations.hpp"

using namespace hyprimate::animation;

namespace {
    const std::string WINDOW_ANIMATION_PASS = "hyprimate-window-animation";

    const std::vector<SMeshRenderVertex> &sheet_canvas_quad() {
        static const std::vector<SMeshRenderVertex> QUAD{
            {.x = 0.F, .y = 0.F, .u = 0.F, .v = 0.F},
            {.x = 0.F, .y = 1.F, .u = 0.F, .v = 1.F},
            {.x = 1.F, .y = 0.F, .u = 1.F, .v = 0.F},
            {.x = 1.F, .y = 0.F, .u = 1.F, .v = 0.F},
            {.x = 0.F, .y = 1.F, .u = 0.F, .v = 1.F},
            {.x = 1.F, .y = 1.F, .u = 1.F, .v = 1.F},
        };
        return QUAD;
    }
}  // namespace

CWindowAnimationPass::CWindowAnimationPass(SData data) : m_data(std::move(data)) {
}

CWindowAnimationPass::~CWindowAnimationPass() {
    hyprimate::gl::release_native(m_data.image, m_data.image_owner);
}

void CWindowAnimationPass::remove_queued() {
    hyprimate::hyprland::remove_queued_pass(WINDOW_ANIMATION_PASS);
}

std::vector<UP<IPassElement>> CWindowAnimationPass::draw(Render::CRenderContext &ctx) {
    if (!m_data.image_owner.ensure_current()) {
        if (m_data.close_guard) {
            m_data.close_guard->physical_failure(ctx);
        }
        return {};
    }
#ifdef HYPRIMATE_DIAGNOSTICS
    std::optional<CProducerFramebufferRestore> producer_restore;
    // Exercise the actual deferred guard with transient host-state changes in an
    // isolated evidence run. Restore before any lifecycle callback can reenter.
    const char *probe = std::getenv("HYPRIMATE_CLOSE_GUARD_PROBE");
    if (probe && std::getenv("HYPRIMATE_SMOKE_SYNCHRONOUS_EVIDENCE") && m_data.close_guard &&
        m_data.close_guard->public_close_only && m_data.close_guard->native &&
        m_data.close_guard->snapshot && m_data.close_guard->snapshot->getTexture()) {
        auto &guard = *m_data.close_guard;
        const std::string_view kind{probe};
        bool denied = false;
        bool handled = true;
        int unchanged = -1, restored = -1;
        if (kind == "texture") {
            const auto texture = guard.snapshot->getTexture();
            const auto original = texture->m_texID;
            texture->m_texID = original ^ 1U;
            denied = !guard.valid(ctx, true);
            texture->m_texID = original;
        } else if (kind == "transform" && guard.monitor) {
            const auto original = guard.monitor->m_transform;
            guard.monitor->m_transform =
                static_cast<decltype(original)>(static_cast<unsigned>(original) ^ 1U);
            denied = !guard.valid(ctx, true);
            guard.monitor->m_transform = original;
        } else if (kind == "producer-framebuffer" && guard.native) {
            // Replace the actual IFadeout producer framebuffer with another
            // real allocated buffer, then fall through: the normal valid(ctx)
            // in the draw below must deny on native->framebuffer() != snapshot.
            // Nothing is drawn by this branch.
            const auto original = guard.native->framebuffer(Render::eSceneMode::MONITOR);
            SP<Render::IFramebuffer> replacement;
            bool installed = original && original == guard.snapshot &&
                             guard.snapshot->isAllocated() && guard.snapshot->m_size.x > 0 &&
                             guard.snapshot->m_size.y > 0;
            // Read-only slot self-check before any write: the slot formed in the
            // derived helper must read back exactly what the public getter returns.
            if (installed &&
                !(guard.native.get()->*CProducerFramebufferAccess::framebufferSlot() == original))
                installed = false;
            if (installed) {
                replacement =
                    g_pHyprRenderer->createFB("hyprimate close producer probe replacement");
                installed = replacement && replacement != original &&
                            replacement != guard.snapshot &&
                            hyprimate::gl::allocate_framebuffer(*replacement,
                                static_cast<int>(guard.snapshot->m_size.x),
                                static_cast<int>(guard.snapshot->m_size.y),
                                guard.snapshot->m_drmFormat) &&
                            replacement->isAllocated() && replacement->getTexture();
            }
            if (installed) {
                guard.native.get()->*CProducerFramebufferAccess::framebufferSlot() = replacement;
                installed = guard.native->framebuffer(Render::eSceneMode::MONITOR) == replacement &&
                            replacement != guard.snapshot;
            }
            if (!installed) {
                const auto current = guard.native->framebuffer(Render::eSceneMode::MONITOR);
                if (replacement && current == replacement)
                    guard.native.get()->*CProducerFramebufferAccess::framebufferSlot() = original;
                std::fprintf(stderr,
                    "[hyprimate] close-guard-probe kind=producer-framebuffer fadeout=%llu denied=0 "
                    "restored=%d replacement=0\n",
                    static_cast<unsigned long long>(guard.fadeout),
                    current == original || current == replacement ? 1 : 0);
                guard.physical_failure(ctx);
                return {};
            }
            // Construct in place inside the optional (no temporary): marking it
            // active only now, after the verified swap above, keeps the
            // replacement producer installed across the normal draw below.
            auto &restore = producer_restore.emplace();
            restore.native = guard.native;
            restore.original = original;
            restore.replacement = replacement;
            restore.fadeout = guard.fadeout;
            restore.denied = !guard.valid(ctx, true);
            restore.active = true;
            handled = false;
        } else if (kind == "fakeframe" || kind == "transformed-source" || kind == "capture" ||
                   kind == "no-swapchain") {
            // Route denial: only a genuinely physical owner draw can test it.
            // Baseline uses the real authority predicate and the read-only
            // valid(ctx, true) (require_native suppresses physical_failure).
            // A non-physical draw (capture/replay of a committed pose) falls
            // through to the normal draw untouched. On a physical draw, flip
            // just the one ctx route flag, invoke the real physical_presented
            // callback, and require the dying view (handle, staged/committed
            // revisions, retained-presented, owner-pending, bridge identity)
            // to be unchanged; restore the flag before any callback reentry.
            if (!close_detail::bridge_physical_monitor(ctx, guard.monitor) ||
                !guard.valid(ctx, true)) {
                handled = false;
            } else {
                const auto view_state = [&] {
                    const auto view = guard.animations->dying_view_for(guard.fadeout);
                    return std::tuple{view ? view->handle.index : 0U,
                        view ? view->handle.generation : 0U,
                        view && view->staged ? view->staged->revision : 0ULL,
                        view && view->committed ? view->committed->revision : 0ULL,
                        view && view->retained_close_presented ? 1ULL : 0ULL,
                        view && view->owner_pending ? 1ULL : 0ULL,
                        view && view->bridge ? view->bridge->serial : 0ULL,
                        view && view->bridge ? view->bridge->frame : 0ULL};
                };
                const auto before = view_state();
                if (kind == "fakeframe") {
                    const auto original = ctx.m_gl.fakeFrame;
                    ctx.m_gl.fakeFrame = true;
                    denied = !close_detail::bridge_physical_monitor(ctx, guard.monitor);
                    guard.physical_presented(ctx, true);
                    guard.physical_failure(ctx);
                    unchanged = view_state() == before ? 1 : 0;
                    ctx.m_gl.fakeFrame = original;
                } else if (kind == "transformed-source") {
                    const auto original = ctx.m_data.renderingTransformedSource;
                    ctx.m_data.renderingTransformedSource = true;
                    denied = !close_detail::bridge_physical_monitor(ctx, guard.monitor);
                    guard.physical_presented(ctx, true);
                    guard.physical_failure(ctx);
                    unchanged = view_state() == before ? 1 : 0;
                    ctx.m_data.renderingTransformedSource = original;
                } else if (kind == "capture") {
                    const auto original = ctx.m_renderingCapture;
                    ctx.m_renderingCapture = true;
                    denied = !close_detail::bridge_physical_monitor(ctx, guard.monitor);
                    guard.physical_presented(ctx, true);
                    guard.physical_failure(ctx);
                    unchanged = view_state() == before ? 1 : 0;
                    ctx.m_renderingCapture = original;
                } else {
                    const auto original = ctx.m_swapchainAcquired;
                    ctx.m_swapchainAcquired = false;
                    denied = !close_detail::bridge_physical_monitor(ctx, guard.monitor);
                    guard.physical_presented(ctx, true);
                    guard.physical_failure(ctx);
                    unchanged = view_state() == before ? 1 : 0;
                    ctx.m_swapchainAcquired = original;
                }
                restored = (close_detail::bridge_physical_monitor(ctx, guard.monitor) &&
                               guard.valid(ctx, true))
                               ? 1
                               : 0;
            }
        } else {
            return {};
        }
        if (handled) {
            if (unchanged >= 0)
                std::fprintf(stderr,
                    "[hyprimate] close-guard-probe kind=%s fadeout=%llu denied=%d unchanged=%d "
                    "restored=%d\n",
                    probe,
                    static_cast<unsigned long long>(guard.fadeout),
                    denied ? 1 : 0,
                    unchanged,
                    restored);
            else
                std::fprintf(stderr,
                    "[hyprimate] close-guard-probe kind=%s fadeout=%llu denied=%d\n",
                    probe,
                    static_cast<unsigned long long>(guard.fadeout),
                    denied ? 1 : 0);
            if (denied) guard.physical_failure(ctx);
            return {};
        }
    }
#endif
    const auto valid = [&] {
        return (!m_data.retained_tail || !m_data.no_screen_share ||
                   !CHyprAnimationCanvas::exports_output(ctx)) &&
               (!m_data.close_guard || m_data.close_guard->valid(ctx));
    };
    with_guarded_display(valid, [&](const auto &guard_display) {
        if (m_data.animations == nullptr || m_data.resources == nullptr || !m_data.image ||
            !m_data.animations->active(m_data.handle)) {
            return;
        }
        const bool lifecycle_owner =
            m_data.close_guard &&
            (m_data.close_guard->centered_close || m_data.close_guard->bridge ||
                (m_data.close_guard->pose.has_value() && m_data.close_guard->pose_is_owner));
        // Establish the GL-error baseline before the first owned draw (the
        // guest draw below), never after it: errors from the guest draw and
        // the final submission are this operation's own and must be
        // attributed across both by the post-submission check in composite,
        // not drained as stale. Only errors queued before this pass began
        // are discarded here.
        if (lifecycle_owner && !hyprimate::gl::detail::clear_preexisting_gl_errors()) {
            m_data.close_guard->physical_failure(ctx);
            return;
        }
        const auto PROFILE_KEY =
            profile_key(m_data.handle.style, m_data.retained_tail ? "shared" : "close");
        const bool PROFILE_LIVE =
            hyprimate::perf::enabled() && ctx.m_mode == Render::RENDER_MODE_NORMAL &&
            !ctx.m_renderingSnapshot && !ctx.m_renderingCapture && !ctx.readOnlyEffects() &&
            !WorkspaceCaptureScope::for_context(ctx) &&
            !WorkspaceCaptureScope::is_destination_live(ctx) &&
            hyprimate::perf::monitor_identity(ctx.m_data.pMonitor.lock()) == m_data.monitor;
        const hyprimate::perf::FrameScope FRAME_PROFILE{
            PROFILE_KEY, PROFILE_LIVE ? m_data.monitor : 0};
        std::optional<hyprimate::perf::GpuScope> GPU_PROFILE;
        if (PROFILE_LIVE)
            GPU_PROFILE.emplace(PROFILE_KEY, FRAME_PROFILE.token(), FRAME_PROFILE.session());
        HYPRIMATE_GPU_STOPWATCH("style.outer-close");
        CHyprAnimationCanvas canvas{ctx, *m_data.resources};
        const bool shader = hyprimate::window::is_shader_backed_style(m_data.handle.style);
        if (shader &&
            !(m_data.close_guard && (m_data.close_guard->pose || m_data.close_guard->bridge ||
                                        m_data.close_guard->centered_close)))
            canvas.allow_direct();
        if (m_data.posed_blur) {
            const auto &blur = *m_data.close_guard->pose->pre_blur;
            canvas.request_mapped_blur(
                {m_data.source.x, m_data.source.y, m_data.source.w, m_data.source.h},
                {blur.box.x, blur.box.y, blur.box.w, blur.box.h},
                {m_data.image_size.x, m_data.image_size.y},
                blur.round,
                blur.rounding_power);
        }
        const Draw<CHyprAnimationCanvas> DRAW{.canvas = &canvas,
            .image = &m_data.image,
            .source = m_data.source,
            .output = m_data.output,
            .canvas_box = m_data.canvas_box,
            .image_origin = m_data.image_origin,
            .image_size = m_data.image_size,
            .scale = m_data.scale,
            .window_rounding = m_data.window_rounding,
            .window_rounding_power = m_data.window_rounding_power,
            .alpha = m_data.alpha,
            .real_pass = !m_data.close_guard || !m_data.close_guard->pose ||
                         m_data.close_guard->pose_is_owner,
            .monitor = m_data.monitor,
            .frame = m_data.frame,
            .close_bridge_serial = m_data.close_guard && m_data.close_guard->bridge
                                       ? m_data.close_guard->bridge->serial
                                       : 0};
        const auto composite = [&] {
            if (canvas.presented_directly()) {
                if (lifecycle_owner) {
                    m_data.close_guard->physical_failure(ctx);
                    return;
                }
                if (canvas.pass() == PassKind::Live && !canvas.captures_pixels()) {
                    hyprimate::perf::touch(PROFILE_KEY, m_data.monitor);
                }
                if (m_data.close_guard) {
                    m_data.close_guard->physical_presented(ctx, true);
                }
                return;
            }
            if (!canvas.layer()) {
                if (m_data.close_guard) {
                    m_data.close_guard->physical_presented(ctx, false);
                }
                return;
            }
            if (lifecycle_owner &&
                (!ctx.m_data.currentFB || !canvas.layer()->getTexture() || m_data.damage.empty())) {
                m_data.close_guard->physical_failure(ctx);
                return;
            }
            if (m_data.close_guard && m_data.close_guard->pose) {
                // The stable texture is larger than some poses. Do not let
                // either color or blur escape the footprint we can retire.
                const auto &pose = m_data.output;
                const double x = std::floor(pose.x), y = std::floor(pose.y);
                m_data.damage.intersect(
                    x, y, std::ceil(pose.x + pose.w) - x, std::ceil(pose.y + pose.h) - y);
                if (m_data.damage.empty()) return;  // Not a physical submission.
            }
            const auto &box = m_data.canvas_box;
            const CBox BOX{box.x, box.y, box.w, box.h};
            HYPRIMATE_GPU_STOPWATCH("canvas.final-mesh");
            if (m_data.posed_blur) {
                if (!canvas.matte_layer() || !canvas.matte_layer()->getTexture()) {
                    m_data.close_guard->physical_failure(ctx);
                    return;
                }
                const auto &blur = *m_data.close_guard->pose->pre_blur;
                CTexPassElement::SRenderData data;
                data.tex = canvas.layer()->getTexture();
                data.box = BOX;
                data.a = m_data.alpha;
                data.damage = m_data.damage;
                data.useProvidedDamage = true;
                data.blur = true;
                data.blurA = blur.alpha;
                data.forceBlurBlend = true;
                data.blurPatternBox = CBox{blur.box.x, blur.box.y, blur.box.w, blur.box.h};
                data.liveBlurOverride =
                    !blur.xray || g_pHyprRenderer->blurProviderRequiresLiveBlur();
                data.blurAlphaMatte = canvas.matte_layer()->getTexture();
                data.blurShapeInvalid = true;
                data.discardMode = 0;
                g_pHyprRenderer->draw(ctx, data, m_data.damage);
            } else {
                Render::GL::CHyprOpenGLImpl::STextureRenderData texture_data{};
                texture_data.damage = &m_data.damage;
                texture_data.a = m_data.alpha;
                texture_data.allowCustomUV = true;
                Render::GL::g_pHyprOpenGL->renderTextureMesh(
                    ctx, canvas.layer()->getTexture(), BOX, sheet_canvas_quad(), texture_data);
            }
            // The host's compositor helper returns void. A failed final
            // submission is not the physical owner's close receipt.
            if (lifecycle_owner && glGetError() != GL_NO_ERROR) {
                m_data.close_guard->physical_failure(ctx);
                return;
            }
            if (m_data.posed_blur) {
                static const bool TRACE = std::getenv("HYPRIMATE_MAPPED_BLUR_TRACE") != nullptr;
                if (TRACE)
                    LOG(Log::DEBUG,
                        "[hyprimate] shader close blur queued: posed tick={}",
                        canvas.paired_tick());
            }
            if (canvas.pass() == PassKind::Live && !canvas.captures_pixels()) {
                hyprimate::perf::touch(PROFILE_KEY, m_data.monitor);
            }
            if (m_data.close_guard) {
                m_data.close_guard->physical_presented(ctx, true);
            }
        };
#ifdef HYPRIMATE_DIAGNOSTICS
        std::optional<hyprimate::smoke_evidence::Scope> evidence_scope;
        if (shader && !(m_data.close_guard && m_data.close_guard->bridge) &&
            hyprimate::smoke_evidence::enabled() &&
            hyprimate::smoke_evidence::frame(m_data.monitor, &ctx))
            evidence_scope.emplace();
#endif
        if (m_data.retained_tail) {
            m_data.animations->display_tail(
                m_data.handle, DRAW, m_data.no_screen_share, [&] { guard_display(composite); });
        } else if (m_data.animations->draw(m_data.handle, DRAW)) {
            guard_display(composite);
        } else if (m_data.close_guard) {
            m_data.close_guard->physical_failure(ctx);
        }
    });
#ifdef HYPRIMATE_DIAGNOSTICS
    if (producer_restore) {
        producer_restore->finish();
    }
#endif
    return {};
}

bool CWindowAnimationPass::needsLiveBlur([[maybe_unused]] Render::CRenderContext &ctx) {
    return m_data.posed_blur && (!m_data.close_guard->pose->pre_blur->xray ||
                                    g_pHyprRenderer->blurProviderRequiresLiveBlur());
}
bool CWindowAnimationPass::needsPrecomputeBlur([[maybe_unused]] Render::CRenderContext &ctx) {
    return m_data.posed_blur && m_data.close_guard->pose->pre_blur->xray &&
           !g_pHyprRenderer->blurProviderRequiresLiveBlur();
}
const char *CWindowAnimationPass::passName() {
    return WINDOW_ANIMATION_PASS.c_str();
}
ePassElementType CWindowAnimationPass::type() {
    return EK_CUSTOM;
}
std::optional<CBox> CWindowAnimationPass::boundingBox(
    [[maybe_unused]] Render::CRenderContext &ctx) {
    const auto &box = m_data.canvas_box;
    return CBox{box.x, box.y, box.w, box.h}.scale(1.0 / m_data.scale).round();
}
CRegion CWindowAnimationPass::opaqueRegion([[maybe_unused]] Render::CRenderContext &ctx) {
    return {};
}
