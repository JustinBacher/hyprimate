#include "HyprContinuationOutput.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <limits>
#include <optional>

#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowEffectsController.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/transformer/TransformerList.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/gl/GLFramebuffer.hpp>

#include "gl/NativeFramebuffer.hpp"
#include "gl/NativeResource.hpp"
#include "gl/RawGlBracket.hpp"
#include "gl/Storage.hpp"

#include "AnimationTransformer.hpp"
#include "shader/hyprland/HyprShaderProgram.hpp"
#include "shader/hyprland/HyprShaderTarget.hpp"
#include "HyprWindowPort.hpp"

#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
#include <hyprland/src/render/gl/GLRenderbuffer.hpp>
#include <hyprland/src/render/ContinuationFence.hpp>
static_assert(HYPRLAND_CONTINUATION_FENCE_ABI == 2);
#endif

using namespace hyprimate::animation;

struct CHyprContinuationOutput::Impl {
    struct Frame {
        PHLMONITORREF monitor;
        FrameStamp stamp{};
    };
    struct Pending {
        bool used = false, approved = false, retained = false;
        Handle handle{};
        StagedContinuation staged{};
        ProducerSample sample{};
        float progress = 0;
        WindowId window = 0;
        Observation observation{};
        FadeoutFacts fadeout{};
        ContinuationObservationGeometry geometry{};
        FrameStamp stamp{};
        std::uint64_t native_token = 0;
    };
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
            bool valid = false, finished = false;
        };
        std::array<Accepted, ContinuationBroker::MAX_DECLARATIONS> accepted{};
    };
    void *plugin;
    CHyprWindowPort &port;
    ContinuationBroker &broker;
    hyprimate::shader::ContinuationCallbacks *callbacks = nullptr;
    std::array<Frame, ContinuationBroker::MAX_AGGREGATES> frames{};
    std::array<Pending, ContinuationBroker::MAX_PRODUCERS> pending{};
    std::array<OwnerBinding, ContinuationBroker::MAX_PRODUCERS> owners{};
    struct Generation {
        std::uint64_t id = 0;
        std::shared_ptr<hyprimate::shader::WindowProgram> program;
    };
    std::array<Generation, ContinuationBroker::MAX_AGGREGATES> generations{};
    std::array<std::optional<ScopedContinuation>, ContinuationBroker::MAX_AGGREGATES> scopes{};
    std::array<std::optional<ScreenTick>, ContinuationBroker::MAX_AGGREGATES> ticks{};
    struct LayerSlot {
        SP<Render::IFramebuffer> image;
        hyprimate::shader::ContinuationLayer lease{};
        ScopedContinuation scope{};
        OutputEpoch output{};
        bool borrowed = false, rendered = false;
    };
    static constexpr std::size_t MAX_LAYERS = 16;
    static constexpr std::uint64_t MAX_LAYER_BYTES = 128ull * 1024 * 1024;
    std::array<LayerSlot, MAX_LAYERS> layers{};
    std::uint64_t next_lease = 0;
    bool rendering_layer = false;
    std::uint64_t next_generation = 0, next_producer = 0;
    const Generation *generation(std::uint64_t id) const noexcept {
        for (const auto &g : generations) if (g.id == id && g.program) return &g;
        return nullptr;
    }
    const hyprimate::shader::ContinuationDeclaration *declaration(std::uint64_t id, std::uint8_t index) const noexcept {
        const auto *g = generation(id);
        if (!g) return nullptr;
        const auto &declarations = g->program->program.package().continuations;
        if (index >= declarations.size() || declarations[index].diagnostic_only) return nullptr;
        return &declarations[index];
    }
    bool reserve_scope(const ScopedContinuation &scope) noexcept {
        const auto *decl = declaration(scope.key.prepared_generation, scope.key.declaration);
        if (!installed || !decl || !callbacks || !callbacks->supports(*decl)) return false;
        for (const auto &entry : scopes) if (entry && *entry == scope) return true;
        auto slot = std::ranges::find_if(scopes, [](const auto &entry) { return !entry; });
        if (slot == scopes.end()) return false;
        try {
            if (!broker.reserve_scope(scope, decl->limits)) return false;
            *slot = scope;
            return true;
        } catch (...) { return false; }
    }
    std::uint64_t next_token = 0, next_identity = 0;
    bool installed = false, revoking = false;
    OwnerBinding::Accepted *accepted(const Pending &item) noexcept {
        if (item.staged.declaration >= ContinuationBroker::MAX_DECLARATIONS) return nullptr;
        for (auto &owner : owners) {
            if (!owner.used || owner.handle != item.handle || owner.producer != item.staged.producer) continue;
            return &owner.accepted[item.staged.declaration];
        }
        return nullptr;
    }
    void remember_scope(ProducerKey key, std::uint8_t declaration, OutputEpoch output, ScopeKey scope) noexcept {
        for (auto &owner : owners) if (owner.used && owner.producer == key)
            for (std::size_t i = 0; i < scopes.size(); ++i)
                if (scopes[i] && scopes[i]->key.prepared_generation == key.prepared_generation &&
                    scopes[i]->key.declaration == declaration && scopes[i]->key.output == output &&
                    scopes[i]->scope == scope) owner.scopes[i] = true;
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
    };
    std::array<Output, ContinuationBroker::MAX_AGGREGATES> outputs{};
    const API *api = nullptr;
    Render::CRenderContext *callback_context = nullptr;
    const Event *callback_event = nullptr;
    Render::CRenderContext *plan_context = nullptr;
    Output *plan_output = nullptr;
    bool planning = false;
    hyprimate::shader::ContinuationPlanStage plan_stage{};
    std::optional<CommitReceipt> result_authority;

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
    static bool same_layer(const hyprimate::shader::ContinuationLayer &a,
        const hyprimate::shader::ContinuationLayer &b) noexcept {
        const auto rect = [](const auto &x, const auto &y) {
            return x.x == y.x && x.y == y.y && x.width == y.width && x.height == y.height;
        };
        return a.lease == b.lease && a.generation == b.generation && a.context_owner == b.context_owner &&
            a.width == b.width && a.height == b.height && a.revision == b.revision &&
            a.placement == b.placement && a.state == b.state &&
            rect(a.geometry.destination, b.geometry.destination) && rect(a.geometry.clip, b.geometry.clip) &&
            a.geometry.u0 == b.geometry.u0 && a.geometry.v0 == b.geometry.v0 &&
            a.geometry.u1 == b.geometry.u1 && a.geometry.v1 == b.geometry.v1;
    }
    void discard_layers(OutputEpoch epoch) noexcept {
        for (auto &slot : layers) if (slot.output == epoch) {
            slot.lease = {};
            slot.scope = {};
            slot.output = {};
            slot.rendered = false;
            slot.image.reset();
        }
        for (auto &tick : ticks) if (tick && tick->continuation.key.output == epoch) tick.reset();
    }
    void revoke_admission(Output &out) noexcept {
        const auto w = out.witness;
        broker.revoke_exclusion(w);
        out.active = false;
        out.full_damage = false;
        discard_layers(w.output);
        for (std::size_t i = 0; i < scopes.size(); ++i) {
            if (!scopes[i] || scopes[i]->key.output != w.output) continue;
            scopes[i].reset();
            for (auto &owner : owners) owner.scopes[i] = false;
        }
        for (auto &item : pending) {
            if (!item.used || item.stamp.monitor != w.output.monitor) continue;
            broker.discard_staged(item.staged);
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
        try { self.event(event); } catch (...) { self.invalidate_all(); }
        self.callback_context = old_context;
        self.callback_event = old_event;
    }
    void invalidate_all() noexcept {
        if (revoking) return;
        revoking = true;
        if (installed && api) api->invalidate(plugin, {});
        for (auto &output : outputs) if (output.used) revoke_admission(output);
        revoking = false;
    }
    void event(const Event &event);
#endif

    Impl(void *handle, CHyprWindowPort &p, ContinuationBroker &b) : plugin(handle), port(p), broker(b) {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
        using Query = const API *(*)(std::uint32_t, std::size_t) noexcept;
        auto symbol = dlsym(RTLD_DEFAULT, "hyprland_continuation_fence");
        Query query = nullptr;
        static_assert(sizeof(query) == sizeof(symbol));
        std::memcpy(&query, &symbol, sizeof(query));
        if (query) {
            const auto candidate = query(HYPRLAND_CONTINUATION_FENCE_ABI, sizeof(API));
            if (candidate && candidate->abi == HYPRLAND_CONTINUATION_FENCE_ABI && candidate->size == sizeof(API) &&
                candidate->subscribe && candidate->unsubscribe && candidate->invalidate && candidate->queue &&
                candidate->paint && candidate->stageOwner && candidate->tagTransformer && candidate->routeEligible &&
                candidate->acceptBody && candidate->requestFullDamage)
                api = candidate;
        }
#endif
    }
};

