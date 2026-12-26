#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <span>
#include <string_view>
#include <vector>

#include "MathParityInputs.hpp"
#include "hyprimate_wasm_v1.h"
#include "wasm/WasmRuntime.hpp"
#include "wasm/hm_math.h"

namespace {
    using namespace hyprimate::wasm;
    struct Captured {
        bool valid = false;
        std::size_t count = 0;
        std::vector<std::uint64_t> values;
    };

    std::int32_t capture(
        void *context, Operation operation, std::uint32_t slot, std::span<std::byte> bytes) {
        auto &cap = *static_cast<Captured *>(context);
        if (operation != Operation::SetParameter) return 0;
        if (bytes.size() != sizeof(HyprimateParameterV1)) return 0;
        const auto *param = reinterpret_cast<const HyprimateParameterV1 *>(bytes.data());
        if (param->type != HyprimateVeC4) return 0;
        const std::uint64_t bits = (static_cast<std::uint64_t>(param->words[1]) << 32) |
                                   static_cast<std::uint64_t>(param->words[0]);
        if (cap.values.size() <= slot) cap.values.resize(slot + 1);
        cap.values[slot] = bits;
        cap.count = std::max<std::size_t>(cap.count, std::size_t{slot} + 1);
        cap.valid = true;
        return 0;
    }

    std::array<std::uint64_t, math_parity::RESULT_COUNT> expected_results() {
        std::array<std::uint64_t, math_parity::RESULT_COUNT> result{};
        std::size_t idx = 0;
        const auto append = [&](double v) { result[idx++] = std::bit_cast<std::uint64_t>(v); };

        for (const double x : math_parity::TRIG_INPUTS) append(hm_sin(x));
        for (const double x : math_parity::TRIG_INPUTS) append(hm_cos(x));
        for (const double x : math_parity::EXP_INPUTS) append(hm_exp(x));
        for (const double x : math_parity::EXPM1_INPUTS) append(hm_expm1(x));
        for (const auto &pair : math_parity::ATAN2_INPUTS) append(hm_atan2(pair[0], pair[1]));
        for (const auto &pair : math_parity::HYPOT_INPUTS) append(hm_hypot(pair[0], pair[1]));
        for (const auto &pair : math_parity::POW_INPUTS) append(hm_pow(pair[0], pair[1]));
        for (const double x : math_parity::ASIN_INPUTS) append(hm_asin(x));

        return result;
    }

    std::vector<std::byte> load(const char *path) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) return {};
        std::vector<std::byte> bytes(static_cast<std::size_t>(file.tellg()));
        file.seekg(0);
        if (!file.read(
                reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
            return {};
        return bytes;
    }

}  // namespace

int main(int argc, char *const *argv) {
    if (argc != 2) {
        std::cerr << "usage: shader-wasm-math-parity guest.wasm\n";
        return 2;
    }
    const auto bytes = load(argv[1]);
    if (bytes.empty()) {
        std::cerr << "failed to read " << argv[1] << '\n';
        return 1;
    }
    constexpr std::array<std::string_view, 1> exports{"run"};
    hyprimate::wasm::Module module;
    auto prepared = module.prepare(bytes, exports, hyprimate::wasm::ImportProfile::Legacy);
    if (!prepared) {
        std::cerr << "module prepare failed: " << prepared.error() << '\n';
        return 1;
    }
    hyprimate::wasm::Instance instance;
    auto initialized = instance.initialize(module);
    if (!initialized) {
        std::cerr << "instance initialize failed: " << initialized.error() << '\n';
        return 1;
    }
    auto tick = instance.begin_tick();
    if (!tick) {
        std::cerr << "tick begin failed: " << tick.error() << '\n';
        return 1;
    }
    Captured captured;
    auto ran = instance.run(0, capture, &captured);
    if (!ran) {
        std::cerr << "run failed: " << ran.error() << '\n';
        return 1;
    }
    if (!captured.valid || captured.count != captured.values.size()) {
        std::cerr << "incomplete capture\n";
        return 1;
    }
    const auto expected = expected_results();
    bool failed = false;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (i >= captured.values.size()) {
            std::cerr << "missing result at index " << i << '\n';
            failed = true;
            break;
        }
        if (expected[i] != captured.values[i]) {
            std::cerr << "mismatch at index " << i << ": expected 0x" << std::hex << expected[i]
                      << std::dec << ", got 0x" << std::hex << captured.values[i] << std::dec
                      << '\n';
            failed = true;
        }
    }
    if (failed) return 1;
    return 0;
}
