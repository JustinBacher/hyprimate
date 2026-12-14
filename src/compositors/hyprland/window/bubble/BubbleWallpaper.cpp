#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include <GLES3/gl32.h>
#include <hyprland/src/desktop/rule/layerRule/LayerRuleApplicator.hpp>
#include <hyprland/src/desktop/rule/windowRule/WindowRuleApplicator.hpp>
#include <hyprland/src/desktop/state/FadingOutState.hpp>
#include <hyprland/src/desktop/state/LayerState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/LayerSurface.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/helpers/memory/Memory.hpp>
#include <hyprland/src/managers/SessionLockManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/gl/GLFramebuffer.hpp>
#include <hyprland/src/render/pass/PassElement.hpp>
#include <hyprland/src/render/types.hpp>
#include <hyprutils/math/Box.hpp>
#include <hyprutils/memory/UniquePtr.hpp>

#include "BubbleWallpaper.hpp"
#include "compositors/hyprland/CaptureScope.hpp"
#include "compositors/hyprland/RenderPassCleanup.hpp"
#include "compositors/hyprland/gl/NativeFramebuffer.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/gl/RawGlBracket.hpp"
#include "gl/GlScopes.hpp"
#include "perf/GpuTimer.hpp"

namespace {
    const std::string BUBBLE_WALLPAPER_PASS = "hyprimate-bubble-wallpaper";

    bool trace_stock_scene() {
        static const bool enabled = std::getenv("HYPRIMATE_STOCK_BACKDROP_TRACE") != nullptr;
        return enabled;
    }
    bool stock_scene_allowed(const Render::CRenderContext &ctx, bool producer) {
        const auto monitor = ctx.m_data.pMonitor.lock();
        if (!ctx.active() || ctx.m_mode != Render::RENDER_MODE_NORMAL || ctx.readOnlyEffects() ||
            ctx.m_renderingCapture || ctx.m_renderingSnapshot ||
            WorkspaceCaptureScope::current_session(ctx) || !monitor ||
            !monitor->m_mirrorOf.expired() || !monitor->m_mirrors.empty() ||
            monitor->m_transform != WL_OUTPUT_TRANSFORM_NORMAL || !ctx.m_data.mainFB ||
            (producer &&
                (ctx.m_data.currentFB != ctx.m_data.mainFB ||
                    ctx.m_data.renderingTransformedSource ||
                    (ctx.m_data.renderModif.enabled && !ctx.m_data.renderModif.modifs.empty()))) ||
            !g_pSessionLockManager || g_pSessionLockManager->isSessionLocked() ||
            !Desktop::windowState() || !Desktop::layerState() || !Desktop::fadingOutState())
            return false;
        for (const auto &window : Desktop::windowState()->windows())
            if (!window || !window->m_ruleApplicator ||
                window->m_ruleApplicator->noScreenShare().valueOrDefault())
                return false;
        for (const auto &layer : Desktop::layerState()->layers())
            if (!layer || !layer->m_ruleApplicator ||
                layer->m_ruleApplicator->noScreenShare().valueOrDefault())
                return false;
        for (const auto &fadeout : Desktop::fadingOutState()->fadeouts()) {
            if (!fadeout || !fadeout->monitor().lock() || fadeout->source().noScreenShare ||
                (fadeout->source().type != Desktop::eFadeoutSource::WINDOW &&
                    fadeout->source().type != Desktop::eFadeoutSource::LAYER) ||
                !fadeout->framebuffer() || !fadeout->framebuffer()->isAllocated() ||
                !fadeout->framebuffer()->getTexture() || !std::isfinite(fadeout->alpha()))
                return false;
        }
        return true;
    }

    class CBubbleWallpaperPass final : public IPassElement {
      public:
        CBubbleWallpaperPass(SP<SBubbleWallpaper> wallpaper, CBox source, CBox bounds)
            : m_wallpaper(std::move(wallpaper)),
              m_source(source),
              m_bounds(bounds),
              m_target(m_wallpaper->stock_target),
              m_monitor(m_wallpaper->stock_monitor),
              m_generation(m_wallpaper->stock_generation) {
        }

        CBubbleWallpaperPass(const CBubbleWallpaperPass &) = delete;
        CBubbleWallpaperPass &operator=(const CBubbleWallpaperPass &) = delete;
        CBubbleWallpaperPass(CBubbleWallpaperPass &&) = delete;
        CBubbleWallpaperPass &operator=(CBubbleWallpaperPass &&) = delete;

        ~CBubbleWallpaperPass() override {
            if (!m_completed && trace_stock_scene())
                std::fprintf(stderr, "[hyprimate] stock lower scene pass not captured\n");
        }

