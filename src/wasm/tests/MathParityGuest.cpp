#include <bit>
#include <cstdint>

#include "MathParityInputs.hpp"
#include "hm_math.h"
#include "hyprimate_wasm_v1.h"

namespace {
    // One set_parameters batch is a single host call; a call per result would
    // exceed the runtime's per-tick host call budget.
    HyprimateParameterV1 results[math_parity::ResultCount];
    std::uint32_t count = 0;

    void record(double value) noexcept {
        if (count >= math_parity::ResultCount) return;
        auto &parameter = results[count++];
        parameter.type = HYPRIMATE_VEC4;
        const auto bits = std::bit_cast<std::uint64_t>(value);
        parameter.words[0] = static_cast<std::uint32_t>(bits);
        parameter.words[1] = static_cast<std::uint32_t>(bits >> 32);
    }
}  // namespace

HYPRIMATE_ENTRY("run") std::int32_t math_parity_run() noexcept {
    count = 0;
    for (double x : math_parity::TrigInputs) record(hm_sin(x));
    for (double x : math_parity::TrigInputs) record(hm_cos(x));
    for (double x : math_parity::ExpInputs) record(hm_exp(x));
    for (double x : math_parity::Expm1Inputs) record(hm_expm1(x));
    for (const auto &pair : math_parity::Atan2Inputs) record(hm_atan2(pair[0], pair[1]));
    for (const auto &pair : math_parity::HypotInputs) record(hm_hypot(pair[0], pair[1]));
    for (const auto &pair : math_parity::PowInputs) record(hm_pow(pair[0], pair[1]));
    for (double x : math_parity::AsinInputs) record(hm_asin(x));
    if (count != math_parity::ResultCount) return 1;
    return hyprimate_set_parameters(0, results, count) == 0 ? 0 : 1;
}
