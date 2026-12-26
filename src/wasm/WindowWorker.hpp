#pragma once
#include <chrono>
#include <vector>

#include "wasm/WasmRuntime.hpp"
#include "window/ContinuationFacts.hpp"

namespace hyprimate::wasm {
    inline constexpr std::size_t WINDOW_WORKER_MAX_PARAMETERS = 64;
    // One Wasmtime async fiber stack is reserved for each admitted worker.
    inline constexpr std::size_t WINDOW_WORKER_FIBER_STACK_BYTES = std::size_t{2} * 1024 * 1024;
    inline constexpr std::size_t WINDOW_WORKER_STAGING_BYTES =
        WINDOW_WORKER_FIBER_STACK_BYTES + std::size_t{17} * 128 * 1024;
    // Includes the adapter's bounded handoff copies as well as receipt metadata.
    inline constexpr std::size_t WINDOW_WORKER_ADAPTER_BYTES = 64 * 1024;
    inline constexpr std::size_t WINDOW_WORKER_CONTINUATION_METADATA_BYTES =
        4 * WORKER_MAX_CONTINUATIONS * sizeof(std::vector<std::byte>);

    // One pool per plugin lifetime; only its lanes touch Stores. Admission, offers,
    // cutoff selection, pin release and revocation all run on one compositor thread.
    class WindowWorkerPool {
      private:
        struct Run;
        struct State;

      public:
        enum class Offer { Accepted, Full, AdvanceLimit, Invalid, Retired };
        struct BatchOffer {
            Offer result;
            std::size_t accepted;
        };
        class Lease;

        class Pin {
          public:
            Pin() = default;
            Pin(const Pin &) = delete;
            Pin &operator=(const Pin &) = delete;
            ~Pin();
            Pin(Pin &&) noexcept;
            Pin &operator=(Pin &&) noexcept;

            [[nodiscard]] explicit operator bool() const noexcept {
                return bool(m_run);
            }
            // Require a nonempty pin. Its data remain valid even after lease revocation.
            [[nodiscard]] std::uint64_t serial() const noexcept;
            [[nodiscard]] WorkerStatus status() const noexcept;
            [[nodiscard]] const WorkerPacket &packet() const noexcept;
            [[nodiscard]] std::span<const std::byte> output(std::size_t slot) const noexcept;
            [[nodiscard]] std::span<const std::byte> handoff() const noexcept;

          private:
            friend class Lease;
            Pin(const std::shared_ptr<Run> &run, std::size_t slot) noexcept;
            void release() noexcept;
            std::shared_ptr<Run> m_run;
            std::size_t m_slot_value2{};
        };

        class Lease {
          public:
            Lease() = default;
            Lease(const Lease &) = delete;
            Lease &operator=(const Lease &) = delete;
            ~Lease();
            Lease(Lease &&) noexcept;
            Lease &operator=(Lease &&) noexcept;

