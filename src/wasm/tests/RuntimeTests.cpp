#include "wasm/WasmRuntime.hpp"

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
    constexpr std::array<std::string_view, 8> GuestExports{
        "counter", "bad_range", "bad_alignment", "trap", "fuel", "grow_memory", "call_budget", "healthy",
    };

    struct HostState {
        std::size_t calls = 0;
        std::size_t set_parameter_calls = 0;
        std::uint32_t last_word = 0;
    };

    int32_t host_callback(void *opaque, Operation operation, std::uint32_t, std::span<std::byte> data) {
        auto &state = *static_cast<HostState *>(opaque);
        ++state.calls;
        if (operation == Operation::SetParameter) {
            ++state.set_parameter_calls;
            if (data.size() >= sizeof(std::uint32_t))
                std::memcpy(&state.last_word, data.data(), sizeof(state.last_word));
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
        if (!damaged.empty()) damaged.front() = std::byte{0};
        expect(!corrupt.prepare(damaged, {}), "preparation rejects corrupt module");

        Module signature;
        constexpr std::array<std::string_view, 1> mismatch{"wrong_signature"};
        expect(!signature.prepare(bytes, mismatch), "preparation rejects mismatched export signature");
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
    Module module;
    const auto prepared = module.prepare(bytes, GuestExports);
    expect(prepared.has_value(), "valid guest module prepares");
    if (prepared) {
        per_instance_state_and_callback_bounds(module);
        limits_traps_and_isolation(module);
    }
    return failures == 0 ? 0 : 1;
}
