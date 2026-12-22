#include <algorithm>
#include <cmath>
#include <cstdio>

#include "ContinuationObservationRegistry.hpp"
#include "compositors/hyprland/diagnostics/ContinuationWitness.hpp"

namespace hyprimate::hyprland {
    ContinuationObservationRegistry::ContinuationObservationRegistry(CHyprWindowPort &port,
        ContinuationBroker &broker,
        diagnostics::ContinuationWitness &continuation_witness) noexcept
        : port(port), broker(broker), continuation_witness(continuation_witness) {
    }

    [[nodiscard]] bool ContinuationObservationRegistry::worker_capacity_available() const noexcept {
        return worker_samples.has_capacity(&worker_vacant);
    }

    ContinuationObservationRegistry::WorkerSample *
    ContinuationObservationRegistry::claim_worker_sample() noexcept {
        return worker_samples.claim(&worker_vacant);
    }

    ContinuationObservationRegistry::Pending *
    ContinuationObservationRegistry::claim_pending() noexcept {
        return pending.claim(&pending_vacant);
    }

    void ContinuationObservationRegistry::cancel_sample(WorkerSample &sample) noexcept {
        if (!sample.token) return;
        // Consume the receipt before invoking either callback so a
        // re-entrant cancellation, or an admission reusing this slot,
        // can never consume it twice.
        const auto tokenValue = sample.token;
        const auto producerValue = sample.reservation.producer;
        const auto windowValue = sample.window;
        const auto modelFrame = sample.sample.model_frame;
        const auto revisionValue = sample.reservation.revision.value;
        sample = {};
        continuation_witness.worker_cancel(tokenValue, windowValue, modelFrame, revisionValue);
        broker.cancel_sample(producerValue, tokenValue);
    }

