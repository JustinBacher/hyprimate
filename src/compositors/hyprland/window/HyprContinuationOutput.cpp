#include "ContinuationPaintBox.hpp"
#include "HyprContinuationOutputImpl.hpp"

#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
#include <dlfcn.h>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/WindowEffectsController.hpp>
#include <hyprland/src/render/ContinuationFence.hpp>
#include <hyprland/src/render/transformer/TransformerList.hpp>

#include "AnimationTransformer.hpp"

static_assert(HYPRLAND_CONTINUATION_FENCE_ABI >= 2 && HYPRLAND_CONTINUATION_FENCE_ABI <= 3);
#endif

using namespace hyprimate::animation;

#if defined(HYPRIMATE_CONTINUATION_WITNESS) && defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
namespace {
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
}  // namespace
#endif

#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
struct CHyprFenceContinuationOutput::Fence {
    Shared &shared;
    using LayerPool = Shared::LayerPool;
    std::uint64_t next_identity = 0;
    bool revoking = false;
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    const LayerPool::Slot *body_scratch = nullptr;
#endif

    using Native = Render::Continuation::SSubmission;
    using Event = Render::Continuation::SEvent;
    using API = Render::Continuation::SAPI;
    struct Output {
        using CommitMode = Render::Continuation::eCommitMode;
        bool used = false, active = false, composed = false;
        bool full_damage = false;
        CommitMode commit_mode = CommitMode::NONE;
        PHLMONITORREF monitor;
        Native native{};
        SubmissionWitness witness{};
        std::array<std::uint64_t, 7> stable{};
        EraseRevision cleanup{};
        std::uint64_t detach_cleanup = 0;
        WindowId detached_window = 0;
        Native detach_submission{};
    };
    std::array<Output, ContinuationBroker::MAX_AGGREGATES> outputs{};
    const API *api = nullptr;
#if defined(HYPRIMATE_HAS_SCENE_CAPTURE_FENCE) && defined(HYPRIMATE_CONTINUATION_WITNESS)
    struct SceneCrop {
        GLuint texture = 0;
        hyprimate::gl::CompositorContextOwner gl_owner;
        Native submission{};
        PHLWINDOWREF owner;
        Observation observation{};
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
    } scene_crop;

    void capture_scene(const Event &event) {
        scene_crop.clear();
        if (!event.context || !event.owner || !event.admitted || !api || !api->validateScene ||
            !shared.port.session_unlocked() || event.submission.scale != 1 ||
            event.submission.transform != 0)
            return;
        const auto observation = shared.port.observe(event.owner);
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
        if (bytes > 32U * 1024U * 1024U || !scene_crop.gl_owner.ensure_current()) return;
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
        glCopyTexSubImage2D(
            GL_TEXTURE_2D, 0, 0, 0, static_cast<GLint>(x), static_cast<GLint>(y), width, height);
        glReadBuffer(static_cast<GLenum>(read_buffer));
        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read_binding));
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture_binding));
        if (!texture || glGetError() != GL_NO_ERROR) {
            if (texture) glDeleteTextures(1, &texture);
            return;
        }
        scene_crop.texture = texture;
        scene_crop.submission = event.submission;
        scene_crop.owner = event.owner;
        scene_crop.observation = *observation;
        scene_crop.physical = {x, y, right - x, bottom - y};
        scene_crop.bytes = bytes;
    }
#endif
    Render::CRenderContext *callback_context = nullptr;
    const Event *callback_event = nullptr;
    Render::CRenderContext *plan_context = nullptr;
    Output *plan_output = nullptr;
    bool planning = false;
    hyprimate::shader::ContinuationPlanStage plan_stage{};
    std::optional<CommitReceipt> result_authority;
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    struct BodyAttempt {
        SubmissionWitness witness{};
        ScopedContinuation scope{};
        ScreenRevision revision{};
        ProducerKey producer{};
        WindowId window = 0;
        std::uint64_t producer_token = 0, placement_token = 0;
        const Event *event = nullptr;
        bool paint_reserved = false, accepted = false;
    } body;

    bool real_route(const Output &out, Render::CRenderContext &ctx) const noexcept {
        const auto monitor = out.monitor.lock();
        const auto &n = out.native;
        const auto identity = [](const auto &p) {
            return reinterpret_cast<std::uintptr_t>(p.get());
        };
        return monitor && ctx.active() && ctx.m_mode == Render::RENDER_MODE_NORMAL &&
               ctx.m_swapchainAcquired && !ctx.readOnlyEffects() && !ctx.m_renderingSnapshot &&
               !ctx.m_renderingCapture && !ctx.m_gl.fakeFrame && !ctx.m_gl.applyFinalShader &&
               !ctx.m_data.renderingTransformedSource && ctx.m_data.mouseZoomFactor == 1.F &&
               ctx.m_data.pMonitor.lock() == monitor &&
               &Render::IHyprRenderer::currentPass(ctx) == &ctx.m_pass &&
               reinterpret_cast<std::uintptr_t>(&ctx) == n.context &&
               reinterpret_cast<std::uintptr_t>(&ctx.m_pass) == n.pass &&
               identity(ctx.m_currentBuffer) == n.buffer &&
               identity(ctx.m_currentRenderbuffer) == n.renderbuffer &&
               identity(monitor->m_output) == n.output && monitor->m_output &&
               identity(monitor->m_output->swapchain) == n.swapchain &&
               identity(monitor->resources()) == n.resources &&
               identity(ctx.sceneResources()) == n.scene &&
               identity(Render::GL::g_pHyprOpenGL) == n.backend &&
               identity(ctx.m_data.mainFB) == n.mainFB && ctx.m_data.mainFB &&
               identity(ctx.m_data.mainFB->getTexture()) == n.mainColor &&
               identity(ctx.m_data.outFB) == n.outFB && ctx.m_data.outFB &&
               identity(ctx.m_data.outFB->getTexture()) == n.outColor &&
               identity(monitor->m_activeWorkspace) == n.workspace &&
               identity(monitor->m_activeSpecialWorkspace) == n.specialWorkspace &&
               reinterpret_cast<std::uintptr_t>(eglGetCurrentContext()) == n.eglContext &&
               reinterpret_cast<std::uintptr_t>(eglGetCurrentDisplay()) == n.eglDisplay &&
               monitor->m_transformedSize.x == n.width &&
               monitor->m_transformedSize.y == n.height && monitor->m_scale == n.scale &&
               static_cast<unsigned>(monitor->m_transform) == n.transform &&
               monitor->m_position.x == out.witness.logical_x &&
               monitor->m_position.y == out.witness.logical_y &&
               monitor->m_size.x == out.witness.logical_width &&
               monitor->m_size.y == out.witness.logical_height;
    }
    bool body_owner(const Output &out, const Event &event) const noexcept {
        if (body.witness != out.witness || body.scope.key.output != out.witness.output ||
            body.scope.key.prepared_generation != body.producer.prepared_generation ||
            !body.window || !body.producer_token ||
            shared.port.identity(event.owner) != body.window)
            return false;
        std::size_t index = 0;
        for (; index < shared.scopes.size(); ++index)
            if (shared.scopes[index] && *shared.scopes[index] == body.scope) break;
        if (index == shared.scopes.size() || !shared.ticks[index] ||
            shared.ticks[index]->submission != out.witness.serial ||
            shared.ticks[index]->revision != body.revision)
            return false;
        std::size_t matching = 0;
        for (const auto &owner : shared.owners)
            if (owner.used && owner.scopes[index] && owner.producer == body.producer &&
                owner.window == body.window && owner.native_token == body.producer_token &&
                body.scope.key.declaration < owner.accepted.size() &&
                owner.accepted[body.scope.key.declaration].valid)
                ++matching;
        if (matching != 1 || !shared.port.session_unlocked()) return false;
        const auto current = shared.port.observe(event.owner);
        if (!current || current->window != body.window || !current->mapped || current->hidden ||
            current->no_screen_share || !current->workspace_visible || current->workspace_moving ||
            current->monitor != out.witness.output.monitor)
            return false;
        const ScopeKey scope =
            current->pinned
                ? ScopeKey{ScopeKind::Pinned, 0}
                : ScopeKey{current->workspace == out.witness.special_workspace ? ScopeKind::Special
                                                                               : ScopeKind::Regular,
                      current->workspace};
        return scope == body.scope.scope &&
               (scope.kind == ScopeKind::Pinned ||
                   (scope.workspace &&
                       scope.workspace == (scope.kind == ScopeKind::Special
                                                  ? out.witness.special_workspace
                                                  : out.witness.regular_workspace)));
    }
#endif

    Output *find_native(const Native &native, const PHLMONITOR &monitor) noexcept {
        for (auto &output : outputs)
            if (output.used && output.monitor.lock() == monitor && output.native == native)
                return &output;
        return nullptr;
    }
    Output *find_epoch(OutputEpoch epoch) noexcept {
        for (auto &output : outputs)
            if (output.used && output.witness.output == epoch) return &output;
        return nullptr;
    }
    Output *active(const SubmissionWitness &w) noexcept {
        auto *out = find_epoch(w.output);
        return shared.installed && out && out->active && out->witness == w ? out : nullptr;
    }
    Render::CRenderContext *context_for(const Output &out) const noexcept {
        if (planning && plan_output == &out) return plan_context;
        if (callback_event && callback_context && callback_event->submission == out.native)
            return callback_context;
        return nullptr;
    }
    bool layer_route(const Output &out, Render::CRenderContext &ctx) const noexcept {
        const auto &native = out.native;
        const auto &scene = ctx.m_data.mainFB;
        return shared.port.session_unlocked() && ctx.active() &&
               reinterpret_cast<std::uintptr_t>(&ctx) == native.context &&
               reinterpret_cast<std::uintptr_t>(&ctx.m_pass) == native.pass &&
               reinterpret_cast<std::uintptr_t>(scene.get()) == native.mainFB && scene &&
               reinterpret_cast<std::uintptr_t>(scene->getTexture().get()) == native.mainColor &&
               reinterpret_cast<std::uintptr_t>(ctx.m_data.outFB.get()) == native.outFB &&
               reinterpret_cast<std::uintptr_t>(ctx.m_currentRenderbuffer.get()) ==
                   native.renderbuffer &&
               reinterpret_cast<std::uintptr_t>(eglGetCurrentContext()) == native.eglContext &&
               reinterpret_cast<std::uintptr_t>(eglGetCurrentDisplay()) == native.eglDisplay;
    }
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    bool body_route(SubmissionWitness w, Render::CRenderContext &ctx) noexcept {
        const auto *out = active(w);
        if (!out || !real_route(*out, ctx)) return false;
        const auto monitor = out->monitor;
        std::uint64_t incarnation = 0, exclusion = 0;
        // The native policy query can synchronously dispatch REVOKED.
        if (!api->routeEligible(shared.plugin, monitor, &incarnation, &exclusion) ||
            incarnation != w.output.incarnation || exclusion != w.exclusion_epoch)
            return false;
        out = active(w);
        return out && real_route(*out, ctx);
    }
    Render::CRenderContext *body_plan_context(const Output &out) const noexcept {
        return planning && !callback_event && plan_output == &out &&
                       plan_stage == hyprimate::shader::ContinuationPlanStage::PostWindows
                   ? plan_context
                   : nullptr;
    }
    bool body_dispatch(const Output &out) const noexcept {
        return body.event && callback_event == body.event && callback_context &&
               callback_context == body.event->context &&
               body.event->kind == Render::Continuation::eEvent::BODY && body.event->admitted &&
               !body.event->token && body.event->submission == out.native &&
               body.witness == out.witness;
    }
    Render::CRenderContext *body_target_context(SubmissionWitness w,
        ScopedContinuation scope,
        ScreenRevision revision,
        std::uint64_t placement) noexcept {
        const auto context = [&](const Output &out) -> Render::CRenderContext * {
            if (!placement) return body_plan_context(out);
            if (body_dispatch(out) && !body.accepted && body.scope == scope &&
                body.revision == revision && body.placement_token == placement &&
                body_owner(out, *body.event))
                return callback_context;
            if (callback_event && callback_context &&
                callback_event->kind == Render::Continuation::eEvent::DRAW &&
                callback_event->submission == out.native && callback_event->token == placement)
                return callback_context;
            return nullptr;
        };
        const auto *out = active(w);
        auto *ctx = out ? context(*out) : nullptr;
        if (!ctx || !body_route(w, *ctx)) return nullptr;
        out = active(w);
        return out && context(*out) == ctx ? ctx : nullptr;
    }
    bool body_records(const ScreenTick &t) noexcept {
        if (!body_scratch || !body_scratch->lease.lease || body_scratch->scope != t.continuation ||
            body_scratch->lease.revision != t.revision || !plan_output)
            return false;
        const auto &w = plan_output->witness;
        return w.output == t.continuation.key.output && w.serial == t.submission &&
               active(w) == plan_output && body_plan_context(*plan_output);
    }
#endif
    void revoke_admission(Output &out) noexcept {
        const auto w = out.witness;
        out.detach_cleanup = 0;
        out.detached_window = 0;
        out.detach_submission = {};
        shared.broker.revoke_exclusion(w);
#ifdef HYPRIMATE_CONTINUATION_WITNESS
        if (body.witness.output == w.output) body = {};
#endif
        out.active = false;
        out.full_damage = false;
        shared.discard_layers(w.output);
        for (std::size_t i = 0; i < shared.scopes.size(); ++i) {
            if (!shared.scopes[i] || shared.scopes[i]->key.output != w.output) continue;
            shared.clear_scope(i);
        }
        for (auto &sample : shared.observations.worker_samples)
            if (sample.token && sample.stamp.monitor == w.output.monitor)
                shared.observations.cancel_sample(sample);
        for (auto &item : shared.observations.pending) {
            if (!item.used || item.stamp.monitor != w.output.monitor) continue;
            shared.broker.revoke_staged(item.staged);
            item = {};
        }
        if (result_authority && result_authority->witness == w) result_authority.reset();
        if (shared.callbacks) shared.callbacks->on_revoked(w);
    }
    std::uint64_t identity() noexcept {
        if (next_identity == std::numeric_limits<std::uint64_t>::max()) return 0;
        return ++next_identity;
    }
    static void observe(void *data, const Event &event) noexcept {
        auto &self = *static_cast<Fence *>(data);
        auto *old_context = self.callback_context;
        const auto *old_event = self.callback_event;
        self.callback_context = event.context;
        self.callback_event = &event;
        try {
            self.event(event);
        } catch (...) {
            self.invalidate_all();
        }
        self.callback_context = old_context;
        self.callback_event = old_event;
    }
    void invalidate_all() noexcept {
        if (revoking) return;
        revoking = true;
        if (shared.installed && api) api->invalidate(shared.plugin, {});
        for (auto &output : outputs)
            if (output.used) revoke_admission(output);
        revoking = false;
    }
    void event(const Event &event);

    explicit Fence(Shared &state) : shared(state) {
        using Query = const API *(*)(std::uint32_t, std::size_t) noexcept;
        auto symbol = dlsym(RTLD_DEFAULT, "hyprland_continuation_fence");
        Query query = nullptr;
        static_assert(sizeof(query) == sizeof(symbol));
        std::memcpy(&query, &symbol, sizeof(query));
        if (query) {
            const auto candidate = query(HYPRLAND_CONTINUATION_FENCE_ABI, sizeof(API));
            if (candidate && candidate->abi == HYPRLAND_CONTINUATION_FENCE_ABI &&
                candidate->size == sizeof(API) && candidate->subscribe && candidate->unsubscribe &&
                candidate->invalidate && candidate->queue && candidate->paint &&
                candidate->stageOwner && candidate->tagTransformer && candidate->routeEligible &&
                candidate->acceptBody && candidate->requestFullDamage)
                api = candidate;
        }
    }
};