#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
void CHyprContinuationOutput::Impl::event(const Event &event) {
    using E = Render::Continuation::eEvent;
    using R = Render::Continuation::eResult;
    using Mode = Render::Continuation::eCommitMode;
    const auto monitor = event.monitor.lock();
    if (!monitor) return;
    const auto monitor_id = port.monitor_identity(monitor);
    if (!monitor_id) return;
    const OutputEpoch epoch{monitor_id, event.submission.incarnation};

    if (event.kind == E::ACQUIRED) {
        if ((!event.admitted && !event.fullRepair) || !event.submission.incarnation || !event.submission.serial ||
            !event.submission.epoch || !event.submission.output || !event.submission.swapchain ||
            !event.submission.buffer || !event.submission.renderbuffer || !event.submission.resources ||
            !event.submission.scene || !event.submission.context || !event.submission.backend ||
            !event.submission.eglDisplay || !event.submission.eglContext || !event.submission.pass ||
            !event.submission.mainFB || !event.submission.mainColor || !event.submission.outFB) return;
        const Frame *frame = nullptr;
        for (const auto &item : frames) if (item.monitor.lock() == monitor) { frame = &item; break; }
        if (!frame || !frame->stamp.frame || frame->stamp.monitor != monitor_id) return;
        for (auto &old : outputs) {
            if (!old.used || old.witness.output.monitor != monitor_id ||
                old.witness.output.incarnation >= epoch.incarnation) continue;
            broker.revoke_output(old.witness.output);
            if (old.active) revoke_admission(old);
            if (!old.composed && !broker.erase_debt(old.witness.output)) old = {};
        }
        auto *output = find_epoch(epoch);
        bool created = false;
        if (!output) {
            for (auto &item : outputs) if (!item.used) {
                item.used = true; item.monitor = event.monitor;
                for (auto &id : item.stable) id = identity();
                output = &item;
                created = true;
                break;
            }
        }
        if (!output) return;
        if (output->active || output->composed || std::ranges::any_of(output->stable, [](auto id) { return !id; })) {
            if (created) *output = {};
            return;
        }
        const auto &native = event.submission;
        SubmissionWitness witness{
            .output = epoch, .serial = native.serial, .model_frame = frame->stamp.frame,
            .exclusion_epoch = native.epoch,
            .physical_output = output->stable[0], .swapchain = output->stable[1],
            .buffer = identity(), .renderbuffer = identity(),
            .regular_workspace = port.workspace_identity(monitor->m_activeWorkspace),
            .special_workspace = port.workspace_identity(monitor->m_activeSpecialWorkspace),
            .scene_resources = output->stable[2], .context = output->stable[3],
            .backend = output->stable[4], .egl_owner = output->stable[5],
            .primary_pass = output->stable[6], .main_fb = identity(), .main_color = identity(), .out_fb = identity(),
            .logical_x = monitor->m_position.x, .logical_y = monitor->m_position.y,
            .logical_width = monitor->m_size.x, .logical_height = monitor->m_size.y, .scale = native.scale,
            .width = native.width, .height = native.height, .transform = static_cast<std::uint8_t>(native.transform),
            .time = frame->stamp.now,
        };
        if (!broker.acquire_submission(witness, {.collect = event.admitted, .full_repair = event.fullRepair, .fence_available = true})) {
            if (created) *output = {};
            return;
        }
        output->native = native; output->witness = witness; output->active = true;
        output->commit_mode = Mode::NONE;
        const bool work = event.admitted &&
            std::ranges::any_of(scopes, [&](const auto &scope) { return scope && broker.scope_needs_tick(*scope, witness); });
        output->full_damage = work && event.context && api->requestFullDamage(plugin, *event.context, native);
        if (work && !output->full_damage) {
            revoke_admission(*output);
            api->invalidate(plugin, event.monitor);
            return;
        }
        if (callbacks) {
            const auto admitted = Admission{.collect = event.admitted, .full_repair = event.fullRepair, .fence_available = true};
            callbacks->on_acquired(witness, admitted);
        }
        if (!installed || !output->active || output->witness != witness) return;

        if (!event.admitted) return;
        for (auto &item : pending) {
            if (!item.used || !item.approved || item.sample.model_frame != witness.model_frame ||
                item.stamp.monitor != monitor_id || item.staged.kind != PublicationKind::ApprovedPrepaintObservation)
                continue;
            const auto same_box = [](const hyprimate::Box &a, const hyprimate::Box &b) {
                return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
            };
            ScopeKey scope{};
            bool valid = port.session_unlocked();
            bool security_revoked = !valid;
            if (item.retained) {
                const auto now = port.fadeout_facts(item.fadeout.fadeout);
                security_revoked |= now && now->no_screen_share;
                const auto &before = item.fadeout;
                valid = valid && now && now->alive && now->image_available && !now->no_screen_share &&
                    now->continuation_owner && before.continuation_owner &&
                    *now->continuation_owner == *before.continuation_owner &&
                    now->continuation_owner->unambiguous && now->continuation_owner->window == item.window &&
                    now->continuation_owner->producer == item.staged.producer &&
                    now->monitor == before.monitor && now->workspace == before.workspace &&
                    now->workspace_bound == before.workspace_bound && now->scale == before.scale &&
                    now->blurred == before.blurred && now->pre_blur == before.pre_blur &&
                    now->pre_blur_info == before.pre_blur_info && same_box(now->native_box, before.native_box) &&
                    now->image_size.x == before.image_size.x && now->image_size.y == before.image_size.y;
                if (valid) scope = now->continuation_owner->scope;
            } else {
                const auto now = port.observe_id(item.window);
                security_revoked |= now && now->no_screen_share;
                const auto &before = item.observation;
                valid = valid && now && now->mapped && !now->hidden && !now->no_screen_share && now->workspace_visible &&
                    !now->workspace_moving && now->window == before.window && now->monitor == before.monitor &&
                    now->workspace == before.workspace && now->pinned == before.pinned && now->scale == before.scale &&
                    same_box(now->body, before.body) && same_box(now->capture, before.capture) &&
                    same_box(now->screen, before.screen) && now->workspace_offset.x == before.workspace_offset.x &&
                    now->workspace_offset.y == before.workspace_offset.y && now->floating_offset.x == before.floating_offset.x &&
                    now->floating_offset.y == before.floating_offset.y;
                if (valid) {
                    if (now->pinned) scope = {ScopeKind::Pinned, 0};
                    else if (now->workspace && now->workspace == witness.special_workspace) scope = {ScopeKind::Special, now->workspace};
                    else scope = {ScopeKind::Regular, now->workspace};
                }
            }
            if (!valid) {
                broker.discard_staged(item.staged);
                if (security_revoked || item.geometry.completed) broker.revoke_producer(item.staged.producer);
                item = {}; continue;
            }
            if ((scope.kind == ScopeKind::Regular && scope.workspace != witness.regular_workspace) ||
                (scope.kind == ScopeKind::Special && scope.workspace != witness.special_workspace) ||
                (scope.kind != ScopeKind::Pinned && !scope.workspace)) {
                broker.discard_staged(item.staged);
                if (item.geometry.completed) broker.revoke_producer(item.staged.producer);
                item = {}; continue;
            }

            std::array<ObservationRoute, ContinuationBroker::MAX_AGGREGATES> routes{};
            std::size_t count = 0;
            bool ready = true;
            for (const auto destination : port.monitors_overlapping(item.geometry.footprint)) {
                Output *target = nullptr;
                for (auto &candidate : outputs) {
                    if (!candidate.used || candidate.witness.output.monitor != destination || !candidate.monitor) continue;
                    std::uint64_t incarnation = 0, exclusion = 0;
                    if (api->routeEligible(plugin, candidate.monitor, &incarnation, &exclusion) &&
                        candidate.witness.output.incarnation == incarnation && candidate.witness.exclusion_epoch == exclusion)
                        target = &candidate;
                }
                if (!target || count == routes.size()) { ready = false; break; }
                ScopeKey destination_scope{scope.kind, 0};
                if (scope.kind == ScopeKind::Regular) destination_scope.workspace = target->witness.regular_workspace;
                if (scope.kind == ScopeKind::Special && target->witness.special_workspace != scope.workspace) continue;
                if (scope.kind == ScopeKind::Special) destination_scope.workspace = target->witness.special_workspace;
                if (scope.kind != ScopeKind::Pinned && !destination_scope.workspace) { ready = false; break; }
                routes[count++] = {target->witness.output, target->witness.exclusion_epoch,
                    destination_scope, witness.time + std::chrono::seconds(2)};
            }
            if (ready && count && broker.accept_observation({item.staged, witness, scope,
                    {routes.data(), count}, item.progress, item.geometry.event_seed, true})) {
                auto *last = accepted(item);
                if (!last) {
                    broker.revoke_producer(item.staged.producer);
                } else {
                    for (std::size_t i = 0; i < count; ++i)
                        remember_scope(item.staged.producer, item.staged.declaration, routes[i].output, routes[i].scope);
                    *last = {item.staged.revision, item.geometry.event_seed, item.progress, true, false};
                    const auto kind = item.geometry.completed ? ProducerNoticeKind::Completed : ProducerNoticeKind::Progress;
                    const bool notified = broker.publish_notice({item.staged.producer, item.staged.declaration,
                        item.staged.revision, kind, item.progress, item.geometry.event_seed});
                    last->finished = notified && item.geometry.completed;
                    if (!notified) broker.revoke_producer(item.staged.producer);
                }
                item = {};
            } else {
                broker.discard_staged(item.staged);
                if (item.geometry.completed) broker.revoke_producer(item.staged.producer);
                item = {};
            }
        }
        return;
    }

    auto *output = find_native(event.submission, monitor);
    if (!output) return;
    if (event.kind == E::REVOKED) {
        revoke_admission(*output);
    } else if (event.kind == E::BODY && output->active && callbacks && event.owner) {
        const auto witness = output->witness;
        const auto window = port.identity(event.owner);
        if (window) callbacks->on_body(witness, window);
    } else if (event.kind == E::DRAW && output->active && callbacks && event.damage) {
        std::array<hyprimate::Box, 64> rectangles{};
        std::size_t count = 0;
        bool overflow = false;
        event.damage->forEachRect([&](const auto &rect) {
            if (count == rectangles.size()) { overflow = true; return; }
            rectangles[count++] = {double(rect.x1), double(rect.y1),
                double(rect.x2 - rect.x1), double(rect.y2 - rect.y1)};
        });
        if (overflow) { api->invalidate(plugin, event.monitor); return; }
        const auto witness = output->witness;
        callbacks->on_draw(witness, event.token, {rectangles.data(), count});
    } else if (event.kind == E::OWNER_ACCEPTED && output->active && event.admitted &&
        event.damage && !event.damage->empty()) {
        const auto owner = event.owner.lock();
        for (auto &item : pending) {
            if (!item.used || item.staged.kind != PublicationKind::AcceptedOwnerDraw ||
                item.native_token != event.token || !owner || item.window != port.identity(event.owner) ||
                item.sample.model_frame != output->witness.model_frame) continue;
            const auto current = port.observe(event.owner);
            const auto &before = item.observation;
            if (!item.approved || !item.geometry.owner_requested || !current || !port.session_unlocked() ||
                current->no_screen_share || !current->mapped || current->hidden || !current->workspace_visible ||
                current->monitor != output->witness.output.monitor || current->workspace != before.workspace ||
                current->pinned != before.pinned || current->scale != before.scale ||
                current->capture.x != before.capture.x || current->capture.y != before.capture.y ||
                current->capture.w != before.capture.w || current->capture.h != before.capture.h ||
                current->workspace_offset.x != before.workspace_offset.x || current->workspace_offset.y != before.workspace_offset.y ||
                current->floating_offset.x != before.floating_offset.x || current->floating_offset.y != before.floating_offset.y) {
                broker.discard_staged(item.staged);
                if (!port.session_unlocked() || (current && current->no_screen_share))
                    broker.revoke_producer(item.staged.producer);
                item = {}; continue;
            }
            const auto scope = current->pinned ? ScopeKey{ScopeKind::Pinned, 0} :
                ScopeKey{current->workspace == output->witness.special_workspace ? ScopeKind::Special : ScopeKind::Regular, current->workspace};
            const auto &w = output->witness;
            const ScopedContinuation partition{
                {item.staged.producer.prepared_generation, item.staged.declaration, w.output}, scope};
            const bool visible = scope.kind == ScopeKind::Pinned || (scope.workspace &&
                scope.workspace == (scope.kind == ScopeKind::Special ? w.special_workspace : w.regular_workspace));
            if (visible && reserve_scope(partition) &&
                broker.accept_owner({item.staged, w, scope, OwnerDrawProof::FinalMappedBody,
                    item.progress, item.geometry.event_seed, true})) {
                if (auto *last = accepted(item)) {
                    *last = {item.staged.revision, item.geometry.event_seed, item.progress, true, false};
                    remember_scope(item.staged.producer, item.staged.declaration, output->witness.output, scope);
                    if (!broker.publish_notice({item.staged.producer, item.staged.declaration,
                            item.staged.revision, ProducerNoticeKind::Progress, item.progress, item.geometry.event_seed}))
                        broker.revoke_producer(item.staged.producer);
                } else
                    broker.revoke_producer(item.staged.producer);
            } else {
                broker.discard_staged(item.staged);
            }
            item = {};
        }
    } else if (event.kind == E::COMPOSED && output->active) {
        if (event.commitID || (event.commitMode != Mode::SYNCHRONOUS && event.commitMode != Mode::ASYNCHRONOUS) ||
            (event.admitted && !broker.seal_collection(output->witness))) {
            revoke_admission(*output);
            api->invalidate(plugin, event.monitor);
            return;
        }
        const CompositionReceipt receipt{output->witness,
            event.commitMode == Mode::SYNCHRONOUS ? std::optional<std::uint64_t>{0} : std::nullopt, {}};
        output->composed = broker.composed(receipt);
        output->active = false;
        if (!output->composed) {
            revoke_admission(*output);
            api->invalidate(plugin, event.monitor);
            return;
        }
        output->commit_mode = event.commitMode;
        if (callbacks) callbacks->on_composed(receipt);
    } else if (event.kind == E::QUEUED && output->composed &&
        output->commit_mode == Mode::ASYNCHRONOUS && event.commitMode == Mode::ASYNCHRONOUS) {
        if (broker.commit_queued(output->witness, event.commitID) && callbacks)
            callbacks->on_queued(output->witness, event.commitID);
    } else if (event.kind == E::RESULT &&
        (event.result == R::COMMITTED || event.result == R::FAILED || event.result == R::REJECTED)) {
        const auto w = output->witness;
        if (event.commitMode == Mode::NONE) {
            if (event.commitID || event.result == R::COMMITTED ||
                (output->composed && !broker.cancel_unassociated(w))) return;
            output->composed = false;
            output->commit_mode = Mode::NONE;
            revoke_admission(*output);
            if (broker.erase_debt(w.output)) api->invalidate(plugin, event.monitor);
            return;
        }
        if (!output->composed || output->commit_mode != event.commitMode ||
            (event.commitMode == Mode::SYNCHRONOUS ? event.commitID != 0 : event.commitID == 0)) return;
        const CommitReceipt receipt{w, event.commitID, event.result == R::COMMITTED};
        if (!broker.commit_result(receipt)) return;
        output->composed = false;
        output->commit_mode = Mode::NONE;
        if (receipt.success) result_authority = receipt;
        if (callbacks) callbacks->on_result(receipt);
        result_authority.reset();
        for (auto &tick : ticks) if (tick && tick->continuation.key.output == w.output &&
            tick->submission == w.serial) tick.reset();
    } else if (event.kind == E::CLEANUP_TRANSFERRED || event.kind == E::CLEANUP_COMPLETED) {
        const OutputEpoch old{monitor_id, event.oldSubmission.incarnation};
        if (const auto debt = broker.erase_debt(old); debt && event.cleanupSerial) {
            broker.acknowledge_native_cleanup({old, debt->revision, output->witness, event.cleanupSerial,
                event.kind == E::CLEANUP_TRANSFERRED ? NativeCleanupKind::Transferred : NativeCleanupKind::Completed});
        }
    }
}
#endif

