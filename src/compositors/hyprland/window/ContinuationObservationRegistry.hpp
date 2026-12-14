#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <memory>
#include <optional>
#include <type_traits>
#include <vector>

#include <hyprland/src/output/Monitor.hpp>

#include "HyprWindowPort.hpp"
#include "compositors/hyprland/diagnostics/ContinuationWitness.hpp"
#include "shader/ContinuationHost.hpp"
#include "window/ContinuationBroker.hpp"

namespace hyprimate::hyprland {
    namespace detail {
        // Lazily allocated, bounded entry store. Entries live in heap chunks
        // that are only ever appended to, so the address of an in-use entry
        // never moves when later entries are admitted or callbacks re-enter.
        // Vacant entries inside existing chunks are reused (first fit, in
        // slot order) before a new chunk is allocated, and iteration follows
        // slot order (chunk, then index) exactly like the fixed arrays this
        // replaces. Iteration and retirement never allocate; the only
        // allocation is a chunk append inside claim(), which fails closed
        // (nullptr) on capacity exhaustion or allocation failure. Chunks are
        // append-only for the store's lifetime and are never reclaimed while
        // it lives: a reference handed to a caller or callback stays valid
        // even after the entry is marked vacant and callbacks re-enter and
        // retire other entries. All storage is released only when the store
        // itself is destroyed (adapter unload).
        template <class T, std::size_t MaxEntries>
        class StableStore {
            static constexpr std::size_t CHUNK_ENTRIES = 8;
            struct Chunk {
                std::array<T, CHUNK_ENTRIES> entries{};
                std::size_t count = CHUNK_ENTRIES;
            };

          public:
            template <bool Const>
            class Iterator {
                using Store = std::conditional_t<Const, const StableStore, StableStore>;
                Store *store = nullptr;
                std::size_t chunk = 0;
                std::size_t slot = 0;
                [[nodiscard]] bool at_end() const noexcept {
                    return !store || (slot == 0 && chunk >= store->chunks_.size());
                }

              public:
                using iterator_concept = std::forward_iterator_tag;
                using iterator_category = std::forward_iterator_tag;
                using value_type = T;
                using difference_type = std::ptrdiff_t;
                using reference = std::conditional_t<Const, const T &, T &>;
                using pointer = std::conditional_t<Const, const T *, T *>;
                Iterator() = default;
                Iterator(Store *store, std::size_t chunk, std::size_t slot) noexcept
                    : store(store), chunk(chunk), slot(slot) {
                }
                reference operator*() const noexcept {
                    return store->entry_at(chunk, slot);
                }
                pointer operator->() const noexcept {
                    return &**this;
                }
                Iterator &operator++() noexcept {
                    if (!store) return *this;
                    if (chunk >= store->chunks_.size()) {
                        chunk = store->chunks_.size();
                        slot = 0;
                        return *this;
                    }
                    if (++slot >= store->chunks_[chunk]->count) {
                        ++chunk;
                        slot = 0;
                    }
                    return *this;
                }
                Iterator operator++(int) noexcept {
                    const auto copy = *this;
                    ++*this;
                    return copy;
                }
                friend bool operator==(const Iterator &lhs, const Iterator &rhs) noexcept {
                    if (lhs.store != rhs.store) return false;
                    if (lhs.at_end() && rhs.at_end()) return true;
                    return lhs.chunk == rhs.chunk && lhs.slot == rhs.slot;
                }

              private:
                friend class StableStore;
            };
            Iterator<false> begin() noexcept {
                return {this, 0, 0};
            }
            Iterator<true> begin() const noexcept {
                return {this, 0, 0};
            }
            Iterator<false> end() noexcept {
                return {this, chunks_.size(), 0};
            }
            Iterator<true> end() const noexcept {
                return {this, chunks_.size(), 0};
            }
            // First vacant entry in slot order, reusing a vacant entry before
            // allocating; appends one chunk only when every existing entry is
            // in use. Returns nullptr when the bound is reached or allocation
            // fails. The claimed entry is reset so no stale fields survive.
            template <class Vacant>
            T *claim(Vacant vacant) noexcept {
                if (auto *entry = find_vacant(vacant)) {
                    *entry = {};
                    return entry;
                }
                if (capacity_ >= MaxEntries) return nullptr;
                const auto count = std::min(CHUNK_ENTRIES, MaxEntries - capacity_);
                try {
                    auto chunk = std::make_unique<Chunk>();
                    chunk->count = count;
                    T *entry = &chunk->entries.front();
                    *entry = {};
                    chunks_.push_back(std::move(chunk));
                    capacity_ += count;
                    return entry;
                } catch (...) {
                    return nullptr;
                }
            }
            template <class Vacant>
            [[nodiscard]] bool has_capacity(Vacant vacant) const noexcept {
                return occupied(vacant) < MaxEntries;
            }
            template <class Vacant>
            [[nodiscard]] std::size_t occupied(Vacant vacant) const noexcept {
                std::size_t count = 0;
                for (const auto &chunk : chunks_)
                    for (std::size_t i = 0; i < chunk->count; ++i)
                        if (!vacant(chunk->entries[i])) ++count;
                return count;
            }
            [[nodiscard]] std::size_t capacity() const noexcept {
                return capacity_;
            }

