#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>

#include "HyprWindowPort.hpp"
#include "StyleTypes.hpp"
#include "WindowAnimationPass.hpp"
#include "compositors/hyprland/CaptureScope.hpp"
#include "compositors/hyprland/RenderPassCleanup.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "diagnostics/SmokeEvidence.hpp"
#include "gl/CloseSourceCrop.hpp"
#include "gl/Storage.hpp"
#include "perf/Diagnostics.hpp"
#include "perf/GpuTimer.hpp"
#include "window/Profiling.hpp"
#include "window/WindowAnimations.hpp"

#ifdef HYPRIMATE_DIAGNOSTICS
#include "compositors/hyprland/diagnostics/CloseGuardProbe.hpp"
#endif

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
    const hyprimate::animation::ClosePreBlur *posed_blur_payload(
        const CloseRenderGuard *guard, bool posed_blur) {
        if (!posed_blur || !guard) return nullptr;
        const auto *pose = guard->pose_route();
        if (!pose) return nullptr;
        if (pose->receipt.pre_blur) return &*pose->receipt.pre_blur;
        return nullptr;
    }
    bool lifecycle_owner_route(const CloseRenderGuard *guard) {
        return guard &&
               (guard->is_centered_close() || guard->bridge_route() || guard->is_pose_owner());
    }
    const CloseRenderGuard *close_guard_or_null(const std::optional<CloseRenderGuard> &guard) {
        return guard ? &*guard : nullptr;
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
    std::optional<hyprimate::diagnostics::CProducerFramebufferRestore> producer_restore;
    if (hyprimate::diagnostics::observe_close_guard(ctx, m_data.close_guard, producer_restore))
        return {};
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
            m_data.close_guard && lifecycle_owner_route(close_guard_or_null(m_data.close_guard));
        // Establish the GL-error baseline before the first owned draw (the
        // guest draw below), never after it: errors from the guest draw and
        // the final submission are this operation's own and must be
        // attributed across both by the post-submission check in composite,
        // not drained as stale. Only errors queued before this pass began
        // are discarded here.
        if (lifecycle_owner && !hyprimate::gl::clear_preexisting_gl_errors()) {
            m_data.close_guard->physical_failure(ctx);
            return;
        }
        const auto PROFILE_KEY =
            profile_key(m_data.handle.style, m_data.retained_tail ? "shared" : "close");
        const bool PROFILE_LIVE =
            hyprimate::perf::enabled() && ctx.m_mode == Render::RENDER_MODE_NORMAL &&
            !ctx.m_renderingSnapshot && !ctx.m_renderingCapture && !ctx.readOnlyEffects() &&
            !WorkspaceCaptureScope::for_context(ctx) &&
            !WorkspaceCaptureScope::is_destination_live(ctx) && !m_data.native_monitor.expired() &&
            m_data.native_monitor.lock() == ctx.m_data.pMonitor.lock();
        const hyprimate::perf::FrameScope FRAME_PROFILE{
            PROFILE_KEY, PROFILE_LIVE ? m_data.monitor : 0};
        std::optional<hyprimate::perf::GpuScope> GPU_PROFILE;
        if (PROFILE_LIVE)
            GPU_PROFILE.emplace(PROFILE_KEY, FRAME_PROFILE.token(), FRAME_PROFILE.session());
        HYPRIMATE_GPU_STOPWATCH("style.outer-close");
        CHyprAnimationCanvas canvas{ctx, *m_data.resources};
        const bool shader = hyprimate::window::is_shader_backed_style(m_data.handle.style);
        if (shader && !(m_data.close_guard &&
                          (m_data.close_guard->pose_route() || m_data.close_guard->bridge_route() ||
                              m_data.close_guard->is_centered_close())))
            canvas.allow_direct();
        if (const auto *blur =
                posed_blur_payload(close_guard_or_null(m_data.close_guard), m_data.posed_blur)) {
            canvas.request_mapped_blur(
                {m_data.source.x, m_data.source.y, m_data.source.w, m_data.source.h},
                {blur->box.x, blur->box.y, blur->box.w, blur->box.h},
                {m_data.image_size.x, m_data.image_size.y},
                blur->round,
                blur->rounding_power);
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
            .real_pass = !m_data.close_guard || !m_data.close_guard->pose_route() ||
                         m_data.close_guard->is_pose_owner(),
            .monitor = m_data.monitor,
            .frame = m_data.frame,
            .close_bridge_serial = (m_data.close_guard && m_data.close_guard->bridge_receipt())
                                       ? m_data.close_guard->bridge_receipt()->serial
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
            if (m_data.close_guard && m_data.close_guard->pose_receipt()) {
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
            if (const auto *blur = posed_blur_payload(
                    close_guard_or_null(m_data.close_guard), m_data.posed_blur)) {
                if (!canvas.matte_layer() || !canvas.matte_layer()->getTexture()) {
                    m_data.close_guard->physical_failure(ctx);
                    return;
                }
                CTexPassElement::SRenderData data;
                data.tex = canvas.layer()->getTexture();
                data.box = BOX;
                data.a = m_data.alpha;
                data.damage = m_data.damage;
                data.useProvidedDamage = true;
                data.blur = true;
                data.blurA = blur->alpha;
                data.forceBlurBlend = true;
                data.blurPatternBox = CBox{blur->box.x, blur->box.y, blur->box.w, blur->box.h};
                data.liveBlurOverride =
                    !blur->xray || g_pHyprRenderer->blurProviderRequiresLiveBlur();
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
        if (shader && !(m_data.close_guard && m_data.close_guard->bridge_route()) &&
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
    const auto *blur =
        posed_blur_payload(close_guard_or_null(m_data.close_guard), m_data.posed_blur);
    return blur && (!blur->xray || g_pHyprRenderer->blurProviderRequiresLiveBlur());
}
bool CWindowAnimationPass::needsPrecomputeBlur([[maybe_unused]] Render::CRenderContext &ctx) {
    const auto *blur =
        posed_blur_payload(close_guard_or_null(m_data.close_guard), m_data.posed_blur);
    return blur && blur->xray && !g_pHyprRenderer->blurProviderRequiresLiveBlur();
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
