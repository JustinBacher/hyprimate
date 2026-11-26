#include "wasm/WasmRuntime.hpp"
#include "hyprimate_wasm_v1.h"

#include <cstring>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace hyprimate::wasm;

namespace {
    constexpr std::array<std::string_view, 12> GuestExports{
        "counter", "bad_range", "bad_alignment", "trap", "fuel", "grow_memory",
        "call_budget", "healthy", "transfer_budget",
        "index_upload", "index_unaligned", "index_odd",
    };

    struct HostState {
        std::size_t calls = 0;
        std::size_t set_parameter_calls = 0;
        std::uint32_t last_word = 0;
        std::uint32_t index_slot = 0;
        std::size_t index_payload_bytes = 0, empty_publications = 0;
        std::array<std::uint16_t, 3> indices{};
    };

    int32_t host_callback(void *opaque, Operation operation, std::uint32_t slot, std::span<std::byte> data) {
        auto &state = *static_cast<HostState *>(opaque);
        ++state.calls;
        if (operation == Operation::SetParameter) {
            if (data.size() != sizeof(HyprimateParameterV1)) return -1;
            ++state.set_parameter_calls;
            std::memcpy(&state.last_word, data.data() + offsetof(HyprimateParameterV1, words),
                sizeof(state.last_word));
        }
        if (operation == Operation::UploadIndices) {
            state.index_slot = slot;
            if (data.empty()) {
                ++state.empty_publications;
            } else {
                state.index_payload_bytes = data.size();
                if (data.size() == sizeof(state.indices))
                    std::memcpy(state.indices.data(), data.data(), data.size());
            }
        }
        return 0;
    }

    int failures = 0;

    void expect(bool condition, std::string_view message) {
        if (!condition) {
            std::cerr << "FAIL: " << message << '\n';
            ++failures;
        }
    }