          private:
            template <class Vacant>
            T *find_vacant(Vacant vacant) noexcept {
                for (auto &chunk : chunks_)
                    for (std::size_t i = 0; i < chunk->count; ++i)
                        if (vacant(chunk->entries[i])) return &chunk->entries[i];
                return nullptr;
            }
            T &entry_at(std::size_t chunk, std::size_t slot) noexcept {
                return chunks_[chunk]->entries[slot];
            }
            const T &entry_at(std::size_t chunk, std::size_t slot) const noexcept {
                return chunks_[chunk]->entries[slot];
            }
            std::vector<std::unique_ptr<Chunk>> chunks_;
            std::size_t capacity_ = 0;
        };
    }  // namespace detail
    // Owns prepaint staging/approvals and accepted current-output observation proofs.
    // Admission, acceptance receipts and scope retirement side effects stay with the host.
    class ContinuationObservationRegistry {
        using Handle = animation::Handle;
        using WindowId = animation::WindowId;
        using MonitorId = animation::MonitorId;
        using OutputEpoch = animation::OutputEpoch;
        using ScopeKey = animation::ScopeKey;
        using Clock = animation::Clock;
        using FrameStamp = animation::FrameStamp;
        using Observation = animation::Observation;
        using FadeoutFacts = animation::FadeoutFacts;
        using ContinuationObservationGeometry = animation::ContinuationObservationGeometry;
        using ContinuationBroker = animation::ContinuationBroker;
        using ScopedContinuation = animation::ScopedContinuation;
        using StagedContinuation = animation::StagedContinuation;
        using ProducerSample = animation::ProducerSample;
        using PublicationKind = animation::PublicationKind;
        using SubmissionWitness = animation::SubmissionWitness;
        using OwnerPrivacy = animation::OwnerPrivacy;
        using OwnerPrivacyState = animation::OwnerPrivacyState;

      public:
        ContinuationObservationRegistry(CHyprWindowPort &port,
            ContinuationBroker &broker,
            diagnostics::ContinuationWitness &continuation_witness) noexcept
            : port(port), broker(broker), continuation_witness(continuation_witness) {
        }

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
            bool owner_proven = false;
            OutputEpoch proof_output{};
            ScopeKey proof_scope{};
            Clock::time_point expires{};
        };
        struct WorkerSample {
            std::uint64_t token = 0;
            Handle handle{};
            hyprimate::shader::ContinuationReservation reservation{};
            PublicationKind kind{};
            ProducerSample sample{};
            WindowId window = 0;
            float progress = 0;
            std::uint64_t event_seed = 0;
            Clock::time_point expires{};
            Observation observation{};
            FadeoutFacts fadeout{};
            ContinuationObservationGeometry geometry{};
            FrameStamp stamp{};
            std::optional<SubmissionWitness> owner_proof;
            ScopeKey owner_scope{};
            bool approved = false, retained = false, claimed = false;
            std::uint8_t remaining = 0;
        };
        detail::StableStore<WorkerSample, ContinuationBroker::MAX_PRODUCERS> worker_samples{};
        // Centralized fail-closed admission: capacity is checked without
        // allocating, and claim allocates only when an entry is admitted.
        [[nodiscard]] bool worker_capacity_available() const noexcept {
            return worker_samples.has_capacity(&worker_vacant);
        }
        WorkerSample *claim_worker_sample() noexcept {
            return worker_samples.claim(&worker_vacant);
        }
        Pending *claim_pending() noexcept {
            return pending.claim(&pending_vacant);
        }
        void cancel_sample(WorkerSample &sample) noexcept {
            if (!sample.token) return;
            // Consume the receipt before invoking either callback so a
            // re-entrant cancellation, or an admission reusing this slot,
            // can never consume it twice.
            const auto token = sample.token;
            const auto producer = sample.reservation.producer;
            const auto window = sample.window;
            const auto model_frame = sample.sample.model_frame;
            const auto revision = sample.reservation.revision.value;
            sample = {};
            continuation_witness.worker_cancel(token, window, model_frame, revision);
            broker.cancel_sample(producer, token);
        }
        detail::StableStore<Pending, ContinuationBroker::MAX_PRODUCERS> pending{};