void CHyprFenceContinuationOutput::Fence::event(const Event &event) {
    using E = Render::Continuation::eEvent;
    using R = Render::Continuation::eResult;
    using Mode = Render::Continuation::eCommitMode;
    const auto monitor = event.monitor.lock();
    if (!monitor) return;
    const auto monitor_id = shared.port.monitor_identity(monitor);
    if (!monitor_id) return;
    const OutputEpoch epoch{monitor_id, event.submission.incarnation};
#if defined(HYPRIMATE_HAS_SCENE_CAPTURE_FENCE) && defined(HYPRIMATE_CONTINUATION_WITNESS)
    if (event.kind == E::ACQUIRED || event.kind == E::REVOKED || event.kind == E::COMPOSED ||
        event.kind == E::RESULT)
        scene_crop.clear();
#endif

    if (event.kind == E::ACQUIRED) {
        if ((!event.admitted && !event.fullRepair) || !event.submission.incarnation ||
            !event.submission.serial || !event.submission.epoch || !event.submission.output ||
            !event.submission.swapchain || !event.submission.buffer ||
            !event.submission.renderbuffer || !event.submission.resources ||
            !event.submission.scene || !event.submission.context || !event.submission.backend ||
            !event.submission.eglDisplay || !event.submission.eglContext ||
            !event.submission.pass || !event.submission.mainFB || !event.submission.mainColor ||
            !event.submission.outFB)
            return;
        const Frame *frame = nullptr;
        for (const auto &item : shared.frames)
            if (item.monitor.lock() == monitor) {
                frame = &item;
                break;
            }
        if (!frame || !frame->stamp.frame || frame->stamp.monitor != monitor_id) return;
        for (auto &old : outputs) {
            if (!old.used || old.witness.output.monitor != monitor_id ||
                old.witness.output.incarnation >= epoch.incarnation)
                continue;
            shared.broker.revoke_output(old.witness.output);
            for (auto &sample : shared.observations.worker_samples)
                if (sample.token && sample.stamp.monitor == monitor_id)
                    shared.observations.cancel_sample(sample);
            for (auto &item : shared.observations.pending)
                if (item.used && item.owner_proven && item.stamp.monitor == monitor_id) {
                    shared.broker.revoke_staged(item.staged);
                    item = {};
                }
            if (old.active) revoke_admission(old);
            if (!old.composed && !shared.broker.erase_debt(old.witness.output)) old = {};
        }
        auto *output = find_epoch(epoch);
        bool created = false;
        if (!output) {
            for (auto &item : outputs)
                if (!item.used) {
                    item.used = true;
                    item.monitor = event.monitor;
                    for (auto &id : item.stable) id = identity();
                    output = &item;
                    created = true;
                    break;
                }
        }
        if (!output) return;
        if (output->active || output->composed ||
            std::ranges::any_of(output->stable, [](auto id) { return !id; })) {
            if (created) *output = {};
            return;
        }
        const auto &native = event.submission;
        SubmissionWitness witness{
            .output = epoch,
            .serial = native.serial,
            .model_frame = frame->stamp.frame,
            .exclusion_epoch = native.epoch,
            .physical_output = output->stable[0],
            .swapchain = output->stable[1],
            .buffer = identity(),
            .renderbuffer = identity(),
            .regular_workspace = shared.port.workspace_identity(monitor->m_activeWorkspace),
            .special_workspace = shared.port.workspace_identity(monitor->m_activeSpecialWorkspace),
            .scene_resources = output->stable[2],
            .context = output->stable[3],
            .backend = output->stable[4],
            .egl_owner = output->stable[5],
            .primary_pass = output->stable[6],
            .main_fb = identity(),
            .main_color = identity(),
            .out_fb = identity(),
            .logical_x = monitor->m_position.x,
            .logical_y = monitor->m_position.y,
            .logical_width = monitor->m_size.x,
            .logical_height = monitor->m_size.y,
            .scale = native.scale,
            .width = native.width,
            .height = native.height,
            .transform = static_cast<std::uint8_t>(native.transform),
            .time = frame->stamp.now,
        };
        if (!shared.broker.acquire_submission(witness,
                {.collect = event.admitted,
                    .full_repair = event.fullRepair,
                    .fence_available = true})) {
            if (created) *output = {};
            return;
        }
        output->native = native;
        output->witness = witness;
        output->active = true;
        output->commit_mode = Mode::NONE;
        const bool work =
            event.admitted && std::ranges::any_of(shared.scopes, [&](const auto &scope) {
                return scope && shared.broker.scope_needs_tick(*scope, witness);
            });
        output->full_damage =
            work && event.context && api->requestFullDamage(shared.plugin, *event.context, native);
        if (work && !output->full_damage) {
            revoke_admission(*output);
            api->invalidate(shared.plugin, event.monitor);
            return;
        }
        if (shared.callbacks) {
            const auto admitted = Admission{.collect = event.admitted,
                .full_repair = event.fullRepair,
                .fence_available = true};
            shared.callbacks->on_acquired(witness, admitted);
        }
        if (!shared.installed || !output->active || output->witness != witness) return;

        if (!event.admitted) return;
        for (auto &item : shared.observations.pending) {
            if (!item.used || !item.approved || item.sample.model_frame != witness.model_frame ||
                item.stamp.monitor != monitor_id ||
                item.staged.kind != PublicationKind::ApprovedPrepaintObservation)
                continue;
            if (shared.observations.refuse_sealed(item)) continue;
            const auto same_box = [](const hyprimate::Box &a, const hyprimate::Box &b) {
                return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
            };
            ScopeKey scope{};
            bool valid = shared.port.session_unlocked();
            bool security_revoked = !valid;
            if (item.retained) {
                const auto now = shared.port.continuation_close_facts(item.fadeout.fadeout);
                const auto privacy = shared.port.owner_privacy(item.window);
                security_revoked |= privacy.state == OwnerPrivacyState::Unknown ||
                                    privacy.protected_owner || (now && now->no_screen_share);
#ifdef HYPRIMATE_DIAGNOSTICS
                if (valid && now && now->alive && now->image_available && now->no_screen_share) {
                    const auto *decl = shared.declaration(
                        item.staged.producer.prepared_generation, item.staged.declaration);
                    if (decl && decl->observation_scope ==
                                    hyprimate::shader::ContinuationObservationScope::CurrentOutput)
                        SCOPED_RECEIPT("scoped observation denied reason=protected");
                }
#endif
                const auto &before = item.fadeout;
                valid =
                    valid && now && now->alive && now->image_available && !now->no_screen_share &&
                    now->continuation_owner && before.continuation_owner &&
                    *now->continuation_owner == *before.continuation_owner &&
                    now->continuation_owner->unambiguous &&
                    now->continuation_owner->window == item.window &&
                    shared.close_producer(*now->continuation_owner, item.staged.producer) &&
                    now->monitor == before.monitor && now->workspace == before.workspace &&
                    now->workspace_bound == before.workspace_bound && now->scale == before.scale &&
                    now->blurred == before.blurred && now->pre_blur == before.pre_blur &&
                    now->pre_blur_info == before.pre_blur_info &&
                    same_box(now->native_box, before.native_box) &&
                    now->image_size.x == before.image_size.x &&
                    now->image_size.y == before.image_size.y;
                if (valid) scope = now->continuation_owner->scope;
            } else {
                const auto now = shared.port.observe_id(item.window);
                security_revoked |= now && now->no_screen_share;
#ifdef HYPRIMATE_DIAGNOSTICS
                if (valid && now && now->mapped && !now->hidden && now->no_screen_share) {
                    const auto *decl = shared.declaration(
                        item.staged.producer.prepared_generation, item.staged.declaration);
                    if (decl && decl->observation_scope ==
                                    hyprimate::shader::ContinuationObservationScope::CurrentOutput)
                        SCOPED_RECEIPT("scoped observation denied reason=protected");
                }
#endif
                const auto &before = item.observation;
                valid = valid && now && now->mapped && !now->hidden && !now->no_screen_share &&
                        now->workspace_visible && !now->workspace_moving &&
                        now->window == before.window && now->monitor == before.monitor &&
                        now->workspace == before.workspace && now->pinned == before.pinned &&
                        now->scale == before.scale && same_box(now->body, before.body) &&
                        same_box(now->capture, before.capture) &&
                        same_box(now->screen, before.screen) &&
                        now->workspace_offset.x == before.workspace_offset.x &&
                        now->workspace_offset.y == before.workspace_offset.y &&
                        now->floating_offset.x == before.floating_offset.x &&
                        now->floating_offset.y == before.floating_offset.y;
                if (valid) {
                    if (now->pinned)
                        scope = {ScopeKind::Pinned, 0};
                    else if (now->workspace && now->workspace == witness.special_workspace)
                        scope = {ScopeKind::Special, now->workspace};
                    else
                        scope = {ScopeKind::Regular, now->workspace};
                }
            }
            if (!valid) {
                if (security_revoked || item.geometry.completed)
                    shared.broker.revoke_producer(item.staged.producer);
                else
                    shared.broker.discard_staged(item.staged);
                item = {};
                continue;
            }
            if ((scope.kind == ScopeKind::Regular &&
                    scope.workspace != witness.regular_workspace) ||
                (scope.kind == ScopeKind::Special &&
                    scope.workspace != witness.special_workspace) ||
                (scope.kind != ScopeKind::Pinned && !scope.workspace)) {
                shared.broker.discard_staged(item.staged);
                if (item.geometry.completed) shared.broker.revoke_producer(item.staged.producer);
                item = {};
                continue;
            }

            const auto *decl = shared.declaration(
                item.staged.producer.prepared_generation, item.staged.declaration);
            const bool current_only =
                decl && decl->observation_scope ==
                            hyprimate::shader::ContinuationObservationScope::CurrentOutput;
            const auto overlaps =
                current_only
                    ? shared.port.monitors_overlapping(item.geometry.footprint)
                    : decltype(shared.port.monitors_overlapping(item.geometry.footprint)){};
            if (current_only &&
                !current_output_footprint(item.geometry.footprint, witness, overlaps)) {
#ifdef HYPRIMATE_DIAGNOSTICS
                if (std::ranges::any_of(
                        overlaps, [&](auto id) { return id != witness.output.monitor; }))
                    SCOPED_RECEIPT("scoped observation denied reason=overlap");
                else if (!current_output_footprint(
                             item.geometry.footprint, witness, std::array{witness.output.monitor}))
                    SCOPED_RECEIPT("scoped observation denied reason=containment");
                else
                    SCOPED_RECEIPT("scoped observation denied reason=output");
#endif
                shared.broker.discard_staged(item.staged);
                if (item.geometry.completed) shared.broker.revoke_producer(item.staged.producer);
                item = {};
                continue;
            }

            std::array<ObservationRoute, ContinuationBroker::MAX_AGGREGATES> routes{};
            std::size_t count = 0;
            bool ready = true;
            for (const auto destination :
                shared.port.monitors_overlapping(item.geometry.footprint)) {
                Output *target = nullptr;
                for (auto &candidate : outputs) {
                    if (!candidate.used || candidate.witness.output.monitor != destination ||
                        !candidate.monitor)
                        continue;
                    std::uint64_t incarnation = 0, exclusion = 0;
                    if (api->routeEligible(
                            shared.plugin, candidate.monitor, &incarnation, &exclusion) &&
                        candidate.witness.output.incarnation == incarnation &&
                        candidate.witness.exclusion_epoch == exclusion)
                        target = &candidate;
                }
                if (!target || count == routes.size() ||
                    (current_only && target->witness.output != witness.output)) {
                    ready = false;
                    break;
                }
                ScopeKey destination_scope{scope.kind, 0};
                if (scope.kind == ScopeKind::Regular)
                    destination_scope.workspace = target->witness.regular_workspace;
                if (scope.kind == ScopeKind::Special &&
                    target->witness.special_workspace != scope.workspace)
                    continue;
                if (scope.kind == ScopeKind::Special)
                    destination_scope.workspace = target->witness.special_workspace;
                if (scope.kind != ScopeKind::Pinned && !destination_scope.workspace) {
                    ready = false;
                    break;
                }
                if (current_only && destination_scope != scope) {
                    ready = false;
                    break;
                }
                if (current_only &&
                    !shared.reserve_scope({{item.staged.producer.prepared_generation,
                                               item.staged.declaration,
                                               target->witness.output},
                        destination_scope})) {
                    ready = false;
                    break;
                }
                routes[count++] = {target->witness.output,
                    target->witness.exclusion_epoch,
                    destination_scope,
                    witness.time + std::chrono::seconds(2)};
            }
            if (ready && count &&
                shared.broker.accept_observation({item.staged,
                    witness,
                    scope,
                    {routes.data(), count},
                    item.progress,
                    item.geometry.event_seed,
                    true})) {
                auto *last = shared.accepted(item);
                if (!last || (current_only && !shared.observations.remember(item,
                                                  {{item.staged.producer.prepared_generation,
                                                       item.staged.declaration,
                                                       witness.output},
                                                      scope},
                                                  witness))) {
                    shared.broker.revoke_producer(item.staged.producer);
                    if (current_only)
                        shared.retire_scope({{item.staged.producer.prepared_generation,
                                                 item.staged.declaration,
                                                 witness.output},
                            scope});
                } else {
                    for (std::size_t i = 0; i < count; ++i)
                        shared.remember_scope(item.staged.producer,
                            item.staged.declaration,
                            routes[i].output,
                            routes[i].scope);
                    *last = {
                        item.staged.revision, item.geometry.event_seed, item.progress, true, false};
                    const auto kind = item.geometry.completed ? ProducerNoticeKind::Completed
                                                              : ProducerNoticeKind::Progress;
                    const bool notified = shared.broker.publish_notice({item.staged.producer,
                        item.staged.declaration,
                        item.staged.revision,
                        kind,
                        item.progress,
                        item.geometry.event_seed});
                    last->finished = notified && item.geometry.completed;
                    if (!notified) shared.broker.revoke_producer(item.staged.producer);
#ifdef HYPRIMATE_DIAGNOSTICS
                    if (current_only && notified)
                        std::fprintf(stderr,
                            "[hyprimate] scoped observation accepted reason=current_output "
                            "owner=%llu revision=%llu\n",
                            static_cast<unsigned long long>(item.window),
                            static_cast<unsigned long long>(item.staged.revision.value));
#endif
                }
                item = {};
            } else {
                shared.broker.discard_staged(item.staged);
                if (item.geometry.completed) shared.broker.revoke_producer(item.staged.producer);
                item = {};
            }
        }
        return;
    }

    auto *output = find_native(event.submission, monitor);
    if (!output) return;
#if defined(HYPRIMATE_HAS_SCENE_CAPTURE_FENCE) && defined(HYPRIMATE_CONTINUATION_WITNESS)
    if (event.kind == E::PRE_OWNER) {
        if (output->active && event.context && real_route(*output, *event.context))
            capture_scene(event);
        return;
    }
#endif
#if defined(HYPRLAND_CONTINUATION_OWNER_DETACH) && defined(HYPRIMATE_CONTINUATION_WITNESS)
    if (event.kind == E::OWNER_DETACHED) {
        const auto window = shared.port.identity(event.owner);
        const bool known = window && std::ranges::any_of(shared.owners, [&](const auto &owner) {
            if (!owner.used || owner.window != window) return false;
            for (std::size_t i = 0; i < shared.scopes.size(); ++i)
                if (owner.scopes[i] && shared.scopes[i] &&
                    shared.scopes[i]->key.output == output->witness.output &&
                    shared.scopes[i]->key.declaration < owner.accepted.size() &&
                    owner.accepted[shared.scopes[i]->key.declaration].valid)
                    return true;
            return false;
        });
        if (!shared.continuation_witness.body_witness() || !known || !event.cleanupSerial ||
            event.oldSubmission != event.submission || !shared.port.session_unlocked() ||
            !shared.broker.begin_owner_detach(output->witness, event.cleanupSerial)) {
            revoke_admission(*output);
            return;
        }
        output->detach_cleanup = event.cleanupSerial;
        output->detached_window = window;
        output->detach_submission = event.submission;
        for (auto &sample : shared.observations.worker_samples)
            if (sample.token && sample.window == window) shared.observations.cancel_sample(sample);
        for (auto &item : shared.observations.pending)
            if (item.used && item.window == window) {
                shared.broker.revoke_staged(item.staged);
                item = {};
            }
        return;
    }
#elif defined(HYPRLAND_CONTINUATION_OWNER_DETACH)
    if (event.kind == E::OWNER_DETACHED) {
        revoke_admission(*output);
        return;
    }
#endif
    if (event.kind == E::REVOKED) {
        revoke_admission(*output);
    } else if (event.kind == E::BODY && output->active && shared.callbacks && event.owner) {
        const auto witness = output->witness;
        const auto window = shared.port.identity(event.owner);
#ifdef HYPRIMATE_CONTINUATION_WITNESS
        if (shared.continuation_witness.body_witness()) {
            if (body.witness != witness || !body.placement_token || body.accepted || body.event ||
                !window || !event.admitted || event.token || !event.damage ||
                event.damage->empty() || !event.context || !body_route(witness, *event.context))
                return;
            if (window != body.window) {
                shared.continuation_witness.body_denied(witness.output.monitor,
                    witness.output.incarnation,
                    witness.serial,
                    witness.exclusion_epoch,
                    window);
                return;
            }
            if (active(witness) != output || body.witness != witness || !body_owner(*output, event))
                return;
            body.event = &event;
            shared.callbacks->on_body(witness, window);
            if (body.event == &event) body.event = nullptr;
            return;
        }
#endif
        if (window) shared.callbacks->on_body(witness, window);
    } else if (event.kind == E::DRAW && output->active && shared.callbacks && event.damage) {
        std::array<hyprimate::Box, 64> rectangles{};
        std::size_t count = 0;
        bool overflow = false;
        event.damage->forEachRect([&](const auto &rect) {
            if (count == rectangles.size()) {
                overflow = true;
                return;
            }
            rectangles[count++] = {double(rect.x1),
                double(rect.y1),
                double(rect.x2 - rect.x1),
                double(rect.y2 - rect.y1)};
        });
        if (overflow) {
            api->invalidate(shared.plugin, event.monitor);
            return;
        }
        const auto witness = output->witness;
        shared.callbacks->on_draw(witness, event.token, {rectangles.data(), count});
    } else if (event.kind == E::OWNER_ACCEPTED && output->active && event.admitted &&
               event.damage && !event.damage->empty()) {
        const auto owner = event.owner.lock();
        for (auto &sample : shared.observations.worker_samples) {
            if (!sample.token || sample.kind != PublicationKind::AcceptedOwnerDraw ||
                sample.token != event.token || !owner ||
                sample.window != shared.port.identity(event.owner) || !sample.approved ||
                !sample.geometry.owner_requested ||
                sample.sample.model_frame != output->witness.model_frame ||
                sample.stamp.monitor != output->witness.output.monitor ||
                Clock::now() >= sample.expires)
                continue;
            const auto current = shared.port.observe(event.owner);
            const auto &before = sample.observation;
            if (!current || !shared.port.session_unlocked() || current->no_screen_share ||
                !current->mapped || current->hidden || !current->workspace_visible ||
                current->workspace_moving || current->monitor != before.monitor ||
                current->workspace != before.workspace || current->pinned != before.pinned ||
                current->scale != before.scale || current->capture.x != before.capture.x ||
                current->capture.y != before.capture.y || current->capture.w != before.capture.w ||
                current->capture.h != before.capture.h ||
                current->workspace_offset.x != before.workspace_offset.x ||
                current->workspace_offset.y != before.workspace_offset.y ||
                current->floating_offset.x != before.floating_offset.x ||
                current->floating_offset.y != before.floating_offset.y) {
                shared.observations.cancel_sample(sample);
                continue;
            }
            const auto scope =
                current->pinned ? ScopeKey{ScopeKind::Pinned, 0}
                                : ScopeKey{current->workspace == output->witness.special_workspace
                                               ? ScopeKind::Special
                                               : ScopeKind::Regular,
                                      current->workspace};
            if (shared.broker.prove_reserved_owner(
                    sample.reservation.producer, sample.token, output->witness, scope)) {
                sample.owner_proof = output->witness;
                sample.owner_scope = scope;
                shared.continuation_witness.worker_proof(sample.token,
                    sample.window,
                    sample.sample.model_frame,
                    sample.reservation.revision.value,
                    output->witness.output.monitor,
                    output->witness.output.incarnation,
                    output->witness.serial,
                    output->witness.exclusion_epoch);
            }
        }
        for (auto &item : shared.observations.pending) {
            if (!item.used || item.staged.kind != PublicationKind::AcceptedOwnerDraw ||
                item.native_token != event.token || !owner ||
                item.window != shared.port.identity(event.owner) ||
                ((!item.owner_proven && item.sample.model_frame != output->witness.model_frame) ||
                    (item.owner_proven && (item.proof_output != output->witness.output ||
                                              Clock::now() >= item.expires))))
                continue;
            const auto current = shared.port.observe(event.owner);
            const auto &before = item.observation;
            if (!item.approved || !item.geometry.owner_requested || !current ||
                !shared.port.session_unlocked() || current->no_screen_share || !current->mapped ||
                current->hidden || !current->workspace_visible ||
                current->monitor != output->witness.output.monitor ||
                current->workspace != before.workspace || current->pinned != before.pinned ||
                current->scale != before.scale || current->capture.x != before.capture.x ||
                current->capture.y != before.capture.y || current->capture.w != before.capture.w ||
                current->capture.h != before.capture.h ||
                current->workspace_offset.x != before.workspace_offset.x ||
                current->workspace_offset.y != before.workspace_offset.y ||
                current->floating_offset.x != before.floating_offset.x ||
                current->floating_offset.y != before.floating_offset.y) {
                if (!shared.port.session_unlocked() || (current && current->no_screen_share))
                    shared.broker.revoke_producer(item.staged.producer);
                else
                    shared.broker.discard_staged(item.staged);
                item = {};
                continue;
            }
            const auto scope =
                current->pinned ? ScopeKey{ScopeKind::Pinned, 0}
                                : ScopeKey{current->workspace == output->witness.special_workspace
                                               ? ScopeKind::Special
                                               : ScopeKind::Regular,
                                      current->workspace};
            if (item.owner_proven && item.proof_scope != scope) {
                shared.broker.discard_staged(item.staged);
                item = {};
                continue;
            }
            const auto &w = output->witness;
            const ScopedContinuation partition{
                {item.staged.producer.prepared_generation, item.staged.declaration, w.output},
                scope};
            const bool visible =
                scope.kind == ScopeKind::Pinned ||
                (scope.workspace &&
                    scope.workspace == (scope.kind == ScopeKind::Special ? w.special_workspace
                                                                         : w.regular_workspace));
#ifdef HYPRIMATE_CONTINUATION_WITNESS
            if (shared.continuation_witness.body_witness()) {
                shared.prune_body_reservations();
                // The private BODY partition may contain several event epochs
                // only when all of them belong to the same native owner.
                bool selected_other = false;
                for (std::size_t i = 0; i < shared.scopes.size(); ++i) {
                    if (!shared.scopes[i] || *shared.scopes[i] != partition) continue;
                    selected_other = std::ranges::any_of(shared.owners, [&](const auto &entry) {
                        return entry.used && entry.scopes[i] && entry.window != item.window;
                    });
                    break;
                }
                if (selected_other) {
                    shared.broker.discard_staged(item.staged);
                    item = {};
                    continue;
                }
            }
#endif
            if (visible && shared.reserve_scope(partition) &&
                shared.broker.accept_owner({item.staged,
                    w,
                    scope,
                    OwnerDrawProof::FinalMappedBody,
                    item.progress,
                    item.geometry.event_seed,
                    true})) {
                if (auto *last = shared.accepted(item)) {
                    *last = {
                        item.staged.revision, item.geometry.event_seed, item.progress, true, false};
                    shared.remember_scope(item.staged.producer,
                        item.staged.declaration,
                        output->witness.output,
                        scope);
                    const bool notified = shared.broker.publish_notice({item.staged.producer,
                        item.staged.declaration,
                        item.staged.revision,
                        ProducerNoticeKind::Progress,
                        item.progress,
                        item.geometry.event_seed});
                    if (!notified) shared.broker.revoke_producer(item.staged.producer);
#ifdef HYPRIMATE_DIAGNOSTICS
                    if (notified)
                        std::fprintf(stderr,
                            "[hyprimate] continuation accepted owner=%llu producer=%llu "
                            "revision=%llu generation=%llu declaration=%u\n",
                            static_cast<unsigned long long>(item.window),
                            static_cast<unsigned long long>(item.native_token),
                            static_cast<unsigned long long>(item.staged.revision.value),
                            static_cast<unsigned long long>(
                                item.staged.producer.prepared_generation),
                            unsigned(item.staged.declaration));
#endif
                    if (notified)
                        shared.continuation_witness.body_publication(w.output.monitor,
                            w.output.incarnation,
                            w.serial,
                            w.exclusion_epoch,
                            item.window,
                            item.native_token,
                            item.staged.revision.value,
                            item.staged.producer.prepared_generation,
                            unsigned(item.staged.declaration),
                            scope.workspace,
                            unsigned(scope.kind));
                } else
                    shared.broker.revoke_producer(item.staged.producer);
            } else {
                shared.broker.discard_staged(item.staged);
            }
            item = {};
        }
    } else if (event.kind == E::COMPOSED && output->active) {
        if (event.commitID ||
            (event.commitMode != Mode::SYNCHRONOUS && event.commitMode != Mode::ASYNCHRONOUS) ||
            (event.admitted && (!shared.validate_observations(output->witness) ||
                                   !shared.broker.seal_collection(output->witness)))) {
            revoke_admission(*output);
            api->invalidate(shared.plugin, event.monitor);
            return;
        }
        const CompositionReceipt receipt{output->witness,
            event.commitMode == Mode::SYNCHRONOUS ? std::optional<std::uint64_t>{0} : std::nullopt,
            {}};
        output->composed = shared.broker.composed(receipt);
        output->active = false;
        if (!output->composed) {
            revoke_admission(*output);
            api->invalidate(shared.plugin, event.monitor);
            return;
        }
        output->commit_mode = event.commitMode;
        if (shared.callbacks) shared.callbacks->on_composed(receipt);
    } else if (event.kind == E::QUEUED && output->composed &&
               output->commit_mode == Mode::ASYNCHRONOUS &&
               event.commitMode == Mode::ASYNCHRONOUS) {
        if (shared.broker.commit_queued(output->witness, event.commitID) && shared.callbacks)
            shared.callbacks->on_queued(output->witness, event.commitID);
    } else if (event.kind == E::RESULT &&
               (event.result == R::COMMITTED || event.result == R::FAILED ||
                   event.result == R::REJECTED)) {
        const auto w = output->witness;
        if (event.commitMode == Mode::NONE) {
            if (event.commitID || event.result == R::COMMITTED ||
                (output->composed && !shared.broker.cancel_unassociated(w)))
                return;
            output->composed = false;
            output->commit_mode = Mode::NONE;
            revoke_admission(*output);
            if (shared.broker.erase_debt(w.output)) api->invalidate(shared.plugin, event.monitor);
            return;
        }
        if (!output->composed || output->commit_mode != event.commitMode ||
            (event.commitMode == Mode::SYNCHRONOUS ? event.commitID != 0 : event.commitID == 0))
            return;
        const CommitReceipt receipt{w, event.commitID, event.result == R::COMMITTED};
#ifdef HYPRIMATE_CONTINUATION_WITNESS
        if (body.witness == w) body = {};
#endif
        const bool observations_valid = !receipt.success || shared.validate_observations(w);
        if (!shared.broker.commit_result(receipt)) return;
        if (!observations_valid) {
            output->composed = false;
            output->commit_mode = Mode::NONE;
            revoke_admission(*output);
            api->invalidate(shared.plugin, event.monitor);
            return;
        }
        output->composed = false;
        output->commit_mode = Mode::NONE;
        if (receipt.success) result_authority = receipt;
        if (shared.callbacks) shared.callbacks->on_result(receipt);
        result_authority.reset();
        for (auto &tick : shared.ticks)
            if (tick && tick->continuation.key.output == w.output && tick->submission == w.serial)
                tick.reset();
    } else if (event.kind == E::CLEANUP_TRANSFERRED || event.kind == E::CLEANUP_COMPLETED) {
        const OutputEpoch old{monitor_id, event.oldSubmission.incarnation};
#if defined(HYPRLAND_CONTINUATION_OWNER_DETACH) && defined(HYPRIMATE_CONTINUATION_WITNESS)
        if (output->detach_cleanup) {
            if (event.kind == E::CLEANUP_TRANSFERRED) return;
            std::uint64_t incarnation = 0, exclusion = 0;
            const auto debt = shared.broker.erase_debt(old);
            if (event.cleanupSerial != output->detach_cleanup ||
                event.oldSubmission != output->detach_submission || old != output->witness.output ||
                event.result != R::COMMITTED || !event.fullRepair || !debt ||
                !shared.port.session_unlocked() ||
                !shared.broker.acknowledge_native_cleanup({old,
                    debt->revision,
                    output->witness,
                    event.cleanupSerial,
                    NativeCleanupKind::Completed}) ||
                !api->routeEligible(shared.plugin, event.monitor, &incarnation, &exclusion) ||
                incarnation != old.incarnation || exclusion != output->witness.exclusion_epoch ||
                !shared.broker.finish_owner_detach(output->witness, event.cleanupSerial)) {
                revoke_admission(*output);
                return;
            }
            bool notified = true;
            for (auto &owner : shared.owners)
                if (owner.used && owner.window == output->detached_window)
                    for (std::size_t declaration = 0; declaration < owner.accepted.size();
                        ++declaration) {
                        auto &last = owner.accepted[declaration];
                        if (!last.valid) continue;
                        if (last.pending_interrupt) {
                            last.finished = shared.broker.publish_notice({owner.producer,
                                static_cast<std::uint8_t>(declaration),
                                last.revision,
                                ProducerNoticeKind::Interrupted,
                                last.progress,
                                last.event_seed});
                            last.pending_interrupt = false;
                            notified &= last.finished;
                        }
                        const bool detached = shared.broker.publish_notice({owner.producer,
                            static_cast<std::uint8_t>(declaration),
                            last.revision,
                            ProducerNoticeKind::OwnerDetached,
                            last.progress,
                            last.event_seed});
                        notified &= detached;
#ifdef HYPRIMATE_DIAGNOSTICS
                        if (detached)
                            std::fprintf(stderr,
                                "[hyprimate] continuation detached owner=%llu producer=%llu "
                                "revision=%llu generation=%llu declaration=%u\n",
                                static_cast<unsigned long long>(owner.window),
                                static_cast<unsigned long long>(owner.native_token),
                                static_cast<unsigned long long>(last.revision.value),
                                static_cast<unsigned long long>(owner.producer.prepared_generation),
                                unsigned(declaration));
#endif
                    }
            if (notified)
                for (auto &owner : shared.owners)
                    if (owner.used && owner.window == output->detached_window)
                        owner.detached = true;
            output->detach_cleanup = 0;
            output->detached_window = 0;
            output->detach_submission = {};
            if (!notified) revoke_admission(*output);
            return;
        }
#endif
        if (const auto debt = shared.broker.erase_debt(old); debt && event.cleanupSerial) {
            const bool acknowledged = shared.broker.acknowledge_native_cleanup({old,
                debt->revision,
                output->witness,
                event.cleanupSerial,
                event.kind == E::CLEANUP_TRANSFERRED ? NativeCleanupKind::Transferred
                                                     : NativeCleanupKind::Completed});
#ifdef HYPRIMATE_DIAGNOSTICS
            if (acknowledged)
                std::fprintf(stderr,
                    "[hyprimate] continuation cleanup output=%llu incarnation=%llu "
                    "debt_remaining=%u completed=%u\n",
                    static_cast<unsigned long long>(old.monitor),
                    static_cast<unsigned long long>(old.incarnation),
                    unsigned(shared.broker.erase_debt(old).has_value()),
                    unsigned(event.kind == E::CLEANUP_COMPLETED));
#else
            (void)acknowledged;
#endif
        }
    }
}

