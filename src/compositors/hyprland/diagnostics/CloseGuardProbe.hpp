#pragma once

#ifdef HYPRIMATE_DIAGNOSTICS
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string_view>
#include <tuple>
#include <type_traits>

#include <hyprland/src/desktop/state/Fadeout.hpp>
#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/render/scene/SceneSelection.hpp>

#include "compositors/hyprland/gl/NativeFramebuffer.hpp"
#include "compositors/hyprland/window/AnimationCloseRendererPrivate.hpp"
#include "compositors/hyprland/window/CloseRenderGuard.hpp"
#include "compositors/hyprland/window/HyprWindowAnimationBinding.hpp"
#include "diagnostics/WindowEvidence.hpp"

namespace hyprimate::diagnostics {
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
    inline bool observe_close_guard(Render::CRenderContext &ctx,
        std::optional<CloseRenderGuard> &close_guard,
        std::optional<CProducerFramebufferRestore> &producer_restore) {
        // Exercise the actual deferred guard with transient host-state changes in an
        // isolated evidence run. Restore before any lifecycle callback can reenter.
        static const char *const probe = std::getenv("HYPRIMATE_CLOSE_GUARD_PROBE");
        if (probe && hyprimate::window_evidence::enabled() && close_guard &&
            close_guard->is_public_close_only() && close_guard->native && close_guard->snapshot &&
            close_guard->snapshot->getTexture()) {
            auto &guard = *close_guard;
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
                guard.monitor->m_transform = static_cast<std::remove_cv_t<decltype(original)>>(
                    static_cast<unsigned>(original) ^ 1U);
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
                    !(guard.native.get()->*CProducerFramebufferAccess::framebufferSlot() ==
                        original))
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
                    guard.native.get()->*CProducerFramebufferAccess::framebufferSlot() =
                        replacement;
                    installed =
                        guard.native->framebuffer(Render::eSceneMode::MONITOR) == replacement &&
                        replacement != guard.snapshot;
                }
                if (!installed) {
                    const auto current = guard.native->framebuffer(Render::eSceneMode::MONITOR);
                    if (replacement && current == replacement)
                        guard.native.get()->*CProducerFramebufferAccess::framebufferSlot() =
                            original;
                    std::fprintf(stderr,
                        "[hyprimate] close-guard-probe kind=producer-framebuffer fadeout=%llu "
                        "denied=0 "
                        "restored=%d replacement=0\n",
                        static_cast<unsigned long long>(guard.fadeout),
                        current == original || current == replacement ? 1 : 0);
                    guard.physical_failure(ctx);
                    return true;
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
                if (!animation::close_detail::bridge_physical_monitor(ctx, guard.monitor) ||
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
                        denied =
                            !animation::close_detail::bridge_physical_monitor(ctx, guard.monitor);
                        guard.physical_presented(ctx, true);
                        guard.physical_failure(ctx);
                        unchanged = view_state() == before ? 1 : 0;
                        ctx.m_gl.fakeFrame = original;
                    } else if (kind == "transformed-source") {
                        const auto original = ctx.m_data.renderingTransformedSource;
                        ctx.m_data.renderingTransformedSource = true;
                        denied =
                            !animation::close_detail::bridge_physical_monitor(ctx, guard.monitor);
                        guard.physical_presented(ctx, true);
                        guard.physical_failure(ctx);
                        unchanged = view_state() == before ? 1 : 0;
                        ctx.m_data.renderingTransformedSource = original;
                    } else if (kind == "capture") {
                        const auto original = ctx.m_renderingCapture;
                        ctx.m_renderingCapture = true;
                        denied =
                            !animation::close_detail::bridge_physical_monitor(ctx, guard.monitor);
                        guard.physical_presented(ctx, true);
                        guard.physical_failure(ctx);
                        unchanged = view_state() == before ? 1 : 0;
                        ctx.m_renderingCapture = original;
                    } else {
                        const auto original = ctx.m_swapchainAcquired;
                        ctx.m_swapchainAcquired = false;
                        denied =
                            !animation::close_detail::bridge_physical_monitor(ctx, guard.monitor);
                        guard.physical_presented(ctx, true);
                        guard.physical_failure(ctx);
                        unchanged = view_state() == before ? 1 : 0;
                        ctx.m_swapchainAcquired = original;
                    }
                    restored =
                        (animation::close_detail::bridge_physical_monitor(ctx, guard.monitor) &&
                            guard.valid(ctx, true))
                            ? 1
                            : 0;
                }
            } else {
                return true;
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
                return true;
            }
        }
        return false;
    }
}  // namespace hyprimate::diagnostics
#endif
