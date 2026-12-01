#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <new>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <GLES3/gl32.h>
#include <cairo/cairo.h>
#include <drm_fourcc.h>
#include <hyprland/src/helpers/DeformableMesh.hpp>
#include <hyprland/src/helpers/memory/Memory.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/render/pass/ClearPassElement.hpp>
#include <hyprland/src/render/pass/PassElement.hpp>
#include <hyprland/src/render/types.hpp>
#include <hyprutils/math/Box.hpp>

#include "gl/CompositorContext.hpp"
#include "gl/NativeFramebuffer.hpp"
#include "gl/NativeResource.hpp"
#include "gl/Storage.hpp"
#include "shared/Core.hpp"
#include "window/swarm/Swarm.hpp"
#include "window/swarm/SwarmGeometry.hpp"
#include "window/swarm/SwarmLiveState.hpp"
#include "window/swarm/SwarmRenderer.hpp"
#include "window/swarm/SwarmSpriteLoader.hpp"
#include "window/swarm/SwarmSurface.hpp"
#include "window/swarm/SwarmSurfaceBody.hpp"

using hyprimate::Vec2;

namespace {

    // Atlas layout, px: a row of cells, each holding one frame with a transparent gutter around it.
    // A solid cell completes merged tiles; a disc rounds detached, shrinking pieces.
    constexpr int FRAME_PX = hyprimate::swarm_geometry::FRAME_PX;
    constexpr int GUTTER_PX = hyprimate::swarm_geometry::GUTTER_PX;
    constexpr int CELL_PX = hyprimate::swarm_geometry::CELL_PX;
    constexpr int SHAPE_CELLS = hyprimate::swarm_geometry::SHAPE_CELLS;