CHyprFenceContinuationOutput::CHyprFenceContinuationOutput(
    void *plugin, CHyprWindowPort &port, ContinuationBroker &broker)
    : CHyprContinuationBase(plugin, port, broker), m_fence(std::make_unique<Fence>(*m)) {
}

CHyprFenceContinuationOutput::~CHyprFenceContinuationOutput() {
    shutdown();
}

bool CHyprFenceContinuationOutput::capable() const noexcept {
    return m_fence->api != nullptr;
}

bool CHyprFenceContinuationOutput::install() noexcept {
    if (m->installed || !m->callbacks || !m_fence->api ||
        !m_fence->api->subscribe(m->plugin, m_fence.get(), &Fence::observe))
        return false;
    m->installed = true;
    // Every existing plugin transformer must become native-owned before any
    // detached work is admitted. Partial tagging is rolled back by unsubscribe.
    for (const auto &window : Desktop::windowState()->windows()) {
        if (!window) continue;
        auto *transformer = window->effects().transformers()->get<CAnimationTransformer>();
        if (transformer &&
            !m_fence->api->tagTransformer(m->plugin, PHLWINDOWREF{window}, transformer)) {
            shutdown();
            return false;
        }
    }
    return true;
}
void CHyprFenceContinuationOutput::shutdown() noexcept {
    if (!m->installed) return;
    revoke_producers();
    CHyprFenceContinuationOutput::invalidate({});
    finish_revoke();
    if (m->installed) m_fence->api->unsubscribe(m->plugin);
    m->installed = false;
}

