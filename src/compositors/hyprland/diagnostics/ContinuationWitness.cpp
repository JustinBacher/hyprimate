#include "ContinuationWitness.hpp"

// The witness translation unit is wired into the build only under
// HYPRIMATE_CONTINUATION_WITNESS; the guard keeps it an empty TU if it is
// ever listed unconditionally, so production builds stay fail-closed.

#ifdef HYPRIMATE_CONTINUATION_WITNESS

#include <cstdio>
#include <cstdlib>

namespace hyprimate::diagnostics {

    ContinuationWitness::ContinuationWitness() {
        if (const char *path = std::getenv("HYPRIMATE_CONTINUATION_BODY_WITNESS"); path && *path)
            m_body_package = path;
    }

    bool ContinuationWitness::worker_trace() const noexcept {
        return body_witness() && std::getenv("HYPRIMATE_CONTINUATION_WORKER_WITNESS");
    }

    bool ContinuationWitness::worker_gate_open(std::string_view package_path) const noexcept {
        if (!worker_trace()) return true;
        if (package_path != m_body_package) return true;
        const char *ready = std::getenv("HYPRIMATE_CONTINUATION_WORKER_READY");
        if (!ready || !*ready) return true;
        auto *file = std::fopen(ready, "r");
        if (!file) return false;
        std::fclose(file);
        return true;
    }

    void ContinuationWitness::worker_cancel(std::uint64_t token,
        std::uint64_t owner,
        std::uint64_t source_frame,
        std::uint64_t revision) const noexcept {
        if (!worker_trace()) return;
        std::fprintf(stderr,
            "hyprimate continuation worker cancel token=%llu owner=%llu source_frame=%llu "
            "revision=%llu\n",
            static_cast<unsigned long long>(token),
            static_cast<unsigned long long>(owner),
            static_cast<unsigned long long>(source_frame),
            static_cast<unsigned long long>(revision));
    }

    void ContinuationWitness::worker_proof(std::uint64_t token,
        std::uint64_t owner,
        std::uint64_t source_frame,
        std::uint64_t revision,
        std::uint64_t output,
        std::uint64_t incarnation,
        std::uint64_t serial,
        std::uint64_t exclusion) const noexcept {
        if (!worker_trace()) return;
        std::fprintf(stderr,
            "hyprimate continuation worker proof token=%llu owner=%llu "
            "source_frame=%llu revision=%llu output=%llu incarnation=%llu "
            "submission=%llu exclusion=%llu\n",
            static_cast<unsigned long long>(token),
            static_cast<unsigned long long>(owner),
            static_cast<unsigned long long>(source_frame),
            static_cast<unsigned long long>(revision),
            static_cast<unsigned long long>(output),
            static_cast<unsigned long long>(incarnation),
            static_cast<unsigned long long>(serial),
            static_cast<unsigned long long>(exclusion));
    }

    void ContinuationWitness::worker_prepare_denied(const char *reason) const noexcept {
        if (!worker_trace()) return;
        std::fprintf(stderr, "hyprimate continuation worker prepare-denied reason=%s\n", reason);
    }

    void ContinuationWitness::worker_package_mismatch(
        const char *actual, const char *expected) const noexcept {
        if (!worker_trace()) return;
        std::fprintf(stderr,
            "hyprimate continuation worker package-mismatch actual=%s expected=%s\n",
            actual,
            expected);
    }

    void ContinuationWitness::worker_reserve_denied(
        std::uint64_t owner, std::uint64_t source_frame, const char *reason) const noexcept {
        if (!worker_trace()) return;
        std::fprintf(stderr,
            "hyprimate continuation worker reserve-denied owner=%llu source_frame=%llu "
            "reason=%s\n",
            static_cast<unsigned long long>(owner),
            static_cast<unsigned long long>(source_frame),
            reason);
    }

    void ContinuationWitness::worker_reserve(std::uint64_t token,
        std::uint64_t owner,
        std::uint64_t source_frame,
        std::uint64_t revision,
        std::uint64_t output) const noexcept {
        if (!worker_trace()) return;
        std::fprintf(stderr,
            "hyprimate continuation worker reserve token=%llu owner=%llu source_frame=%llu "
            "revision=%llu output=%llu\n",
            static_cast<unsigned long long>(token),
            static_cast<unsigned long long>(owner),
            static_cast<unsigned long long>(source_frame),
            static_cast<unsigned long long>(revision),
            static_cast<unsigned long long>(output));
    }

    void ContinuationWitness::worker_claim(std::uint64_t token,
        std::uint64_t owner,
        std::uint64_t source_frame,
        std::uint64_t frame,
        std::uint64_t revision) const noexcept {
        if (!worker_trace()) return;
        std::fprintf(stderr,
            "hyprimate continuation worker claim token=%llu owner=%llu source_frame=%llu "
            "frame=%llu revision=%llu\n",
            static_cast<unsigned long long>(token),
            static_cast<unsigned long long>(owner),
            static_cast<unsigned long long>(source_frame),
            static_cast<unsigned long long>(frame),
            static_cast<unsigned long long>(revision));
    }

    void ContinuationWitness::body_denied(std::uint64_t output,
        std::uint64_t incarnation,
        std::uint64_t serial,
        std::uint64_t exclusion,
        std::uint64_t owner) const noexcept {
        if (!body_witness()) return;
        std::fprintf(stderr,
            "hyprimate continuation body denied output=%llu incarnation=%llu "
            "submission=%llu exclusion=%llu owner=%llu reason=wrong_owner\n",
            static_cast<unsigned long long>(output),
            static_cast<unsigned long long>(incarnation),
            static_cast<unsigned long long>(serial),
            static_cast<unsigned long long>(exclusion),
            static_cast<unsigned long long>(owner));
    }