CHyprContinuationOutput::CHyprContinuationOutput(void *plugin, CHyprWindowPort &port, ContinuationBroker &broker)
    : m(std::make_unique<Impl>(plugin, port, broker)) {}
CHyprContinuationOutput::~CHyprContinuationOutput() { shutdown(); }
bool CHyprContinuationOutput::capable() const noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    return m->api != nullptr;
#else
    return false;
#endif
}
void CHyprContinuationOutput::set_callbacks(hyprimate::shader::ContinuationCallbacks *callbacks) noexcept {
    if (!m->installed) m->callbacks = callbacks;
}
bool CHyprContinuationOutput::installed() const noexcept { return m->installed; }
bool CHyprContinuationOutput::install() noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    if (m->installed || !m->callbacks || !m->api || !m->api->subscribe(m->plugin, m.get(), &Impl::observe)) return false;
    m->installed = true;
    // Every existing plugin transformer must become native-owned before any
    // detached work is admitted. Partial tagging is rolled back by unsubscribe.
    for (const auto &window : Desktop::windowState()->windows()) {
        if (!window) continue;
        auto *transformer = window->effects().transformers()->get<CAnimationTransformer>();
        if (transformer && !m->api->tagTransformer(m->plugin, PHLWINDOWREF{window}, transformer)) {
            shutdown();
            return false;
        }
    }
    return true;