bool CHyprFenceContinuationOutput::defer_interrupt(WindowId window) const noexcept {
    return std::ranges::any_of(m_fence->outputs, [&](const auto &output) {
        return output.detach_cleanup && output.detached_window == window;
    });
}

std::optional<CHyprFenceContinuationOutput::LowerSceneCrop>
CHyprFenceContinuationOutput::lower_scene(Render::CRenderContext &ctx,
    const PHLWINDOWREF &owner,
    const hyprimate::Box &rect,
    const SP<Render::IFramebuffer> &target) noexcept {
#if defined(HYPRIMATE_HAS_SCENE_CAPTURE_FENCE) && defined(HYPRIMATE_CONTINUATION_WITNESS)
    auto &crop = m_fence->scene_crop;
    if (!m->installed || !m_fence->api || !m_fence->api->validateScene || !crop.texture || !owner ||
        crop.owner != owner || !hyprimate::is_usable(rect) || !m->port.session_unlocked() ||
        !ctx.m_data.mainFB || !target ||
        !hyprimate::shader::hyprland::same_encoding(ctx.m_data.mainFB, target) ||
        !crop.gl_owner.ensure_current())
        return std::nullopt;
    const auto submission = crop.submission;
    if (!m_fence->api->validateScene(m->plugin, ctx, submission, owner) || !crop.texture ||
        crop.submission != submission || crop.owner != owner)
        return std::nullopt;
    const auto observation = m->port.observe(owner);
    const auto &before = crop.observation;
    if (!observation || !observation->mapped || observation->hidden ||
        observation->no_screen_share || !observation->workspace_visible ||
        observation->workspace_moving || observation->monitor != before.monitor ||
        observation->workspace != before.workspace || observation->pinned != before.pinned ||
        observation->scale != before.scale || observation->capture.x != before.capture.x ||
        observation->capture.y != before.capture.y || observation->capture.w != before.capture.w ||
        observation->capture.h != before.capture.h ||
        observation->workspace_offset.x != before.workspace_offset.x ||
        observation->workspace_offset.y != before.workspace_offset.y ||
        observation->floating_offset.x != before.floating_offset.x ||
        observation->floating_offset.y != before.floating_offset.y || rect.x < crop.physical.x ||
        rect.y < crop.physical.y || rect.x + rect.w > crop.physical.x + crop.physical.w ||
        rect.y + rect.h > crop.physical.y + crop.physical.h)
        return std::nullopt;
    return LowerSceneCrop{crop.texture, crop.physical, crop.bytes};
#else
    (void)ctx;
    (void)owner;
    (void)rect;
    (void)target;
    return std::nullopt;
#endif
}

void CHyprFenceContinuationOutput::plan(const PHLMONITOR &monitor,
    Render::CRenderContext &ctx,
    hyprimate::shader::ContinuationPlanStage stage) noexcept {
    if (!m->installed || !m->callbacks || m_fence->planning || m_fence->callback_event || !monitor)
        return;
    if (stage != hyprimate::shader::ContinuationPlanStage::PostWallpaper &&
        stage != hyprimate::shader::ContinuationPlanStage::PostWindows)
        return;
    for (auto &out : m_fence->outputs) {
        if (!out.used || !out.active || out.monitor.lock() != monitor ||
            out.native.context != reinterpret_cast<std::uintptr_t>(&ctx) ||
            out.native.pass != reinterpret_cast<std::uintptr_t>(&ctx.m_pass))
            continue;
        const auto witness = out.witness;
#ifdef HYPRIMATE_CONTINUATION_WITNESS
        if (body_witness() &&
            (stage != hyprimate::shader::ContinuationPlanStage::PostWindows ||
                !m_fence->body_route(witness, ctx) || m_fence->active(witness) != &out))
            return;
#endif
        m_fence->planning = true;
        m_fence->plan_context = &ctx;
        m_fence->plan_output = &out;
        m_fence->plan_stage = stage;
        m->callbacks->on_plan(witness, stage);
        m_fence->planning = false;
        m_fence->plan_context = nullptr;
        m_fence->plan_output = nullptr;
        return;
    }
}

void CHyprFenceContinuationOutput::invalidate(const PHLMONITORREF &monitor) noexcept {
    for (auto &output : m_fence->outputs) {
        if (!output.used || (monitor && output.monitor != monitor)) continue;
        m_fence->revoke_admission(output);
    }
    if (m->installed && m_fence->api) m_fence->api->invalidate(m->plugin, monitor);
}

void CHyprFenceContinuationOutput::remove_monitor(const PHLMONITOR &monitor) noexcept {
    if (!m->installed || !monitor) return;
    const auto id = m->port.monitor_identity(monitor);
    invalidate(PHLMONITORREF{monitor});
    for (auto &sample : m->observations.worker_samples)
        if (sample.token && sample.stamp.monitor == id) m->observations.cancel_sample(sample);
    for (auto &item : m->observations.pending)
        if (item.used && item.stamp.monitor == id) {
            m->broker.revoke_staged(item.staged);
            item = {};
        }
    for (auto &frame : m->frames)
        if (frame.stamp.monitor == id) frame = {};
    m->observations.remove_monitor(id, m->retire_observation_scope());
    for (auto &out : m_fence->outputs)
        if (out.used && out.witness.output.monitor == id)
            m->broker.revoke_output(out.witness.output);
    // A removed monitor is no longer admissible. Keep any outstanding
    // matching commit or dirty backing debt until native retirement.
    if (m->broker.forget_monitor(id))
        for (auto &out : m_fence->outputs)
            if (out.used && out.witness.output.monitor == id) out = {};
}

bool CHyprFenceContinuationOutput::needs_frame(MonitorId monitor) const noexcept {
    if (m->observations.sealed_on_monitor(monitor)) return true;
    for (const auto &output : m_fence->outputs)
        if (output.used && output.witness.output.monitor == monitor &&
            m->broker.needs_frame(output.witness.output))
            return true;
    return false;
}

std::size_t CHyprFenceContinuationOutput::ready_scopes(
    const SubmissionWitness &w, std::span<ReadyScope> scopes) const noexcept {
    const auto *out = m_fence->active(w);
    if (!out || !m_fence->planning || m_fence->plan_output != out) return scopes.size() + 1;
    std::size_t count = 0;
    for (const auto &scope : m->scopes) {
        if (!scope || !m->broker.scope_needs_tick(*scope, w)) continue;
        const auto *generation = m->generation(scope->key.prepared_generation);
        if (!out->full_damage || !generation || count == scopes.size()) return scopes.size() + 1;
        scopes[count++] = {*scope, generation->program};
    }
    return count;
}

std::optional<ScreenRevision> CHyprFenceContinuationOutput::committed_revision(
    const ScopedContinuation &scope, const CommitReceipt &result) const noexcept {
    if (!m_fence->result_authority || m_fence->result_authority->witness != result.witness ||
        m_fence->result_authority->commit_id != result.commit_id || !result.success)
        return std::nullopt;
    return m->broker.committed_revision(scope, result);
}

void CHyprFenceContinuationOutput::require_clean(const SubmissionWitness &w) noexcept {
    auto *out = m_fence->find_epoch(w.output);
    if (m->installed && out && out->witness == w && m->broker.erase_debt(w.output))
        m_fence->api->invalidate(m->plugin, out->monitor);
}

bool CHyprFenceContinuationOutput::tag_transformer(
    const PHLWINDOWREF &window, Render::IWindowTransformer *transformer) noexcept {
    return !m->installed || m_fence->api->tagTransformer(m->plugin, window, transformer);
}

void CHyprFenceContinuationOutput::stage_owner(
    Handle handle, const PHLWINDOWREF &window, Render::CRenderContext &ctx) noexcept {
    if (!m->installed || !window) return;
    const auto id = m->port.identity(window);
    if (!id) return;
    for (const auto &entry : m->observations.pending) {
        if (entry.used && entry.approved && entry.geometry.owner_requested &&
            entry.handle == handle && entry.window == id &&
            entry.staged.kind == PublicationKind::AcceptedOwnerDraw &&
            m_fence->api->stageOwner(m->plugin, ctx, window, entry.native_token))
            return;
    }
    for (const auto &entry : m->observations.worker_samples) {
        if (entry.token && !entry.claimed && !entry.owner_proof && entry.approved &&
            entry.geometry.owner_requested && entry.handle == handle && entry.window == id &&
            entry.kind == PublicationKind::AcceptedOwnerDraw && Clock::now() < entry.expires &&
            m_fence->api->stageOwner(m->plugin, ctx, window, entry.token))
            return;
    }
}

