#pragma once

#include <cstdint>

namespace hyprimate::wasm {
    // Additive measurements for calls made with a non-null profile pointer.
    // host_calls and transfer_bytes exclude math; math_calls counts operations,
    // and math_host_calls counts scalar and batch crossings.
    // inclusive_ns covers the Wasmtime function call and host_ns covers data
    // callback validation and handling, but not separately bounded math.
    // Their difference is not pure guest time.
    struct ExecutionStatistics {
        std::uint64_t entry_calls{};
        std::uint64_t host_calls{};
        std::uint64_t math_calls{};
        std::uint64_t math_host_calls{};
        std::uint64_t transfer_bytes{};
        std::uint64_t inclusive_ns{};
        std::uint64_t host_ns{};
        // Fuel consumed by worker exports, measured from the actual Store balance.
        std::uint64_t worker_fuel{};
    };
}  // namespace hyprimate::wasm
