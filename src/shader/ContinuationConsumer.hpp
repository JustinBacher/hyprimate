#pragma once

#include <array>
#include <optional>
#include <vector>

#include "ContinuationHost.hpp"
#include "GlesInstances.hpp"
#include "GlesRuntime.hpp"
#include "PackageTypes.hpp"
#include "window/ContinuationBroker.hpp"

namespace hyprimate::shader {
    // One generation/output/scope partition, driven synchronously by the trusted host.
    // The host outlives this object and pins the same Program and generation
    // for the consumer lifetime, including reentrant callbacks.
    // Retire explicitly with the owning GLES context current to reclaim its resources.
    // Destruction falls back to abandon, which does not delete GLES resources.
    class ContinuationConsumer {
      public:
        enum class Paint { Candidate, Replay };

        ContinuationConsumer(ContinuationHost &, animation::ScopedContinuation);
        ~ContinuationConsumer();
        ContinuationConsumer(const ContinuationConsumer &) = delete;
        ContinuationConsumer &operator=(const ContinuationConsumer &) = delete;

        // The scope must already be reserved by the host. Lease placement zero is
        // a private update scratch request (never a queue or composite token).
        // `visible == false` is an explicit host decision to skip every draw.
        bool begin(
            Program &, const animation::SubmissionWitness &, bool visible, std::string &error);
        bool has_candidate_placement(ContinuationPlacement placement) const noexcept {
            return (m_placements & (std::uint64_t{1} << static_cast<unsigned>(placement))) != 0;
        }

        // Tokens come from the native caller, never from the guest placement enum.
        // The host must positively authorize their native stage when queueing/painting.
        bool plan(Paint,
            const animation::SubmissionWitness &,
            ContinuationPlacement,
            std::uint64_t token) noexcept;
        bool draw(Paint,
            const animation::SubmissionWitness &,
            ContinuationPlacement,
            std::uint64_t token);
        bool body(
            Paint, const animation::SubmissionWitness &, animation::WindowId, std::uint64_t token);
        // The host alone decides whether this unclaimed producer may paint in
        // the post-windows fallback. Absence of a BODY callback is not a decision.
        bool fallback(Paint,
            const animation::SubmissionWitness &,
            std::uint64_t producer,
            std::uint64_t token);
        // True when a draw of this candidate tick waits for the under-owner element of `window`.
        bool under_pending(const animation::SubmissionWitness &, animation::WindowId) noexcept;
        // Called only for a positive host skip. Producer zero selects the whole logical placement.
        bool skip(const animation::SubmissionWitness &,
            ContinuationPlacement,
            std::uint64_t producer = 0) noexcept;

        // Call after the host broker accepts the final composition. A queued ID
        // assigned later may be installed only after native/broker correlation.
        bool composed(const animation::CompositionReceipt &) noexcept;
        // After broker.finish_stock_frame: keep the simulation, not the candidate raster.
        bool finish_stock_frame(const animation::SubmissionWitness &) noexcept;
        bool commit_queued(const animation::SubmissionWitness &, std::uint64_t commit_id) noexcept;
        // Dispatch after the broker processes the result. The trusted caller
        // must supply the revision actually committed for this scope by that
        // result, not the submitted tick or a previously committed revision.
        bool result(const animation::CommitReceipt &,
            std::optional<animation::ScreenRevision> broker_committed) noexcept;

        // Both revoke broker authority and release host layer leases. Reentrant
        // requests are applied at the end of the active dispatch.
        void retire() noexcept;  // Requires the owning GLES context.
        void abandon() noexcept;  // For loss of the owning context.
        bool retired() const noexcept {
            return m_retired || m_revoke;
        }
        const Statistics &statistics() const noexcept {
            return m_instance.statistics();
        }

      private:
        static constexpr auto MAX_DRAWS = animation::ContinuationBroker::MAX_PACKET_RECORDS;
        struct Draw {
            ContinuationPlacement placement;
            std::uint64_t producer;
            ContinuationGeometry geometry;
            std::optional<ContinuationLayer> layer;
            std::optional<OriginalWallpaperRequest> wallpaper_request;
            std::optional<OriginalWallpaperEvidence> wallpaper_evidence;
            bool done = false;
        };
        struct Layers {
            std::array<Draw, MAX_DRAWS> draws;
            std::size_t count = 0;
            animation::ScreenRevision revision;
        };
        struct Call;

        Layers &candidate() noexcept {
            return m_layers[1 - m_committed];
        }
        Layers &committed() noexcept {
            return m_layers[m_committed];
        }
        Layers *select(Paint, const animation::SubmissionWitness &) noexcept;
        bool matching(const animation::SubmissionWitness &) const noexcept;
        bool account() noexcept;
        bool finish_tick(bool promote) noexcept;
        bool update(Program &,
            const ContinuationTarget *,
            const ContinuationOutputFacts &,
            HyprimateContinuationFrameResultV1 &,
            std::span<HyprimateContinuationDrawV1>,
            std::string &);
        bool paint(Paint,
            Layers &,
            const animation::SubmissionWitness &,
            ContinuationPlacement,
            std::span<const std::uint64_t> producers,
            std::uint64_t token,
            animation::WindowId body = 0);
        bool raster(Draw &, unsigned index, std::uint64_t token);
        std::optional<ContinuationLayer> lease(std::uint64_t token, const ContinuationGeometry &);
        void release_layer(std::optional<ContinuationLayer> &) noexcept;
        void release_layers(Layers &) noexcept;
        void retire_now() noexcept;

        ContinuationHost &m_host;
        const animation::ScopedContinuation M_SCOPE;
        ContinuationInstance m_instance;
        std::array<Layers, 2> m_layers;
        // Grow-only reusable update scratch; spans into it are lent only
        // during the synchronous packet-byte callback and cleared before return.
        std::vector<ContinuationInput> m_inputs;
        std::vector<std::size_t> m_packet_sizes;
        std::vector<HyprimateContinuationNoticeV1> m_notices;
        std::optional<animation::ScreenTick> m_tick;
        animation::SubmissionWitness m_witness{}, m_replay_witness{};
        std::size_t m_committed = 0;
        std::uint64_t m_bytes = 0, m_placements = 0, m_accounted = 0;
        std::optional<std::uint64_t> m_commit_id;
        double m_elapsed = 0;
        bool m_initialized = false, m_accepted = false, m_composed = false;
        bool m_busy = false, m_revoke = false, m_retired = false;
        bool m_abandon = false;
        bool m_wallpaper_original = false;
    };
}  // namespace hyprimate::shader