        [[nodiscard]] bool retained_handle_active(Handle handle, WindowId window) const noexcept {
            return std::ranges::any_of(pending, [&](const auto &item) {
                return item.used && item.retained && item.handle == handle && item.window == window;
            }) || std::ranges::any_of(worker_samples, [&](const auto &sample) {
                return sample.token && sample.retained && sample.handle == handle &&
                       sample.window == window;
            }) || std::ranges::any_of(observation_proofs, [&](const auto &proof) {
                return proof.used && proof.sample.retained && proof.sample.handle == handle &&
                       proof.sample.window == window;
            });
        }
        [[nodiscard]] bool sealed_on_monitor(MonitorId monitor) const noexcept {
            return std::ranges::any_of(observation_proofs, [&](const auto &proof) {
                return proof.used && proof.sealed && proof.scope.key.output.monitor == monitor;
            });
        }
        void clear_scope(const ScopedContinuation &scope) noexcept {
            for (auto &proof : observation_proofs)
                if (proof.used && proof.scope == scope) proof = {};
        }
        template <class RetireScope, class Revoked>
        void revoke_handle(Handle handle, RetireScope retire_scope, Revoked revoked) noexcept {
            for (auto &proof : observation_proofs)
                if (proof.used && proof.sample.handle == handle) {
                    const auto scope = proof.scope;
                    const auto witness = proof.witness;
#ifdef HYPRIMATE_DIAGNOSTICS
                    report_sealed_retired(scope, "producer");
#endif
                    retire_scope(scope);
                    revoked(witness);
                }
        }
        template <class RetireScope>
        void remove_monitor(MonitorId monitor, RetireScope retire_scope) noexcept {
            for (auto &proof : observation_proofs)
                if (proof.used && proof.sealed && proof.scope.key.output.monitor == monitor) {
                    const auto scope = proof.scope;
#ifdef HYPRIMATE_DIAGNOSTICS
                    report_sealed_retired(scope, "output");
#endif
                    retire_scope(scope);
                }
        }
        template <class HasGeneration, class RetireScope, class Revoked>
        void revalidate_sealed(const PHLMONITOR &monitor,
            const FrameStamp &stamp,
            HasGeneration has_generation,
            RetireScope retire_scope,
            Revoked revoked) noexcept {
            if (!port.session_unlocked()) {
                for (auto &proof : observation_proofs)
                    if (proof.used && proof.sealed) {
                        const auto witness = proof.witness;
                        const auto scope = proof.scope;
#ifdef HYPRIMATE_DIAGNOSTICS
                        report_sealed_retired(scope, "lock");
#endif
                        retire_scope(scope);
                        revoked(witness);
                    }
            }
            for (auto &proof : observation_proofs) {
                if (!proof.used || !proof.sealed || proof.scope.key.output.monitor != stamp.monitor)
                    continue;
                auto current = proof.witness;
                current.regular_workspace = port.workspace_identity(monitor->m_activeWorkspace);
                current.special_workspace =
                    port.workspace_identity(monitor->m_activeSpecialWorkspace);
                current.logical_x = monitor->m_position.x;
                current.logical_y = monitor->m_position.y;
                current.logical_width = monitor->m_size.x;
                current.logical_height = monitor->m_size.y;
                current.scale = monitor->m_scale;
                current.width = static_cast<std::uint32_t>(monitor->m_transformedSize.x);
                current.height = static_cast<std::uint32_t>(monitor->m_transformedSize.y);
                current.transform = static_cast<std::uint8_t>(monitor->m_transform);
                const auto *failure = observation_host_failure(proof, current, has_generation);
                if (!failure && stamp.now - proof.sealed_at >= std::chrono::seconds(60))
                    failure = "cap";
                if (!failure) continue;
                const auto scope = proof.scope;
                const auto witness = proof.witness;
#ifdef HYPRIMATE_DIAGNOSTICS
                report_sealed_retired(scope, failure);
#endif
                retire_scope(scope);
                revoked(witness);
            }
        }
        void expire(const FrameStamp &stamp) noexcept {
            broker.expire(stamp.now);
            for (auto &sample : worker_samples)
                if (sample.token && (stamp.now >= sample.expires ||
                                        (sample.stamp.monitor == stamp.monitor &&
                                            sample.stamp.frame < stamp.frame &&
                                            !(sample.kind == PublicationKind::AcceptedOwnerDraw &&
                                                sample.owner_proof))))
                    cancel_sample(sample);
            for (auto &entry : pending) {
                if (entry.used && refuse_sealed(entry)) continue;
                // First-close samples may be rebound on a later frame, but cannot
                // outlive the broker's staged-publication lifetime indefinitely.
                if (entry.used && entry.sample.first_close_fadeout && !entry.approved &&
                    stamp.now >= entry.expires) {
                    const auto staged = entry.staged;
                    entry = {};
                    broker.revoke_staged(staged);
                    continue;
                }
                if (entry.used && !entry.sample.first_close_fadeout &&
                    ((entry.owner_proven && stamp.now >= entry.expires) ||
                        (!entry.owner_proven && entry.sample.model_frame < stamp.frame &&
                            entry.stamp.monitor == stamp.monitor))) {
                    const auto staged = entry.staged;
                    const bool completed = entry.geometry.completed;
                    entry = {};
                    broker.discard_staged(staged);
                    if (completed) broker.revoke_producer(staged.producer);
                }
            }
        }

