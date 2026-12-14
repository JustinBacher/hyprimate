#include <string>
#include <utility>

#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/desktop/state/Fadeout.hpp>
#include <hyprland/src/helpers/memory/Memory.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/RectPassElement.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>
#include <hyprutils/math/Region.hpp>
#include <hyprutils/memory/UniquePtr.hpp>

#include "CloseRenderGuard.hpp"
#include "CornerRadiiCompat.hpp"
#include "NativeFadeoutPass.hpp"
#include "compositors/hyprland/RenderPassCleanup.hpp"

namespace {
    const std::string NATIVE_CLOSE_PASS = "hyprimate-native-close";

    // Preserve native dispatch and its per-element damage. The host asks type() immediately
    // before drawing native data; a revoked item instead becomes a no-op custom pass.
    template <class Native>
    class CGuardedClosePass final : public Native {
      public:
        template <class Data>
        CGuardedClosePass(Data &&data,
            CloseRenderGuard guard,
            Render::CRenderContext &ctx,
            bool require_native = true)
            : Native(std::forward<Data>(data)),
              m_guard(std::move(guard)),
              m_context(ctx),
              m_require_native(require_native) {
        }
        ePassElementType type() override {
            return m_guard.valid(m_context.get(), m_require_native) ? Native::type() : EK_CUSTOM;
        }
        const char *passName() override {
            return NATIVE_CLOSE_PASS.c_str();
        }
        CRegion opaqueRegion(Render::CRenderContext &) override {
            return {};
        }
        bool disableSimplification(Render::CRenderContext &) override {
            return true;
        }
        std::vector<UP<IPassElement>> draw(Render::CRenderContext &) override {
            return {};
        }

      private:
        CloseRenderGuard m_guard;
        std::reference_wrapper<Render::CRenderContext> m_context;
        bool m_require_native;
    };
}  // namespace

CNativeFadeoutPass::CNativeFadeoutPass(Render::CRenderContext &ctx, PHLMONITOR monitor)
    : m_ctx(ctx), m_monitor(std::move(monitor)) {
}

void CNativeFadeoutPass::remove_queued() {
    hyprimate::hyprland::remove_queued_pass(NATIVE_CLOSE_PASS);
}

CRegion CNativeFadeoutPass::damage() const {
    return CRegion{0, 0, m_monitor->m_transformedSize.x, m_monitor->m_transformedSize.y};
}

void CNativeFadeoutPass::draw_backdrop(
    const Desktop::SFadeoutRenderEffects &effects, const CloseRenderGuard &guard) {
    if (!guard.valid(m_ctx.get(), true)) {
        return;
    }

    if (effects.dimAroundAlpha > 0.F) {
        CRectPassElement::SRectData data;
        data.box = {0, 0, m_monitor->m_transformedSize.x, m_monitor->m_transformedSize.y};
        data.color = CHyprColor(0, 0, 0, effects.dimAroundAlpha);
        Render::IHyprRenderer::addPassElement(
            m_ctx.get(), makeUnique<CGuardedClosePass<CRectPassElement>>(data, guard, m_ctx.get()));
    }

    if (guard.valid(m_ctx.get(), true) && effects.preBlur) {
        CRectPassElement::SRectData data;
        data.box = effects.preBlur->box;
        data.color = CHyprColor(0, 0, 0, 0);
        data.blur = true;
        data.blurA = effects.preBlur->alpha;
        data.round = hyprimate::hyprland::native_corner_radii<decltype(data.round)>(
            hyprimate::hyprland::corner_radii(effects.preBlur->round));
        data.roundingPower = effects.preBlur->roundingPower;
        data.xray = effects.preBlur->xray;
        Render::IHyprRenderer::addPassElement(
            m_ctx.get(), makeUnique<CGuardedClosePass<CRectPassElement>>(data, guard, m_ctx.get()));
    }
}

UP<IPassElement> CNativeFadeoutPass::prepare_texture(const Desktop::IFadeout &fadeout,
    const SP<Render::ITexture> &tex,
    const Desktop::SFadeoutRenderEffects &effects,
    const CloseRenderGuard &guard) {
    CTexPassElement::SRenderData data;
    data.tex = tex;
    data.box = fadeout.renderBox();
    data.a = fadeout.alpha();
    data.damage = damage();
    data.blur = effects.textureBlur.enabled;
    data.blurA = effects.textureBlur.alpha;
    data.forceBlurBlend = effects.textureBlur.forceBlend;
    data.blurShapeInvalid = true;
    data.ignoreAlpha = effects.textureBlur.ignoreAlpha;
    data.blockBlurOptimization = effects.textureBlur.blockBlurOptimization;

    return makeUnique<CGuardedClosePass<CTexPassElement>>(std::move(data), guard, m_ctx.get());
}
