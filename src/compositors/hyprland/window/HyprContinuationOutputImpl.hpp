#pragma once
// Private implementation state shared by the fence-backed and stock continuation hosts.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>

#include <dlfcn.h>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowEffectsController.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/gl/GLFramebuffer.hpp>
#include <hyprland/src/render/transformer/TransformerList.hpp>

#include "AnimationTransformer.hpp"
#include "ContinuationLayerPool.hpp"
#include "ContinuationObservationRegistry.hpp"
#include "HyprContinuationOutput.hpp"
#include "HyprWindowPort.hpp"
#include "compositors/hyprland/diagnostics/ContinuationWitness.hpp"
#include "compositors/hyprland/gl/NativeFramebuffer.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/gl/RawGlBracket.hpp"
#include "compositors/hyprland/shader/HyprShaderProgram.hpp"
#include "compositors/hyprland/shader/HyprShaderTarget.hpp"
#include "gl/Storage.hpp"

#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
#include <hyprland/src/render/ContinuationFence.hpp>
static_assert(HYPRLAND_CONTINUATION_FENCE_ABI >= 2 && HYPRLAND_CONTINUATION_FENCE_ABI <= 3);
#endif

using namespace hyprimate::animation;

#ifdef HYPRIMATE_DIAGNOSTICS
#define SCOPED_RECEIPT(message) std::fprintf(stderr, "[hyprimate] " message "\n")
#else
#define SCOPED_RECEIPT(message) ((void)0)
#endif