        void approve_observation(bool installed,
            Handle handle,
            const Observation &observation,
            const FrameStamp &stamp,
            const ContinuationObservationGeometry &geometry) noexcept {
            if (!installed || !observation.mapped || observation.hidden ||
                observation.no_screen_share || !observation.workspace_visible ||
                observation.workspace_moving || observation.monitor != stamp.monitor ||
                !stamp.frame || !hyprimate::is_usable(geometry.footprint) ||
                !std::isfinite(geometry.footprint.x + geometry.footprint.w) ||
                !std::isfinite(geometry.footprint.y + geometry.footprint.h))
                return;
            for (auto &entry : worker_samples) {
                if (!entry.token || entry.claimed || entry.handle != handle ||
                    entry.window != observation.window || entry.sample.model_frame != stamp.frame ||
                    entry.stamp.monitor != stamp.monitor || entry.stamp.now != stamp.now ||
                    entry.event_seed != geometry.event_seed ||
                    (entry.kind == PublicationKind::ApprovedPrepaintObservation &&
                        !geometry.observation_requested) ||
                    (entry.kind == PublicationKind::AcceptedOwnerDraw && !geometry.owner_requested))
                    continue;
                entry.observation = observation;
                entry.geometry = geometry;
                entry.stamp = stamp;
                entry.retained = false;
                entry.approved = true;
            }
            for (auto &entry : pending) {
                if (!entry.used || entry.handle != handle || entry.window != observation.window ||
                    entry.sample.model_frame != stamp.frame ||
                    (entry.staged.kind == PublicationKind::ApprovedPrepaintObservation &&
                        !geometry.observation_requested) ||
                    (entry.staged.kind == PublicationKind::AcceptedOwnerDraw &&
                        !geometry.owner_requested))
                    continue;
                entry.observation = observation;
                entry.geometry = geometry;
                entry.stamp = stamp;
                entry.retained = false;
                entry.approved = true;
            }
        }
        template <class CloseProducer>
        void approve_close_observation(bool installed,
            Handle handle,
            const FadeoutFacts &facts,
            const FrameStamp &stamp,
            const ContinuationObservationGeometry &geometry,
            CloseProducer close_producer) noexcept {
            const auto privacy = facts.continuation_owner
                                     ? port.owner_privacy(facts.continuation_owner->window)
                                     : OwnerPrivacy{};
            if (!installed || privacy.state == OwnerPrivacyState::Unknown ||
                privacy.protected_owner || !port.session_unlocked() ||
                !geometry.observation_requested || !facts.alive || !facts.image_available ||
                facts.no_screen_share || !facts.continuation_owner ||
                !facts.continuation_owner->unambiguous || facts.monitor != stamp.monitor ||
                !stamp.frame || !hyprimate::is_usable(geometry.footprint) ||
                !std::isfinite(geometry.footprint.x + geometry.footprint.w) ||
                !std::isfinite(geometry.footprint.y + geometry.footprint.h)) {
#ifdef HYPRIMATE_DIAGNOSTICS
                std::fprintf(stderr,
                    "[hyprimate] close approval refused reason=%s\n",
                    !geometry.observation_requested          ? "not_requested"
                    : !facts.alive                           ? "dead"
                    : !facts.image_available                 ? "no_image"
                    : facts.no_screen_share                  ? "protected"
                    : !facts.continuation_owner              ? "no_owner"
                    : !facts.continuation_owner->unambiguous ? "ambiguous"
                    : facts.monitor != stamp.monitor         ? "monitor"
                    : !stamp.frame                           ? "frame"
                                                             : "footprint");
#endif
                return;
            }
            for (auto &entry : worker_samples) {
                if (!entry.token || entry.claimed || entry.handle != handle ||
                    entry.window != facts.continuation_owner->window ||
                    !close_producer(*facts.continuation_owner, entry.reservation.producer) ||
                    entry.kind != PublicationKind::ApprovedPrepaintObservation ||
                    entry.sample.model_frame != stamp.frame ||
                    entry.stamp.monitor != stamp.monitor || entry.stamp.now != stamp.now ||
                    entry.event_seed != geometry.event_seed)
                    continue;
                entry.fadeout = facts;
                entry.geometry = geometry;
                entry.stamp = stamp;
                entry.retained = true;
                entry.approved = true;
            }
            for (auto &entry : pending) {
                if (!entry.used || entry.handle != handle ||
                    entry.window != facts.continuation_owner->window ||
                    !close_producer(*facts.continuation_owner, entry.staged.producer) ||
                    entry.staged.kind != PublicationKind::ApprovedPrepaintObservation) {
#ifdef HYPRIMATE_DIAGNOSTICS
                    if (entry.used && entry.handle == handle)
                        std::fprintf(stderr,
                            "[hyprimate] close approval mismatch handle=%u window=%u producer=%u "
                            "kind=%u "
                            "inc=%llu/%llu gen=%llu/%llu\n",
                            unsigned(entry.handle != handle),
                            unsigned(entry.window != facts.continuation_owner->window),
                            unsigned(
                                !close_producer(*facts.continuation_owner, entry.staged.producer)),
                            unsigned(
                                entry.staged.kind != PublicationKind::ApprovedPrepaintObservation),
                            static_cast<unsigned long long>(entry.staged.producer.incarnation),
                            static_cast<unsigned long long>(
                                facts.continuation_owner->producer.incarnation),
                            static_cast<unsigned long long>(
                                entry.staged.producer.prepared_generation),
                            static_cast<unsigned long long>(
                                facts.continuation_owner->producer.prepared_generation));
#endif
                    continue;
                }
                if (entry.sample.first_close_fadeout) {
                    if (entry.sample.first_close_fadeout != facts.fadeout ||
                        entry.stamp.monitor != stamp.monitor ||
                        !broker.rebind_staged(
                            entry.staged, entry.sample, ProducerSample{stamp.frame})) {
#ifdef HYPRIMATE_DIAGNOSTICS
                        std::fprintf(stderr,
                            "[hyprimate] close approval skipped reason=first_close_rebind\n");
#endif
                        continue;
                    }
                    entry.sample = ProducerSample{stamp.frame};
                } else if (entry.sample.model_frame != stamp.frame) {
#ifdef HYPRIMATE_DIAGNOSTICS
                    std::fprintf(stderr,
                        "[hyprimate] close approval skipped reason=frame sample=%llu stamp=%llu\n",
                        static_cast<unsigned long long>(entry.sample.model_frame),
                        static_cast<unsigned long long>(stamp.frame));
#endif
                    continue;
                }
#ifdef HYPRIMATE_DIAGNOSTICS
                std::fprintf(stderr,
                    "[hyprimate] close approval matched owner=%llu revision=%llu\n",
                    static_cast<unsigned long long>(entry.window),
                    static_cast<unsigned long long>(entry.staged.revision.value));
#endif
                entry.fadeout = facts;
                entry.geometry = geometry;
                entry.stamp = stamp;
                entry.retained = true;
                entry.approved = true;
            }
        }
        bool remember(const Pending &item,
            const ScopedContinuation &scope,
            const SubmissionWitness &w) noexcept {
            ObservationProof *slot = nullptr;
            for (auto &proof : observation_proofs) {
                if (proof.used && proof.scope == scope &&
                    proof.sample.staged.producer == item.staged.producer) {
                    slot = &proof;
                    break;
                }
                if (!proof.used && !slot) slot = &proof;
            }
            if (!slot) slot = observation_proofs.claim(&proof_vacant);
            if (!slot) return false;
            auto footprint = item.geometry.footprint;
            if (slot->used) {
                if (slot->witness.output != w.output || slot->witness.logical_x != w.logical_x ||
                    slot->witness.logical_y != w.logical_y ||
                    slot->witness.logical_width != w.logical_width ||
                    slot->witness.logical_height != w.logical_height ||
                    slot->witness.scale != w.scale || slot->witness.transform != w.transform)
                    return false;
                const auto &old = slot->footprint;
                const auto x = std::min(old.x, footprint.x), y = std::min(old.y, footprint.y);
                footprint = {x,
                    y,
                    std::max(old.x + old.w, footprint.x + footprint.w) - x,
                    std::max(old.y + old.h, footprint.y + footprint.h) - y};
            }
            *slot = {true, scope, item, w, footprint, false, w.model_frame, {}};
            return true;
        }
        bool refuse_sealed(Pending &item) noexcept {
            if (!broker.observation_sealed(item.staged.producer, item.staged.declaration))
                return false;
#ifdef HYPRIMATE_DIAGNOSTICS
            std::fprintf(stderr,
                "[hyprimate] sealed observation refused owner=%llu\n",
                static_cast<unsigned long long>(item.window));
#endif
            const auto staged = item.staged;
            item = {};
            broker.revoke_staged(staged);
            return true;
        }
        template <class HasGeneration, class CloseProducer, class RetireScope>
        bool validate(const SubmissionWitness &w,
            HasGeneration has_generation,
            CloseProducer close_producer,
            RetireScope retire_scope) noexcept {
            bool valid = true;
            for (auto &proof : observation_proofs) {
                if (!proof.used || proof.scope.key.output != w.output) continue;
                const auto *failure = observation_host_failure(proof, w, has_generation);
                if (proof.sealed && !failure &&
                    w.time - proof.sealed_at >= std::chrono::seconds(60))
                    failure = "cap";
                // A sealed scope receives no further input, so once its committed material stops
                // running nothing can restart it: retire it (and repair its pixels) now rather than
                // leaving an idle scope that a later, stalled tick would fail.
                if (proof.sealed && !failure && broker.scope_settled(proof.scope))
                    failure = "complete";
                bool owner_unavailable = false, owner_protected = false;
                if (!failure && proof.sealed) continue;
                if (!failure && observation_valid(
                                    proof, w, owner_unavailable, owner_protected, close_producer)) {
                    proof.validated_frame = w.model_frame;
                    continue;
                }
                if (!failure && owner_unavailable && proof.sample.retained &&
                    proof.validated_frame < w.model_frame &&
                    broker.seal_observation(
                        proof.sample.staged.producer, proof.sample.staged.declaration)) {
                    proof.sealed = true;
                    proof.sealed_at = w.time;
                    for (auto &item : pending)
                        if (item.used && item.staged.producer == proof.sample.staged.producer &&
                            item.staged.declaration == proof.sample.staged.declaration)
                            refuse_sealed(item);
#ifdef HYPRIMATE_DIAGNOSTICS
                    std::fprintf(stderr,
                        "[hyprimate] scoped proof sealed reason=owner_detached owner=%llu "
                        "generation=%llu declaration=%u output=%llu incarnation=%llu\n",
                        static_cast<unsigned long long>(proof.sample.window),
                        static_cast<unsigned long long>(proof.scope.key.prepared_generation),
                        unsigned(proof.scope.key.declaration),
                        static_cast<unsigned long long>(w.output.monitor),
                        static_cast<unsigned long long>(w.output.incarnation));
#endif
                    continue;
                }
                // A mapped owner whose last accepted observation no longer matches (it moved,
                // resized or unmapped) without becoming protected contributed only geometry records
                // that were valid when accepted. When a sealed aftermath shares the scope, that
                // scope keeps being revalidated through the sealed proof, so stop tracking this
                // proof instead of retiring the shared scope and erasing another owner's aftermath.
                // The owner's later observations are revalidated on acceptance, and its protection
                // still revokes its producers (and with them the shared aggregate) through the
                // acceptance and close paths.
                if (!failure && !owner_protected && !proof.sealed && !proof.sample.retained &&
                    std::ranges::any_of(observation_proofs, [&](const auto &other) {
                        return &other != &proof && other.used && other.sealed &&
                               other.scope == proof.scope;
                    })) {
#ifdef HYPRIMATE_DIAGNOSTICS
                    std::fprintf(stderr,
                        "[hyprimate] scoped proof released reason=%s owner=%llu\n",
                        owner_unavailable ? "owner_departed" : "owner_changed",
                        static_cast<unsigned long long>(proof.sample.window));
#endif
                    proof = {};
                    continue;
                }
                const auto scope = proof.scope;
#ifdef HYPRIMATE_DIAGNOSTICS
                const auto owner = proof.sample.window;
                std::fprintf(stderr,
                    "[hyprimate] scoped proof retire failure=%s unavailable=%u protected=%u "
                    "sealed=%u "
                    "retained=%u owner=%llu validated=%llu frame=%llu\n",
                    failure ? failure : "owner",
                    unsigned(owner_unavailable),
                    unsigned(owner_protected),
                    unsigned(proof.sealed),
                    unsigned(proof.sample.retained),
                    static_cast<unsigned long long>(owner),
                    static_cast<unsigned long long>(proof.validated_frame),
                    static_cast<unsigned long long>(w.model_frame));
                if (proof.sealed)
                    std::fprintf(stderr,
                        "[hyprimate] sealed continuation retired reason=%s output=%llu "
                        "incarnation=%llu generation=%llu declaration=%u\n",
                        failure ? failure : "producer",
                        static_cast<unsigned long long>(scope.key.output.monitor),
                        static_cast<unsigned long long>(scope.key.output.incarnation),
                        static_cast<unsigned long long>(scope.key.prepared_generation),
                        unsigned(scope.key.declaration));
#endif
                if (owner_unavailable)
                    scoped_receipt("scoped proof retired reason=owner_unavailable");
                retire_scope(scope);
#ifdef HYPRIMATE_DIAGNOSTICS
                if (owner_protected)
                    std::fprintf(stderr,
                        "[hyprimate] scoped observation revoked reason=owner_protected "
                        "owner=%llu\n",
                        static_cast<unsigned long long>(owner));
#endif
                valid = false;
            }
            return valid;
        }
#ifdef HYPRIMATE_DIAGNOSTICS
        void report_sealed_retired(
            const ScopedContinuation &scope, const char *reason) const noexcept {
            if (!std::ranges::any_of(observation_proofs, [&](const auto &proof) {
                    return proof.used && proof.sealed && proof.scope == scope;
                }))
                return;
            std::fprintf(stderr,
                "[hyprimate] sealed continuation retired reason=%s output=%llu incarnation=%llu "
                "generation=%llu declaration=%u\n",
                reason,
                static_cast<unsigned long long>(scope.key.output.monitor),
                static_cast<unsigned long long>(scope.key.output.incarnation),
                static_cast<unsigned long long>(scope.key.prepared_generation),
                unsigned(scope.key.declaration));
        }
#endif