        std::vector<UP<IPassElement>> draw(Render::CRenderContext &ctx) override {
            constexpr hyprimate::perf::Key KEY{hyprimate::perf::Domain::Window, "bubble", "shared"};
            const hyprimate::perf::CpuScope CPU_PROFILE{KEY, hyprimate::perf::Phase::Draw};
            if (!g_pHyprRenderer || !Render::GL::g_pHyprOpenGL || ctx.m_renderingCapture ||
                ctx.m_renderingSnapshot ||
                g_pHyprRenderer->type() != Render::IHyprRenderer::RT_GL) {
                return {};
            }
            if (!m_wallpaper->owner.ensure_current()) return {};
            if (m_generation != m_wallpaper->stock_generation || !stock_scene_allowed(ctx, true) ||
                m_target.lock() != ctx.m_data.currentFB ||
                m_monitor.lock() != ctx.m_data.pMonitor.lock())
                return {};
            const auto SOURCE = ctx.m_data.currentFB;
            if (!SOURCE || !SOURCE->getTexture() || (SOURCE->getTexture()->m_texID == 0U) ||
                m_source.empty()) {
                return {};
            }

            // Stock is admitted only for an untransformed normal target. Its
            // framebuffer rows and damage are both top-first output pixels.
            const double RIGHT_EDGE = m_bounds.x + m_bounds.w;
            const double BOTTOM_EDGE = m_bounds.y + m_bounds.h;
            const double LEFT = std::max(0.0, std::floor(std::min(m_bounds.x, RIGHT_EDGE)) - 1.0);
            const double CLIP_TOP =
                std::max(0.0, std::floor(std::min(m_bounds.y, BOTTOM_EDGE)) - 1.0);
            const double RIGHT =
                std::min(SOURCE->m_size.x, std::ceil(std::max(m_bounds.x, RIGHT_EDGE)) + 1.0);
            const double TOP =
                std::min(SOURCE->m_size.y, std::ceil(std::max(m_bounds.y, BOTTOM_EDGE)) + 1.0);
            const Vector2D EXTENT{RIGHT - LEFT, TOP - CLIP_TOP};
            if (!(EXTENT.x > 0) || !(EXTENT.y > 0) || !std::isfinite(EXTENT.x) ||
                !std::isfinite(EXTENT.y)) {
                return {};
            }
            if (EXTENT.x * EXTENT.y > 32.0 * 1024 * 1024 / 8) return {};
            CRegion missing{LEFT, CLIP_TOP, EXTENT.x, EXTENT.y};
            missing.subtract(ctx.m_data.damage);
            if (!missing.empty()) {
                if (trace_stock_scene())
                    std::fprintf(stderr, "[hyprimate] stock lower scene damage incomplete\n");
                return {};
            }

            const Render::GL::CFramebufferBindingGuard BINDINGS{g_pHyprRenderer->glBackend()};
            const auto STATE = ctx.saveDrawState();
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast): RT_GL selects the GL
            // framebuffer backend.
            const auto SOURCE_ID =
                static_cast<Render::GL::CGLFramebuffer *>(SOURCE.get())->getFBID();
            SP<Render::IFramebuffer> destination;
            const auto &existing = m_wallpaper->framebuffer;
            const bool reuse = existing && existing->isAllocated() && existing->m_size == EXTENT &&
                               existing->m_drmFormat == SOURCE->m_drmFormat;
            if (reuse) {
                destination = existing;
                destination->setImageDescription(SOURCE->imageDescription());
            } else {
                destination = g_pHyprRenderer->createFB("hyprimate mapped backdrop");
                if (!destination || !hyprimate::gl::allocate_framebuffer(*destination,
                                        static_cast<int>(EXTENT.x),
                                        static_cast<int>(EXTENT.y),
                                        SOURCE->m_drmFormat)) {
                    return {};
                }
                destination->setImageDescription(SOURCE->imageDescription());
            }
            if (!destination->getTexture() ||
                destination->getTexture()->m_texID == SOURCE->getTexture()->m_texID) {
                return {};
            }
            // Anchor a plugin-created capture before replacing any old capture or publishing
            // coordinates.
            if (!reuse) {
                destination = hyprimate::gl::retain_native(std::move(destination));
                if (!destination) return {};
            }

