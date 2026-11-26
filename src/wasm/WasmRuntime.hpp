#pragma once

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
    inline constexpr std::uint64_t FuelPerTick = 32'000'000;
    inline constexpr std::size_t HostCallsPerTick = 64;
    inline constexpr std::size_t TransferBytesPerTick = std::size_t{8} * 1024 * 1024;

    // Additive measurements for calls made with a non-null profile pointer. host_calls and
    // transfer_bytes are deltas from the bounded tick counters: a call is counted after argument
    // and call-budget checks, while bytes count only ranges accepted by validation and transfer-budget checks.
    // inclusive_ns covers only the Wasmtime function call; host_ns covers each host callback's
    // validation and native handling, including failures. Their difference is not pure guest time.
    struct ExecutionStatistics {
        std::uint64_t entry_calls{};
        std::uint64_t host_calls{};
        std::uint64_t transfer_bytes{};
        std::uint64_t inclusive_ns{};
        std::uint64_t host_ns{};
    };

    enum class Operation { Frame, Parameter, SetParameter, OutputInfo, Upload, UploadIndices };
    using Host = std::int32_t (*)(void*, Operation, std::uint32_t slot, std::span<std::byte>);

    class Module {
      public:
        Module();
        ~Module();
        Module(const Module&) = delete;
        Module& operator=(const Module&) = delete;

        [[nodiscard]] std::expected<void, std::string> prepare(std::span<const std::byte> bytes, std::span<const std::string_view> exports);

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
        [[nodiscard]] std::expected<void, std::string> begin_tick();
        [[nodiscard]] std::expected<void, std::string> run(std::size_t export_index, Host host, void* context,
                                                           ExecutionStatistics* profile = nullptr);

      private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };
}