struct CHyprContinuationOutput::Impl {
    struct Frame {
        PHLMONITORREF monitor;
        FrameStamp stamp{};
    };
    using LayerPool = hyprimate::hyprland::ContinuationLayerPool;
    using ObservationRegistry = hyprimate::hyprland::ContinuationObservationRegistry;
    struct OwnerBinding {
        bool used = false;
        Handle handle{};
        ProducerKey producer{};
        std::uint64_t native_token = 0;
        std::uint64_t revision = 0;
        WindowId window = 0;
        std::array<bool, ContinuationBroker::MAX_AGGREGATES> scopes{};
        struct Accepted {
            OwnerRevision revision{};
            std::uint64_t event_seed = 0;
            float progress = 0;
            bool valid = false, finished = false, pending_interrupt = false;
        };
        std::array<Accepted, ContinuationBroker::MAX_DECLARATIONS> accepted{};
        std::uint64_t event_epoch = 0;
        // Stock host: monitor of the last accepted sample, to judge whether its window drew.
        std::uint64_t monitor = 0;
        bool detached = false;
    };
    void *plugin;
    CHyprWindowPort &port;
    ContinuationBroker &broker;
    hyprimate::shader::ContinuationCallbacks *callbacks = nullptr;
    std::array<Frame, ContinuationBroker::MAX_AGGREGATES> frames{};
    std::array<OwnerBinding, ContinuationBroker::MAX_PRODUCERS> owners{};
    struct Generation {
        std::uint64_t id = 0;
        std::shared_ptr<hyprimate::shader::WindowProgram> program;
    };
    std::array<Generation, ContinuationBroker::MAX_AGGREGATES> generations{};
    std::array<std::optional<ScopedContinuation>, ContinuationBroker::MAX_AGGREGATES> scopes{};
    // A close identity is minted when the fadeout is associated, before the Close event's
    // producer exists. The Close producer is the newest binding of the same handle and program
    // generation; an older (Open/Move) producer of that handle never matches.
    [[nodiscard]] bool close_producer(
        const ContinuationCloseIdentity &owner, const ProducerKey &producer) const noexcept {
        if (producer.handle_index != owner.producer.handle_index ||
            producer.handle_generation != owner.producer.handle_generation ||
            (owner.producer.prepared_generation &&
                producer.prepared_generation != owner.producer.prepared_generation) ||
            producer.incarnation < owner.producer.incarnation)
            return false;
        const OwnerBinding *newest = nullptr;
        for (const auto &binding : owners)
            if (binding.used && binding.handle.index == producer.handle_index &&
                binding.handle.generation == producer.handle_generation &&
                (!newest || binding.event_epoch > newest->event_epoch))
                newest = &binding;
        return newest && newest->producer == producer;
    }
    auto has_generation() const noexcept {
        return [this](std::uint64_t id) { return generation(id) != nullptr; };
    }
    auto close_producer_matches() const noexcept {
        return [this](const ContinuationCloseIdentity &owner, const ProducerKey &producer) {
            return close_producer(owner, producer);
        };
    }
    auto retire_observation_scope() noexcept {
        return [this](const ScopedContinuation &scope) { retire_scope(scope); };
    }
    auto notify_observation_revoked() noexcept {
        return [this](const SubmissionWitness &witness) {
            if (callbacks) callbacks->on_revoked(witness);
        };
    }
    bool validate_observations(const SubmissionWitness &w) noexcept {
        return observations.validate(
            w, has_generation(), close_producer_matches(), retire_observation_scope());
    }
    std::array<std::optional<ScreenTick>, ContinuationBroker::MAX_AGGREGATES> ticks{};
    LayerPool layer_pool;
    bool current_tick(const SubmissionWitness &w,
        const ScopedContinuation &scope,
        ScreenRevision revision) const noexcept {
        if (scope.key.output != w.output ||
            !declaration(scope.key.prepared_generation, scope.key.declaration))
            return false;
        bool matched = false;
        for (const auto &tick : ticks) {
            if (!tick || tick->continuation != scope || tick->submission != w.serial ||
                tick->revision != revision)
                continue;
            if (matched) return false;
            matched = true;
        }
        return matched;
    }
    std::uint64_t next_generation = 0, next_producer = 0;
    const Generation *generation(std::uint64_t id) const noexcept {
        for (const auto &g : generations)
            if (g.id == id && g.program) return &g;
        return nullptr;
    }
    const hyprimate::shader::ContinuationDeclaration *declaration(
        std::uint64_t id, std::uint8_t index) const noexcept {
        const auto *g = generation(id);
        if (!g) return nullptr;
        const auto &declarations = g->program->program.package().continuations;
        if (index >= declarations.size() || declarations[index].diagnostic_only) return nullptr;
        return &declarations[index];
    }
    bool reserve_scope(const ScopedContinuation &scope) noexcept {
        const auto *decl = declaration(scope.key.prepared_generation, scope.key.declaration);
        if (!installed || !decl || !callbacks || !callbacks->supports(*decl)) return false;
        if (continuation_witness.body_witness()) {
            const auto *g = generation(scope.key.prepared_generation);
            if (!g || g->program->program.package().path != continuation_witness.body_package() ||
                g->program->program.package().continuations.size() != 1)
                return false;
            for (const auto &entry : scopes)
                if (entry && *entry != scope) return false;
        }
        for (const auto &entry : scopes)
            if (entry && *entry == scope) return true;
        auto slot = std::ranges::find_if(scopes, [](const auto &entry) { return !entry; });
        if (slot == scopes.end()) return false;
        try {
            if (!broker.reserve_scope(scope, decl->limits)) return false;
            *slot = scope;
            return true;
        } catch (...) {
            return false;
        }
    }
    std::uint64_t next_token = 0, next_identity = 0;
    hyprimate::diagnostics::ContinuationWitness continuation_witness;
    ObservationRegistry observations{port, broker, continuation_witness};
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    std::array<bool, ContinuationBroker::MAX_AGGREGATES> body_started{};
    const LayerPool::Slot *body_scratch = nullptr;
#endif
    bool installed = false, revoking = false;
    OwnerBinding::Accepted *accepted(const ObservationRegistry::Pending &item) noexcept {
        if (item.staged.declaration >= ContinuationBroker::MAX_DECLARATIONS) return nullptr;
        for (auto &owner : owners) {
            if (!owner.used || owner.handle != item.handle ||
                owner.producer != item.staged.producer)
                continue;
            return &owner.accepted[item.staged.declaration];
        }
        return nullptr;
    }
    void remember_scope(
        ProducerKey key, std::uint8_t declaration, OutputEpoch output, ScopeKey scope) noexcept {
        for (auto &owner : owners)
            if (owner.used && owner.producer == key)
                for (std::size_t i = 0; i < scopes.size(); ++i)
                    if (scopes[i] &&
                        scopes[i]->key.prepared_generation == key.prepared_generation &&
                        scopes[i]->key.declaration == declaration &&
                        scopes[i]->key.output == output && scopes[i]->scope == scope)
                        owner.scopes[i] = true;
    }

