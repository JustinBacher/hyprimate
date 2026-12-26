#include <bit>
#include <cstdint>

#include "MathParityInputs.hpp"
#include "hyprimate_wasm_v1.h"
#include "wasm/hm_math.h"

namespace {
    // One set_parameters batch is a single host call; a call per result would
    // exceed the runtime's per-tick host call budget.
    HyprimateParameterV1 results[math_parity::RESULT_COUNT];
    std::uint32_t count = 0;

    void record(double value) noexcept {
        if (count >= math_parity::RESULT_COUNT) return;
        auto &parameter = results[count++];
        parameter.type = HyprimateVeC4;
        const auto bits = std::bit_cast<std::uint64_t>(value);
        parameter.words[0] = static_cast<std::uint32_t>(bits);
        parameter.words[1] = static_cast<std::uint32_t>(bits >> 32);
    }
}  // namespace

HYPRIMATE_ENTRY("run") std::int32_t math_parity_run() noexcept {
    count = 0;
    for (double x : math_parity::TRIG_INPUTS) record(hm_sin(x));
    for (double x : math_parity::TRIG_INPUTS) record(hm_cos(x));
    for (double x : math_parity::EXP_INPUTS) record(hm_exp(x));
    for (double x : math_parity::EXPM1_INPUTS) record(hm_expm1(x));
    for (const auto &pair : math_parity::ATAN2_INPUTS) record(hm_atan2(pair[0], pair[1]));
    for (const auto &pair : math_parity::HYPOT_INPUTS) record(hm_hypot(pair[0], pair[1]));
    for (const auto &pair : math_parity::POW_INPUTS) record(hm_pow(pair[0], pair[1]));
    for (double x : math_parity::ASIN_INPUTS) record(hm_asin(x));
    if (count != math_parity::RESULT_COUNT) return 1;
    return hyprimate_set_parameters(0, results, count) == 0 ? 0 : 1;
}