    // Permanent decode errors are cached; transient atlas allocation failures are not.
    cairo_status_t bake(const std::string &creature,
        CSwarmSprites::SSheet &sheet,
        std::vector<std::uint8_t> &pixels) {
        using Surface = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;
        const Surface source{hyprimate::load_swarm_sprite(
            creature, HYPRIMATE_SPRITE_DIR, HYPRIMATE_EMBED_BUILTIN_SPRITES), cairo_surface_destroy};
        auto *image = source.get();
        if (cairo_surface_status(image) != CAIRO_STATUS_SUCCESS) {
            return cairo_surface_status(image);
        }

        constexpr int COLUMNS = 4;
        constexpr int ROWS = 2;
        constexpr int FRAMES = COLUMNS * ROWS;
        const int WIDTH = (FRAMES + SHAPE_CELLS) * CELL_PX;
        const Surface backing{
            cairo_image_surface_create(CAIRO_FORMAT_ARGB32, WIDTH, CELL_PX), cairo_surface_destroy};
        auto *atlas = backing.get();
        cairo_t *context = cairo_create(atlas);
        const double FRAME_W = static_cast<double>(cairo_image_surface_get_width(image)) / COLUMNS;
        const double FRAME_H = static_cast<double>(cairo_image_surface_get_height(image)) / ROWS;
        for (int k = 0; k < FRAMES; ++k) {
            const double FRAME_X = (k * CELL_PX) + GUTTER_PX;
            cairo_save(context);
            cairo_rectangle(context, FRAME_X, GUTTER_PX, FRAME_PX, FRAME_PX);
            cairo_clip(context);
            cairo_translate(context, FRAME_X, GUTTER_PX);
            cairo_scale(context, FRAME_PX / FRAME_W, FRAME_PX / FRAME_H);
            const int FRAME_ROW = -(k / COLUMNS);
            cairo_set_source_surface(
                context, image, -(k % COLUMNS) * FRAME_W, static_cast<double>(FRAME_ROW) * FRAME_H);
            cairo_pattern_set_filter(cairo_get_source(context), CAIRO_FILTER_BEST);
            cairo_paint(context);
            cairo_restore(context);
        }
        const double SHAPES = FRAMES * CELL_PX;
        cairo_set_source_rgba(context, 0.0, 0.0, 0.0, 1.0);
        cairo_rectangle(context, SHAPES, 0.0, CELL_PX, CELL_PX);
        cairo_fill(context);
        cairo_arc(context,
            SHAPES + (CELL_PX * 1.5),
            CELL_PX * 0.5,
            0.5 * FRAME_PX,
            0.0,
            2.0 * std::numbers::pi);
        cairo_fill(context);
        const auto PAINT_STATUS = cairo_status(context);
        cairo_destroy(context);
        cairo_surface_flush(atlas);
        const auto STATUS =
            PAINT_STATUS == CAIRO_STATUS_SUCCESS ? cairo_surface_status(atlas) : PAINT_STATUS;

        if (STATUS == CAIRO_STATUS_SUCCESS) {
            // Premultiplied ARGB32 in native byte order: B, G, R, A in memory, as
            // DRM_FORMAT_ARGB8888 wants.
            const unsigned char *data = cairo_image_surface_get_data(atlas);
            const int STRIDE = cairo_image_surface_get_stride(atlas);
            pixels.resize(static_cast<std::size_t>(WIDTH) * CELL_PX * 4);
            auto source_rows = std::span{data, static_cast<std::size_t>(STRIDE) * CELL_PX};
            auto target_rows = std::span{pixels};
            for (int atlas_row = 0; atlas_row < CELL_PX; ++atlas_row) {
                std::memcpy(
                    target_rows.data(), source_rows.data(), static_cast<std::size_t>(WIDTH) * 4);
                source_rows = source_rows.subspan(STRIDE);
                target_rows = target_rows.subspan(static_cast<std::size_t>(WIDTH) * 4);
            }

            std::vector<std::uint8_t> alpha(static_cast<std::size_t>(FRAME_PX) * FRAME_PX);
            sheet.frames.clear();
            sheet.core_share = 1.0;
            for (int k = 0; k < FRAMES; ++k) {
                auto target = alpha.begin();
                auto atlas_rows =
                    std::span{pixels}.subspan(static_cast<std::size_t>(GUTTER_PX) * WIDTH * 4);
                for (int row_index = 0; row_index < FRAME_PX; ++row_index) {
                    const auto PIXEL_ROW = atlas_rows.subspan(
                        ((static_cast<std::size_t>(k) * CELL_PX) + GUTTER_PX) * 4,
                        static_cast<std::size_t>(FRAME_PX) * 4);
                    auto pixel = PIXEL_ROW.begin();
                    for (int col_index = 0; col_index < FRAME_PX; ++col_index) {
                        *target++ = *std::next(pixel, 3);
                        std::advance(pixel, 4);
                    }
                    atlas_rows = atlas_rows.subspan(static_cast<std::size_t>(WIDTH) * 4);
                }
                sheet.frames.push_back(hyprimate::measure_sprite(alpha, FRAME_PX));
                const auto &frame = sheet.frames.back();
                sheet.core_share =
                    std::min(sheet.core_share, frame.reach > 0.0 ? frame.core / frame.reach : 0.0);
            }
            sheet.forward = -0.5 * std::numbers::pi;
            sheet.stride = 1.0;
        }
        return STATUS;
    }


}  // namespace

CSwarmSprites::SEntry &CSwarmSprites::entry(const std::string &creature) {
    SEntry &sprite_entry = m_entries[creature];
    if (!sprite_entry.tried) {
        const auto STATUS = bake(creature, sprite_entry.sheet, sprite_entry.pixels);
        if (STATUS != CAIRO_STATUS_SUCCESS) {
            sprite_entry.sheet.frames.clear();
            sprite_entry.pixels.clear();
        }
        sprite_entry.tried = STATUS != CAIRO_STATUS_NO_MEMORY;
    }
    return sprite_entry;
}