      private:
        static void scoped_receipt([[maybe_unused]] const char *message) noexcept {
#ifdef HYPRIMATE_DIAGNOSTICS
            std::fprintf(stderr, "[hyprimate] %s\n", message);
#endif
        }
        CHyprWindowPort &port;
        ContinuationBroker &broker;
        diagnostics::ContinuationWitness &continuation_witness;
        struct ObservationProof {
            bool used = false;
            ScopedContinuation scope{};
            Pending sample{};
            SubmissionWitness witness{};
            hyprimate::Box footprint{};
            bool sealed = false;
            std::uint64_t validated_frame = 0;
            Clock::time_point sealed_at{};
        };
        static bool pending_vacant(const Pending &entry) noexcept {
            return !entry.used;
        }
        static bool worker_vacant(const WorkerSample &entry) noexcept {
            return !entry.token;
        }
        static bool proof_vacant(const ObservationProof &entry) noexcept {
            return !entry.used;
        }
        detail::StableStore<ObservationProof, ContinuationBroker::MAX_PRODUCERS>
            observation_proofs{};
        template <class HasGeneration>
        const char *observation_host_failure(const ObservationProof &proof,
            const SubmissionWitness &w,
            HasGeneration has_generation) noexcept {
            if (!port.session_unlocked()) return "lock";
            if (proof.scope.key.output != w.output) return "output";
            if (!has_generation(proof.scope.key.prepared_generation)) return "producer";
            if (proof.sample.retained) {
                const auto privacy = port.owner_privacy(proof.sample.window);
                if (privacy.state == OwnerPrivacyState::Unknown || privacy.protected_owner) {
#ifdef HYPRIMATE_DIAGNOSTICS
                    std::fprintf(stderr,
                        "[hyprimate] owner privacy revoked owner=%llu reason=%s\n",
                        static_cast<unsigned long long>(proof.sample.window),
                        privacy.state == OwnerPrivacyState::Unknown     ? "unknown"
                        : privacy.state == OwnerPrivacyState::Destroyed ? "destroy_protected"
                                                                        : "rule");
#endif
                    return "producer";
                }
            }
            if (proof.witness.regular_workspace != w.regular_workspace ||
                proof.witness.special_workspace != w.special_workspace)
                return "workspace";
            if (!current_output_footprint(
                    proof.footprint, w, port.monitors_overlapping(proof.footprint)) ||
                proof.witness.logical_x != w.logical_x || proof.witness.logical_y != w.logical_y ||
                proof.witness.logical_width != w.logical_width ||
                proof.witness.logical_height != w.logical_height ||
                proof.witness.scale != w.scale || proof.witness.transform != w.transform ||
                proof.witness.width != w.width || proof.witness.height != w.height)
                return "geometry";
            const auto monitor = port.monitor_facts(w.output.monitor);
            if (!monitor) return "output";
            if (monitor->workspace != w.regular_workspace ||
                monitor->special_workspace != w.special_workspace)
                return "workspace";
            if (monitor->screen.x != w.logical_x || monitor->screen.y != w.logical_y ||
                monitor->screen.w != w.logical_width || monitor->screen.h != w.logical_height ||
                monitor->scale != w.scale)
                return "geometry";
            return nullptr;
        }
        template <class CloseProducer>
        bool observation_valid(const ObservationProof &proof,
            const SubmissionWitness &w,
            bool &owner_unavailable,
            bool &owner_protected,
            CloseProducer close_producer) noexcept {
            const auto &item = proof.sample;
            const auto same_box = [](const hyprimate::Box &a, const hyprimate::Box &b) {
                return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
            };
            if (item.retained) {
                const auto now = port.continuation_close_facts(item.fadeout.fadeout);
                if (!now)
                    owner_unavailable = true;
                else if (now->alive && now->image_available && now->no_screen_share) {
                    owner_protected = true;
                    scoped_receipt("scoped observation denied reason=protected");
                }
                const auto &before = item.fadeout;
                // The native fadeout's render box and pre-blur box animate under the owned close;
                // the proof's footprint containment is enforced by observation_host_failure
                // instead.
                const bool valid =
                    now && now->alive && now->image_available && !now->no_screen_share &&
                    now->continuation_owner && before.continuation_owner &&
                    *now->continuation_owner == *before.continuation_owner &&
                    now->continuation_owner->unambiguous &&
                    now->continuation_owner->window == item.window &&
                    close_producer(*now->continuation_owner, item.staged.producer) &&
                    now->monitor == w.output.monitor && now->monitor == before.monitor &&
                    now->workspace == before.workspace &&
                    now->workspace_bound == before.workspace_bound && now->scale == before.scale &&
                    now->blurred == before.blurred && now->pre_blur == before.pre_blur &&
                    now->image_size.x == before.image_size.x &&
                    now->image_size.y == before.image_size.y;
#ifdef HYPRIMATE_DIAGNOSTICS
                if (now && !valid)
                    std::fprintf(stderr,
                        "[hyprimate] retained proof check alive=%u image=%u protected=%u owner=%u "
                        "producer=%u monitor=%u workspace=%u scale=%u blur=%u pre_blur=%u "
                        "size=%u\n",
                        unsigned(now->alive),
                        unsigned(now->image_available),
                        unsigned(now->no_screen_share),
                        unsigned(now->continuation_owner && before.continuation_owner &&
                                 *now->continuation_owner == *before.continuation_owner),
                        unsigned(now->continuation_owner &&
                                 close_producer(*now->continuation_owner, item.staged.producer)),
                        unsigned(
                            now->monitor == w.output.monitor && now->monitor == before.monitor),
                        unsigned(now->workspace == before.workspace &&
                                 now->workspace_bound == before.workspace_bound),
                        unsigned(now->scale == before.scale),
                        unsigned(now->blurred == before.blurred),
                        unsigned(now->pre_blur == before.pre_blur),
                        unsigned(now->image_size.x == before.image_size.x &&
                                 now->image_size.y == before.image_size.y));
#endif
                return valid;
            }
            const auto now = port.observe_id(item.window);
            if (!now)
                owner_unavailable = true;
            else if (now->mapped && !now->hidden && now->no_screen_share) {
                owner_protected = true;
                scoped_receipt("scoped observation denied reason=protected");
            }
            const auto &before = item.observation;
            return now && now->mapped && !now->hidden && !now->no_screen_share &&
                   now->workspace_visible && !now->workspace_moving &&
                   now->window == before.window && now->monitor == w.output.monitor &&
                   now->monitor == before.monitor && now->workspace == before.workspace &&
                   now->pinned == before.pinned && now->scale == before.scale &&
                   same_box(now->body, before.body) && same_box(now->capture, before.capture) &&
                   same_box(now->screen, before.screen) &&
                   now->workspace_offset.x == before.workspace_offset.x &&
                   now->workspace_offset.y == before.workspace_offset.y &&
                   now->floating_offset.x == before.floating_offset.x &&
                   now->floating_offset.y == before.floating_offset.y;
        }
    };
}  // namespace hyprimate::hyprland