    [[nodiscard]] bool ContinuationObservationRegistry::retained_handle_active(
        Handle handle, WindowId window) const noexcept {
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

    [[nodiscard]] bool ContinuationObservationRegistry::sealed_on_monitor(
        MonitorId monitor) const noexcept {
        return std::ranges::any_of(observation_proofs, [&](const auto &proof) {
            return proof.used && proof.sealed && proof.scope.key.output.monitor == monitor;
        });
    }

    void ContinuationObservationRegistry::clear_scope(const ScopedContinuation &scope) noexcept {
        for (auto &proof : observation_proofs)
            if (proof.used && proof.scope == scope) proof = {};
    }

    void ContinuationObservationRegistry::expire(const FrameStamp &stamp) noexcept {
        broker.expire(stamp.now);
        for (auto &sample : worker_samples)
            if (sample.token &&
                (stamp.now >= sample.expires ||
                    (sample.stamp.monitor == stamp.monitor && sample.stamp.frame < stamp.frame &&
                        !(sample.kind == PublicationKind::AcceptedOwnerDraw &&
                            sample.owner_proof))))
                cancel_sample(sample);
        for (auto &entry : pending) {
            if (entry.used && refuse_sealed(entry)) continue;
            // First-close samples may be rebound on a later frame, but cannot
            // outlive the broker's staged-publication lifetime indefinitely.
            if (entry.used && entry.sample.first_close_fadeout && !entry.approved &&
                stamp.now >= entry.expires) {
                const auto stagedValue2 = entry.staged;
                entry = {};
                broker.revoke_staged(stagedValue2);
                continue;
            }
            if (entry.used && !entry.sample.first_close_fadeout &&
                ((entry.owner_proven && stamp.now >= entry.expires) ||
                    (!entry.owner_proven && entry.sample.model_frame < stamp.frame &&
                        entry.stamp.monitor == stamp.monitor))) {
                const auto stagedValue2 = entry.staged;
                const bool completedValue = entry.geometry.completed;
                entry = {};
                broker.discard_staged(stagedValue2);
                if (completedValue) broker.revoke_producer(stagedValue2.producer);
            }
        }
    }

    void ContinuationObservationRegistry::approve_observation(bool installed,
        Handle handle,
        const Observation &observation,
        const FrameStamp &stamp,
        const ContinuationObservationGeometry &geometry) noexcept {
        if (!installed || !observation.mapped || observation.hidden ||
            observation.no_screen_share || !observation.workspace_visible ||
            observation.workspace_moving || observation.monitor != stamp.monitor || !stamp.frame ||
            !hyprimate::is_usable(geometry.footprint) ||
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

    bool ContinuationObservationRegistry::motion_owner_valid(
        const Observation &before, const Observation &now) const noexcept {
        // A certified sweep is history, not a live window image. The owner may have
        // moved again or crossed the seam before the other output renders. Both
        // its original and current workspaces must still be public and visible.
        if (!port.session_unlocked() || !now.mapped || now.hidden || now.no_screen_share ||
            !now.workspace_visible || now.workspace_moving || now.window != before.window ||
            now.pinned != before.pinned || now.workspace_offset.x != before.workspace_offset.x ||
            now.workspace_offset.y != before.workspace_offset.y ||
            now.floating_offset.x != before.floating_offset.x ||
            now.floating_offset.y != before.floating_offset.y)
            return false;
        const auto visible = [this](const Observation &owner) {
            const auto output = port.monitor_facts(owner.monitor);
            return output && output->screen == owner.screen && output->scale == owner.scale &&
                   (owner.pinned || (owner.workspace && output->workspace == owner.workspace));
        };
        if (!visible(now)) return false;
        if (now.monitor == before.monitor)
            return now.workspace == before.workspace && now.screen == before.screen &&
                   now.scale == before.scale;
        return visible(before);
    }

    bool ContinuationObservationRegistry::remember(
        const Pending &item, const ScopedContinuation &scope, const SubmissionWitness &w) noexcept {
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
            if (slot->witness.output != w.output ||
                slot->witness.regular_workspace != w.regular_workspace ||
                slot->witness.special_workspace != w.special_workspace ||
                slot->witness.logical_x != w.logical_x || slot->witness.logical_y != w.logical_y ||
                slot->witness.logical_width != w.logical_width ||
                slot->witness.logical_height != w.logical_height ||
                slot->witness.scale != w.scale || slot->witness.transform != w.transform)
                return false;
            const auto &old = slot->footprint;
            const auto xValue = std::min(old.x, footprint.x), yValue = std::min(old.y, footprint.y);
            footprint = {xValue,
                yValue,
                std::max(old.x + old.w, footprint.x + footprint.w) - xValue,
                std::max(old.y + old.h, footprint.y + footprint.h) - yValue};
        }
        *slot = {true, scope, item, w, footprint, false, w.model_frame, {}};
        return true;
    }

    bool ContinuationObservationRegistry::refuse_sealed(Pending &item) noexcept {
        if (!broker.observation_sealed(item.staged.producer, item.staged.declaration)) return false;
#ifdef HYPRIMATE_DIAGNOSTICS
        std::fprintf(stderr,
            "[hyprimate] sealed observation refused owner=%llu\n",
            static_cast<unsigned long long>(item.window));
#endif
        const auto stagedValue = item.staged;
        item = {};
        broker.revoke_staged(stagedValue);
        return true;
    }

#ifdef HYPRIMATE_DIAGNOSTICS
    void ContinuationObservationRegistry::report_sealed_retired(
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

    void ContinuationObservationRegistry::scoped_receipt(
        [[maybe_unused]] const char *message) noexcept {
#ifdef HYPRIMATE_DIAGNOSTICS
        std::fprintf(stderr, "[hyprimate] %s\n", message);
#endif
    }

    bool ContinuationObservationRegistry::pending_vacant(const Pending &entry) noexcept {
        return !entry.used;
    }

    bool ContinuationObservationRegistry::worker_vacant(const WorkerSample &entry) noexcept {
        return !entry.token;
    }

    bool ContinuationObservationRegistry::proof_vacant(const ObservationProof &entry) noexcept {
        return !entry.used;
    }
}  // namespace hyprimate::hyprland
