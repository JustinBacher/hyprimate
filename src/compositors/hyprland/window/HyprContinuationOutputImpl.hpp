#pragma once
// Shared continuation state. Native transport evidence lives in its own host.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <span>

#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/gl/GLFramebuffer.hpp>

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

using namespace hyprimate::animation;

#ifdef HYPRIMATE_DIAGNOSTICS
#define SCOPED_RECEIPT(message) std::fprintf(stderr, "[hyprimate] " message "\n")
#else
#define SCOPED_RECEIPT(message) ((void)0)
#endif

struct CHyprContinuationBase::Shared {
    struct Frame {
        PHLMONITORREF monitor;
        FrameStamp stamp{};
    };
    CHyprContinuationBase &host;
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
            bool valid = false, finished = false;
            // Deferred terminal notice awaiting the transport's cleanup acknowledgement.
            bool pending_interrupt = false;
        };
        std::array<Accepted, ContinuationBroker::MAX_DECLARATIONS> accepted{};
        std::uint64_t event_epoch = 0;
        bool detached = false;
    };
    void *plugin;
    CHyprWindowPort &port;
    ContinuationBroker &broker;
    hyprimate::shader::ContinuationCallbacks *callbacks = nullptr;
    std::array<Frame, ContinuationBroker::MAX_AGGREGATES> frames{};
    // Lazily allocated in bounded chunks (see StableStore): no chunk exists
    // until the first owner is admitted, and chunks are retained for the
    // Shared lifetime so references handed to callbacks stay valid.
    using OwnerStore =
        hyprimate::hyprland::detail::StableStore<OwnerBinding, ContinuationBroker::MAX_PRODUCERS>;
    OwnerStore owners{};
    static bool owner_vacant(const OwnerBinding &entry) noexcept {
        return !entry.used;
    }
    OwnerBinding *claim_owner() noexcept {
        return owners.claim(&owner_vacant);
    }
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
    // Shared observation-registry teardown composition for both transports.
    // Each predicate keeps its call site's policy (monitor/window/handle/
    // generation/expiry); iteration and side-effect order live here so the
    // fence and stock hosts no longer poke the registry stores directly.
    template <class Match>
    void cancel_worker_samples_if(Match match) noexcept {
        for (auto &sample : observations.worker_samples)
            if (sample.token && match(sample)) observations.cancel_sample(sample);
    }
    template <class Match>
    void revoke_pending_if(Match match) noexcept {
        for (auto &item : observations.pending) {
            if (!item.used || !match(item)) continue;
            broker.revoke_staged(item.staged);
            item = {};
        }
    }
    template <class Match>
    void clear_pending_if(Match match) noexcept {
        for (auto &item : observations.pending)
            if (item.used && match(item)) item = {};
    }
    void cancel_observations_for_monitor(MonitorId monitor) noexcept {
        cancel_worker_samples_if([monitor](const ObservationRegistry::WorkerSample &sample) {
            return sample.stamp.monitor == monitor;
        });
        revoke_pending_if([monitor](const ObservationRegistry::Pending &item) {
            return item.stamp.monitor == monitor;
        });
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
    // Footprint already denied for the current output: overlap takes
    // precedence over containment, then the output itself.
    void scoped_footprint_denied(const hyprimate::Box &footprint,
        const SubmissionWitness &witness,
        std::span<const MonitorId> overlaps) const noexcept {
#ifdef HYPRIMATE_DIAGNOSTICS
        bool overlap = false;
        for (const MonitorId id : overlaps)
            overlap |= id != witness.output.monitor;
        if (overlap)
            SCOPED_RECEIPT("scoped observation denied reason=overlap");
        else if (!current_output_footprint(
                     footprint, witness, std::array{witness.output.monitor}))
            SCOPED_RECEIPT("scoped observation denied reason=containment");
        else
            SCOPED_RECEIPT("scoped observation denied reason=output");
#else
        (void)footprint;
        (void)witness;
        (void)overlaps;
#endif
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
    std::uint64_t next_token = 0;
    hyprimate::diagnostics::ContinuationWitness continuation_witness;
    ObservationRegistry observations{port, broker, continuation_witness};
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    std::array<bool, ContinuationBroker::MAX_AGGREGATES> body_started{};
#endif
    bool installed = false;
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
                const auto staged = item.staged;
                item = {};
                broker.revoke_staged(staged);
            }
#if defined(HYPRIMATE_CONTINUATION_WITNESS) && defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
        host.scope_retiring(scope);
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

    Shared(CHyprContinuationBase &owner, void *handle, CHyprWindowPort &p, ContinuationBroker &b)
        : host(owner), plugin(handle), port(p), broker(b) {
    }
};