#else
    return false;
#endif
}
void CHyprContinuationOutput::shutdown() noexcept {
    revoke_all();
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    if (m->installed) {
        m->api->unsubscribe(m->plugin);
        m->installed = false;
    }
#endif
    for (auto &entry : m->pending) {
        if (entry.used) m->broker.discard_staged(entry.staged);
        entry = {};
    }
}
void CHyprContinuationOutput::revoke_handle(Handle handle) noexcept {
    for (auto &owner : m->owners) {
        if (owner.used && owner.handle == handle) {
            m->broker.revoke_producer(owner.producer);
            owner = {};
        }
    }
    for (auto &entry : m->pending) if (entry.used && entry.handle == handle) entry = {};
}
void CHyprContinuationOutput::interrupt_handle(Handle handle) noexcept {
    for (auto &owner : m->owners) {
        if (!owner.used || owner.handle != handle) continue;
        bool revoke = false;
        for (std::size_t declaration = 0; declaration < owner.accepted.size(); ++declaration) {
            auto &last = owner.accepted[declaration];
            if (!last.valid || last.finished) continue;
            last.finished = m->broker.publish_notice({owner.producer, static_cast<std::uint8_t>(declaration),
                last.revision, ProducerNoticeKind::Interrupted, last.progress, last.event_seed});
            revoke |= !last.finished;
        }
        if (revoke) m->broker.revoke_producer(owner.producer);
    }
    for (auto &entry : m->pending) {
        if (!entry.used || entry.handle != handle) continue;
        m->broker.discard_staged(entry.staged);
        entry = {};
    }
}
void CHyprContinuationOutput::revoke_all() noexcept {
    for (auto &owner : m->owners) {
        if (owner.used) m->broker.revoke_producer(owner.producer);
        owner = {};
    }
    for (auto &entry : m->pending) {
        if (entry.used) m->broker.discard_staged(entry.staged);
        entry = {};
    }
    invalidate();
    for (auto &scope : m->scopes) scope.reset();
    for (auto &generation : m->generations) {
        if (generation.id) m->broker.retire_generation(generation.id);
        generation = {};
    }
}
void CHyprContinuationOutput::retire_generation(std::uint64_t generation) noexcept {
    if (!generation) return;
    m->broker.retire_generation(generation);
    for (auto &owner : m->owners)
        if (owner.used && owner.producer.prepared_generation == generation) owner = {};
    for (auto &entry : m->pending)
        if (entry.used && entry.staged.producer.prepared_generation == generation) entry = {};
    for (auto &scope : m->scopes)
        if (scope && scope->key.prepared_generation == generation) scope.reset();
    for (auto &entry : m->generations)
        if (entry.id == generation) entry = {};
    invalidate();
}
void CHyprContinuationOutput::frame(const PHLMONITOR &monitor, const FrameStamp &stamp) noexcept {
    if (!monitor || !stamp.monitor || !stamp.frame) return;
    m->broker.expire(stamp.now);
    for (auto &entry : m->pending) {
        if (entry.used && !entry.sample.first_close_fadeout &&
            entry.sample.model_frame < stamp.frame && entry.stamp.monitor == stamp.monitor) {
            m->broker.discard_staged(entry.staged);
            if (entry.geometry.completed) m->broker.revoke_producer(entry.staged.producer);
            entry = {};
        }
    }
    for (auto &entry : m->frames) {
        if (entry.monitor.lock() == monitor || !entry.monitor) {
            entry = {PHLMONITORREF{monitor}, stamp};
            return;
        }
    }
}
void CHyprContinuationOutput::plan(const PHLMONITOR &monitor, Render::CRenderContext &ctx,
    hyprimate::shader::ContinuationPlanStage stage) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    if (!m->installed || !m->callbacks || m->planning || m->callback_event || !monitor) return;
    if (stage != hyprimate::shader::ContinuationPlanStage::PostWallpaper &&
        stage != hyprimate::shader::ContinuationPlanStage::PostWindows) return;
    for (auto &out : m->outputs) {
        if (!out.used || !out.active || out.monitor.lock() != monitor ||
            out.native.context != reinterpret_cast<std::uintptr_t>(&ctx) ||
            out.native.pass != reinterpret_cast<std::uintptr_t>(&ctx.m_pass)) continue;
        m->planning = true;
        m->plan_context = &ctx;
        m->plan_output = &out;
        m->plan_stage = stage;
        m->callbacks->on_plan(out.witness, stage);
        m->planning = false;
        m->plan_context = nullptr;
        m->plan_output = nullptr;
        return;
    }
#else
    (void)monitor; (void)ctx; (void)stage;
#endif
}
void CHyprContinuationOutput::invalidate(const PHLMONITORREF &monitor) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    for (auto &output : m->outputs) {
        if (!output.used || (monitor && output.monitor != monitor)) continue;
        m->revoke_admission(output);
    }
    if (m->installed) m->api->invalidate(m->plugin, monitor);
#else
    (void)monitor;
#endif
}
void CHyprContinuationOutput::remove_monitor(const PHLMONITOR &monitor) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    if (!m->installed || !monitor) return;
    const auto id = m->port.monitor_identity(monitor);
    invalidate(PHLMONITORREF{monitor});
    for (auto &frame : m->frames) if (frame.stamp.monitor == id) frame = {};
    for (auto &out : m->outputs) if (out.used && out.witness.output.monitor == id)
        m->broker.revoke_output(out.witness.output);
    // A removed monitor is no longer admissible. Keep any outstanding
    // matching commit or dirty backing debt until native retirement.
    if (m->broker.forget_monitor(id))
        for (auto &out : m->outputs) if (out.used && out.witness.output.monitor == id) out = {};
#else
    (void)monitor;
#endif
}
bool CHyprContinuationOutput::needs_frame(MonitorId monitor) const noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    for (const auto &output : m->outputs)
        if (output.used && output.witness.output.monitor == monitor && m->broker.needs_frame(output.witness.output)) return true;
#else
    (void)monitor;
#endif
    return false;
}
std::size_t CHyprContinuationOutput::ready_scopes(const SubmissionWitness &w, std::span<ReadyScope> scopes) const noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    const auto *out = m->active(w);
    if (!out || !m->planning || m->plan_output != out) return scopes.size() + 1;
    std::size_t count = 0;
    for (const auto &scope : m->scopes) {
        if (!scope || !m->broker.scope_needs_tick(*scope, w)) continue;
        const auto *generation = m->generation(scope->key.prepared_generation);
        if (!out->full_damage || !generation || count == scopes.size()) return scopes.size() + 1;
        scopes[count++] = {*scope, generation->program};
    }
    return count;
#else
    (void)w; (void)scopes;
    return 0;
#endif
}
bool CHyprContinuationOutput::retained_work(const ScopedContinuation &scope) const noexcept {
    return m->installed && m->broker.retained_work(scope);
}
std::optional<ScreenRevision> CHyprContinuationOutput::committed_revision(
    const ScopedContinuation &scope, const CommitReceipt &result) const noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    if (!m->result_authority || m->result_authority->witness != result.witness ||
        m->result_authority->commit_id != result.commit_id || !result.success) return std::nullopt;
    return m->broker.committed_revision(scope, result);