std::optional<std::size_t> CHyprFenceContinuationOutput::resolve_body_tokens(
    const SubmissionWitness &w, WindowId window, std::span<std::uint64_t> tokens) const noexcept {
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    if (m->continuation_witness.body_witness()) {
        const auto *out = m_fence->active(w);
        const auto &body = m_fence->body;
        if (!out || !m_fence->body_dispatch(*out) || body.window != window ||
            !body.producer_token || tokens.empty() || !m_fence->body_owner(*out, *body.event))
            return std::nullopt;
        std::size_t index = 0, count = 0;
        for (; index < m->scopes.size(); ++index)
            if (m->scopes[index] && *m->scopes[index] == body.scope) break;
        if (index == m->scopes.size()) return std::nullopt;
        for (const auto &owner : m->owners) {
            if (!owner.used || !owner.scopes[index] || owner.window != window ||
                !owner.native_token)
                continue;
            if (count == tokens.size()) return std::nullopt;
            tokens[count++] = owner.native_token;
        }
        return count;
    }
#endif
    const auto *out = m_fence->find_epoch(w.output);
    if (!m->installed || !out || !out->active || out->witness != w || !window) return std::nullopt;
    std::size_t count = 0;
    for (const auto &owner : m->owners) {
        if (!owner.used || owner.window != window) continue;
        bool visible = false;
        for (std::size_t i = 0; i < m->scopes.size(); ++i) {
            if (!owner.scopes[i] || !m->scopes[i] || m->scopes[i]->key.output != w.output) continue;
            const auto scope = m->scopes[i]->scope;
            visible |=
                scope.kind == ScopeKind::Pinned ||
                (scope.kind == ScopeKind::Regular && scope.workspace == w.regular_workspace) ||
                (scope.kind == ScopeKind::Special && scope.workspace == w.special_workspace);
        }
        if (!visible) continue;
        if (std::find(tokens.begin(), tokens.begin() + count, owner.native_token) !=
            tokens.begin() + count)
            continue;
        if (count == tokens.size()) return std::nullopt;
        tokens[count++] = owner.native_token;
    }
    return count;
}

std::optional<hyprimate::shader::ContinuationOutputFacts>
CHyprFenceContinuationOutput::output_facts(
    const ScopedContinuation &scope, const SubmissionWitness &w) const noexcept {
    const auto *out = m_fence->find_epoch(w.output);
    if (!m->installed || !out || !out->active || out->witness != w ||
        scope.key.output != w.output ||
        !m->declaration(scope.key.prepared_generation, scope.key.declaration))
        return std::nullopt;
    std::size_t index = 0;
    for (; index < m->scopes.size(); ++index)
        if (m->scopes[index] && *m->scopes[index] == scope) break;
    if (index == m->scopes.size()) return std::nullopt;
    std::uint64_t seed = scope.key.prepared_generation ^
                         (w.output.monitor * 0x9e3779b97f4a7c15ULL) ^
                         (w.output.incarnation * 0xbf58476d1ce4e5b9ULL) ^ scope.scope.workspace ^
                         (std::uint64_t(index + 1) << 32);
    if (!seed) seed = 1;
    return hyprimate::shader::ContinuationOutputFacts{
        {w.logical_x, w.logical_y, w.logical_width, w.logical_height},
        w.scale,
        scope.scope.kind == ScopeKind::Regular ? static_cast<std::uint32_t>(index + 1) : 0U,
        scope.scope.kind == ScopeKind::Special ? static_cast<std::uint32_t>(index + 1) : 0U,
        seed};
}

bool CHyprFenceContinuationOutput::stage_screen(
    const ScreenTick &t, const ScreenMaterial &s) noexcept {
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    if (m->continuation_witness.body_witness()) {
        const auto under = std::uint64_t{1} << static_cast<unsigned>(
                               hyprimate::shader::ContinuationPlacement::UnderOwner);
        const auto post = std::uint64_t{1} << static_cast<unsigned>(
                              hyprimate::shader::ContinuationPlacement::PostWindows);
        if (s.placements & ~(under | post)) return false;
    }
#endif
    const auto *out = m_fence->find_epoch(t.continuation.key.output);
    return m->installed && out && out->active && out->full_damage &&
           out->witness.serial == t.submission && m->broker.stage_screen(t, s);
}

bool CHyprFenceContinuationOutput::queue(const SubmissionWitness &w,
    hyprimate::shader::ContinuationPlanStage stage,
    std::uint64_t token) noexcept {
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    if (body_witness() &&
        (stage != hyprimate::shader::ContinuationPlanStage::PostWindows || !m_fence->plan_context ||
            !m_fence->body_route(w, *m_fence->plan_context)))
        return false;
#endif
    const auto *out = m_fence->active(w);
    return token && out && m_fence->planning && m_fence->plan_stage == stage &&
           m_fence->plan_output == out && m_fence->plan_context && !m->layer_pool.rendering() &&
           m_fence->api->queue(m->plugin, *m_fence->plan_context, out->native, token);
}

bool CHyprFenceContinuationOutput::accept_body(
    const SubmissionWitness &w, WindowId window) noexcept {
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    if (m->continuation_witness.body_witness()) {
        auto *out = m_fence->active(w);
        auto &body = m_fence->body;
        if (!out || !m_fence->body_dispatch(*out) || !body.paint_reserved || body.accepted ||
            body.window != window || !m_fence->body_owner(*out, *body.event) ||
            !m_fence->body_route(w, *m_fence->callback_context) || m_fence->active(w) != out ||
            !m_fence->body_dispatch(*out) ||
            !m_fence->api->acceptBody(
                m->plugin, *m_fence->callback_context, out->native, body.event->owner) ||
            m_fence->active(w) != out || !m_fence->body_dispatch(*out))
            return false;
        body.accepted = true;
        m->continuation_witness.body_accepted(w.output.monitor,
            w.output.incarnation,
            w.serial,
            w.exclusion_epoch,
            window,
            body.producer_token,
            body.placement_token,
            body.revision.value,
            body.scope.key.prepared_generation,
            unsigned(body.scope.key.declaration));
        return true;
    }
#endif
    const auto *out = m_fence->find_epoch(w.output);
    return m->installed && out && out->active && out->witness == w && m_fence->callback_context &&
           m_fence->callback_event &&
           m_fence->callback_event->kind == Render::Continuation::eEvent::BODY &&
           m->port.identity(m_fence->callback_event->owner) == window &&
           m_fence->api->acceptBody(
               m->plugin, *m_fence->callback_context, out->native, m_fence->callback_event->owner);
}

std::optional<hyprimate::shader::ContinuationLayer> CHyprFenceContinuationOutput::acquire_layer(
    const SubmissionWitness &w,
    const ScopedContinuation &scope,
    ScreenRevision revision,
    std::uint64_t placement,
    std::uint32_t width,
    std::uint32_t height,
    const hyprimate::shader::ContinuationGeometry &geometry) noexcept {
    auto *out = m_fence->active(w);
    auto *ctx = out ? m_fence->context_for(*out) : nullptr;
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    if (body_witness()) ctx = m_fence->body_target_context(w, scope, revision, placement);
#endif
    if (!ctx || m_fence->active(w) != out || !m_fence->layer_route(*out, *ctx) ||
        !m->current_tick(w, scope, revision))
        return std::nullopt;
    const auto result = m->layer_pool.acquire(
        w, scope, revision, placement, width, height, geometry, ctx->m_data.mainFB);
    if (result.failure) return std::nullopt;
    return result.layer;
}

bool CHyprFenceContinuationOutput::with_layer_target(const SubmissionWitness &w,
    const hyprimate::shader::ContinuationLayer &layer,
    hyprimate::shader::ContinuationRender render,
    void *data) noexcept {
    auto *out = m_fence->active(w);
    auto *ctx = out ? m_fence->context_for(*out) : nullptr;
    if (!ctx || !render) return false;
    const auto authorize = [&](const ScopedContinuation &scope) {
#ifdef HYPRIMATE_CONTINUATION_WITNESS
        if (body_witness() &&
            m_fence->body_target_context(w, scope, layer.revision, layer.placement) != ctx)
            return false;
#endif
        return m_fence->active(w) == out && m_fence->context_for(*out) == ctx &&
               m_fence->layer_route(*out, *ctx) && m->current_tick(w, scope, layer.revision);
    };
    return !m->layer_pool.with_target(
        w,
        *ctx,
        layer,
        out->native.renderbuffer,
        authorize,
        [](const auto &) { return false; },
        [&](const Shared::LayerPool::Slot &slot,
            const hyprimate::shader::ContinuationTarget &target) {
#ifdef HYPRIMATE_CONTINUATION_WITNESS
            if (body_witness() && !layer.placement) m_fence->body_scratch = &slot;
#else
            (void)slot;
#endif
            const bool ok = render(data, target);
#ifdef HYPRIMATE_CONTINUATION_WITNESS
            m_fence->body_scratch = nullptr;
#endif
            return ok;
        });
}

bool CHyprFenceContinuationOutput::promote_layer(
    const SubmissionWitness &w, const hyprimate::shader::ContinuationLayer &layer) noexcept {
    if (!m->installed || !m_fence->result_authority || m_fence->result_authority->witness != w ||
        !m_fence->result_authority->success)
        return false;
    return m->layer_pool.promote(w, layer, [&](const ScopedContinuation &scope) {
        const auto revision = m->broker.committed_revision(scope, *m_fence->result_authority);
        return revision && *revision == layer.revision;
    });
}

bool CHyprFenceContinuationOutput::begin_paint(const SubmissionWitness &w,
    std::uint64_t token,
    const hyprimate::shader::ContinuationLayer &layer) noexcept {
    auto *out = m_fence->active(w);
    auto *ctx = out ? m_fence->context_for(*out) : nullptr;
    if (!ctx || !m_fence->layer_route(*out, *ctx) || !m->validate_observations(w) ||
        m_fence->active(w) != out || m_fence->context_for(*out) != ctx ||
        !m_fence->layer_route(*out, *ctx))
        return false;
    const auto *event = m_fence->callback_event;
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    if (m->continuation_witness.body_witness() && event &&
        event->kind == Render::Continuation::eEvent::BODY) {
        auto &body = m_fence->body;
        if (!event->damage ||
            m_fence->body_target_context(w, body.scope, layer.revision, token) != ctx || !token ||
            token != layer.placement ||
            layer.state != hyprimate::shader::ContinuationLayerState::Candidate ||
            w.transform != 0 || m->layer_pool.rendering() ||
            ctx->m_data.currentFB != ctx->m_data.mainFB ||
            (ctx->m_data.projectionType != Render::RPT_MONITOR &&
                ctx->m_data.projectionType != Render::RPT_OUTPUT) ||
            (ctx->m_data.renderModif.enabled && !ctx->m_data.renderModif.modifs.empty()))
            return false;
        const auto *slot = m->layer_pool.paint_slot(w, token, layer);
        if (!slot || slot->scope != body.scope ||
            !Shared::LayerPool::independent_image(*ctx, slot->image, out->native.renderbuffer))
            return false;
        const auto texture = slot->image->getTexture();
        const auto &scene = ctx->m_data.mainFB;
        const auto scene_color = scene->getTexture();
        auto *main_fb = dynamic_cast<Render::GL::CGLFramebuffer *>(scene.get());
        GLint binding = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &binding);
        if (!main_fb || !main_fb->isAllocated() || !main_fb->getFBID() ||
            static_cast<GLuint>(binding) != main_fb->getFBID() ||
            glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ||
            !hyprimate::gl::framebuffer_attachment_is(
                GL_COLOR_ATTACHMENT0, scene_color->m_texID, GL_TEXTURE) ||
            !hyprimate::gl::framebuffer_has_single_draw_buffer(GL_COLOR_ATTACHMENT0))
            return false;
        const auto &clip = layer.geometry.clip;
        auto damage = event->damage->copy().intersect(clip.x, clip.y, clip.width, clip.height);
        if (!ctx->m_data.clipBox.empty()) damage.intersect(CRegion{ctx->m_data.clipBox});
        if (damage.empty()) return false;
        if (!m_fence->api->paint(m->plugin, *ctx, out->native) || m_fence->active(w) != out ||
            !m_fence->body_dispatch(*out) || !Shared::LayerPool::matches(*slot, w.output, layer))
            return false;
        if (!m->broker.note_screen_paint(slot->scope, layer.revision, w)) {
            m_fence->api->invalidate(m->plugin, out->monitor);
            return false;
        }
        body.paint_reserved = true;
        m->continuation_witness.body_reserved(w.output.monitor,
            w.output.incarnation,
            w.serial,
            w.exclusion_epoch,
            body.window,
            body.producer_token,
            token,
            layer.revision.value,
            body.scope.key.prepared_generation,
            unsigned(body.scope.key.declaration));
        bool drawn = false;
        try {
            const CBodyDrawState saved{*ctx};
            ctx->m_data.currentWindow.reset();
            ctx->m_data.surface.reset();
            Render::GL::CHyprOpenGLShared::STextureRenderData data{};
            data.damage = &damage;
            data.allowDim = false;
            data.allowCustomUV = false;
            const hyprimate::gl::NativeMeshSamplers samplers;
            Render::GL::g_pHyprOpenGL->renderTexture(
                *ctx, texture, hyprimate::hyprland::continuation_paint_box(layer), data);
            drawn = true;
        } catch (...) {
        }
        const bool ok = drawn && glGetError() == GL_NO_ERROR && m_fence->active(w) == out &&
                        m_fence->body_dispatch(*out) && m_fence->real_route(*out, *ctx) &&
                        Shared::LayerPool::matches(*slot, w.output, layer);
        if (!ok && m->installed) m_fence->api->invalidate(m->plugin, out->monitor);
        return ok;
    }
#endif
    // This witness profile accepts only queued PostWindows DRAW receipts.
    if (!event || event->kind != Render::Continuation::eEvent::DRAW || !event->damage ||
        event->token != token || !token || w.transform != 0 || m->layer_pool.rendering() ||
        ctx->m_data.currentFB != ctx->m_data.mainFB ||
        (ctx->m_data.projectionType != Render::RPT_MONITOR &&
            ctx->m_data.projectionType != Render::RPT_OUTPUT) ||
        (ctx->m_data.renderModif.enabled && !ctx->m_data.renderModif.modifs.empty()))
        return false;
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    if (body_witness() && (!m_fence->body_route(w, *ctx) || m_fence->active(w) != out))
        return false;