            [[nodiscard]] explicit operator bool() const noexcept {
                return bool(m_run);
            }
            // Queue BEGIN first (zero advance), then ADVANCE with strictly increasing
            // serials. Unpublished intermediate jobs are still fully validated;
            // terminal results always publish. A terminal result may stop offers.
            [[nodiscard]] Offer offer(const HyprimateWindowWorkerJobV1 &job,
                bool publish = true,
                WorkerSourceReservation source = {}) noexcept;
            // Atomically enqueue the accepted prefix, normally publishing its final
            // result (and any COMPLETE). With previews, any accepted job also publishes
            // if no owner draw is pending when the lane starts it; previews never block
            // and carry no source token. The source belongs to the final accepted job;
            // every job must describe the same source sample.
            // Result describes the first rejection, or Accepted for the full span.
            [[nodiscard]] BatchOffer offer_batch(std::span<const HyprimateWindowWorkerJobV1> jobs,
                WorkerSourceReservation source = {},
                bool publish = true,
                bool previews = false) noexcept;
            [[nodiscard]] std::uint64_t sample_ready() const noexcept;
            // Choose the newest result at or before the sampled cutoff, retaining it
            // for reselection if not drawn. Older results survive only in existing pins.
            // At most three live pins per lease; a missed cutoff or pin limit returns empty.
            [[nodiscard]] Pin select(std::uint64_t cutoff) noexcept;
            // Retain an exact still-ready packet without changing the selection.
            [[nodiscard]] Pin pin_serial(std::uint64_t serial) noexcept;
            [[nodiscard]] bool failed() const noexcept;
            // The shared cell outlives the lease while a broker owns a submission.
            [[nodiscard]] std::shared_ptr<animation::PublicationReceipt> publication_receipt(
                std::size_t declaration) const noexcept;
            // Exchange a selected packet's exclusively owned sideband with the
            // broker synchronously. A live lease is required; a Pin is not authority.
            using Adopt = bool (*)(void *,
                std::uint16_t,
                animation::ReservedBlock &&,
                animation::ReservedBlock &) noexcept;
            [[nodiscard]] bool exchange_continuation(
                Pin &, std::size_t declaration, Adopt, void *) noexcept;
            // Owner draw acknowledgment, never a queued or read-only draw.
            void acknowledge(std::uint64_t serial) noexcept;
            // Call only for an authenticated scene receipt. A later scratch
            // acknowledgment does not replace this serial.
            void acknowledge_scene(std::uint64_t serial) noexcept;
            // Enable presentation publications before the first offer; confirmed
            // persists, while rollback is supplied only to the next Close job.
            void set_presentation_serials(std::uint64_t confirmed_serial,
                std::uint64_t rollback_serial,
                std::uint64_t retain_from_serial) noexcept;
            void suspend_for_close() noexcept;
            // Revoke the mapped authorization and replace queued Open work with
            // one Close quantum in the same lane-owned instance.
            [[nodiscard]] bool continue_close(const HyprimateWindowWorkerJobV1 &job,
                std::span<const HyprimateParameterV1> parameters,
                std::uint64_t scene_serial,
                const HyprimateWindowWorkerObstaclesV3 *obstacles = nullptr) noexcept;
            // Live means authoritative; COMPLETE and Fault are separate run states.
            [[nodiscard]] bool live() const noexcept;
            void cancel() noexcept;

          private:
            friend class WindowWorkerPool;
            explicit Lease(std::shared_ptr<Run> run) noexcept;
            [[nodiscard]] BatchOffer offer_impl(std::span<const HyprimateWindowWorkerJobV1> jobs,
                bool publish,
                WorkerSourceReservation source,
                bool previews) noexcept;
            std::shared_ptr<Run> m_run;
        };

        // Private scheduling witnesses supplied only by tests. The context must
        // outlive the pool; callbacks execute on its lanes.
        struct TestHooks {
            void *context{};
            void (*after_status_load)(void *) noexcept {};
            void (*before_invocation)(void *) noexcept {};
            void (*before_spacing_wait)(void *, std::chrono::steady_clock::time_point) noexcept {};
            std::chrono::nanoseconds start_spacing{};  // Zero uses the production interval.
        };

        [[nodiscard]] static unsigned default_lane_count() noexcept;
        explicit WindowWorkerPool(unsigned lanes = default_lane_count());
        WindowWorkerPool(unsigned lanes, TestHooks hooks);
        ~WindowWorkerPool();
        WindowWorkerPool(const WindowWorkerPool &) = delete;
        WindowWorkerPool &operator=(const WindowWorkerPool &) = delete;
        WindowWorkerPool(WindowWorkerPool &&) = delete;
        WindowWorkerPool &operator=(WindowWorkerPool &&) = delete;

        // produces_handoff reserves sideband capacity for Move/Resize packets;
        // Open and Close do not publish that sideband.
        [[nodiscard]] std::expected<Lease, std::string_view> admit(
            std::shared_ptr<const Module> module,
            std::span<const HyprimateParameterV1> parameters,
            std::span<const WorkerOutputSpec> output_specs,
            std::uint64_t fuel_per_quantum = FUEL_PER_TICK,
            std::uint32_t handoff_bytes = 0,
            std::span<const std::byte> handoff = {},
            bool continuation = false,
            std::uint64_t handoff_serial = 0,
            bool produces_handoff = false,
            const HyprimateWindowWorkerObstaclesV3 *obstacles = nullptr,
            std::span<const WorkerContinuationSpec> continuations = {});
        void stop() noexcept;  // Shutdown only; revokes all runs and joins the lanes.

      private:
        std::unique_ptr<State> m_state_value2;
    };
}  // namespace hyprimate::wasm