#else
    (void)scope; (void)result;
    return std::nullopt;
#endif
}
void CHyprContinuationOutput::require_clean(const SubmissionWitness &w) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    auto *out = m->find_epoch(w.output);
    if (m->installed && out && out->witness == w && m->broker.erase_debt(w.output))
        m->api->invalidate(m->plugin, out->monitor);
#else
    (void)w;
#endif
}
std::optional<hyprimate::shader::ContinuationReservation> CHyprContinuationOutput::prepare_advance(
    Handle handle, const std::shared_ptr<hyprimate::shader::WindowProgram> &program, PublicationKind kind) noexcept {
    if (!m->installed || !program || !handle.generation) return std::nullopt;
    const auto &decls = program->program.package().continuations;
    if (decls.empty() || !m->callbacks || std::ranges::any_of(decls, [&](const auto &declaration) {
            return !declaration.diagnostic_only && declaration.ingress == kind && !m->callbacks->supports(declaration);
        })) return std::nullopt;
    try {
        auto generation = std::ranges::find_if(m->generations, [&](const auto &g) { return g.program == program; });
        if (generation == m->generations.end()) {
            generation = std::ranges::find_if(m->generations, [](const auto &g) { return !g.program; });
            if (generation == m->generations.end() || m->next_generation == UINT64_MAX) return std::nullopt;
            *generation = {++m->next_generation, program};
        }
        auto owner = std::ranges::find_if(m->owners, [&](const auto &o) {
            return o.used && o.handle == handle && o.producer.prepared_generation == generation->id;
        });
        ProducerKey key{};
        if (owner != m->owners.end()) key = owner->producer;
        else {
            if (m->next_producer == UINT64_MAX) return std::nullopt;
            key = {++m->next_producer, generation->id, handle.index, handle.generation};
        }
        std::uint8_t mask = 0, required = 0;
        for (std::size_t i = 0; i < decls.size() && i < ContinuationBroker::MAX_DECLARATIONS; ++i) {
            if (decls[i].diagnostic_only || decls[i].ingress != kind) continue;
            required |= static_cast<std::uint8_t>(1u << i);
            const auto declaration = static_cast<std::uint8_t>(i);
            auto ready = m->broker.producer_ready(key, declaration);
            if (!ready) {
                if (!reserve_producer(handle, key, declaration)) return std::nullopt;
                ready = m->broker.producer_ready(key, declaration);
                if (!ready) return std::nullopt;
            }
            if (*ready) mask |= static_cast<std::uint8_t>(1u << i);
        }
        if (!required) return std::nullopt;
        // Backpressure forbids publishing this frame, not drawing the owner.
        // can_stage() remains false until all declarations have reserved space.
        if (mask != required) return hyprimate::shader::ContinuationReservation{key, {}, 0};
        owner = std::ranges::find_if(m->owners, [&](const auto &o) { return o.used && o.producer == key; });
        if (owner == m->owners.end() || owner->revision == UINT64_MAX) return std::nullopt;
        return hyprimate::shader::ContinuationReservation{key, {++owner->revision}, mask};
    } catch (...) { return std::nullopt; }
}
bool CHyprContinuationOutput::reserve_producer(Handle handle, ProducerKey key, std::uint8_t declaration) noexcept {
    const auto *decl = m->declaration(key.prepared_generation, declaration);
    if (!m->installed || !decl || key.handle_index != handle.index || key.handle_generation != handle.generation) return false;
    auto owner = std::ranges::find_if(m->owners, [&](const auto &entry) {
        return entry.used && entry.handle == handle && entry.producer == key;
    });
    const bool created = owner == m->owners.end();
    std::uint64_t token = 0;
    if (created) {
        for (const auto &entry : m->owners)
            if (entry.used && entry.handle == handle) { token = entry.native_token; break; }
        if (!token) {
            if (m->next_token == std::numeric_limits<std::uint64_t>::max()) return false;
            token = ++m->next_token;
        }
    }
    if (created) {
        owner = std::ranges::find_if(m->owners, [](const auto &entry) { return !entry.used; });
        if (owner == m->owners.end()) return false;
    }
    try {
        if (!m->broker.reserve_producer(key, declaration, decl->ingress, decl->limits, decl->lanes)) return false;
    } catch (...) { return false; }
    if (created) *owner = {true, handle, key, token};
    return true;
}
bool CHyprContinuationOutput::reserve_scope(const ScopedContinuation &scope) noexcept {
    return m->reserve_scope(scope);
}
std::optional<StagedContinuation> CHyprContinuationOutput::stage_records(Handle handle, ProducerKey key, std::uint8_t declaration,
    OwnerRevision revision, ProducerSample sample, std::uint16_t count, std::span<const std::byte> bytes,
    WindowId window, float progress) noexcept {
    if (!m->installed || key.handle_index != handle.index || key.handle_generation != handle.generation) return std::nullopt;
    try {
        const auto staged = m->broker.stage_records(key, declaration, revision, sample, count, bytes);
        if (!staged) return std::nullopt;
        if (remember_staged(handle, *staged, sample, window, progress)) return staged;
        m->broker.discard_staged(*staged);
    } catch (...) {}
    return std::nullopt;
}
std::optional<StagedContinuation> CHyprContinuationOutput::adopt_staged(Handle handle, ProducerKey key,
    std::uint8_t declaration, OwnerRevision revision, ProducerSample sample, std::uint16_t count,
    ReservedBlock &&input, ReservedBlock &recycled, WindowId window, float progress) noexcept {
    if (&input == &recycled || recycled || recycled.used() != 0) return std::nullopt;
    const bool known = m->installed && key.handle_index == handle.index && key.handle_generation == handle.generation &&
        std::ranges::any_of(m->owners, [&](const auto &owner) {
            return owner.used && owner.handle == handle && owner.producer == key;
        });
    if (!known) {
        recycled = std::move(input);
        return std::nullopt;
    }
    try {
        const auto staged = m->broker.adopt_staged(key, declaration, revision, sample, count, std::move(input), recycled);
        if (!staged) return std::nullopt;
        if (remember_staged(handle, *staged, sample, window, progress)) return staged;
        m->broker.discard_staged(*staged);
    } catch (...) {
        if (!recycled && recycled.used() == 0) recycled = std::move(input);
    }
    return std::nullopt;
}
bool CHyprContinuationOutput::remember_staged(Handle handle, const StagedContinuation &staged,
    const ProducerSample &sample, WindowId window, float progress) noexcept {
    if (!m->installed || !window || !sample.model_frame || !std::isfinite(progress) || progress < 0 || progress > 1 ||
        staged.producer.handle_index != handle.index || staged.producer.handle_generation != handle.generation || !staged.revision.value) return false;
    const FrameStamp *stamp = nullptr;
    for (const auto &frame : m->frames)
        if (frame.monitor && frame.stamp.frame == sample.model_frame) { stamp = &frame.stamp; break; }
    if (!stamp) return false;
    for (auto &entry : m->pending) {
        if (entry.used && entry.handle == handle && entry.staged.declaration == staged.declaration) return false;
    }
    auto owner = std::ranges::find_if(m->owners, [&](const auto &entry) {
        return entry.used && entry.handle == handle && entry.producer == staged.producer;
    });
    if (owner == m->owners.end() || !owner->native_token) return false;
    if (owner->window && owner->window != window) return false;
    owner->window = window;
    for (auto &entry : m->pending) if (!entry.used) {
        entry.used = true; entry.handle = handle; entry.staged = staged; entry.sample = sample; entry.progress = progress;
        entry.stamp = *stamp;
        entry.window = window; entry.native_token = owner->native_token;
        return true;
    }
    return false;
}
void CHyprContinuationOutput::approve_observation(Handle handle, const Observation &observation, const FrameStamp &stamp,
    const ContinuationObservationGeometry &geometry) noexcept {
    if (!m->installed || !observation.mapped || observation.hidden || observation.no_screen_share ||
        !observation.workspace_visible || observation.workspace_moving || observation.monitor != stamp.monitor || !stamp.frame ||
        !hyprimate::is_usable(geometry.footprint) || !std::isfinite(geometry.footprint.x + geometry.footprint.w) ||
        !std::isfinite(geometry.footprint.y + geometry.footprint.h)) return;
    for (auto &entry : m->pending) {
        if (!entry.used || entry.handle != handle || entry.window != observation.window || entry.sample.model_frame != stamp.frame ||
            (entry.staged.kind == PublicationKind::ApprovedPrepaintObservation && !geometry.observation_requested) ||
            (entry.staged.kind == PublicationKind::AcceptedOwnerDraw && !geometry.owner_requested)) continue;
        entry.observation = observation; entry.geometry = geometry; entry.stamp = stamp;
        entry.retained = false; entry.approved = true;
    }
}
void CHyprContinuationOutput::approve_close_observation(Handle handle, const FadeoutFacts &facts, const FrameStamp &stamp,
    const ContinuationObservationGeometry &geometry) noexcept {
    if (!m->installed || !geometry.observation_requested || !facts.alive || !facts.image_available || facts.no_screen_share ||
        !facts.continuation_owner || !facts.continuation_owner->unambiguous || facts.monitor != stamp.monitor ||
        !stamp.frame || !hyprimate::is_usable(geometry.footprint) ||
        !std::isfinite(geometry.footprint.x + geometry.footprint.w) ||
        !std::isfinite(geometry.footprint.y + geometry.footprint.h)) return;
    for (auto &entry : m->pending) {
        if (!entry.used || entry.handle != handle || entry.window != facts.continuation_owner->window ||
            entry.staged.producer != facts.continuation_owner->producer ||
            entry.staged.kind != PublicationKind::ApprovedPrepaintObservation) continue;
        if (entry.sample.first_close_fadeout) {
            if (entry.sample.first_close_fadeout != facts.fadeout || entry.stamp.monitor != stamp.monitor ||
                !m->broker.rebind_staged(entry.staged, entry.sample, ProducerSample{stamp.frame})) continue;
            entry.sample = ProducerSample{stamp.frame};
        } else if (entry.sample.model_frame != stamp.frame) continue;
        entry.fadeout = facts; entry.geometry = geometry; entry.stamp = stamp;
        entry.retained = true; entry.approved = true;
    }
}
std::optional<ContinuationCloseIdentity> CHyprContinuationOutput::close_identity(
    Handle handle, WindowId window, ScopeKey scope) const noexcept {
    if (!m->installed || !window ||
        (scope.kind == ScopeKind::Pinned ? scope.workspace != 0 : !scope.workspace)) return std::nullopt;
    const Impl::OwnerBinding *selected = nullptr;
    for (const auto &owner : m->owners) {
        if (!owner.used || owner.handle != handle) continue;
        if (selected && selected->producer != owner.producer) return std::nullopt;
        selected = &owner;
    }
    if (!selected || !selected->producer.incarnation || !selected->producer.prepared_generation) return std::nullopt;
    return ContinuationCloseIdentity{scope, selected->producer, window, true};
}
bool CHyprContinuationOutput::tag_transformer(const PHLWINDOWREF &window, Render::IWindowTransformer *transformer) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    return !m->installed || m->api->tagTransformer(m->plugin, window, transformer);
#else
    (void)window; (void)transformer; return true;