#endif
    const auto *slot = m->layer_pool.paint_slot(w, token, layer);
    if (!slot || !Shared::LayerPool::independent_image(*ctx, slot->image, out->native.renderbuffer))
        return false;
    if (layer.state == hyprimate::shader::ContinuationLayerState::Candidate) {
        if (!m->current_tick(w, slot->scope, layer.revision)) return false;
    } else {
        const auto committed = m->broker.replay(slot->scope, w);
        if (!committed || committed->revision != layer.revision) return false;
    }
    const auto &clip = layer.geometry.clip;
    auto damage = event->damage->copy().intersect(clip.x, clip.y, clip.width, clip.height);
    if (!ctx->m_data.clipBox.empty()) damage.intersect(CRegion{ctx->m_data.clipBox});
    if (damage.empty()) return false;
    if (!m_fence->api->paint(m->plugin, *ctx, out->native) || m_fence->active(w) != out ||
        m_fence->callback_event != event || m_fence->context_for(*out) != ctx ||
        !m_fence->layer_route(*out, *ctx) || !Shared::LayerPool::matches(*slot, w.output, layer))
        return false;
    if (!m->broker.note_screen_paint(slot->scope, layer.revision, w)) {
        m_fence->api->invalidate(m->plugin, out->monitor);
        return false;
    }
    Render::GL::CHyprOpenGLShared::STextureRenderData data{};
    data.damage = &damage;
    data.a = 1.F;
    const hyprimate::gl::NativeMeshSamplers samplers;
    Render::GL::g_pHyprOpenGL->renderTexture(
        *ctx, slot->image->getTexture(), hyprimate::hyprland::continuation_paint_box(layer), data);
    const bool ok = glGetError() == GL_NO_ERROR && m_fence->active(w) == out &&
                    m_fence->layer_route(*out, *ctx) &&
                    Shared::LayerPool::matches(*slot, w.output, layer);
    if (!ok && m->installed) m_fence->api->invalidate(m->plugin, out->monitor);
    return ok;
}

#ifdef HYPRIMATE_CONTINUATION_WITNESS
bool CHyprFenceContinuationOutput::allow_tick(const SubmissionWitness &w) noexcept {
    if (!body_witness()) return true;
    const auto *out = m_fence->active(w);
    return out && m_fence->body_plan_context(*out);
}

void CHyprFenceContinuationOutput::scope_retiring(const ScopedContinuation &scope) noexcept {
    if (m_fence->body.scope == scope) m_fence->body = {};
}

bool CHyprFenceContinuationOutput::detached_scope(const ScopedContinuation &scope) const noexcept {
    if (!m->installed) return false;
    for (std::size_t i = 0; i < m->scopes.size(); ++i)
        if (m->scopes[i] && *m->scopes[i] == scope) {
            bool found = false;
            for (const auto &owner : m->owners)
                if (owner.used && owner.scopes[i]) {
                    if (!owner.detached) return false;
                    found = true;
                }
            return found;
        }
    return false;
}

bool CHyprFenceContinuationOutput::plan_body(
    const SubmissionWitness &w, const ScopedContinuation &scope, std::uint64_t placement) noexcept {
    auto *out = m_fence->active(w);
    if (!m->continuation_witness.body_witness() || !out || !out->full_damage || !placement ||
        !m_fence->planning || m_fence->body_plan_context(*out) != m_fence->plan_context ||
        !m_fence->plan_context || !m_fence->real_route(*out, *m_fence->plan_context) ||
        m_fence->body.event || scope.key.output != w.output)
        return false;
    std::size_t index = 0;
    for (; index < m->scopes.size(); ++index)
        if (m->scopes[index] && *m->scopes[index] == scope) break;
    if (index == m->scopes.size() || !m->ticks[index]) return false;
    const auto &tick = *m->ticks[index];
    if (tick.submission != w.serial || tick.continuation != scope || !tick.revision.value)
        return false;
    const Shared::OwnerBinding *selected = nullptr;
    for (const auto &owner : m->owners) {
        if (!owner.used || !owner.scopes[index] || !owner.window || !owner.native_token ||
            owner.producer.prepared_generation != scope.key.prepared_generation ||
            scope.key.declaration >= owner.accepted.size() ||
            !owner.accepted[scope.key.declaration].valid)
            continue;
        if (selected && selected->window != owner.window) return false;
        if (!selected) selected = &owner;
    }
    if (!selected) return false;
    const auto belongs = [&](ProducerKey producer) {
        return std::ranges::any_of(m->owners, [&](const auto &owner) {
            return owner.used && owner.scopes[index] && owner.window == selected->window &&
                   owner.producer == producer && owner.native_token;
        });
    };
    for (std::size_t i = 0; i < tick.packets; ++i) {
        const auto packet = m->broker.packet(tick, i);
        if (!packet || !belongs(packet->producer)) return false;
    }
    for (std::size_t i = 0; i < tick.notices; ++i) {
        const auto notice = m->broker.notice(tick, i);
        if (!notice || !belongs(notice->producer) || notice->declaration != scope.key.declaration ||
            notice->scope != scope.scope)
            return false;
    }
    m_fence->body = {.witness = w,
        .scope = scope,
        .revision = tick.revision,
        .producer = selected->producer,
        .window = selected->window,
        .producer_token = selected->native_token,
        .placement_token = placement};
    m->continuation_witness.body_planned(w.output.monitor,
        w.output.incarnation,
        w.serial,
        w.exclusion_epoch,
        selected->window,
        selected->native_token,
        placement,
        tick.revision.value,
        scope.key.prepared_generation,
        unsigned(scope.key.declaration),
        scope.scope.workspace,
        unsigned(scope.scope.kind));
    return true;
}

std::optional<ContinuationPacket> CHyprFenceContinuationOutput::packet(
    const ScreenTick &t, std::size_t i) const noexcept {
    if (body_witness() && !m_fence->body_records(t)) return std::nullopt;
    return CHyprContinuationBase::packet(t, i);
}

bool CHyprFenceContinuationOutput::with_packet_bytes(
    const ScreenTick &t, ContinuationPacketReader reader, void *data) const noexcept {
    if (body_witness()) {
        if (!m_fence->body_records(t)) return false;
        const auto witness = m_fence->plan_output->witness;
        if (!m_fence->body_route(witness, *m_fence->plan_context) || !m_fence->body_records(t))
            return false;
    }
    return CHyprContinuationBase::with_packet_bytes(t, reader, data);
}

std::optional<ProducerNotice> CHyprFenceContinuationOutput::notice(
    const ScreenTick &t, std::size_t i) const noexcept {
    if (body_witness() && !m_fence->body_records(t)) return std::nullopt;
    return CHyprContinuationBase::notice(t, i);
}

bool CHyprFenceContinuationOutput::account_placement(const ScreenTick &t,
    const SubmissionWitness &w,
    std::uint64_t placement,
    PlacementResult result) noexcept {
    if (m->continuation_witness.body_witness()) {
        const auto *out = m_fence->active(w);
        const auto &body = m_fence->body;
        const auto under = std::uint64_t{1} << static_cast<unsigned>(
                               hyprimate::shader::ContinuationPlacement::UnderOwner);
        const auto post = std::uint64_t{1} << static_cast<unsigned>(
                              hyprimate::shader::ContinuationPlacement::PostWindows);
        const bool skipped_detached =
            out && placement == under && result == PlacementResult::Skipped &&
            m_fence->body_plan_context(*out) && detached_scope(t.continuation);
        if (!out ||
            (placement == under && !skipped_detached &&
                (!m_fence->body_dispatch(*out) || !body.accepted || body.scope != t.continuation ||
                    body.revision != t.revision)) ||
            (placement == post &&
                (!m_fence->callback_event || !m_fence->callback_context ||
                    m_fence->callback_event->kind != Render::Continuation::eEvent::DRAW ||
                    m_fence->callback_event->submission != out->native)) ||
            (placement != under && placement != post) ||
            !m->broker.account_placement(t, w, placement, result))
            return false;
        if (placement != under || skipped_detached) return true;
        m->continuation_witness.body_placed(w.output.monitor,
            w.output.incarnation,
            w.serial,
            w.exclusion_epoch,
            body.window,
            body.producer_token,
            body.placement_token,
            body.revision.value,
            body.scope.key.prepared_generation,
            unsigned(body.scope.key.declaration));
        return true;
    }
    return CHyprContinuationBase::account_placement(t, w, placement, result);
}

bool CHyprFenceContinuationOutput::accept_screen_draw(
    const ScreenTick &t, const SubmissionWitness &w) noexcept {
    if (body_witness()) {
        const auto *out = m_fence->active(w);
        if (!out || !m_fence->context_for(*out)) return false;
    }
    return CHyprContinuationBase::accept_screen_draw(t, w);
}
#endif
#endif

CHyprContinuationBase::CHyprContinuationBase(
    void *plugin, CHyprWindowPort &port, ContinuationBroker &broker)
    : m(std::make_unique<Shared>(*this, plugin, port, broker)) {
}

CHyprContinuationBase::~CHyprContinuationBase() = default;
void CHyprContinuationBase::set_callbacks(
    hyprimate::shader::ContinuationCallbacks *callbacks) noexcept {
    if (!callbacks || !m->installed) m->callbacks = callbacks;
}
bool CHyprContinuationBase::installed() const noexcept {
    return m->installed;
}

std::optional<CHyprContinuationBase::LowerSceneCrop> CHyprContinuationBase::lower_scene(
    Render::CRenderContext &,
    const PHLWINDOWREF &,
    const hyprimate::Box &,
    const SP<Render::IFramebuffer> &) noexcept {
    return std::nullopt;
}

bool CHyprContinuationBase::plan_body(
    const SubmissionWitness &, const ScopedContinuation &, std::uint64_t) noexcept {
    return false;
}

std::optional<ScreenRevision> CHyprContinuationBase::committed_revision(
    const ScopedContinuation &, const CommitReceipt &) const noexcept {
    return std::nullopt;
}

bool CHyprContinuationBase::body_witness() const noexcept {
    return m->continuation_witness.body_witness();
}

bool CHyprContinuationBase::retained_handle_active(Handle handle, WindowId window) const noexcept {
    return m->observations.retained_handle_active(handle, window);
}

void CHyprContinuationBase::revoke_handle(Handle handle) noexcept {
    m->observations.revoke_handle(
        handle, m->retire_observation_scope(), m->notify_observation_revoked());
    for (auto &sample : m->observations.worker_samples)
        if (sample.token && sample.handle == handle) m->observations.cancel_sample(sample);
    for (auto &owner : m->owners) {
        if (owner.used && owner.handle == handle) {
            m->broker.revoke_producer(owner.producer);
            owner = {};
        }
    }
    for (auto &entry : m->observations.pending)
        if (entry.used && entry.handle == handle) entry = {};
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    m->prune_body_reservations();
#endif
}
void CHyprContinuationBase::interrupt_handle(Handle handle) noexcept {
    for (auto &sample : m->observations.worker_samples)
        if (sample.token && sample.handle == handle) m->observations.cancel_sample(sample);
    for (auto &owner : m->owners) {
        if (!owner.used || owner.handle != handle) continue;
        bool revoke = false;
        for (std::size_t declaration = 0; declaration < owner.accepted.size(); ++declaration) {
            auto &last = owner.accepted[declaration];
            if (!last.valid || last.finished) continue;
            if (defer_interrupt(owner.window)) {
                last.pending_interrupt = true;
                continue;
            }
            last.finished = m->broker.publish_notice({owner.producer,
                static_cast<std::uint8_t>(declaration),
                last.revision,
                ProducerNoticeKind::Interrupted,
                last.progress,
                last.event_seed});
            revoke |= !last.finished;
        }
        if (revoke) m->broker.revoke_producer(owner.producer);
    }
    for (auto &entry : m->observations.pending) {
        if (!entry.used || entry.handle != handle) continue;
        m->broker.revoke_staged(entry.staged);
        entry = {};
    }
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    if (body_witness()) {
        m->prune_body_reservations();
        for (auto &owner : m->owners) {
            if (!owner.used || owner.handle != handle ||
                std::ranges::any_of(owner.scopes, std::identity{}))
                continue;
            m->broker.revoke_producer(owner.producer);
            owner = {};
        }
    }
#endif
}
void CHyprContinuationBase::revoke_all() noexcept {
    revoke_producers();
    invalidate();
    finish_revoke();
}

void CHyprContinuationBase::revoke_producers() noexcept {
    for (auto &sample : m->observations.worker_samples) m->observations.cancel_sample(sample);
    for (auto &owner : m->owners) {
        if (owner.used) m->broker.revoke_producer(owner.producer);
        owner = {};
    }
    for (auto &entry : m->observations.pending) {
        if (entry.used) m->broker.discard_staged(entry.staged);
        entry = {};
    }
}

void CHyprContinuationBase::finish_revoke() noexcept {
    for (std::size_t i = 0; i < m->scopes.size(); ++i) m->clear_scope(i);
    for (auto &generation : m->generations) {
        if (generation.id) m->broker.retire_generation(generation.id);
        generation = {};
    }
}
void CHyprContinuationBase::retire_generation(std::uint64_t generation) noexcept {
    if (!generation) return;
    for (auto &sample : m->observations.worker_samples)
        if (sample.token && sample.reservation.producer.prepared_generation == generation)
            m->observations.cancel_sample(sample);
    m->broker.retire_generation(generation);
    for (auto &owner : m->owners)
        if (owner.used && owner.producer.prepared_generation == generation) owner = {};
    for (auto &entry : m->observations.pending)
        if (entry.used && entry.staged.producer.prepared_generation == generation) entry = {};
    for (std::size_t i = 0; i < m->scopes.size(); ++i) {
        if (!m->scopes[i] || m->scopes[i]->key.prepared_generation != generation) continue;
#ifdef HYPRIMATE_DIAGNOSTICS
        m->observations.report_sealed_retired(*m->scopes[i], "producer");
#endif
        m->clear_scope(i);
    }
    for (auto &entry : m->generations)
        if (entry.id == generation) entry = {};
    invalidate();
}
void CHyprContinuationBase::frame(const PHLMONITOR &monitor, const FrameStamp &stamp) noexcept {
    if (!monitor || !stamp.monitor || !stamp.frame) return;
    m->observations.revalidate_sealed(monitor,
        stamp,
        m->has_generation(),
        m->retire_observation_scope(),
        m->notify_observation_revoked());
    m->observations.expire(stamp);

#ifdef HYPRIMATE_CONTINUATION_WITNESS
    m->prune_body_reservations();
#endif
    for (auto &entry : m->frames) {
        if (entry.monitor.lock() == monitor || !entry.monitor) {
            entry = {PHLMONITORREF{monitor}, stamp};
            return;
        }
    }
}

bool CHyprContinuationBase::retained_work(const ScopedContinuation &scope) const noexcept {
    return m->installed && m->broker.retained_work(scope);
}
#ifdef HYPRIMATE_DIAGNOSTICS
void CHyprContinuationBase::report_sealed_complete(const ScopedContinuation &scope) const noexcept {
    m->observations.report_sealed_retired(scope, "complete");
}
#endif

