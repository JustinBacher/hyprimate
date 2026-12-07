#include <utility>
#include <optional>

#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>

#include "HyprWindowPort.hpp"
#include "StyleTypes.hpp"
#include "WindowAnimationPass.hpp"
#include "gl/NativeResource.hpp"
#include "gl/Storage.hpp"
#include "window/WindowAnimations.hpp"
#include "window/shared/SheetRenderer.hpp"
#include "window/Profiling.hpp"
#include "perf/GpuTimer.hpp"
#include "perf/Diagnostics.hpp"
#include "perf/SmokeEvidence.hpp"
#include "perf/MonitorIdentity.hpp"
#include "workspace/WorkspaceCaptureScope.hpp"

using namespace hyprimate::animation;

CWindowAnimationPass::CWindowAnimationPass(SData data) : m_data(std::move(data)) {
}

CWindowAnimationPass::~CWindowAnimationPass() {
    hyprimate::gl::release_native(m_data.image, m_data.image_owner);
}

std::vector<UP<IPassElement>> CWindowAnimationPass::draw(Render::CRenderContext &ctx) {
    if (!m_data.image_owner.ensure_current()) {
        if (m_data.close_guard) { m_data.close_guard->physical_failure(ctx); }
        return {};
    }
    const auto valid = [&] {
        return (!m_data.retained_tail || !m_data.no_screen_share ||
                   !CHyprAnimationCanvas::exports_output(ctx)) &&
               (!m_data.close_guard || m_data.close_guard->valid(ctx));
    };
    with_guarded_display(valid, [&](const auto &guard_display) {
        if (m_data.animations == nullptr || m_data.resources == nullptr || !m_data.image ||
            !m_data.animations->active(m_data.handle)) { return; }
        const auto PROFILE_KEY =
            profile_key(m_data.handle.style, m_data.retained_tail ? "shared" : "close");
        const bool PROFILE_LIVE = hyprimate::perf::enabled() &&
            ctx.m_mode == Render::RENDER_MODE_NORMAL && !ctx.m_renderingSnapshot &&
            !ctx.m_renderingCapture && !ctx.readOnlyEffects() &&
            !WorkspaceCaptureScope::for_context(ctx) && !WorkspaceCaptureScope::is_destination_live(ctx) &&
            hyprimate::perf::monitor_identity(ctx.m_data.pMonitor.lock()) == m_data.monitor;
        const hyprimate::perf::FrameScope FRAME_PROFILE{PROFILE_KEY,
            PROFILE_LIVE ? m_data.monitor : 0};
        std::optional<hyprimate::perf::GpuScope> GPU_PROFILE;
        if (PROFILE_LIVE)
            GPU_PROFILE.emplace(PROFILE_KEY, FRAME_PROFILE.token(), FRAME_PROFILE.session());
        HYPRIMATE_GPU_STOPWATCH("style.outer-close");
        CHyprAnimationCanvas canvas{ctx, *m_data.resources};
        const bool shader = hyprimate::window::is_shader_backed_style(m_data.handle.style);
        if (shader &&
            !(m_data.close_guard && (m_data.close_guard->pose || m_data.close_guard->bridge))) canvas.allow_direct();
        const Draw<CHyprAnimationCanvas> DRAW{.canvas = &canvas, .image = &m_data.image,
            .source = m_data.source, .output = m_data.output, .canvas_box = m_data.canvas_box,
            .image_origin = m_data.image_origin, .image_size = m_data.image_size,
            .scale = m_data.scale,
            .window_rounding = m_data.window_rounding,
            .window_rounding_power = m_data.window_rounding_power, .alpha = m_data.alpha,
            .real_pass = !m_data.close_guard || !m_data.close_guard->pose ||
                m_data.close_guard->pose_is_owner,
            .monitor = m_data.monitor, .frame = m_data.frame,
            .close_bridge_serial = m_data.close_guard && m_data.close_guard->bridge ?
                m_data.close_guard->bridge->serial : 0};
        const auto composite = [&] {
            const bool lifecycle_owner = m_data.close_guard &&
                (m_data.close_guard->bridge ||
                    (m_data.close_guard->pose.has_value() && m_data.close_guard->pose_is_owner));
            if (canvas.presented_directly()) {
                if (lifecycle_owner) {
                    m_data.close_guard->physical_failure(ctx);
                    return;
                }
                if (canvas.pass() == PassKind::Live && !canvas.captures_pixels()) {
                    hyprimate::perf::touch(PROFILE_KEY, m_data.monitor);
                }
                if (m_data.close_guard) { m_data.close_guard->physical_presented(ctx, true); }
                return;
            }
            if (!canvas.layer()) {
                if (m_data.close_guard) { m_data.close_guard->physical_presented(ctx, false); }
                return;
            }
            if (lifecycle_owner && (!ctx.m_data.currentFB || !canvas.layer()->getTexture() ||
                    m_data.damage.empty() || glGetError() != GL_NO_ERROR)) {
                m_data.close_guard->physical_failure(ctx);
                return;
            }
            const auto &box = m_data.canvas_box;
            const CBox BOX{box.x, box.y, box.w, box.h};
            Render::GL::CHyprOpenGLImpl::STextureRenderData texture_data{};
            texture_data.damage = &m_data.damage;
            texture_data.a = m_data.alpha;
            texture_data.allowCustomUV = true;
            HYPRIMATE_GPU_STOPWATCH("canvas.final-mesh");
            Render::GL::g_pHyprOpenGL->renderTextureMesh(
                ctx, canvas.layer()->getTexture(), BOX, sheet_canvas_quad(), texture_data);
            // The host's compositor helper returns void. A failed final
            // submission is not the physical owner's close receipt.
            if (lifecycle_owner && glGetError() != GL_NO_ERROR) {
                m_data.close_guard->physical_failure(ctx);
                return;
            }
            if (canvas.pass() == PassKind::Live && !canvas.captures_pixels()) {
                hyprimate::perf::touch(PROFILE_KEY, m_data.monitor);
            }
            if (m_data.close_guard) { m_data.close_guard->physical_presented(ctx, true); }
        };
#ifdef HYPRIMATE_DIAGNOSTICS
        std::optional<hyprimate::smoke_evidence::Scope> evidence_scope;
        if (shader && !(m_data.close_guard && m_data.close_guard->bridge) &&
            hyprimate::smoke_evidence::enabled() &&
            hyprimate::smoke_evidence::frame(m_data.monitor, &ctx))
            evidence_scope.emplace();
#endif
        if (m_data.retained_tail) {
            m_data.animations->display_tail(m_data.handle, DRAW, m_data.no_screen_share, [&] { guard_display(composite); });
        } else if (m_data.animations->draw(m_data.handle, DRAW)) {
            guard_display(composite);
        } else if (m_data.close_guard) {
            m_data.close_guard->physical_failure(ctx);
        }
    });
    return {};
}

bool CWindowAnimationPass::needsLiveBlur([[maybe_unused]] Render::CRenderContext &ctx) {
    return false;
}
bool CWindowAnimationPass::needsPrecomputeBlur([[maybe_unused]] Render::CRenderContext &ctx) {
    return false;
}
const char *CWindowAnimationPass::passName() {
    return "hyprimate-window-animation";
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