const CSwarmSprites::SSheet *CSwarmSprites::sheet(const std::string &creature) {
    const SEntry &sprite_entry = entry(creature);
    return sprite_entry.sheet.frames.empty() ? nullptr : &sprite_entry.sheet;
}

SP<Render::ITexture> CSwarmSprites::texture(const std::string &creature) {
    SEntry &sprite_entry = entry(creature);
    if (sprite_entry.texture)
        return sprite_entry.owner.ensure_current() ? sprite_entry.texture : nullptr;
    if (sprite_entry.pixels.empty() || !g_pHyprRenderer) return nullptr;
    const int WIDTH = (static_cast<int>(sprite_entry.sheet.frames.size()) + SHAPE_CELLS) * CELL_PX;
    const hyprimate::gl::ScopedCompositorContext CONTEXT{};
    if (!CONTEXT || !sprite_entry.owner.ensure_current()) {
        return nullptr;
    }
    const hyprimate::gl::TextureUploadBinding BINDING;
    const hyprimate::gl::ClientPixelUnpack UNPACK;
    auto candidate = g_pHyprRenderer->createTexture(DRM_FORMAT_ARGB8888,
        sprite_entry.pixels.data(),
        WIDTH * 4,
        Vector2D{static_cast<double>(WIDTH), static_cast<double>(CELL_PX)},
        false,
        false);
    if (!candidate || !hyprimate::gl::has_color_storage(candidate->m_texID)) {
        return nullptr;
    }
    candidate = hyprimate::gl::retain_native(std::move(candidate));
    if (!candidate) return nullptr;
    sprite_entry.texture = std::move(candidate);
    sprite_entry.pixels = {};
    return sprite_entry.texture;
}

CBox swarm_layer_box(const CBox &source) {
    const auto BOX = hyprimate::swarm_geometry::layer_box(
        hyprimate::swarm_geometry::Box{source.x, source.y, source.w, source.h});
    return CBox{BOX.x, BOX.y, BOX.w, BOX.h};
}

Vector2D swarm_layer_size(const CBox &source) {
    const auto SIZE = hyprimate::swarm_geometry::layer_size(
        hyprimate::swarm_geometry::Box{source.x, source.y, source.w, source.h});
    return Vector2D{SIZE.x, SIZE.y};
}

void fill_swarm_meshes(const hyprimate::Swarm &swarm,
    const CSwarmSprites::SSheet &sheet,
    const CBox &source,
    const CBox &output,
    Vec2 texture_origin,
    Vec2 texture_size,
    SSwarmMeshes &meshes) {
    hyprimate::swarm_geometry::fill(swarm,
        sheet.frames,
        sheet.forward,
        sheet.stride,
        sheet.core_share,
        {source.x, source.y, source.w, source.h},
        {output.x, output.y, output.w, output.h},
        texture_origin,
        texture_size,
        meshes);
}