    void ContinuationWitness::body_publication(std::uint64_t output,
        std::uint64_t incarnation,
        std::uint64_t serial,
        std::uint64_t exclusion,
        std::uint64_t owner,
        std::uint64_t producer,
        std::uint64_t owner_revision,
        std::uint64_t generation,
        unsigned declaration,
        std::uint64_t workspace,
        unsigned scope) const noexcept {
        if (!body_witness()) return;
        std::fprintf(stderr,
            "hyprimate continuation body publication output=%llu incarnation=%llu "
            "submission=%llu exclusion=%llu owner=%llu producer=%llu "
            "owner_revision=%llu generation=%llu declaration=%u workspace=%llu "
            "scope=%u\n",
            static_cast<unsigned long long>(output),
            static_cast<unsigned long long>(incarnation),
            static_cast<unsigned long long>(serial),
            static_cast<unsigned long long>(exclusion),
            static_cast<unsigned long long>(owner),
            static_cast<unsigned long long>(producer),
            static_cast<unsigned long long>(owner_revision),
            static_cast<unsigned long long>(generation),
            declaration,
            static_cast<unsigned long long>(workspace),
            scope);
    }

    void ContinuationWitness::body_planned(std::uint64_t output,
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
        unsigned scope) const noexcept {
        if (!body_witness()) return;
        std::fprintf(stderr,
            "hyprimate continuation body planned output=%llu incarnation=%llu submission=%llu "
            "exclusion=%llu owner=%llu producer=%llu token=%llu revision=%llu generation=%llu "
            "declaration=%u workspace=%llu scope=%u\n",
            static_cast<unsigned long long>(output),
            static_cast<unsigned long long>(incarnation),
            static_cast<unsigned long long>(serial),
            static_cast<unsigned long long>(exclusion),
            static_cast<unsigned long long>(owner),
            static_cast<unsigned long long>(producer),
            static_cast<unsigned long long>(token),
            static_cast<unsigned long long>(revision),
            static_cast<unsigned long long>(generation),
            declaration,
            static_cast<unsigned long long>(workspace),
            scope);
    }

    void ContinuationWitness::body_placed(std::uint64_t output,
        std::uint64_t incarnation,
        std::uint64_t serial,
        std::uint64_t exclusion,
        std::uint64_t owner,
        std::uint64_t producer,
        std::uint64_t token,
        std::uint64_t revision,
        std::uint64_t generation,
        unsigned declaration) const noexcept {
        if (!body_witness()) return;
        std::fprintf(stderr,
            "hyprimate continuation body placed output=%llu incarnation=%llu submission=%llu "
            "exclusion=%llu owner=%llu producer=%llu token=%llu revision=%llu generation=%llu "
            "declaration=%u\n",
            static_cast<unsigned long long>(output),
            static_cast<unsigned long long>(incarnation),
            static_cast<unsigned long long>(serial),
            static_cast<unsigned long long>(exclusion),
            static_cast<unsigned long long>(owner),
            static_cast<unsigned long long>(producer),
            static_cast<unsigned long long>(token),
            static_cast<unsigned long long>(revision),
            static_cast<unsigned long long>(generation),
            declaration);
    }

    void ContinuationWitness::body_accepted(std::uint64_t output,
        std::uint64_t incarnation,
        std::uint64_t serial,
        std::uint64_t exclusion,
        std::uint64_t owner,
        std::uint64_t producer,
        std::uint64_t token,
        std::uint64_t revision,
        std::uint64_t generation,
        unsigned declaration) const noexcept {
        if (!body_witness()) return;
        std::fprintf(stderr,
            "hyprimate continuation body accepted output=%llu incarnation=%llu submission=%llu "
            "exclusion=%llu owner=%llu producer=%llu token=%llu revision=%llu generation=%llu "
            "declaration=%u\n",
            static_cast<unsigned long long>(output),
            static_cast<unsigned long long>(incarnation),
            static_cast<unsigned long long>(serial),
            static_cast<unsigned long long>(exclusion),
            static_cast<unsigned long long>(owner),
            static_cast<unsigned long long>(producer),
            static_cast<unsigned long long>(token),
            static_cast<unsigned long long>(revision),
            static_cast<unsigned long long>(generation),
            declaration);
    }

    void ContinuationWitness::body_reserved(std::uint64_t output,
        std::uint64_t incarnation,
        std::uint64_t serial,
        std::uint64_t exclusion,
        std::uint64_t owner,
        std::uint64_t producer,
        std::uint64_t token,
        std::uint64_t revision,
        std::uint64_t generation,
        unsigned declaration) const noexcept {
        if (!body_witness()) return;
        std::fprintf(stderr,
            "hyprimate continuation body reserved output=%llu incarnation=%llu submission=%llu "
            "exclusion=%llu owner=%llu producer=%llu token=%llu revision=%llu generation=%llu "
            "declaration=%u\n",
            static_cast<unsigned long long>(output),
            static_cast<unsigned long long>(incarnation),
            static_cast<unsigned long long>(serial),
            static_cast<unsigned long long>(exclusion),
            static_cast<unsigned long long>(owner),
            static_cast<unsigned long long>(producer),
            static_cast<unsigned long long>(token),
            static_cast<unsigned long long>(revision),
            static_cast<unsigned long long>(generation),
            declaration);
    }

}  // namespace hyprimate::diagnostics

#endif
