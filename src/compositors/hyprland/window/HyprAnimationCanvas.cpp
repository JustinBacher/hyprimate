#include <cmath>

#include <hyprland/src/output/MonitorResources.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/ClearPassElement.hpp>
#include <hyprland/src/render/pass/RectPassElement.hpp>

#include "CornerRadiiCompat.hpp"
#include "HyprAnimationCanvas.hpp"
#include "compositors/hyprland/gl/NativeFramebuffer.hpp"
#include "compositors/hyprland/workspace/WorkspaceCaptureScope.hpp"
#include "shader/PresentationTracker.hpp"

using namespace hyprimate::animation;

PassKind CHyprAnimationCanvas::pass() const {
    if (WorkspaceCaptureScope::for_context(context()) != nullptr) {
        return PassKind::WorkspaceSource;
    }
    if (WorkspaceCaptureScope::is_destination_live(context())) {
        return PassKind::Live;
    }
    if (context().readOnlyEffects() || context().m_renderingCapture ||
        context().m_renderingSnapshot) {
        return PassKind::Inert;
    }
    return PassKind::Live;
}
bool CHyprAnimationCanvas::captures_pixels() const {
    // Both workspace scopes target retained framebuffers. DestinationLive still
    // uses PassKind::Live for normal animation bookkeeping, not privacy authority.
    return hyprimate::shader::PresentationTracker::capture_target(context().m_renderingCapture,
        context().m_renderingSnapshot,
        context().readOnlyEffects(),
        WorkspaceCaptureScope::for_context(context()) != nullptr,
        WorkspaceCaptureScope::is_destination_live(context()));
}

bool CHyprAnimationCanvas::exports_output(const Render::CRenderContext &ctx) {
    // Monitor/region shares may copy already-rendered scanout pixels, bypassing
    // the read-only window/workspace draw path and masking only native footprints.
    const auto monitor = ctx.m_data.pMonitor.lock();
    return monitor && (monitor->resources()->shouldKeepMirrorFB() || monitor->needsACopyFB());
}

bool CHyprAnimationCanvas::workspace_switch() const {
    const auto &ctx = context();
    if (WorkspaceCaptureScope::for_context(ctx) ||
        WorkspaceCaptureScope::is_destination_live(ctx)) {
        return WorkspaceCaptureScope::is_workspace_switch(ctx);
    }
    const auto monitor = ctx.m_data.pMonitor.lock();
    for (const auto &state : m_resources->workspace_switches) {
        if (monitor && state.monitor.lock() == monitor) {
            return state.active;
        }
    }
    return false;
}

CHyprAnimationCanvas::Image CHyprAnimationCanvas::mapped_shape(const CBox &source_box,
    const CBox &shape_box,
    Vector2D backing_size,
    hyprimate::CornerRadii rounding,
    float rounding_power) {
    if (source_box.empty() || shape_box.empty() || backing_size.x <= 0 || backing_size.y <= 0 ||
        !std::isfinite(rounding_power) || rounding_power < 1 || !rounding.valid())
        return nullptr;
    auto image = hyprimate::gl::get_work_buffer(context(), backing_size);
    if (!image || image == context().m_data.currentFB) return nullptr;
    const Render::GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
    const auto state = context().saveDrawState();
    g_pHyprRenderer->bindFB(context(), image);
    context().m_data.fbSize = backing_size;
    context().m_data.damage = CRegion{0, 0, backing_size.x, backing_size.y};
    context().m_data.clipBox = {};
    context().m_data.renderModif = {};
    context().m_data.renderModif.modifs.emplace_back(
        Render::SRenderModifData::RMOD_TYPE_TRANSLATE, Vector2D{-source_box.x, -source_box.y});
    g_pHyprRenderer->setProjectionType(context(), Render::RPT_EXPORT);
    g_pHyprRenderer->draw(context(), CClearPassElement::SClearData{CHyprColor(0, 0, 0, 1)});
    g_pHyprRenderer->draw(context(),
        CRectPassElement::SRectData{.box = shape_box,
            .color = CHyprColor(1, 1, 1, 1),
            .round = hyprimate::hyprland::native_corner_radii<
                decltype(CRectPassElement::SRectData::round)>(rounding),
            .roundingPower = rounding_power},
        CRegion{0, 0, backing_size.x, backing_size.y});
    return image;
}

bool CHyprAnimationCanvas::copy_native_layer(
    const Image &target, const Image &source, const CBox &source_box, const CBox &output_box) {
    if (!target || !source || !source->getTexture() || target == source) return false;
    const Render::GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
    const auto state = context().saveDrawState();
    g_pHyprRenderer->bindFB(context(), target);
    context().m_data.fbSize = output_box.size();
    context().m_data.damage = CRegion{0, 0, output_box.w, output_box.h};
    context().m_data.clipBox = {};
    context().m_data.renderModif = {};
    context().m_data.renderModif.modifs.emplace_back(
        Render::SRenderModifData::RMOD_TYPE_TRANSLATE, -output_box.pos());
    g_pHyprRenderer->setProjectionType(context(), Render::RPT_EXPORT);
    g_pHyprRenderer->draw(context(), CClearPassElement::SClearData{CHyprColor(0, 0, 0, 0)});
    Render::GL::CHyprOpenGLImpl::STextureRenderData data{};
    data.allowDim = false;
    Render::GL::g_pHyprOpenGL->renderTexture(context(), source->getTexture(), source_box, data);
    return true;
}

hyprimate::Vec2 CHyprAnimationCanvas::image_size(const Image &image) {
    if (!image || !image->getTexture()) {
        return {};
    }
    const auto SIZE = image->getTexture()->m_size;
    return {.x = SIZE.x, .y = SIZE.y};
}