SP<Render::IFramebuffer> render_swarm_layer(Render::CRenderContext &ctx,
    const SP<Render::ITexture> &window,
    const SP<Render::ITexture> &atlas,
    const Vector2D &size,
    const SSwarmMeshes &meshes,
    CSwarmSurface &surface) try {
    if (!window || !atlas || meshes.content.empty() || !(size.x > 0.0) || !(size.y > 0.0)) {
        return nullptr;
    }
    hyprimate::gl::CompositorContextOwner current;
    if (!current.ensure_current()) return nullptr;

    // Entry blend state, restored on exit; the wrapper does not expose the blend function, so GL is
    // queried for it.
    const bool ENTRY_BLEND = Render::GL::g_pHyprOpenGL->blendEnabled();
    GLint entry_src = 0;
    GLint entry_dst = 0;
    GLint entry_src_alpha = 0;
    GLint entry_dst_alpha = 0;
    glGetIntegerv(GL_BLEND_SRC_RGB, &entry_src);
    glGetIntegerv(GL_BLEND_DST_RGB, &entry_dst);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &entry_src_alpha);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &entry_dst_alpha);
    const auto RESTORE_BLEND = [&] {
        Render::GL::g_pHyprOpenGL->blend(ENTRY_BLEND);
        Render::GL::g_pHyprOpenGL->blendFunc(
            static_cast<GLenum>(entry_src), static_cast<GLenum>(entry_dst));
        glBlendFuncSeparate(static_cast<GLenum>(entry_src),
            static_cast<GLenum>(entry_dst),
            static_cast<GLenum>(entry_src_alpha),
            static_cast<GLenum>(entry_dst_alpha));
    };
    struct BlendRestore {
        const decltype(RESTORE_BLEND) &restore;
        ~BlendRestore() { restore(); }
    } blend_restore{RESTORE_BLEND};

    const Render::GL::CFramebufferBindingGuard BINDINGS{g_pHyprRenderer->glBackend()};
    const auto STATE = ctx.saveDrawState();
    auto &data = ctx.m_data;

    const auto LAYER = hyprimate::gl::get_work_buffer(ctx, size);
    if (!LAYER) {
        return nullptr;
    }

    g_pHyprRenderer->bindFB(ctx, LAYER);
    data.damage = CRegion{0.0, 0.0, size.x, size.y};
    data.fbSize = size;
    g_pHyprRenderer->setProjectionType(ctx, Render::RPT_EXPORT);
    g_pHyprRenderer->draw(ctx, CClearPassElement::SClearData{CHyprColor(0, 0, 0, 0)});

    Render::GL::CHyprOpenGLImpl::STextureRenderData texture_data{};
    texture_data.damage = &data.damage;
    texture_data.allowCustomUV = true;
    const CBox BOX{0.0, 0.0, size.x, size.y};
    const hyprimate::gl::NativeMeshSamplers SAMPLERS;

    // Silhouettes, unblended: tiles never overlap in the layer, and only the alpha they leave is
    // used.
    texture_data.allowDim = false;
    Render::GL::g_pHyprOpenGL->blend(false);
    if (!meshes.mask.empty()) {
        Render::GL::g_pHyprOpenGL->renderTextureMesh(ctx, atlas, BOX, meshes.mask, texture_data);
    }
    if (!meshes.walking_cut.empty()) {
        Render::GL::g_pHyprOpenGL->blend(true);
        Render::GL::g_pHyprOpenGL->blendFunc(GL_ZERO, GL_SRC_ALPHA);
        glBlendFunc(GL_ZERO, GL_SRC_ALPHA);
        Render::GL::g_pHyprOpenGL->renderTextureMesh(
            ctx, atlas, BOX, meshes.walking_cut, texture_data);
    }

    auto smooth = surface.filter(ctx,
        LAYER,
        size,
        meshes.standing_at,
        meshes.smoothing_radius,
        meshes.corner_radius,
        meshes.bodies);
    if (!smooth) {
        return nullptr;
    }
    g_pHyprRenderer->bindFB(ctx, smooth);
    Render::GL::g_pHyprOpenGL->blend(true);
    Render::GL::g_pHyprOpenGL->blendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    if (!meshes.creatures.empty()) {
        Render::GL::g_pHyprOpenGL->renderTextureMesh(
            ctx, atlas, BOX, meshes.creatures, texture_data);
    }

    // The window, weighted by that alpha: pixels outside every silhouette stay transparent.
    texture_data.allowDim = true;
    Render::GL::g_pHyprOpenGL->blend(true);
    Render::GL::g_pHyprOpenGL->blendFunc(GL_DST_ALPHA, GL_ZERO);
    glBlendFunc(GL_DST_ALPHA, GL_ZERO);
    Render::GL::g_pHyprOpenGL->renderTextureMesh(ctx, window, BOX, meshes.content, texture_data);

    return std::exchange(smooth, SP<Render::IFramebuffer>{});
} catch (const std::bad_alloc &) {
    return nullptr;
}