std::optional<hyprimate::shader::ContinuationReservation> CHyprContinuationBase::prepare_advance(
    Handle handle,
    const std::shared_ptr<hyprimate::shader::WindowProgram> &program,
    PublicationKind kind,
    std::uint64_t event_epoch) noexcept {
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    const auto denied =
        [&](const char *reason) -> std::optional<hyprimate::shader::ContinuationReservation> {
        m->continuation_witness.worker_prepare_denied(reason);
        return std::nullopt;
    };
#else
    const auto denied =
        [](const char *reason) -> std::optional<hyprimate::shader::ContinuationReservation> {
#ifdef HYPRIMATE_DIAGNOSTICS
        // A package without this ingress kind is the normal case, not a denial.
        if (std::strcmp(reason, "no-matching-ingress") != 0)
            std::fprintf(stderr, "[hyprimate] continuation reservation denied: %s\n", reason);
#else
        (void)reason;
#endif
        return std::nullopt;
    };
#endif
    if (!m->installed || !program || !handle.generation || !event_epoch)
        return denied("invalid-input");
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    if (m->continuation_witness.body_witness()) {
        const auto &package = program->program.package();
        if (package.path != m->continuation_witness.body_package()) {
            m->continuation_witness.worker_package_mismatch(
                package.path.c_str(), m->continuation_witness.body_package().c_str());
            return denied("package-path");
        }
        if (package.continuations.size() != 1 || package.continuations.front().diagnostic_only ||
            kind != PublicationKind::AcceptedOwnerDraw)
            return denied("body-contract");
        m->prune_body_reservations();
    }
#endif
    const auto &decls = program->program.package().continuations;
    if (decls.empty() || !m->callbacks || std::ranges::any_of(decls, [&](const auto &declaration) {
            return !declaration.diagnostic_only && declaration.ingress == kind &&
                   !m->callbacks->supports(declaration);
        }))
        return denied("unsupported-declaration");
    try {
        auto generation = std::ranges::find_if(
            m->generations, [&](const auto &g) { return g.program == program; });
        if (generation == m->generations.end()) {
            generation =
                std::ranges::find_if(m->generations, [](const auto &g) { return !g.program; });
            if (generation == m->generations.end() || m->next_generation == UINT64_MAX)
                return denied("generation-capacity");
            *generation = {++m->next_generation, program};
        }
        auto owner = std::ranges::find_if(m->owners, [&](const auto &o) {
            return o.used && o.handle == handle &&
                   o.producer.prepared_generation == generation->id && o.event_epoch == event_epoch;
        });
        ProducerKey key{};
        if (owner != m->owners.end())
            key = owner->producer;
        else {
            if (m->next_producer == UINT64_MAX) return denied("producer-capacity");
            key = {++m->next_producer, generation->id, handle.index, handle.generation};
        }
        std::uint8_t mask = 0, required = 0;
        for (std::size_t i = 0; i < decls.size() && i < ContinuationBroker::MAX_DECLARATIONS; ++i) {
            if (decls[i].diagnostic_only || decls[i].ingress != kind) continue;
            required |= static_cast<std::uint8_t>(1U << i);
            const auto declaration = static_cast<std::uint8_t>(i);
            auto ready = m->broker.producer_ready(key, declaration);
            if (!ready) {
                if (!reserve_producer(handle, key, declaration)) return denied("reserve-producer");
                auto binding = std::ranges::find_if(
                    m->owners, [&](const auto &o) { return o.used && o.producer == key; });
                if (binding == m->owners.end()) return denied("owner-missing");
                binding->event_epoch = event_epoch;
                ready = m->broker.producer_ready(key, declaration);
                if (!ready) return denied("producer-missing");
            }
            if (!*ready && m->broker.producer_full(key, declaration).value_or(false)) {
                m->broker.revoke_producer(key);
                return denied("sample-capacity");
            }
            if (*ready) mask |= static_cast<std::uint8_t>(1U << i);
        }
        if (!required) return denied("no-matching-ingress");
        // Backpressure forbids publishing this frame, not drawing the owner.
        // can_stage() remains false until all declarations have reserved space.
        if (mask != required) return hyprimate::shader::ContinuationReservation{key, {}, 0};
        owner = std::ranges::find_if(
            m->owners, [&](const auto &o) { return o.used && o.producer == key; });
        if (owner == m->owners.end() || owner->revision == UINT64_MAX)
            return denied("owner-missing");
        return hyprimate::shader::ContinuationReservation{key, {++owner->revision}, mask};
    } catch (...) {
        return denied("exception");
    }
}
hyprimate::shader::WorkerSampleReservation CHyprContinuationBase::reserve_worker_sample(
    Handle handle,
    const std::shared_ptr<hyprimate::shader::WindowProgram> &program,
    PublicationKind kind,
    ProducerSample sample,
    WindowId window,
    float progress,
    std::uint64_t seed,
    std::uint64_t event_epoch) noexcept {
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    const auto denied = [&](const char *reason) {
        m->continuation_witness.worker_reserve_denied(window, sample.model_frame, reason);
        return hyprimate::shader::WorkerSampleReservation{};
    };
#else
    const auto denied = [](const char *) { return hyprimate::shader::WorkerSampleReservation{}; };
#endif
    // The private harness opens this gate only after its synthetic scene is
    // positioned and stacked. It never fabricates a reservation or a proof.
    if (!m->continuation_witness.worker_gate_open(
            program ? std::string_view{program->program.package().path} : std::string_view{}))
        return {};
    if (!m->installed || !sample.model_frame || sample.first_close_fadeout || !window ||
        !std::isfinite(progress) || progress < 0 || progress > 1)
        return denied("invalid-input");
    const FrameStamp *source_frame = nullptr;
    for (const auto &frame : m->frames) {
        if (!frame.monitor || frame.stamp.frame != sample.model_frame) continue;
        if (source_frame) return denied("ambiguous-frame");
        source_frame = &frame.stamp;
    }
    if (!source_frame) return denied("missing-frame");
    const auto now = Clock::now();
    for (auto &entry : m->observations.worker_samples) {
        if (entry.token && entry.expires <= now) m->observations.cancel_sample(entry);
    }
    auto slot = std::ranges::find_if(
        m->observations.worker_samples, [](const auto &entry) { return !entry.token; });
    if (slot == m->observations.worker_samples.end() || m->next_token == UINT64_MAX)
        return denied("capacity");
    const auto reservation = prepare_advance(handle, program, kind, event_epoch);
    if (!reservation || !reservation->declarations)
        return denied(reservation ? "backpressure" : "prepare");
    const auto token = ++m->next_token;
    if (!m->broker.reserve_sample(
            reservation->producer, reservation->declarations, reservation->revision, sample, token))
        return denied("broker");
    slot->token = token;
    slot->handle = handle;
    slot->reservation = *reservation;
    slot->kind = kind;
    slot->sample = sample;
    slot->window = window;
    slot->progress = progress;
    slot->event_seed = seed;
    slot->stamp = *source_frame;
    slot->expires = now + std::chrono::seconds(2);
    slot->remaining = reservation->declarations;
    m->continuation_witness.worker_reserve(
        token, window, sample.model_frame, reservation->revision.value, source_frame->monitor);
    return {token, reservation->declarations};
}
std::optional<hyprimate::shader::WorkerSampleClaim> CHyprContinuationBase::take_worker_sample(
    Handle handle, std::uint64_t token, ProducerSample current) noexcept {
    for (auto &entry : m->observations.worker_samples) {
        if (!token || entry.token != token || entry.handle != handle) continue;
        const bool frame_live = std::ranges::any_of(m->frames, [&](const auto &frame) {
            return frame.monitor && frame.stamp.monitor == entry.stamp.monitor &&
                   frame.stamp.frame == current.model_frame &&
                   (entry.kind == PublicationKind::AcceptedOwnerDraw && entry.owner_proof
                           ? current.model_frame >= entry.sample.model_frame
                           : frame.stamp.now == entry.stamp.now);
        });
        if (!m->installed || entry.claimed || !entry.approved || Clock::now() >= entry.expires ||
            (entry.kind == PublicationKind::AcceptedOwnerDraw
                    ? !entry.owner_proof
                    : current.model_frame != entry.sample.model_frame) ||
            current.first_close_fadeout != entry.sample.first_close_fadeout || !frame_live) {
            m->observations.cancel_sample(entry);
            return std::nullopt;
        }
        entry.claimed = true;
        m->continuation_witness.worker_claim(token,
            entry.window,
            entry.sample.model_frame,
            current.model_frame,
            entry.reservation.revision.value);
        return hyprimate::shader::WorkerSampleClaim{
            entry.reservation, entry.sample, entry.window, entry.progress, entry.event_seed};
    }
    return std::nullopt;
}
void CHyprContinuationBase::cancel_worker_sample(Handle handle, std::uint64_t token) noexcept {
    for (auto &entry : m->observations.worker_samples)
        if (token && entry.token == token && entry.handle == handle) {
            m->observations.cancel_sample(entry);
            return;
        }
}
bool CHyprContinuationBase::reserve_producer(
    Handle handle, ProducerKey key, std::uint8_t declaration) noexcept {
    const auto *decl = m->declaration(key.prepared_generation, declaration);
    if (!m->installed || !decl || key.handle_index != handle.index ||
        key.handle_generation != handle.generation) {
#ifdef HYPRIMATE_DIAGNOSTICS
        std::fprintf(stderr,
            "[hyprimate] reserve_producer denied: identity installed=%d decl=%d\n",
            int(m->installed),
            int(decl != nullptr));
#endif
        return false;
    }
    auto owner = std::ranges::find_if(m->owners, [&](const auto &entry) {
        return entry.used && entry.handle == handle && entry.producer == key;
    });
    const bool created = owner == m->owners.end();
    std::uint64_t token = 0;
    if (created) {
        if (m->next_token == std::numeric_limits<std::uint64_t>::max()) return false;
        token = ++m->next_token;
    }
    if (created) {
        owner = std::ranges::find_if(m->owners, [](const auto &entry) { return !entry.used; });
        if (owner == m->owners.end()) {
#ifdef HYPRIMATE_DIAGNOSTICS
            std::fprintf(stderr, "[hyprimate] reserve_producer denied: no free owner binding\n");
#endif
            return false;
        }
    }
    try {
        if (!m->broker.reserve_producer(
                key, declaration, decl->ingress, decl->limits, decl->lanes)) {
#ifdef HYPRIMATE_DIAGNOSTICS
            std::fprintf(stderr,
                "[hyprimate] reserve_producer denied: broker refused producer=%llu generation=%llu "
                "handle=%u:%u decl=%u stride=%u packet=%u bytes=%u lanes=%zu\n",
                (unsigned long long)key.incarnation,
                (unsigned long long)key.prepared_generation,
                unsigned(key.handle_index),
                unsigned(key.handle_generation),
                unsigned(declaration),
                unsigned(decl->limits.stride),
                unsigned(decl->limits.packet_records),
                unsigned(decl->limits.packet_bytes),
                decl->lanes.size());
#endif
            return false;
        }
    } catch (...) {
        return false;
    }
    if (created) *owner = {true, handle, key, token};
    return true;
}
bool CHyprContinuationBase::reserve_scope(const ScopedContinuation &scope) noexcept {
    return m->reserve_scope(scope);
}
std::optional<StagedContinuation> CHyprContinuationBase::stage_records(Handle handle,
    ProducerKey key,
    std::uint8_t declaration,
    OwnerRevision revision,
    ProducerSample sample,
    std::uint16_t count,
    std::span<const std::byte> bytes,
    WindowId window,
    float progress) noexcept {
    if (!m->installed || key.handle_index != handle.index ||
        key.handle_generation != handle.generation)
        return std::nullopt;
    try {
        const auto staged =
            m->broker.stage_records(key, declaration, revision, sample, count, bytes);
        if (!staged) return std::nullopt;
        if (remember_staged(handle, *staged, sample, window, progress)) {
#ifdef HYPRIMATE_DIAGNOSTICS
            std::fprintf(stderr,
                "[hyprimate] continuation staged owner=%llu revision=%llu generation=%llu "
                "declaration=%u records=%u\n",
                static_cast<unsigned long long>(window),
                static_cast<unsigned long long>(revision.value),
                static_cast<unsigned long long>(key.prepared_generation),
                unsigned(declaration),
                unsigned(count));
#endif
            return staged;
        }
        m->broker.discard_staged(*staged);
    } catch (...) {
    }
    return std::nullopt;
}
std::optional<StagedContinuation> CHyprContinuationBase::adopt_staged(Handle handle,
    ProducerKey key,
    std::uint8_t declaration,
    OwnerRevision revision,
    ProducerSample sample,
    std::uint16_t count,
    ReservedBlock &&input,
    ReservedBlock &recycled,
    WindowId window,
    float progress,
    std::uint64_t token) noexcept {
    if (&input == &recycled || recycled || recycled.used() != 0) return std::nullopt;
    const bool known = m->installed && key.handle_index == handle.index &&
                       key.handle_generation == handle.generation &&
                       std::ranges::any_of(m->owners, [&](const auto &owner) {
                           return owner.used && owner.handle == handle && owner.producer == key;
                       });
    if (!known) {
        recycled = std::move(input);
        return std::nullopt;
    }
    Shared::ObservationRegistry::WorkerSample *source = nullptr;
    if (token) {
        for (auto &entry : m->observations.worker_samples)
            if (entry.token == token && entry.handle == handle) {
                source = &entry;
                break;
            }
        const bool frame_live = source && std::ranges::any_of(m->frames, [&](const auto &frame) {
            return frame.monitor && frame.stamp.monitor == source->stamp.monitor &&
                   (source->kind == PublicationKind::AcceptedOwnerDraw && source->owner_proof
                           ? frame.stamp.frame >= source->stamp.frame
                           : frame.stamp.frame == source->stamp.frame &&
                                 frame.stamp.now == source->stamp.now);
        });
        if (!source || !source->claimed || !source->approved || !frame_live ||
            Clock::now() >= source->expires || source->reservation.producer != key ||
            source->reservation.revision != revision ||
            source->sample.model_frame != sample.model_frame ||
            source->sample.first_close_fadeout != sample.first_close_fadeout ||
            source->window != window || source->progress != progress ||
            declaration >= ContinuationBroker::MAX_DECLARATIONS ||
            !(source->remaining & (1U << declaration))) {
            recycled = std::move(input);
            return std::nullopt;
        }
        source->remaining &= static_cast<std::uint8_t>(~(1U << declaration));
    }
    try {
        const auto staged =
            source ? m->broker.adopt_reserved(
                         key, declaration, token, count, std::move(input), recycled)
                   : m->broker.adopt_staged(
                         key, declaration, revision, sample, count, std::move(input), recycled);
        if (!staged) return std::nullopt;
        if (remember_staged(handle, *staged, sample, window, progress)) {
#ifdef HYPRIMATE_DIAGNOSTICS
            std::fprintf(stderr,
                "[hyprimate] continuation staged owner=%llu revision=%llu generation=%llu "
                "declaration=%u records=%u\n",
                static_cast<unsigned long long>(window),
                static_cast<unsigned long long>(revision.value),
                static_cast<unsigned long long>(key.prepared_generation),
                unsigned(declaration),
                unsigned(count));
#endif
            if (source)
                for (auto &entry : m->observations.pending)
                    if (entry.used && entry.staged == *staged) {
                        entry.observation = source->observation;
                        entry.fadeout = source->fadeout;
                        entry.geometry = source->geometry;
                        entry.stamp = source->stamp;
                        entry.retained = source->retained;
                        entry.approved = true;
                        if (source->owner_proof) {
                            entry.owner_proven = true;
                            entry.proof_output = source->owner_proof->output;
                            entry.proof_scope = source->owner_scope;
                            entry.expires = source->expires;
                        }
                        break;
                    }
            return staged;
        }
        m->broker.discard_staged(*staged);
    } catch (...) {
        if (!recycled && recycled.used() == 0) recycled = std::move(input);
    }
    return std::nullopt;
}
bool CHyprContinuationBase::remember_staged(Handle handle,
    const StagedContinuation &staged,
    const ProducerSample &sample,
    WindowId window,
    float progress) noexcept {
    if (!m->installed || !window || !sample.model_frame || !std::isfinite(progress) ||
        progress < 0 || progress > 1 || staged.producer.handle_index != handle.index ||
        staged.producer.handle_generation != handle.generation || !staged.revision.value)
        return false;
    const FrameStamp *stamp = nullptr;
    for (const auto &frame : m->frames)
        if (frame.monitor && frame.stamp.frame == sample.model_frame) {
            stamp = &frame.stamp;
            break;
        }
    if (!stamp)
        for (const auto &source : m->observations.worker_samples)
            if (source.token && source.claimed && source.handle == handle &&
                source.sample.model_frame == sample.model_frame &&
                source.reservation.producer == staged.producer &&
                source.reservation.revision == staged.revision && source.owner_proof) {
                stamp = &source.stamp;
                break;
            }
    if (!stamp) return false;
    auto owner = std::ranges::find_if(m->owners, [&](const auto &entry) {
        return entry.used && entry.handle == handle && entry.producer == staged.producer;
    });
    if (owner == m->owners.end() || !owner->native_token) return false;
    if (owner->window && owner->window != window) return false;
    for (auto &entry : m->observations.pending) {
        if (!entry.used || entry.handle != handle || entry.staged.declaration != staged.declaration)
            continue;
        if (entry.staged.producer == staged.producer) {
            // Reaching this point means the broker accepted the new revision,
            // so the old staged revision is no longer live there (for example,
            // it expired just before this staging). Do not revoke the new one.
            if (entry.sample.first_close_fadeout && !entry.approved &&
                entry.staged.revision.value < staged.revision.value &&
                entry.sample.model_frame < sample.model_frame) {
                entry = {};
                continue;
            }
#ifdef HYPRIMATE_DIAGNOSTICS
            std::fprintf(stderr,
                "[hyprimate] staging refused reason=pending_same_producer approved=%u "
                "first_close=%llu old_rev=%llu new_rev=%llu\n",
                unsigned(entry.approved),
                static_cast<unsigned long long>(entry.sample.first_close_fadeout),
                static_cast<unsigned long long>(entry.staged.revision.value),
                static_cast<unsigned long long>(staged.revision.value));
#endif
            return false;
        }
        const auto previous = std::ranges::find_if(m->owners, [&](const auto &binding) {
            return binding.used && binding.handle == handle &&
                   binding.producer == entry.staged.producer;
        });
        // Only a known, newer event can supersede an unconsumed publication.
        // An older worker result must not displace the current event's sample.
        if (previous == m->owners.end() || !previous->event_epoch || !owner->event_epoch ||
            previous->event_epoch >= owner->event_epoch)
            return false;
    }
    for (auto &entry : m->observations.pending) {
        if (!entry.used || entry.handle != handle || entry.staged.declaration != staged.declaration)
            continue;
        m->broker.revoke_staged(entry.staged);
        entry = {};
    }
    owner->window = window;
    for (auto &entry : m->observations.pending)
        if (!entry.used) {
            entry.used = true;
            entry.handle = handle;
            entry.staged = staged;
            entry.sample = sample;
            entry.progress = progress;
            entry.stamp = *stamp;
            if (sample.first_close_fadeout) entry.expires = Clock::now() + std::chrono::seconds(2);
            entry.window = window;
            entry.native_token = owner->native_token;
            return true;
        }
    return false;
}
void CHyprContinuationBase::approve_observation(Handle handle,
    const Observation &observation,
    const FrameStamp &stamp,
    const ContinuationObservationGeometry &geometry) noexcept {
    m->observations.approve_observation(m->installed, handle, observation, stamp, geometry);
}
void CHyprContinuationBase::approve_close_observation(Handle handle,
    const FadeoutFacts &facts,
    const FrameStamp &stamp,
    const ContinuationObservationGeometry &geometry) noexcept {
    m->observations.approve_close_observation(
        m->installed, handle, facts, stamp, geometry, m->close_producer_matches());
}
std::optional<ContinuationCloseIdentity> CHyprContinuationBase::close_identity(
    Handle handle, WindowId window, ScopeKey scope) const noexcept {
    if (!m->installed || !window ||
        (scope.kind == ScopeKind::Pinned ? scope.workspace != 0 : !scope.workspace))
        return std::nullopt;
    const Shared::OwnerBinding *selected = nullptr;
    for (const auto &owner : m->owners) {
        if (!owner.used || owner.handle != handle) continue;
        if (!selected || owner.event_epoch > selected->event_epoch) selected = &owner;
    }
    // The Close event's producer is reserved after the fadeout is associated, so an identity may
    // precede every producer of the handle. It then names only the handle; close_producer()
    // admits the newest producer of that handle, never one from another lifecycle.
    if (!selected)
        return ContinuationCloseIdentity{
            scope, ProducerKey{0, 0, handle.index, handle.generation}, window, true};
    if (!selected->producer.incarnation || !selected->producer.prepared_generation)
        return std::nullopt;
    return ContinuationCloseIdentity{scope, selected->producer, window, true};
}