#endif
}
void CHyprContinuationOutput::stage_owner(Handle handle, const PHLWINDOWREF &window, Render::CRenderContext &ctx) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    if (!m->installed || !window) return;
    const auto id = m->port.identity(window);
    if (!id) return;
    for (const auto &entry : m->pending) {
        if (entry.used && entry.approved && entry.geometry.owner_requested && entry.handle == handle &&
            entry.window == id && entry.staged.kind == PublicationKind::AcceptedOwnerDraw &&
            m->api->stageOwner(m->plugin, ctx, window, entry.native_token)) return;
    }
#else
    (void)handle; (void)window; (void)ctx;
#endif
}

bool CHyprContinuationOutput::discard_staged(const StagedContinuation &staged) noexcept {
    for (auto &item : m->pending) if (item.used && item.staged == staged) item = {};
    return m->broker.discard_staged(staged);
}
bool CHyprContinuationOutput::publish_notice(const ProducerNotice &notice) noexcept {
    return m->installed && m->broker.publish_notice(notice);
}
bool CHyprContinuationOutput::seal_collection(const SubmissionWitness &w) noexcept {
    return m->installed && m->broker.seal_collection(w);
}
std::optional<ScreenTick> CHyprContinuationOutput::begin_output_tick(
    const ScopedContinuation &scope, const SubmissionWitness &w, Clock::time_point now, bool visible) noexcept {
    if (!m->installed) return std::nullopt;
    for (std::size_t i = 0; i < m->scopes.size(); ++i) {
        if (!m->scopes[i] || *m->scopes[i] != scope || m->ticks[i]) continue;
        auto tick = m->broker.begin_output_tick(scope, w, now, visible);
        if (tick) m->ticks[i] = *tick;
        return tick;
    }
    return std::nullopt;
}
std::optional<std::uint64_t> CHyprContinuationOutput::resolve_producer_token(
    const ScopedContinuation &scope, ProducerKey key) const noexcept {
    if (!m->installed || scope.key.prepared_generation != key.prepared_generation ||
        !m->declaration(key.prepared_generation, scope.key.declaration)) return std::nullopt;
    for (std::size_t i = 0; i < m->scopes.size(); ++i) if (m->scopes[i] && *m->scopes[i] == scope)
        for (const auto &owner : m->owners)
            if (owner.used && owner.producer == key && owner.scopes[i] && owner.native_token)
                return owner.native_token;
    return std::nullopt;
}
std::optional<std::size_t> CHyprContinuationOutput::resolve_body_tokens(
    const SubmissionWitness &w, WindowId window, std::span<std::uint64_t> tokens) const noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    const auto *out = m->find_epoch(w.output);
    if (!m->installed || !out || !out->active || out->witness != w || !window) return std::nullopt;
    std::size_t count = 0;
    for (const auto &owner : m->owners) {
        if (!owner.used || owner.window != window) continue;
        bool visible = false;
        for (std::size_t i = 0; i < m->scopes.size(); ++i) {
            if (!owner.scopes[i] || !m->scopes[i] || m->scopes[i]->key.output != w.output) continue;
            const auto scope = m->scopes[i]->scope;
            visible |= scope.kind == ScopeKind::Pinned ||
                (scope.kind == ScopeKind::Regular && scope.workspace == w.regular_workspace) ||
                (scope.kind == ScopeKind::Special && scope.workspace == w.special_workspace);
        }
        if (!visible) continue;
        if (std::find(tokens.begin(), tokens.begin() + count, owner.native_token) != tokens.begin() + count) continue;
        if (count == tokens.size()) return std::nullopt;
        tokens[count++] = owner.native_token;
    }
    return count;
#else
    (void)w; (void)window; (void)tokens;
    return std::nullopt;
#endif
}
std::optional<hyprimate::shader::ContinuationOutputFacts> CHyprContinuationOutput::output_facts(
    const ScopedContinuation &scope, const SubmissionWitness &w) const noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    const auto *out = m->find_epoch(w.output);
    if (!m->installed || !out || !out->active || out->witness != w || scope.key.output != w.output ||
        !m->declaration(scope.key.prepared_generation, scope.key.declaration)) return std::nullopt;
    std::size_t index = 0;
    for (; index < m->scopes.size(); ++index) if (m->scopes[index] && *m->scopes[index] == scope) break;
    if (index == m->scopes.size()) return std::nullopt;
    std::uint64_t seed = scope.key.prepared_generation ^ (w.output.monitor * 0x9e3779b97f4a7c15ULL) ^
        (w.output.incarnation * 0xbf58476d1ce4e5b9ULL) ^ scope.scope.workspace ^ (std::uint64_t(index + 1) << 32);
    if (!seed) seed = 1;
    return hyprimate::shader::ContinuationOutputFacts{
        {w.logical_x, w.logical_y, w.logical_width, w.logical_height}, w.scale,
        scope.scope.kind == ScopeKind::Regular ? static_cast<std::uint32_t>(index + 1) : 0u,
        scope.scope.kind == ScopeKind::Special ? static_cast<std::uint32_t>(index + 1) : 0u, seed};
#else
    (void)scope; (void)w;
    return std::nullopt;
