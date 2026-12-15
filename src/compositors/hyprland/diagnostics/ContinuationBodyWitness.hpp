#pragma once

// Opt-in continuation body-witness collaborator for the fence-backed host.
// Owns the witness-only state that used to be embedded in the fence output:
// the single body attempt, the layer scratch slot borrowed while records are
// staged, and (where the host exposes scene capture) the cropped scene copy.
// The fence host keeps only thin delegates that pass its live route facts and
// lookup callbacks explicitly; the route/owner/dispatch predicates and the
// scene capture live here so the production host carries no witness state.
//
// Compiled in only under HYPRIMATE_CONTINUATION_WITNESS on a fence-capable
// host (the same macro pair that gated this logic inline). Without the macro
// this header is empty and the fence host is byte-for-byte the production
// host: no state, no polling, no prints.

#if defined(HYPRIMATE_CONTINUATION_WITNESS) && defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/ContinuationFence.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/gl/GLFramebuffer.hpp>

#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "compositors/hyprland/window/ContinuationLayerPool.hpp"
#include "compositors/hyprland/window/HyprWindowPort.hpp"
#include "shader/ContinuationHost.hpp"
#include "shared/Core.hpp"
#include "window/ContinuationBroker.hpp"

namespace hyprimate::diagnostics {

    // Draw-state bracket for the witness body paint: forces the one blend
    // equation/factor pair the native texture render expects, then restores
    // the caller's scissor/blend state (keeping the native blend cache in
    // sync) without unbinding the native program.
    class CBodyDrawState {
      public:
        explicit CBodyDrawState(Render::CRenderContext &ctx)
            : m_context(ctx),
              m_backend(*Render::GL::g_pHyprOpenGL),
              m_bindings{Render::GL::g_pHyprOpenGL},
              m_draw(ctx.saveDrawState()),
              m_scissor_enabled(glIsEnabled(GL_SCISSOR_TEST)),
              m_blend_enabled(m_backend.blendEnabled()) {
            glGetIntegerv(GL_SCISSOR_BOX, m_scissor.data());
            glGetIntegerv(GL_BLEND_SRC_RGB, &m_blend_src);
            glGetIntegerv(GL_BLEND_DST_RGB, &m_blend_dst);
            glGetIntegerv(GL_BLEND_SRC_ALPHA, &m_blend_src_alpha);
            glGetIntegerv(GL_BLEND_DST_ALPHA, &m_blend_dst_alpha);
            glGetIntegerv(GL_BLEND_EQUATION_RGB, &m_equation_rgb);
            glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &m_equation_alpha);
            if (m_equation_rgb != GL_FUNC_ADD || m_equation_alpha != GL_FUNC_ADD)
                glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
            m_backend.blend(true);
            if (m_blend_src_alpha != GL_ONE || m_blend_dst_alpha != GL_ONE_MINUS_SRC_ALPHA)
                glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        }

        ~CBodyDrawState() {
            m_backend.scissor(
                m_context, m_scissor[0], m_scissor[1], m_scissor[2], m_scissor[3], false);
            if (!m_scissor_enabled) m_backend.disableScissor();
            m_backend.blend(m_blend_enabled);
            // Keep the native RGB cache synchronized, including uncommon
            // callers that entered with separate alpha factors.
            m_backend.blendFunc(static_cast<GLenum>(m_blend_src), static_cast<GLenum>(m_blend_dst));
            if (m_blend_src_alpha != m_blend_src || m_blend_dst_alpha != m_blend_dst)
                glBlendFuncSeparate(static_cast<GLenum>(m_blend_src),
                    static_cast<GLenum>(m_blend_dst),
                    static_cast<GLenum>(m_blend_src_alpha),
                    static_cast<GLenum>(m_blend_dst_alpha));
            if (m_equation_rgb != GL_FUNC_ADD || m_equation_alpha != GL_FUNC_ADD)
                glBlendEquationSeparate(
                    static_cast<GLenum>(m_equation_rgb), static_cast<GLenum>(m_equation_alpha));
            // Leave the native program bound: useShader owns its cached identity.
        }

