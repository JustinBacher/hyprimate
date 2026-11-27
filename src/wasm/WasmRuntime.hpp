#pragma once

#include "../../examples/shaders/hyprimate_window_worker_v1.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace hyprimate::wasm {
    inline constexpr std::size_t MemoryBytes = std::size_t{32} * 1024 * 1024;
    inline constexpr std::size_t MaxModuleBytes = std::size_t{512} * 1024;
    inline constexpr std::size_t FrameBytes = 128;
    inline constexpr std::size_t ParameterBytes = 24;
    inline constexpr std::size_t OutputInfoBytes = 24;
    inline constexpr std::size_t WindowObservationBytes = 544;
    inline constexpr std::size_t WindowStepResultBytes = 48;
    inline constexpr std::size_t WindowPoseResultBytes = 72;
    inline constexpr std::size_t WindowLastPromotedTickBytes = sizeof(std::uint64_t);
    inline constexpr std::uint64_t FuelPerTick = 32'000'000;
    inline constexpr std::uint64_t MaxWorkerFuelPerQuantum = 128'000'000;
    inline constexpr std::size_t HostCallsPerTick = 64;
    inline constexpr std::size_t WorkerMathCallsPerQuantum = 131'072;
    inline constexpr std::size_t TransferBytesPerTick = std::size_t{8} * 1024 * 1024;

    // Additive measurements for calls made with a non-null profile pointer. host_calls and
    // transfer_bytes are deltas from the bounded data callback counters, excluding scalar math.
    // inclusive_ns covers only the Wasmtime function call; host_ns covers data callback validation
    // and native handling, including failures, but not the separately bounded scalar math calls.
    // Their difference is not pure guest time.
    struct ExecutionStatistics {
        std::uint64_t entry_calls{};
        std::uint64_t host_calls{};
        std::uint64_t transfer_bytes{};
        std::uint64_t inclusive_ns{};
        std::uint64_t host_ns{};
        // Fuel consumed by worker exports, measured from the actual Store balance.
        std::uint64_t worker_fuel{};
    };

    enum class Operation { Frame, Parameter, SetParameter, OutputInfo, Upload, UploadIndices,
                           WindowObservation, WindowStepResult, WindowPoseResult, WindowStageOutput,
                           WindowLastPromotedTick, WindowEdgeSides, WorkerJob, WorkerResult,
                           WorkerPublication, WorkerStageHandoff, WorkerReadHandoff };
    enum class ImportProfile { Legacy, WindowLifecycleV1, WindowLifecycleEdgeSidesV1,
                               WindowLifecycleHandoffV1, WindowLifecycleHandoffEdgeSidesV1,
                               WindowWorkerV1, WindowWorkerResizeV2, WindowWorkerV3, PaperOpenFiberProbe };
    using Host = std::int32_t (*)(void*, Operation, std::uint32_t slot, std::span<std::byte>);
    using WindowHost = std::int32_t (*)(void*, Operation, std::uint32_t slot, std::uint32_t offset,
                                        std::span<std::byte>);
    using ReadRange = std::expected<void, std::string> (*)(void*, std::span<const std::byte>);

    inline constexpr std::size_t WorkerMaxOutputs = 16;
    inline constexpr std::size_t WorkerMaxPacketBytes = 256 * 1024;
    enum class WorkerOutputFormat { F32, U16, U32 };
    struct WorkerOutputSpec {
        WorkerOutputFormat format = WorkerOutputFormat::F32;
        std::uint32_t bytes{}, vertices{};
    };
    enum class WorkerStatus { Pose, Complete };
    struct WorkerPacket {
        struct Output { std::uint32_t end{}, max_index{}; };
        HyprimateWindowPoseResultV1 pose{};
        std::array<Output, WorkerMaxOutputs> outputs{};
        std::uint32_t output_count{};
        std::uint32_t handoff_end{};
    };
    inline constexpr std::size_t WorkerMaxHandoffBytes = 16 * 1024;
    struct WorkerExchange {
        std::span<const std::byte> handoff;
        std::uint32_t handoff_bytes{};
        std::uint64_t last_drawn_serial{};
        bool publish_eligible = true;
        bool open_to_close = false;
    };
    // Reserve space for the host publication slot's receipt and pin metadata.
    inline constexpr std::size_t WorkerMaxPayloadBytes = WorkerMaxPacketBytes - sizeof(WorkerPacket) - 64;
    [[nodiscard]] bool valid_worker_output_specs(std::span<const WorkerOutputSpec> specs) noexcept;

    // A reservation may be acquired before enqueue and follows the store until
    // destruction. Failed initialization leaves the caller's reservation intact.
    class StoreReservation {
      public:
        StoreReservation() = default;
        ~StoreReservation();
        StoreReservation(const StoreReservation&) = delete;
        StoreReservation& operator=(const StoreReservation&) = delete;
        StoreReservation(StoreReservation&& other) noexcept;
        StoreReservation& operator=(StoreReservation&& other) noexcept;
        [[nodiscard]] static StoreReservation try_acquire();
        [[nodiscard]] explicit operator bool() const noexcept { return held_; }
      private:
        bool held_{};
        friend class Instance;
    };

    class Module {
      public:
        Module();
        ~Module();
        Module(const Module&) = delete;
        Module& operator=(const Module&) = delete;

        [[nodiscard]] std::expected<void, std::string> prepare(std::span<const std::byte> bytes,
            std::span<const std::string_view> exports, ImportProfile profile = ImportProfile::Legacy);

      private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
        friend class Instance;
    };

    class Instance {
      public:
        Instance();
        ~Instance();
        Instance(const Instance&) = delete;
        Instance& operator=(const Instance&) = delete;

        [[nodiscard]] std::expected<void, std::string> initialize(const Module& module);
        [[nodiscard]] std::expected<void, std::string> initialize_worker(const Module& module, StoreReservation&& reservation);
        // Exclusively owned by one lane. The caller provides a reserved packet
        // buffer; no borrowed guest memory escapes. Any error permanently faults
        // the worker instance, and packet is cleared.
        [[nodiscard]] std::expected<WorkerStatus, std::string> run_worker(
            const HyprimateWindowWorkerJobV1& job, std::span<const HyprimateParameterV1> parameters,
            std::span<const WorkerOutputSpec> output_specs, WorkerPacket& packet,
            std::span<std::byte> storage, ExecutionStatistics* profile = nullptr,
            std::uint64_t fuel_per_quantum = FuelPerTick, const WorkerExchange* exchange = nullptr);
        // Private numerical probe only. A budget is granted once for the entire
        // activation; pending polls never refill it. The callback context must
        // outlive the future, which must be polled, cancelled and destroyed on
        // its starting thread. Each live Wasmtime fiber also uses the SDK's
        // default 2 MiB native stack, separate from bounded guest linear memory.
        enum class FiberPoll { Pending, Returned, FuelExhausted };
        [[nodiscard]] std::expected<void, std::string> begin_paper_fiber_budget(
            std::uint64_t total_fuel, std::uint64_t yield_interval);
        [[nodiscard]] std::expected<void, std::string> start_paper_fiber(
            std::size_t export_index, WindowHost host, void* context);
        [[nodiscard]] std::expected<FiberPoll, std::string> poll_paper_fiber();
        [[nodiscard]] std::expected<void, std::string> cancel_paper_fiber();
        [[nodiscard]] std::expected<std::uint64_t, std::string> paper_fuel_consumed() const;
        [[nodiscard]] std::expected<void, std::string> begin_tick();
        [[nodiscard]] std::expected<void, std::string> run(std::size_t export_index, Host host, void* context,
                                                           ExecutionStatistics* profile = nullptr);
        [[nodiscard]] std::expected<void, std::string> run_window(std::size_t export_index, WindowHost host, void* context,
                                                                  ExecutionStatistics* profile = nullptr);
        // Borrow a subrange staged by the last successful window export, against current memory.
        // The callback is synchronous; Store operations and guest calls are rejected until it returns.
        // Staged bytes were already metered. A subsequent invocation or begin_tick invalidates them.
        [[nodiscard]] std::expected<void, std::string> with_read_range(std::uint32_t offset, std::uint32_t size,
                                                                       ReadRange read, void* context);

      private:
        struct Impl;
        [[nodiscard]] std::expected<void, std::string> initialize_reserved(const Module&, StoreReservation&);
        std::unique_ptr<Impl> impl_;
    };
}