#endif
}
std::optional<ContinuationPacket> CHyprContinuationOutput::packet(const ScreenTick &t, std::size_t i) const noexcept {
    return m->installed ? m->broker.packet(t, i) : std::nullopt;
}
bool CHyprContinuationOutput::with_packet_bytes(const ScreenTick &t, ContinuationPacketReader reader, void *data) const noexcept {
    return m->installed && m->broker.with_packet_bytes(t, reader, data);
}
std::optional<ProducerNotice> CHyprContinuationOutput::notice(const ScreenTick &t, std::size_t i) const noexcept {
    return m->installed ? m->broker.notice(t, i) : std::nullopt;
}
bool CHyprContinuationOutput::stage_screen(const ScreenTick &t, const ScreenMaterial &s) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    const auto *out = m->find_epoch(t.continuation.key.output);
    return m->installed && out && out->active && out->full_damage && out->witness.serial == t.submission &&
        m->broker.stage_screen(t, s);
#else
    (void)t; (void)s;
    return false;
#endif
}
bool CHyprContinuationOutput::account_placement(const ScreenTick &t, const SubmissionWitness &w,
    std::uint64_t placement, PlacementResult result) noexcept {
    return m->installed && m->broker.account_placement(t, w, placement, result);
}
bool CHyprContinuationOutput::accept_screen_draw(const ScreenTick &t, const SubmissionWitness &w) noexcept {
    return m->installed && m->broker.accept_screen_draw(t, w);
}
bool CHyprContinuationOutput::reject_screen(const ScreenTick &t, const SubmissionWitness &w) noexcept {
    if (!m->installed || !m->broker.reject_screen(t, w)) return false;
    for (auto &tick : m->ticks) if (tick && tick->continuation == t.continuation &&
        tick->revision == t.revision && tick->submission == t.submission) tick.reset();
    return true;
}
std::optional<CommittedScreen> CHyprContinuationOutput::replay(const ScopedContinuation &scope,
    const SubmissionWitness &w) const noexcept {
    return m->installed ? m->broker.replay(scope, w) : std::nullopt;
}
void CHyprContinuationOutput::retire_scope(const ScopedContinuation &scope) noexcept {
    m->broker.retire_scope(scope);
    for (auto &slot : m->layers) if (slot.scope == scope) {
        slot.lease = {};
        slot.rendered = false;
        slot.scope = {};
    }
    for (std::size_t i = 0; i < m->scopes.size(); ++i) if (m->scopes[i] && *m->scopes[i] == scope) {
        m->ticks[i].reset();
        m->scopes[i].reset();
        for (auto &owner : m->owners) owner.scopes[i] = false;
    }
}
bool CHyprContinuationOutput::queue(const SubmissionWitness &w,
    hyprimate::shader::ContinuationPlanStage stage, std::uint64_t token) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    const auto *out = m->active(w);
    return token && out && m->planning && m->plan_stage == stage && m->plan_output == out && m->plan_context &&
        !m->rendering_layer && m->api->queue(m->plugin, *m->plan_context, out->native, token);
#else
    (void)w; (void)stage; (void)token; return false;
#endif
}
bool CHyprContinuationOutput::accept_body(const SubmissionWitness &w, WindowId window) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    const auto *out = m->find_epoch(w.output);
    return m->installed && out && out->active && out->witness == w && m->callback_context && m->callback_event &&
        m->callback_event->kind == Render::Continuation::eEvent::BODY &&
        m->port.identity(m->callback_event->owner) == window &&
        m->api->acceptBody(m->plugin, *m->callback_context, out->native, m->callback_event->owner);
#else
    (void)w; (void)window; return false;
#endif
}

// The source-free fence provides no independently authorized wallpaper image.
bool CHyprContinuationOutput::with_post_wallpaper(const SubmissionWitness &,
    const hyprimate::shader::PostWallpaperRequest &, hyprimate::shader::PostWallpaperRender, void *) noexcept {
    return false;
}
std::optional<hyprimate::shader::ContinuationLayer> CHyprContinuationOutput::acquire_layer(
    const SubmissionWitness &w, const ScopedContinuation &scope, ScreenRevision revision, std::uint64_t placement,
    std::uint32_t width, std::uint32_t height, const hyprimate::shader::ContinuationGeometry &geometry) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    auto *out = m->active(w);
    auto *ctx = out ? m->context_for(*out) : nullptr;
    const auto generation = scope.key.prepared_generation;
    const auto &d = geometry.destination;
    const auto &c = geometry.clip;
    if (!ctx || m->rendering_layer || !generation || !revision.value || !width || !height ||
        width != w.width || height != w.height || w.transform != 0 ||
        width > 8192 || height > 8192 || d.x != 0 || d.y != 0 || d.width != width || d.height != height ||
        c.x < 0 || c.y < 0 || !c.width || !c.height ||
        std::uint64_t(c.x) + c.width > width || std::uint64_t(c.y) + c.height > height ||
        geometry.u0 != 0 || geometry.v0 != 0 || geometry.u1 != 1 || geometry.v1 != 1 ||
        reinterpret_cast<std::uintptr_t>(eglGetCurrentContext()) != out->native.eglContext ||
        reinterpret_cast<std::uintptr_t>(eglGetCurrentDisplay()) != out->native.eglDisplay ||
        m->next_lease == std::numeric_limits<std::uint64_t>::max()) return std::nullopt;
    const auto scene = ctx->m_data.mainFB;
    if (!scene || reinterpret_cast<std::uintptr_t>(scene.get()) != out->native.mainFB ||
        hyprimate::shader::hyprland::alpha_format(scene->m_drmFormat) != DRM_FORMAT_ABGR8888) return std::nullopt;
    const auto encoding = scene->imageDescription();
    if (!encoding) return std::nullopt;
    const ScreenTick *match = nullptr;
    for (const auto &tick : m->ticks) {
        if (!tick || tick->continuation != scope || scope.key.output != w.output ||
            tick->submission != w.serial || tick->revision != revision) continue;
        if (match) return std::nullopt;
        match = &*tick;
    }
    if (!match || !m->declaration(generation, match->continuation.key.declaration)) return std::nullopt;
    const auto bytes = std::uint64_t(width) * height * 4;
    std::uint64_t total = 0;
    Impl::LayerSlot *slot = nullptr;
    for (auto &entry : m->layers) {
        if (entry.image) total += std::uint64_t(entry.image->m_size.x) * std::uint64_t(entry.image->m_size.y) * 4;
        if (!slot && !entry.lease.lease && !entry.borrowed && entry.image &&
            entry.output == w.output && entry.image->m_size == Vector2D(double(width), double(height)) &&
            hyprimate::gl::native_current(entry.image)) slot = &entry;
    }
    if (!slot) {
        for (auto &entry : m->layers) if (!entry.lease.lease && !entry.borrowed && !entry.image) { slot = &entry; break; }
        if (!slot || bytes > Impl::MAX_LAYER_BYTES || total > Impl::MAX_LAYER_BYTES - bytes) return std::nullopt;
        try {
            hyprimate::gl::CRawGlBracket<1> guard({.framebuffer = 0});
            auto image = hyprimate::gl::retain_native(g_pHyprRenderer->createFB("hyprimate continuation private"));
            if (!image || !hyprimate::gl::allocate_framebuffer(*image, width, height, DRM_FORMAT_ABGR8888))
                return std::nullopt;
            slot->image = std::move(image);
        } catch (...) { return std::nullopt; }
    }
    auto *fb = dynamic_cast<Render::GL::CGLFramebuffer *>(slot->image.get());
    const auto texture = slot->image->getTexture();
    if (!fb || !slot->image->isAllocated() || slot->image->getMirrorTexture() ||
        !fb->getFBID() || !texture || !texture->m_texID || texture->m_type != Render::TEXTURE_RGBA ||
        texture->m_size != Vector2D(double(width), double(height)) || !hyprimate::gl::native_current(slot->image)) {
        slot->image.reset();
        slot->output = {};
        return std::nullopt;
    }
    // The source-free pass writes in the scene's working encoding. This is
    // host color metadata for a fresh, independent destination, not a scene loan.
    slot->image->setImageDescription(encoding);
    // Raw GLSL puts logical top at high GL y. Hyprland samples native output
    // textures with their top at v=0. Flip the private image, not scene damage.
    texture->m_transform = HYPRUTILS_TRANSFORM_FLIPPED_180;
    slot->scope = match->continuation;
    slot->output = w.output;
    slot->rendered = false;
    slot->lease = {++m->next_lease, generation, w.context, width, height, revision, placement, geometry,
        hyprimate::shader::ContinuationLayerState::Candidate};
    return slot->lease;