bool CHyprContinuationBase::discard_staged(const StagedContinuation &staged) noexcept {
    for (auto &item : m->observations.pending)
        if (item.used && item.staged == staged) item = {};
    return m->broker.discard_staged(staged);
}
bool CHyprContinuationBase::bind_publication_receipt(const StagedContinuation &staged,
    std::shared_ptr<PublicationReceipt> receipt,
    std::uint64_t correlation) noexcept {
    return m->installed &&
           m->broker.bind_publication_receipt(staged, std::move(receipt), correlation);
}
bool CHyprContinuationBase::publish_notice(const ProducerNotice &notice) noexcept {
    return m->installed && m->broker.publish_notice(notice);
}
bool CHyprContinuationBase::seal_collection(const SubmissionWitness &w) noexcept {
    return m->installed && m->validate_observations(w) && m->broker.seal_collection(w);
}
std::optional<ScreenTick> CHyprContinuationBase::begin_output_tick(const ScopedContinuation &scope,
    const SubmissionWitness &w,
    Clock::time_point now,
    bool visible) noexcept {
    if (!m->installed) return std::nullopt;
    if (!m->validate_observations(w)) return std::nullopt;
#if defined(HYPRIMATE_CONTINUATION_WITNESS) && defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    if (!allow_tick(w)) return std::nullopt;
#endif
    for (std::size_t i = 0; i < m->scopes.size(); ++i) {
        if (!m->scopes[i] || *m->scopes[i] != scope) continue;
        if (m->ticks[i]) {
#ifdef HYPRIMATE_DIAGNOSTICS
            std::fprintf(
                stderr, "[hyprimate] continuation tick refused: previous tick still held\n");
#endif
            continue;
        }
        auto tick = m->broker.begin_output_tick(scope, w, now, visible);
#ifdef HYPRIMATE_DIAGNOSTICS
        if (!tick)
            std::fprintf(stderr,
                "[hyprimate] continuation tick refused by broker (serial=%llu frame=%llu)\n",
                static_cast<unsigned long long>(w.serial),
                static_cast<unsigned long long>(w.model_frame));
#endif
        if (tick) {
            m->ticks[i] = *tick;
#if defined(HYPRIMATE_CONTINUATION_WITNESS) && defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
            if (body_witness()) m->body_started[i] = true;
#endif
        }
        return tick;
    }
    return std::nullopt;
}
std::optional<std::uint64_t> CHyprContinuationBase::resolve_producer_token(
    const ScopedContinuation &scope, ProducerKey key) const noexcept {
    if (!m->installed || scope.key.prepared_generation != key.prepared_generation ||
        !m->declaration(key.prepared_generation, scope.key.declaration))
        return std::nullopt;
    for (std::size_t i = 0; i < m->scopes.size(); ++i)
        if (m->scopes[i] && *m->scopes[i] == scope)
            for (const auto &owner : m->owners)
                if (owner.used && owner.producer == key && owner.scopes[i] && owner.native_token)
                    return owner.native_token;
    return std::nullopt;
}

std::optional<ContinuationPacket> CHyprContinuationBase::packet(
    const ScreenTick &t, std::size_t i) const noexcept {
    auto packet = m->installed ? m->broker.packet(t, i) : std::nullopt;
#ifdef HYPRIMATE_DIAGNOSTICS
    if (packet)
        for (const auto &owner : m->owners)
            if (owner.used && owner.producer == packet->producer) {
                std::fprintf(stderr,
                    "[hyprimate] continuation packet owner=%llu producer=%llu revision=%llu "
                    "generation=%llu declaration=%u submission=%llu records=%u\n",
                    static_cast<unsigned long long>(owner.window),
                    static_cast<unsigned long long>(owner.native_token),
                    static_cast<unsigned long long>(packet->revision.value),
                    static_cast<unsigned long long>(packet->producer.prepared_generation),
                    unsigned(t.continuation.key.declaration),
                    static_cast<unsigned long long>(t.submission),
                    unsigned(packet->records));
                break;
            }
#endif
    return packet;
}
bool CHyprContinuationBase::with_packet_bytes(
    const ScreenTick &t, ContinuationPacketReader reader, void *data) const noexcept {
    return m->installed && m->broker.with_packet_bytes(t, reader, data);
}
std::optional<ProducerNotice> CHyprContinuationBase::notice(
    const ScreenTick &t, std::size_t i) const noexcept {
    auto notice = m->installed ? m->broker.notice(t, i) : std::nullopt;
#ifdef HYPRIMATE_DIAGNOSTICS
    if (notice && notice->kind == ProducerNoticeKind::OwnerDetached) {
        for (const auto &owner : m->owners)
            if (owner.used && owner.producer == notice->producer) {
                std::fprintf(stderr,
                    "[hyprimate] continuation notice owner=%llu producer=%llu revision=%llu "
                    "generation=%llu declaration=%u submission=%llu\n",
                    static_cast<unsigned long long>(owner.window),
                    static_cast<unsigned long long>(owner.native_token),
                    static_cast<unsigned long long>(notice->revision.value),
                    static_cast<unsigned long long>(notice->producer.prepared_generation),
                    unsigned(notice->declaration),
                    static_cast<unsigned long long>(t.submission));
                break;
            }
    }
#endif
    return notice;
}
bool CHyprContinuationBase::account_placement(const ScreenTick &t,
    const SubmissionWitness &w,
    std::uint64_t placement,
    PlacementResult result) noexcept {
    return m->installed && m->broker.account_placement(t, w, placement, result);
}
bool CHyprContinuationBase::accept_screen_draw(
    const ScreenTick &t, const SubmissionWitness &w) noexcept {
    return m->installed && m->broker.accept_screen_draw(t, w);
}

bool CHyprContinuationBase::reject_screen(
    const ScreenTick &t, const SubmissionWitness &w) noexcept {
    if (!m->installed || !m->broker.reject_screen(t, w)) return false;
    for (auto &tick : m->ticks)
        if (tick && tick->continuation == t.continuation && tick->revision == t.revision &&
            tick->submission == t.submission)
            tick.reset();
    return true;
}
std::optional<CommittedScreen> CHyprContinuationBase::replay(
    const ScopedContinuation &scope, const SubmissionWitness &w) const noexcept {
    return m->installed && !body_witness() ? m->broker.replay(scope, w) : std::nullopt;
}
void CHyprContinuationBase::retire_scope(const ScopedContinuation &scope) noexcept {
    m->retire_scope(scope);
}

// The source-free fence provides no independently authorized wallpaper image.
bool CHyprContinuationBase::with_post_wallpaper(const SubmissionWitness &,
    const hyprimate::shader::PostWallpaperRequest &,
    hyprimate::shader::PostWallpaperRender,
    void *) noexcept {
    return false;
}
bool CHyprContinuationBase::with_original_wallpaper(const SubmissionWitness &,
    const hyprimate::shader::OriginalWallpaperRequest &,
    hyprimate::shader::OriginalWallpaperRender,
    void *) noexcept {
    return false;
}
bool CHyprContinuationBase::validate_original_wallpaper(const SubmissionWitness &,
    const hyprimate::shader::OriginalWallpaperRequest &,
    const hyprimate::shader::OriginalWallpaperEvidence &) noexcept {
    return false;
}
bool CHyprContinuationBase::original_wallpaper_identity_still_authorized(const SubmissionWitness &,
    const hyprimate::shader::OriginalWallpaperRequest &,
    const hyprimate::shader::OriginalWallpaperEvidence &) noexcept {
    return false;
}

void CHyprContinuationBase::release_layer(
    const hyprimate::shader::ContinuationLayer &layer) noexcept {
    m->layer_pool.release(layer);
}

std::optional<FrameStamp> CHyprContinuationBase::last_stamp(MonitorId monitor) const noexcept {
    if (!m->installed || !monitor) return std::nullopt;
    for (const auto &frame : m->frames)
        if (frame.monitor && frame.stamp.monitor == monitor && frame.stamp.frame)
            return frame.stamp;
    return std::nullopt;
}
