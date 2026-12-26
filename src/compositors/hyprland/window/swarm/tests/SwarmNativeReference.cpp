#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/ClearPassElement.hpp>

#include "SwarmNativeReference.hpp"
#include "compositors/hyprland/gl/NativeFramebuffer.hpp"
#include "compositors/hyprland/window/HyprAnimationCanvas.hpp"
#include "gl/Storage.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;

bool draw_swarm_native_reference(SSwarmNativeReferenceState &state,
    const Draw<CHyprAnimationCanvas> &draw,
    CSwarmSprites &sprites) {
    auto &canvas = *draw.canvas;
    const auto &image = *draw.image;
    const auto &source = draw.source;
    const auto &output = draw.output;
    const auto &canvas_box = draw.canvas_box;
    const auto *sheet = sprites.sheet(state.creature);
    const auto atlas = sheet != nullptr ? sprites.texture(state.creature) : SP<Render::ITexture>{};
    if (sheet == nullptr || !atlas || !image || !image->getTexture()) {
        return false;
    }
    const CBox sourceValue{source.x, source.y, source.w, source.h};
    const CBox outputValue{output.x, output.y, output.w, output.h};
    const CBox canvasValue{canvas_box.x, canvas_box.y, canvas_box.w, canvas_box.h};
    auto &meshes = canvas.pass() == PassKind::Live ? state.meshes : state.scratch_meshes;
    fill_swarm_meshes(
        state.swarm, *sheet, sourceValue, outputValue, draw.image_origin, draw.image_size, meshes);
    auto &ctx = canvas.context();
    const auto layerValue = render_swarm_layer(
        ctx, image->getTexture(), atlas, swarm_layer_size(sourceValue), meshes, sprites.surface());
    if (!layerValue) {
        return false;
    }
    const auto out = hyprimate::gl::get_work_buffer(ctx, canvasValue.size());
    if (!out) {
        return false;
    }
    const Render::GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
    const auto drawState = ctx.saveDrawState();
    auto &render_data = ctx.m_data;
    g_pHyprRenderer->bindFB(ctx, out);
    render_data.damage = CRegion{0.0, 0.0, canvasValue.w, canvasValue.h};
    render_data.fbSize = canvasValue.size();
    g_pHyprRenderer->setProjectionType(ctx, Render::RPT_EXPORT);
    g_pHyprRenderer->draw(ctx, CClearPassElement::SClearData{CHyprColor(0, 0, 0, 0)});
    if (!meshes.pieces.empty()) {
        Render::GL::CHyprOpenGLImpl::STextureRenderData texture_data{};
        texture_data.damage = &render_data.damage;
        texture_data.allowCustomUV = true;
        texture_data.allowDim = false;
        const CBox local{output.x - canvas_box.x, output.y - canvas_box.y, output.w, output.h};
        const hyprimate::gl::NativeMeshSamplers samplers;
        Render::GL::g_pHyprOpenGL->renderTextureMesh(
            ctx, layerValue->getTexture(), local, meshes.pieces, texture_data);
    }
    canvas.layer() = out;
    return true;
}