            const hyprimate::perf::GpuScope GPU_PROFILE{KEY};
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast): RT_GL selects
            // the GL framebuffer backend.
            const auto DESTINATION_ID =
                static_cast<Render::GL::CGLFramebuffer *>(destination.get())->getFBID();
            hyprimate::gl::detail::SHyprlandRawGlShadow shadow;
            bool blit_ok = false;
            {
                const hyprimate::gl::FramebufferBindingScope<
                    hyprimate::gl::detail::SHyprlandRawGlShadow>
                    fb_scope{shadow, SOURCE_ID, DESTINATION_ID};
                const hyprimate::gl::ScissorDisabledScope<
                    hyprimate::gl::detail::SHyprlandRawGlShadow>
                    scissor_scope{shadow};
                const hyprimate::gl::ReadBufferScope read_scope;
                glBlitFramebuffer(static_cast<GLint>(LEFT),
                    static_cast<GLint>(CLIP_TOP),
                    static_cast<GLint>(RIGHT),
                    static_cast<GLint>(TOP),
                    0,
                    0,
                    static_cast<GLint>(EXTENT.x),
                    static_cast<GLint>(EXTENT.y),
                    GL_COLOR_BUFFER_BIT,
                    GL_NEAREST);
                blit_ok = glGetError() == GL_NO_ERROR;
            }
            if (!blit_ok) return {};
            if (!reuse) {
                hyprimate::gl::release_native(m_wallpaper->framebuffer, m_wallpaper->owner);
                m_wallpaper->framebuffer = std::move(destination);
            }
            m_wallpaper->stock_crop = {LEFT, CLIP_TOP, EXTENT.x, EXTENT.y};
            m_wallpaper->stock_ready = true;
            m_completed = true;
            if (trace_stock_scene())
                std::fprintf(stderr, "[hyprimate] stock lower scene captured\n");
            return {};
        }

        bool needsLiveBlur([[maybe_unused]] Render::CRenderContext &ctx) override {
            return true;
        }
        bool needsPrecomputeBlur([[maybe_unused]] Render::CRenderContext &ctx) override {
            return false;
        }
        const char *passName() override {
            return BUBBLE_WALLPAPER_PASS.c_str();
        }
        ePassElementType type() override {
            return EK_CUSTOM;
        }
        bool disableSimplification([[maybe_unused]] Render::CRenderContext &ctx) override {
            return false;
        }
        bool requiresFullDamage([[maybe_unused]] Render::CRenderContext &ctx) override {
            return false;
        }
        std::optional<CBox> boundingBox(Render::CRenderContext &ctx) override {
            if (!ctx.m_data.pMonitor) return std::nullopt;
            auto bounds = m_bounds;
            bounds.x -= 2;
            bounds.y -= 2;
            bounds.w += 4;
            bounds.h += 4;
            return bounds.scale(1.0 / ctx.m_data.pMonitor->m_scale).round();
        }

      private:
        SP<SBubbleWallpaper> m_wallpaper;
        CBox m_source;
        CBox m_bounds;
        WP<Render::IFramebuffer> m_target;
        PHLMONITORREF m_monitor;
        std::uint64_t m_generation;
        bool m_completed = false;
    };
}  // namespace

void remove_queued_bubble_wallpaper() {
    hyprimate::hyprland::remove_queued_pass(BUBBLE_WALLPAPER_PASS);
}

void queue_bubble_wallpaper(Render::CRenderContext &ctx,
    const SP<SBubbleWallpaper> &wallpaper,
    const CBox &source,
    const CBox &bounds,
    hyprimate::animation::PassKind pass,
    hyprimate::animation::FrameId stock_frame) {
    if (!wallpaper || !g_pHyprRenderer || pass == hyprimate::animation::PassKind::Inert ||
        ctx.m_renderingCapture || ctx.m_renderingSnapshot) {
        return;
    }
    if (!wallpaper->owner.ensure_current()) return;
    // A popup can emit another pre-window event after the body has drawn.
    // Only the first eligible owner checkpoint may capture this frame.
    if (stock_frame != 0 && wallpaper->stock_frame == stock_frame) return;
    ++wallpaper->stock_generation;
    wallpaper->stock_ready = false;
    wallpaper->stock_frame = stock_frame;
    if (!stock_frame || pass != hyprimate::animation::PassKind::Live ||
        !stock_scene_allowed(ctx, true)) {
        hyprimate::gl::release_native(wallpaper->framebuffer, wallpaper->owner);
        if (trace_stock_scene())
            std::fprintf(stderr,
                "[hyprimate] stock lower scene denied initial admission (frame=%llu, main=%d, "
                "active=%d)\n",
                static_cast<unsigned long long>(stock_frame),
                ctx.m_data.mainFB && ctx.m_data.currentFB == ctx.m_data.mainFB,
                ctx.active());
        return;
    }
    const auto monitor = ctx.m_data.pMonitor.lock();
    wallpaper->stock_monitor = monitor;
    wallpaper->stock_target = ctx.m_data.currentFB;
    wallpaper->stock_extent = monitor->m_transformedSize;
    wallpaper->stock_screen = monitor->logicalBox();
    wallpaper->stock_scale = monitor->m_scale;
    if (!ctx.m_data.pMonitor ||
        bounds.copy().intersection(CBox{{}, ctx.m_data.pMonitor->m_transformedSize}).empty()) {
        return;
    }
    Render::IHyprRenderer::addPassElement(
        ctx, makeUnique<CBubbleWallpaperPass>(wallpaper, source, bounds));
}

bool stock_bubble_wallpaper_valid(const SBubbleWallpaper &wallpaper,
    const Render::CRenderContext &ctx,
    hyprimate::animation::FrameId frame) {
    const auto monitor = ctx.m_data.pMonitor.lock();
    return frame && wallpaper.stock_frame == frame && wallpaper.stock_ready &&
           wallpaper.framebuffer && wallpaper.owner.ensure_current() &&
           stock_scene_allowed(ctx, false) && monitor &&
           wallpaper.stock_monitor.lock() == monitor &&
           wallpaper.stock_target.lock() == ctx.m_data.mainFB &&
           wallpaper.stock_extent == monitor->m_transformedSize &&
           wallpaper.stock_scale == monitor->m_scale &&
           wallpaper.stock_screen == monitor->logicalBox();
}