    std::vector<std::byte> load_guest(const char *path) {
        std::ifstream file(path, std::ios::binary);
        if (!file) return {};
        std::vector<char> raw{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
        std::vector<std::byte> bytes(raw.size());
        if (!raw.empty()) std::memcpy(bytes.data(), raw.data(), raw.size());
        return bytes;
    }

    bool begin_tick(Instance &instance, std::string_view label) {
        const auto result = instance.begin_tick();
        expect(result.has_value(), std::string(label) + ": begin_tick failed");
        return result.has_value();
    }

    bool run(Instance &instance, std::size_t index, HostState &host, std::string_view label) {
        const auto result = instance.run(index, host_callback, &host);
        if (!result) std::cerr << "INFO: " << label << " rejected: " << result.error() << '\n';
        return result.has_value();
    }

    void preparation_rejects_bad_modules(std::span<const std::byte> bytes) {
        Module missing;
        constexpr std::array<std::string_view, 1> absent{"missing_export"};
        expect(!missing.prepare(bytes, absent), "preparation rejects missing export");

        Module corrupt;
        std::vector<std::byte> damaged(bytes.begin(), bytes.end());
        if (damaged.size() > 1) damaged[1] = std::byte{0};
        expect(!corrupt.prepare(damaged, absent), "preparation rejects corrupt module");

        Module signature;
        constexpr std::array<std::string_view, 1> mismatch{"wrong_signature"};
        expect(!signature.prepare(bytes, mismatch), "preparation rejects mismatched export signature");

        Module simd;
        constexpr std::array<std::string_view, 1> simd_result{"simd_signature"};
        expect(!simd.prepare(bytes, simd_result), "preparation rejects v128 entry-point signature");
    }

    void expanded_locals_are_bounded() {
        // Both variants declare one () -> i32 entry point and exported memory.
        // The sole local group declares 4,097 i32s in the rejected variant.
        auto bytes = std::to_array<std::uint8_t>({
            0, 97, 115, 109, 1, 0, 0, 0,       // module header
            1, 5, 1, 0x60, 0, 1, 0x7f,       // type
            3, 2, 1, 0,                      // function
            5, 3, 1, 0, 1,                   // memory
            7, 16, 2, 3, 'r', 'u', 'n', 0, 0, 6, 'm', 'e', 'm', 'o', 'r', 'y', 2, 0,
            10, 9, 1, 7, 1, 0x81, 0x20, 0x7f, 0x41, 0, 0x0b, // code
        });
        constexpr std::array<std::string_view, 1> exports{"run"};
        Module over_budget;
        expect(!over_budget.prepare(std::as_bytes(std::span(bytes)), exports),
            "preflight rejects expanded locals over the per-function limit");
        bytes[bytes.size() - 6] = 0x80;
        Module at_budget;
        expect(at_budget.prepare(std::as_bytes(std::span(bytes)), exports).has_value(),
            "valid module at the expanded local limit prepares");
    }

    void per_instance_state_and_callback_bounds(const Module &module) {
        Instance first, second;
        expect(first.initialize(module).has_value(), "first instance initializes");
        expect(second.initialize(module).has_value(), "second instance initializes");
        HostState first_host, second_host;
        begin_tick(first, "first counter");
        begin_tick(second, "second counter");
        expect(run(first, 0, first_host, "first counter"), "first counter call succeeds");
        expect(run(second, 0, second_host, "second counter"), "second counter call succeeds");
        expect(first_host.last_word == 1 && second_host.last_word == 1, "instances maintain separate guest counters");

        HostState invalid_host;
        begin_tick(first, "invalid pointers");
        expect(!run(first, 1, invalid_host, "out-of-range pointer"), "out-of-range guest memory access is rejected");
        expect(!run(first, 2, invalid_host, "misaligned pointer"), "misaligned guest memory access is rejected");
        expect(invalid_host.calls == 0, "invalid pointers never invoke host callback");
    }

    void execution_statistics_are_deterministic(const Module& module) {
        Instance instance;
        expect(instance.initialize(module).has_value(), "profiled instance initializes");
        HostState host;
        ExecutionStatistics profile;
        expect(profile.entry_calls == 0 && profile.host_calls == 0 && profile.transfer_bytes == 0 &&
                   profile.inclusive_ns == 0 && profile.host_ns == 0,
            "execution statistics default to zero");

        begin_tick(instance, "profiled counter");
        const auto counter = instance.run(0, host_callback, &host, &profile);
        expect(counter.has_value(), "profiled counter succeeds");
        expect(profile.entry_calls == 1 && profile.host_calls == 1 && profile.transfer_bytes == ParameterBytes,
            "profiled counter accounts for one parameter callback and its validated payload");
        const auto counter_again = instance.run(0, host_callback, &host, &profile);
        expect(counter_again.has_value(), "second profiled counter succeeds");
        expect(profile.entry_calls == 2 && profile.host_calls == 2 &&
                   profile.transfer_bytes == 2 * ParameterBytes,
            "profile statistics accumulate deterministic event deltas across calls");

        ExecutionStatistics trapped_profile;
        const auto trap = instance.run(3, host_callback, &host, &trapped_profile);
        expect(!trap, "profiled trap preserves trap behavior");
        expect(trapped_profile.entry_calls == 1 && trapped_profile.host_calls == 0 &&
                   trapped_profile.transfer_bytes == 0,
            "profiled trap records entry call without nonexistent host work");

        const auto counters_before_unprofiled = profile;
        const auto healthy = instance.run(7, host_callback, &host);
        expect(healthy.has_value(), "unprofiled call succeeds after profiled trap");
        expect(profile.entry_calls == counters_before_unprofiled.entry_calls &&
                   profile.host_calls == counters_before_unprofiled.host_calls &&
                   profile.transfer_bytes == counters_before_unprofiled.transfer_bytes &&
                   profile.inclusive_ns == counters_before_unprofiled.inclusive_ns &&
                   profile.host_ns == counters_before_unprofiled.host_ns,
            "unprofiled call does not update prior statistics");
    }


    void compact_index_uploads_validate_memory(const Module &module) {
        Instance instance;
        if (!instance.initialize(module)) {
            expect(false, "index guest initializes");
            return;
        }
        HostState host;
        begin_tick(instance, "compact indices");
        expect(run(instance, 9, host, "index span"), "six-byte index and empty spans accepted");
        expect(host.indices == std::array<std::uint16_t, 3>{9, 127, 65535} &&
                   host.index_slot == 2 && host.empty_publications == 1,
            "host receives the requested unsigned index bytes and empty publication");
        const auto calls = host.calls;
        begin_tick(instance, "malformed indices");
        expect(!run(instance, 10, host, "misaligned index range"), "unaligned index pointer is rejected");
        expect(!run(instance, 11, host, "odd index range"), "odd index byte count is rejected");
        expect(host.calls == calls, "invalid index memory cannot reach the host");
    }

    void limits_traps_and_isolation(const Module &module) {
        Instance limited;
        expect(limited.initialize(module).has_value(), "limited instance initializes");
        HostState host;

        begin_tick(limited, "trap");
        expect(!run(limited, 3, host, "explicit trap"), "explicit guest trap is rejected");

        begin_tick(limited, "fuel");
        expect(!run(limited, 4, host, "fuel exhaustion"), "guest exceeding per-tick fuel is rejected");
        expect(!run(limited, 7, host, "run after fuel exhaustion"), "fuel is cumulative within the tick");

        begin_tick(limited, "memory growth");
        expect(run(limited, 5, host, "memory overgrowth"), "guest detects denied memory growth");

        begin_tick(limited, "host call budget");
        const auto callbacks_before = host.calls;
        expect(!run(limited, 6, host, "host-call budget exhaustion"), "unchecked host calls exceeding budget reject export");
        expect(host.calls - callbacks_before == HostCallsPerTick, "host callback stops at the configured call budget");

        begin_tick(limited, "host transfer budget");
        const auto transfers_before = host.calls;
        expect(!run(limited, 8, host, "host transfer budget exhaustion"),
               "cumulative bytes beyond the transfer budget reject the export");
        expect(host.calls - transfers_before == 1 && host.index_payload_bytes == TransferBytesPerTick,
            "index and ordinary uploads share the transfer budget");

        Instance healthy;
        expect(healthy.initialize(module).has_value(), "healthy instance initializes independently");
        HostState healthy_host;
        begin_tick(healthy, "healthy after trap");
        expect(run(healthy, 7, healthy_host, "healthy export after another instance traps"),
               "healthy instance runs after another instance traps");
        expect(healthy_host.set_parameter_calls == 1 && healthy_host.last_word == 0x51a7u,
               "healthy instance reaches its callback with expected payload");
    }
}

int main(int argc, char **argv) {
    if (argc != 2) {
        std::cerr << "usage: wasm-runtime-tests guest.wasm\n";
        return 2;
    }

    const auto bytes = load_guest(argv[1]);
    if (bytes.empty()) {
        std::cerr << "FAIL: could not read guest WASM module: " << argv[1] << '\n';
        return 2;
    }

    preparation_rejects_bad_modules(bytes);
    expanded_locals_are_bounded();
    Module module;
    const auto prepared = module.prepare(bytes, GuestExports);
    expect(prepared.has_value(), "valid guest module prepares");
    if (prepared) {
        per_instance_state_and_callback_bounds(module);
        limits_traps_and_isolation(module);
        execution_statistics_are_deterministic(module);
        compact_index_uploads_validate_memory(module);
    }
    return failures == 0 ? 0 : 1;
}
