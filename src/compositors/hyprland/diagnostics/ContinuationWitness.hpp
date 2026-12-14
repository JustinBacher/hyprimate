#pragma once

// Private continuation-witness evidence harness for the fence-backed host:
// the exact-package body selection, the worker-trace env polling, the
// worker-ready file gate and the witness evidence lines written to stderr.
// The format strings in ContinuationWitness.cpp are the evidence contract
// consumed by the private witness harness; changing them changes the
// evidence.
//
// Compiled in only under HYPRIMATE_CONTINUATION_WITNESS (its translation
// unit is wired into the build under that same condition). The runtime env
// gates still apply on top of the macro: HYPRIMATE_CONTINUATION_BODY_WITNESS
// selects the exact body package at construction, and
// HYPRIMATE_CONTINUATION_WORKER_WITNESS / HYPRIMATE_CONTINUATION_WORKER_READY
// are polled per call by the worker evidence paths. Without the macro this
// type is inert with the same API: no env is read, no file is opened, nothing
// is printed and the worker gate is always open, so production hosts built
// without the witness never pay the polling or I/O cost.

#include <cstdint>
#include <string>
#include <string_view>

namespace hyprimate::diagnostics {

    class ContinuationWitness {
      public:
#ifdef HYPRIMATE_CONTINUATION_WITNESS
        // Reads HYPRIMATE_CONTINUATION_BODY_WITNESS once, at host
        // construction, before any fence capability is probed.
        ContinuationWitness();
#else
        ContinuationWitness() = default;
#endif
        ContinuationWitness(const ContinuationWitness &) = delete;
        ContinuationWitness &operator=(const ContinuationWitness &) = delete;
        ContinuationWitness(ContinuationWitness &&) = delete;
        ContinuationWitness &operator=(ContinuationWitness &&) = delete;

        // True only when an exact body package was selected. This is the
        // whole witness authority: without it every path below is closed.
        [[nodiscard]] bool body_witness() const noexcept {
            return !m_body_package.empty();
        }
        [[nodiscard]] const std::string &body_package() const noexcept {
            return m_body_package;
        }

#ifdef HYPRIMATE_CONTINUATION_WITNESS
        // Polled per call, as before extraction: a body package is selected
        // and HYPRIMATE_CONTINUATION_WORKER_WITNESS is present in the env
        // (an empty value still counts, matching getenv semantics).
        [[nodiscard]] bool worker_trace() const noexcept;
        // The private harness opens this gate only after its synthetic scene
        // is positioned and stacked: while tracing the selected package, the
        // HYPRIMATE_CONTINUATION_WORKER_READY file must exist. It never
        // fabricates a reservation or a proof.
        [[nodiscard]] bool worker_gate_open(std::string_view package_path) const noexcept;

        void worker_cancel(std::uint64_t token,
            std::uint64_t owner,
            std::uint64_t source_frame,
            std::uint64_t revision) const noexcept;
        void worker_proof(std::uint64_t token,
            std::uint64_t owner,
            std::uint64_t source_frame,
            std::uint64_t revision,
            std::uint64_t output,
            std::uint64_t incarnation,
            std::uint64_t serial,
            std::uint64_t exclusion) const noexcept;
        void worker_prepare_denied(const char *reason) const noexcept;
        void worker_package_mismatch(const char *actual, const char *expected) const noexcept;
        void worker_reserve_denied(
            std::uint64_t owner, std::uint64_t source_frame, const char *reason) const noexcept;
        void worker_reserve(std::uint64_t token,
            std::uint64_t owner,
            std::uint64_t source_frame,
            std::uint64_t revision,
            std::uint64_t output) const noexcept;
        void worker_claim(std::uint64_t token,
            std::uint64_t owner,
            std::uint64_t source_frame,
            std::uint64_t frame,
            std::uint64_t revision) const noexcept;

        void body_denied(std::uint64_t output,
            std::uint64_t incarnation,
            std::uint64_t serial,
            std::uint64_t exclusion,
            std::uint64_t owner) const noexcept;
        void body_publication(std::uint64_t output,
            std::uint64_t incarnation,
            std::uint64_t serial,
            std::uint64_t exclusion,
            std::uint64_t owner,
            std::uint64_t producer,
            std::uint64_t owner_revision,
            std::uint64_t generation,
            unsigned declaration,
            std::uint64_t workspace,
            unsigned scope) const noexcept;
        void body_planned(std::uint64_t output,
            std::uint64_t incarnation,
            std::uint64_t serial,
            std::uint64_t exclusion,
            std::uint64_t owner,
            std::uint64_t producer,
            std::uint64_t token,
            std::uint64_t revision,
            std::uint64_t generation,
            unsigned declaration,
            std::uint64_t workspace,
            unsigned scope) const noexcept;
        void body_placed(std::uint64_t output,
            std::uint64_t incarnation,
            std::uint64_t serial,
            std::uint64_t exclusion,
            std::uint64_t owner,
            std::uint64_t producer,
            std::uint64_t token,
            std::uint64_t revision,
            std::uint64_t generation,
            unsigned declaration) const noexcept;
        void body_accepted(std::uint64_t output,
            std::uint64_t incarnation,
            std::uint64_t serial,
            std::uint64_t exclusion,
            std::uint64_t owner,
            std::uint64_t producer,
            std::uint64_t token,
            std::uint64_t revision,
            std::uint64_t generation,
            unsigned declaration) const noexcept;
        void body_reserved(std::uint64_t output,
            std::uint64_t incarnation,
            std::uint64_t serial,
            std::uint64_t exclusion,
            std::uint64_t owner,
            std::uint64_t producer,
            std::uint64_t token,
            std::uint64_t revision,
            std::uint64_t generation,
            unsigned declaration) const noexcept;
#else
        [[nodiscard]] bool worker_trace() const noexcept {
            return false;
        }
        [[nodiscard]] bool worker_gate_open(std::string_view) const noexcept {
            return true;
        }
        void worker_cancel(
            std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t) const noexcept {
        }
        void worker_proof(std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t) const noexcept {
        }
        void worker_prepare_denied(const char *) const noexcept {
        }
        void worker_package_mismatch(const char *, const char *) const noexcept {
        }
        void worker_reserve_denied(std::uint64_t, std::uint64_t, const char *) const noexcept {
        }
        void worker_reserve(std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t) const noexcept {
        }
        void worker_claim(std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t) const noexcept {
        }
        void body_denied(std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t) const noexcept {
        }
        void body_publication(std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            unsigned,
            std::uint64_t,
            unsigned) const noexcept {
        }
        void body_planned(std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            unsigned,
            std::uint64_t,
            unsigned) const noexcept {
        }
        void body_placed(std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            unsigned) const noexcept {
        }
        void body_accepted(std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            unsigned) const noexcept {
        }
        void body_reserved(std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            std::uint64_t,
            unsigned) const noexcept {
        }
#endif

      private:
        // Exact package selection is private test authority, not a manifest
        // capability. Production builds never populate it.
        std::string m_body_package;
    };

}  // namespace hyprimate::diagnostics