#else
    (void)w; (void)scope; (void)revision; (void)placement; (void)width; (void)height; (void)geometry;
    return std::nullopt;
#endif
}
bool CHyprContinuationOutput::with_layer_target(const SubmissionWitness &w,
    const hyprimate::shader::ContinuationLayer &layer, hyprimate::shader::ContinuationRender render, void *data) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    auto *out = m->active(w);
    auto *ctx = out ? m->context_for(*out) : nullptr;
    if (!ctx || !render || m->rendering_layer || layer.state != hyprimate::shader::ContinuationLayerState::Candidate ||
        reinterpret_cast<std::uintptr_t>(eglGetCurrentContext()) != out->native.eglContext ||
        reinterpret_cast<std::uintptr_t>(eglGetCurrentDisplay()) != out->native.eglDisplay) return false;
    for (auto &slot : m->layers) {
        if (!slot.image || slot.borrowed || slot.rendered || slot.output != w.output ||
            !Impl::same_layer(slot.lease, layer) || !hyprimate::gl::native_current(slot.image)) continue;
        bool current = false;
        for (const auto &tick : m->ticks)
            current |= tick && tick->continuation == slot.scope && tick->submission == w.serial &&
                tick->revision == layer.revision;
        if (!current) return false;
        auto image = slot.image;
        auto *fb = dynamic_cast<Render::GL::CGLFramebuffer *>(image.get());
        auto texture = image->getTexture();
        const auto scene = ctx->m_data.mainFB;
        const auto output = ctx->m_data.outFB;
        const auto scene_color = scene ? scene->getTexture() : nullptr;
        const auto output_color = output ? output->getTexture() : nullptr;
        if (!fb || !texture || !texture->m_texID || !fb->getFBID() || !scene_color || !output ||
            image == scene || image == output || texture->m_texID == scene_color->m_texID ||
            (output_color && texture->m_texID == output_color->m_texID)) return false;
        if (!output_color) {
            // The acquired GL swapchain can be backed by an imported renderbuffer.
            // Require its exact framebuffer; the private color is a fresh GL texture.
            auto *rb = dynamic_cast<Render::GL::CGLRenderbuffer *>(ctx->m_currentRenderbuffer.get());
            if (!rb || !rb->good() || rb->getFB() != output ||
                reinterpret_cast<std::uintptr_t>(rb) != out->native.renderbuffer) return false;
        }
        bool ok = false;
        slot.borrowed = true;
        m->rendering_layer = true;
        {
            hyprimate::gl::CRawGlBracket<1> guard({.viewport_width = static_cast<GLsizei>(layer.width),
                .viewport_height = static_cast<GLsizei>(layer.height), .framebuffer = fb->getFBID()});
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fb->getFBID());
            const bool valid = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
                hyprimate::gl::framebuffer_attachment_is(GL_COLOR_ATTACHMENT0, texture->m_texID, GL_TEXTURE) &&
                hyprimate::gl::framebuffer_has_single_draw_buffer(GL_COLOR_ATTACHMENT0);
            if (valid) {
                ok = render(data, {fb->getFBID(), texture->m_texID, layer.width, layer.height});
                glBindFramebuffer(GL_FRAMEBUFFER, fb->getFBID());
                ok = ok && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
                    hyprimate::gl::framebuffer_attachment_is(GL_COLOR_ATTACHMENT0, texture->m_texID, GL_TEXTURE) &&
                    hyprimate::gl::framebuffer_has_single_draw_buffer(GL_COLOR_ATTACHMENT0);
            }
        }
        m->rendering_layer = false;
        slot.borrowed = false;
        if (!ok || !m->active(w) || !slot.image || !Impl::same_layer(slot.lease, layer)) return false;
        slot.rendered = true;
        return true;
    }
    return false;
#else
    (void)w; (void)layer; (void)render; (void)data; return false;
#endif
}
bool CHyprContinuationOutput::promote_layer(const SubmissionWitness &w,
    const hyprimate::shader::ContinuationLayer &layer) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    if (!m->installed || !m->result_authority || m->result_authority->witness != w ||
        !m->result_authority->success ||
        layer.state != hyprimate::shader::ContinuationLayerState::Candidate) return false;
    for (auto &slot : m->layers) {
        if (!slot.image || slot.borrowed || !slot.rendered || slot.output != w.output ||
            !Impl::same_layer(slot.lease, layer)) continue;
        const auto revision = m->broker.committed_revision(slot.scope, *m->result_authority);
        if (!revision || *revision != layer.revision) return false;
        slot.lease.state = hyprimate::shader::ContinuationLayerState::Committed;
        return true;
    }
    return false;
#else
    (void)w; (void)layer; return false;
#endif
}
void CHyprContinuationOutput::release_layer(const hyprimate::shader::ContinuationLayer &layer) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    for (auto &slot : m->layers) if (slot.image && Impl::same_layer(slot.lease, layer)) {
        slot.lease = {};
        slot.rendered = false;
        return;
    }
#else
    (void)layer;
#endif
}
bool CHyprContinuationOutput::begin_paint(const SubmissionWitness &w, std::uint64_t token,
    const hyprimate::shader::ContinuationLayer &layer) noexcept {
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    auto *out = m->active(w);
    auto *ctx = out ? m->context_for(*out) : nullptr;
    const auto *event = m->callback_event;
    // This witness profile accepts only queued PostWindows DRAW receipts.
    if (!ctx || !event || event->kind != Render::Continuation::eEvent::DRAW || !event->damage ||
        event->token != token || !token || w.transform != 0 || m->rendering_layer ||
        ctx->m_data.currentFB != ctx->m_data.mainFB ||
        (ctx->m_data.projectionType != Render::RPT_MONITOR && ctx->m_data.projectionType != Render::RPT_OUTPUT) ||
        (ctx->m_data.renderModif.enabled && !ctx->m_data.renderModif.modifs.empty())) return false;
    for (auto &slot : m->layers) {
        if (!slot.image || slot.borrowed || !slot.rendered || slot.output != w.output ||
            !Impl::same_layer(slot.lease, layer) || !hyprimate::gl::native_current(slot.image) ||
            (layer.state == hyprimate::shader::ContinuationLayerState::Candidate && layer.placement != token))
            continue;
        if (layer.state == hyprimate::shader::ContinuationLayerState::Candidate) {
            bool current = false;
            for (const auto &tick : m->ticks)
                current |= tick && tick->continuation == slot.scope && tick->submission == w.serial &&
                    tick->revision == layer.revision;
            if (!current) return false;
        } else {
            const auto committed = m->broker.replay(slot.scope, w);
            if (!committed || committed->revision != layer.revision) return false;
        }
        const auto &clip = layer.geometry.clip;
        if (!hyprimate::shader::hyprland::same_encoding(ctx->m_data.mainFB, slot.image)) return false;
        auto damage = event->damage->copy().intersect(clip.x, clip.y, clip.width, clip.height);
        if (!ctx->m_data.clipBox.empty()) damage.intersect(CRegion{ctx->m_data.clipBox});
        if (damage.empty()) return false;
        if (!m->api->paint(m->plugin, *ctx, out->native)) return false;
        if (!m->broker.note_screen_paint(slot.scope, layer.revision, w)) {
            m->api->invalidate(m->plugin, out->monitor);
            return false;
        }
        Render::GL::CHyprOpenGLImpl::STextureRenderData data{};
        data.damage = &damage;
        data.a = 1.F;
        const hyprimate::gl::NativeMeshSamplers samplers;
        Render::GL::g_pHyprOpenGL->renderTexture(*ctx, slot.image->getTexture(),
            CBox{0, 0, double(layer.width), double(layer.height)}, data);
        const bool ok = glGetError() == GL_NO_ERROR && m->active(w) && Impl::same_layer(slot.lease, layer);
        if (!ok && m->installed) m->api->invalidate(m->plugin, out->monitor);
        return ok;
    }
    return false;
#else
    (void)w; (void)token; (void)layer; return false;
#endif
}

std::optional<FrameStamp> CHyprContinuationOutput::last_stamp(MonitorId monitor) const noexcept {
    if (!m->installed || !monitor) return std::nullopt;
    for (const auto &frame : m->frames)
        if (frame.monitor && frame.stamp.monitor == monitor && frame.stamp.frame) return frame.stamp;
    return std::nullopt;
}