      private:
        Render::CRenderContext &m_context;
        Render::GL::CHyprOpenGLImpl &m_backend;
        Render::GL::CFramebufferBindingGuard m_bindings;
        decltype(m_context.saveDrawState()) m_draw;
        bool m_scissor_enabled, m_blend_enabled;
        std::array<GLint, 4> m_scissor{};
        GLint m_blend_src = GL_ONE, m_blend_dst = GL_ZERO;
        GLint m_blend_src_alpha = GL_ONE, m_blend_dst_alpha = GL_ZERO;
        GLint m_equation_rgb = GL_FUNC_ADD, m_equation_alpha = GL_FUNC_ADD;
    };

    class ContinuationBodyWitness {
      public:
        using Native = Render::Continuation::SSubmission;
        using Event = Render::Continuation::SEvent;
        using API = Render::Continuation::SAPI;
        using SubmissionWitness = hyprimate::animation::SubmissionWitness;
        using ScopedContinuation = hyprimate::animation::ScopedContinuation;
        using ScreenRevision = hyprimate::animation::ScreenRevision;
        using ProducerKey = hyprimate::animation::ProducerKey;
        using WindowId = hyprimate::animation::WindowId;
        using ScopeKey = hyprimate::animation::ScopeKey;
        using ScopeKind = hyprimate::animation::ScopeKind;
        using ScreenTick = hyprimate::animation::ScreenTick;
        using OutputEpoch = hyprimate::animation::OutputEpoch;
        using LayerSlot = hyprimate::hyprland::ContinuationLayerPool::Slot;
        static constexpr std::size_t MAX_SCOPES =
            hyprimate::animation::ContinuationBroker::MAX_AGGREGATES;

        // The one in-flight body attempt: planned by the consumer, then
        // dispatched, reserved and accepted against the native BODY event.
        struct Attempt {
            SubmissionWitness witness{};
            ScopedContinuation scope{};
            ScreenRevision revision{};
            ProducerKey producer{};
            WindowId window = 0;
            std::uint64_t producer_token = 0, placement_token = 0;
            const Event *event = nullptr;
            bool paint_reserved = false, accepted = false;
        };

        [[nodiscard]] Attempt &attempt() noexcept {
            return m_attempt;
        }
        [[nodiscard]] const Attempt &attempt() const noexcept {
            return m_attempt;
        }
        void reset_attempt() noexcept {
            m_attempt = {};
        }
        void reset_for_output(const OutputEpoch &epoch) noexcept {
            if (m_attempt.witness.output == epoch) m_attempt = {};
        }
        void reset_for_witness(const SubmissionWitness &witness) noexcept {
            if (m_attempt.witness == witness) m_attempt = {};
        }
        void reset_for_scope(const ScopedContinuation &scope) noexcept {
            if (m_attempt.scope == scope) m_attempt = {};
        }

        // Layer slot borrowed while the consumer renders records for a tick.
        void set_scratch(const LayerSlot *slot) noexcept {
            m_scratch = slot;
        }
        void clear_scratch() noexcept {
            m_scratch = nullptr;
        }

        // The context must be the exact physical route the native submission
        // was acquired on: same monitor, pass, buffers, outputs, workspaces,
        // EGL binding and logical geometry, in a normal untransformed frame.
        static bool real_route(const PHLMONITORREF &monitor_ref,
            const Native &native,
            const SubmissionWitness &witness,
            Render::CRenderContext &ctx) noexcept {
            const auto monitor = monitor_ref.lock();
            const auto identity = [](const auto &p) {
                return reinterpret_cast<std::uintptr_t>(p.get());
            };
            return monitor && ctx.active() && ctx.m_mode == Render::RENDER_MODE_NORMAL &&
                   ctx.m_swapchainAcquired && !ctx.readOnlyEffects() && !ctx.m_renderingSnapshot &&
                   !ctx.m_renderingCapture && !ctx.m_gl.fakeFrame && !ctx.m_gl.applyFinalShader &&
                   !ctx.m_data.renderingTransformedSource && ctx.m_data.mouseZoomFactor == 1.F &&
                   ctx.m_data.pMonitor.lock() == monitor &&
                   &Render::IHyprRenderer::currentPass(ctx) == &ctx.m_pass &&
                   reinterpret_cast<std::uintptr_t>(&ctx) == native.context &&
                   reinterpret_cast<std::uintptr_t>(&ctx.m_pass) == native.pass &&
                   identity(ctx.m_currentBuffer) == native.buffer &&
                   identity(ctx.m_currentRenderbuffer) == native.renderbuffer &&
                   identity(monitor->m_output) == native.output && monitor->m_output &&
                   identity(monitor->m_output->swapchain) == native.swapchain &&
                   identity(monitor->resources()) == native.resources &&
                   identity(ctx.sceneResources()) == native.scene &&
                   identity(Render::GL::g_pHyprOpenGL) == native.backend &&
                   identity(ctx.m_data.mainFB) == native.mainFB && ctx.m_data.mainFB &&
                   identity(ctx.m_data.mainFB->getTexture()) == native.mainColor &&
                   identity(ctx.m_data.outFB) == native.outFB && ctx.m_data.outFB &&
                   identity(ctx.m_data.outFB->getTexture()) == native.outColor &&
                   identity(monitor->m_activeWorkspace) == native.workspace &&
                   identity(monitor->m_activeSpecialWorkspace) == native.specialWorkspace &&
                   reinterpret_cast<std::uintptr_t>(eglGetCurrentContext()) == native.eglContext &&
                   reinterpret_cast<std::uintptr_t>(eglGetCurrentDisplay()) == native.eglDisplay &&
                   monitor->m_transformedSize.x == native.width &&
                   monitor->m_transformedSize.y == native.height &&
                   monitor->m_scale == native.scale &&
                   static_cast<unsigned>(monitor->m_transform) == native.transform &&
                   monitor->m_position.x == witness.logical_x &&
                   monitor->m_position.y == witness.logical_y &&
                   monitor->m_size.x == witness.logical_width &&
                   monitor->m_size.y == witness.logical_height;
        }

        // True only when the attempt belongs to the event's owner window:
        // matching witness/scope/tick, exactly one live owner binding for the
        // producer token, and the owner's current observation still agrees.
        // `matching_owners(index)` counts live bindings at a scope slot that
        // match the attempt's producer/window/token with an accepted notice.
        template <class MatchingOwners>
        [[nodiscard]] bool owner(CHyprWindowPort &port,
            const SubmissionWitness &witness,
            const Event &event,
            const std::array<std::optional<ScopedContinuation>, MAX_SCOPES> &scopes,
            const std::array<std::optional<ScreenTick>, MAX_SCOPES> &ticks,
            MatchingOwners &&matching_owners) const noexcept {
            const auto &body = m_attempt;
            if (body.witness != witness || body.scope.key.output != witness.output ||
                body.scope.key.prepared_generation != body.producer.prepared_generation ||
                !body.window || !body.producer_token || port.identity(event.owner) != body.window)
                return false;
            std::size_t index = 0;
            for (; index < scopes.size(); ++index)
                if (scopes[index] && *scopes[index] == body.scope) break;
            if (index == scopes.size() || !ticks[index] ||
                ticks[index]->submission != witness.serial ||
                ticks[index]->revision != body.revision)
                return false;
            if (matching_owners(index) != 1 || !port.session_unlocked()) return false;
            const auto current = port.observe(event.owner);
            if (!current || current->window != body.window || !current->mapped || current->hidden ||
                current->no_screen_share || !current->workspace_visible ||
                current->workspace_moving || current->monitor != witness.output.monitor)
                return false;
            const ScopeKey scope =
                current->pinned
                    ? ScopeKey{ScopeKind::Pinned, 0}
                    : ScopeKey{current->workspace == witness.special_workspace ? ScopeKind::Special
                                                                               : ScopeKind::Regular,
                          current->workspace};
            return scope == body.scope.scope &&
                   (scope.kind == ScopeKind::Pinned ||
                       (scope.workspace &&
                           scope.workspace == (scope.kind == ScopeKind::Special
                                                      ? witness.special_workspace
                                                      : witness.regular_workspace)));
        }

        // Real-route check plus the native policy query. The query can
        // synchronously dispatch REVOKED, so the active output is re-resolved
        // afterwards and the route rechecked against it.
        template <class ActiveOutput>
        [[nodiscard]] bool route(const SubmissionWitness &witness,
            Render::CRenderContext &ctx,
            const API *api,
            void *plugin,
            ActiveOutput &&active_output) noexcept {
            const auto *out = active_output(witness);
            if (!out || !real_route(out->monitor, out->native, out->witness, ctx)) return false;
            const auto monitor = out->monitor;
            std::uint64_t incarnation = 0, exclusion = 0;
            if (!api->routeEligible(plugin, monitor, &incarnation, &exclusion) ||
                incarnation != witness.output.incarnation || exclusion != witness.exclusion_epoch)
                return false;
            out = active_output(witness);
            return out && real_route(out->monitor, out->native, out->witness, ctx);
        }

        // The plan context only while the host is planning PostWindows for
        // this output outside any native callback.
        [[nodiscard]] static Render::CRenderContext *plan_context(bool planning,
            const Event *callback_event,
            const void *plan_output,
            const void *output,
            hyprimate::shader::ContinuationPlanStage plan_stage,
            Render::CRenderContext *plan_context) noexcept {
            return planning && !callback_event && plan_output == output &&
                           plan_stage == hyprimate::shader::ContinuationPlanStage::PostWindows
                       ? plan_context
                       : nullptr;
        }

        // The attempt is the one currently being dispatched as this BODY event.
        [[nodiscard]] bool dispatch(const Event *callback_event,
            Render::CRenderContext *callback_context,
            const Native &native,
            const SubmissionWitness &witness) const noexcept {
            return m_attempt.event && callback_event == m_attempt.event && callback_context &&
                   callback_context == m_attempt.event->context &&
                   m_attempt.event->kind == Render::Continuation::eEvent::BODY &&
                   m_attempt.event->admitted && !m_attempt.event->token &&
                   m_attempt.event->submission == native && m_attempt.witness == witness;
        }

        // The context a witness tick may draw into for this placement: the
        // plan context, the dispatching BODY context, or the exact DRAW
        // callback context — revalidated through route() afterwards.
        template <class ActiveOutput, class MatchingOwners>
        [[nodiscard]] Render::CRenderContext *target_context(const SubmissionWitness &witness,
            ScopedContinuation scope,
            ScreenRevision revision,
            std::uint64_t placement,
            bool planning,
            const Event *callback_event,
            Render::CRenderContext *callback_context,
            const void *plan_output,
            hyprimate::shader::ContinuationPlanStage plan_stage,
            Render::CRenderContext *plan_context,
            const API *api,
            void *plugin,
            CHyprWindowPort &port,
            const std::array<std::optional<ScopedContinuation>, MAX_SCOPES> &scopes,
            const std::array<std::optional<ScreenTick>, MAX_SCOPES> &ticks,
            ActiveOutput &&active_output,
            MatchingOwners &&matching_owners) noexcept {
            const auto context = [&](const auto &out) -> Render::CRenderContext * {
                if (!placement)
                    return ContinuationBodyWitness::plan_context(planning,
                        callback_event,
                        plan_output,
                        static_cast<const void *>(&out),
                        plan_stage,
                        plan_context);
                if (dispatch(callback_event, callback_context, out.native, out.witness) &&
                    !m_attempt.accepted && m_attempt.scope == scope &&
                    m_attempt.revision == revision && m_attempt.placement_token == placement &&
                    owner(port, out.witness, *m_attempt.event, scopes, ticks, matching_owners))
                    return callback_context;
                if (callback_event && callback_context &&
                    callback_event->kind == Render::Continuation::eEvent::DRAW &&
                    callback_event->submission == out.native && callback_event->token == placement)
                    return callback_context;
                return nullptr;
            };
            const auto *out = active_output(witness);
            auto *ctx = out ? context(*out) : nullptr;
            if (!ctx || !route(witness, *ctx, api, plugin, active_output)) return nullptr;
            out = active_output(witness);
            return out && context(*out) == ctx ? ctx : nullptr;
        }

        // Records may only be read while the borrowed scratch slot is the
        // tick's own and the host is planning this output at PostWindows.
        template <class ActiveOutput, class OutputT>
        [[nodiscard]] bool records(const ScreenTick &tick,
            const OutputT *plan_output,
            bool planning,
            const Event *callback_event,
            hyprimate::shader::ContinuationPlanStage plan_stage,
            Render::CRenderContext *plan_context,
            ActiveOutput &&active_output) const noexcept {
            if (!m_scratch || !m_scratch->lease.lease || m_scratch->scope != tick.continuation ||
                m_scratch->lease.revision != tick.revision || !plan_output)
                return false;
            const auto &witness = plan_output->witness;
            return witness.output == tick.continuation.key.output &&
                   witness.serial == tick.submission && active_output(witness) == plan_output &&
                   ContinuationBodyWitness::plan_context(planning,
                       callback_event,
                       static_cast<const void *>(plan_output),
                       static_cast<const void *>(plan_output),
                       plan_stage,
                       plan_context) != nullptr;
        }

#if defined(HYPRIMATE_HAS_SCENE_CAPTURE_FENCE)
        // The latest PRE_OWNER scene crop, held only until the next
        // acquisition/revocation/composition/result event clears it.
        struct SceneCrop {
            GLuint texture = 0;
            hyprimate::gl::CompositorContextOwner gl_owner;
            Native submission{};
            PHLWINDOWREF owner;
            hyprimate::animation::Observation observation{};
            hyprimate::Box physical{};
            std::uint64_t bytes = 0;
            void clear() noexcept {
                if (texture) {
                    const hyprimate::gl::ScopedCompositorContext context{gl_owner};
                    if (context) glDeleteTextures(1, &texture);
                }
                texture = 0;
                submission = {};
                owner = {};
                observation = {};
                physical = {};
                bytes = 0;
            }
            ~SceneCrop() {
                clear();
            }
        };

        [[nodiscard]] SceneCrop &scene_crop() noexcept {
            return m_scene_crop;
        }
        void clear_scene() noexcept {
            m_scene_crop.clear();
        }
        void capture_scene(CHyprWindowPort &port, const API *api, const Event &event) {
            m_scene_crop.clear();
            if (!event.context || !event.owner || !event.admitted || !api || !api->validateScene ||
                !port.session_unlocked() || event.submission.scale != 1 ||
                event.submission.transform != 0)
                return;
            const auto observation = port.observe(event.owner);
            const auto monitor = event.monitor.lock();
            auto &ctx = *event.context;
            const auto image = ctx.m_data.mainFB;
            auto *framebuffer =
                image ? dynamic_cast<Render::GL::CGLFramebuffer *>(image.get()) : nullptr;
            if (!observation || !monitor || !observation->mapped || observation->hidden ||
                observation->no_screen_share || !observation->workspace_visible ||
                observation->workspace_moving || !hyprimate::is_usable(observation->capture) ||
                !framebuffer || !image->isAllocated() || !image->getTexture() ||
                ctx.m_data.currentFB != image ||
                (image->m_drmFormat != DRM_FORMAT_ABGR8888 &&
                    image->m_drmFormat != DRM_FORMAT_XBGR8888 &&
                    image->m_drmFormat != DRM_FORMAT_ABGR16161616F &&
                    image->m_drmFormat != DRM_FORMAT_XBGR16161616F))
                return;
            const auto &r = observation->capture;
            const double x = std::floor(r.x + observation->workspace_offset.x +
                                        observation->floating_offset.x - observation->screen.x);
            const double y = std::floor(r.y + observation->workspace_offset.y +
                                        observation->floating_offset.y - observation->screen.y);
            const double right = std::ceil(r.x + r.w + observation->workspace_offset.x +
                                           observation->floating_offset.x - observation->screen.x);
            const double bottom = std::ceil(r.y + r.h + observation->workspace_offset.y +
                                            observation->floating_offset.y - observation->screen.y);
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(right) ||
                !std::isfinite(bottom) || x < 0 || y < 0 || right > event.submission.width ||
                bottom > event.submission.height || right <= x || bottom <= y || right - x > 8192 ||
                bottom - y > 8192)
                return;
            const bool wide = image->m_drmFormat == DRM_FORMAT_ABGR16161616F ||
                              image->m_drmFormat == DRM_FORMAT_XBGR16161616F;
            const auto width = static_cast<unsigned>(right - x),
                       height = static_cast<unsigned>(bottom - y);
            const std::uint64_t bytes = std::uint64_t{width} * height * (wide ? 8 : 4);
            if (bytes > 32U * 1024U * 1024U || !m_scene_crop.gl_owner.ensure_current()) return;
            GLint texture_binding = 0, read_binding = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture_binding);
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_binding);
            GLuint texture = 0;
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, wide ? GL_RGBA16F : GL_RGBA8, width, height);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer->getFBID());
            GLint read_buffer = 0;
            glGetIntegerv(GL_READ_BUFFER, &read_buffer);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glCopyTexSubImage2D(GL_TEXTURE_2D,
                0,
                0,
                0,
                static_cast<GLint>(x),
                static_cast<GLint>(y),
                width,
                height);
            glReadBuffer(static_cast<GLenum>(read_buffer));
            glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read_binding));
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture_binding));
            if (!texture || glGetError() != GL_NO_ERROR) {
                if (texture) glDeleteTextures(1, &texture);
                return;
            }
            m_scene_crop.texture = texture;
            m_scene_crop.submission = event.submission;
            m_scene_crop.owner = event.owner;
            m_scene_crop.observation = *observation;
            m_scene_crop.physical = {x, y, right - x, bottom - y};
            m_scene_crop.bytes = bytes;
        }
#endif

      private:
        Attempt m_attempt{};
        const LayerSlot *m_scratch = nullptr;
#if defined(HYPRIMATE_HAS_SCENE_CAPTURE_FENCE)
        SceneCrop m_scene_crop{};
#endif
    };

}  // namespace hyprimate::diagnostics
#endif