    void clear_scope(std::size_t index) noexcept {
        ticks[index].reset();
        if (scopes[index]) observations.clear_scope(*scopes[index]);
        scopes[index].reset();
#ifdef HYPRIMATE_CONTINUATION_WITNESS
        body_started[index] = false;
#endif
        for (auto &owner : owners) owner.scopes[index] = false;
    }
    void retire_scope(const ScopedContinuation &scope) noexcept {
        bool registered = false;
        for (const auto &entry : scopes) registered |= entry && *entry == scope;
        for (auto &sample : observations.worker_samples)
            if (sample.token && sample.owner_proof &&
                sample.reservation.producer.prepared_generation == scope.key.prepared_generation &&
                sample.owner_proof->output == scope.key.output && sample.owner_scope == scope.scope)
                observations.cancel_sample(sample);
        for (auto &item : observations.pending)
            if (item.used && item.owner_proven &&
                item.staged.producer.prepared_generation == scope.key.prepared_generation &&
                item.staged.declaration == scope.key.declaration &&
                item.proof_output == scope.key.output && item.proof_scope == scope.scope) {
                broker.revoke_staged(item.staged);
                item = {};
            }
#if defined(HYPRIMATE_CONTINUATION_WITNESS) && defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
        if (body.scope == scope) body = {};
#endif
        broker.retire_scope(scope);
        layer_pool.retire_scope(scope);
        for (std::size_t i = 0; i < scopes.size(); ++i)
            if (scopes[i] && *scopes[i] == scope) clear_scope(i);
        // A fresh broker aggregate restarts its revision clock; drop the matching consumer before
        // a later reservation can reuse this scope key with its old Instance.
        if (registered && callbacks) callbacks->on_scope_revoked(scope);
    }
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    void prune_body_reservations() noexcept {
        if (!continuation_witness.body_witness()) return;
        for (std::size_t i = 0; i < scopes.size(); ++i) {
            // Once a consumer has begun, it owns retirement. Before that, no
            // presentation object exists to remove a revoked or expired scope.
            if (scopes[i] && !body_started[i] && !ticks[i] && !broker.retained_work(*scopes[i])) {
                const auto scope = *scopes[i];
                retire_scope(scope);
            }
        }
        for (auto &owner : owners) {
            if (!owner.used || std::ranges::any_of(owner.scopes, std::identity{}) ||
                std::ranges::any_of(observations.pending, [&](const auto &item) {
                    return item.used && item.staged.producer == owner.producer;
                }))
                continue;
            if (port.find_visuals(owner.handle) &&
                broker.producer_ready(owner.producer, 0).has_value())
                continue;
            broker.revoke_producer(owner.producer);
            owner = {};
        }
    }
#endif

    void discard_layers(OutputEpoch epoch) noexcept {
        layer_pool.discard_output(epoch);
        for (auto &tick : ticks)
            if (tick && tick->continuation.key.output == epoch) tick.reset();
    }
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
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
            !body.window || !body.producer_token || port.identity(event.owner) != body.window)
            return false;
        std::size_t index = 0;
        for (; index < scopes.size(); ++index)
            if (scopes[index] && *scopes[index] == body.scope) break;
        if (index == scopes.size() || !ticks[index] ||
            ticks[index]->submission != out.witness.serial ||
            ticks[index]->revision != body.revision)
            return false;
        std::size_t matching = 0;
        for (const auto &owner : owners)
            if (owner.used && owner.scopes[index] && owner.producer == body.producer &&
                owner.window == body.window && owner.native_token == body.producer_token &&
                body.scope.key.declaration < owner.accepted.size() &&
                owner.accepted[body.scope.key.declaration].valid)
                ++matching;
        if (matching != 1 || !port.session_unlocked()) return false;
        const auto current = port.observe(event.owner);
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
        return installed && out && out->active && out->witness == w ? out : nullptr;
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
        return port.session_unlocked() && ctx.active() &&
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
        if (!api->routeEligible(plugin, monitor, &incarnation, &exclusion) ||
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
        broker.revoke_exclusion(w);
#ifdef HYPRIMATE_CONTINUATION_WITNESS
        if (body.witness.output == w.output) body = {};
#endif
        out.active = false;
        out.full_damage = false;
        discard_layers(w.output);
        for (std::size_t i = 0; i < scopes.size(); ++i) {
            if (!scopes[i] || scopes[i]->key.output != w.output) continue;
            clear_scope(i);
        }
        for (auto &sample : observations.worker_samples)
            if (sample.token && sample.stamp.monitor == w.output.monitor)
                observations.cancel_sample(sample);
        for (auto &item : observations.pending) {
            if (!item.used || item.stamp.monitor != w.output.monitor) continue;
            broker.revoke_staged(item.staged);
            item = {};
        }
        if (result_authority && result_authority->witness == w) result_authority.reset();
        if (callbacks) callbacks->on_revoked(w);
    }
    std::uint64_t identity() noexcept {
        if (next_identity == std::numeric_limits<std::uint64_t>::max()) return 0;
        return ++next_identity;
    }
    static void observe(void *data, const Event &event) noexcept {
        auto &self = *static_cast<Impl *>(data);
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
        if (installed && api) api->invalidate(plugin, {});
        for (auto &output : outputs)
            if (output.used) revoke_admission(output);
        revoking = false;
    }
    void event(const Event &event);
#endif

    Impl(void *handle, CHyprWindowPort &p, ContinuationBroker &b)
        : plugin(handle), port(p), broker(b) {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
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
#endif
    }
};
