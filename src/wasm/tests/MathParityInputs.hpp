#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

// Inputs shared by the native oracle and the WASI guest. Both sides evaluate the
// same vendored musl routines and must produce bit-identical results, so every
// special class (NaN sign/payload, signed infinities and zeros, subnormals,
// normal extremes) is fed to every function.
namespace math_parity {
    constexpr double from_bits(std::uint64_t bits) {
        return std::bit_cast<double>(bits);
    }

    inline constexpr double QNAN_POS = from_bits(0x7FF8000000000000ULL);
    inline constexpr double QNAN_NEG = from_bits(0xFFF8000000000000ULL);
    inline constexpr double QNAN_PAYLOAD = from_bits(0x7FF8000000000001ULL);
    inline constexpr double QNAN_NEG_PAYLOAD = from_bits(0xFFF80000DEADBEEFULL);
    inline constexpr double POS_INF = from_bits(0x7FF0000000000000ULL);
    inline constexpr double NEG_INF = from_bits(0xFFF0000000000000ULL);
    inline constexpr double NEG_ZERO = from_bits(0x8000000000000000ULL);
    inline constexpr double MIN_SUBNORMAL = from_bits(0x0000000000000001ULL);
    inline constexpr double MAX_SUBNORMAL = from_bits(0x000FFFFFFFFFFFFFULL);
    inline constexpr double MIN_NORMAL = from_bits(0x0010000000000000ULL);
    inline constexpr double MAX_NORMAL = from_bits(0x7FEFFFFFFFFFFFFFULL);

    // Appended to every unary input list.
    inline constexpr std::array SPECIALS = {QNAN_POS,
        QNAN_NEG,
        QNAN_PAYLOAD,
        QNAN_NEG_PAYLOAD,
        POS_INF,
        NEG_INF,
        0.0,
        NEG_ZERO,
        MIN_SUBNORMAL,
        -MIN_SUBNORMAL,
        MAX_SUBNORMAL,
        -MAX_SUBNORMAL,
        MIN_NORMAL,
        -MIN_NORMAL,
        MAX_NORMAL,
        -MAX_NORMAL};

    // Crossed with itself and appended to every binary input list.
    inline constexpr std::array PAIR_SPECIALS = {QNAN_POS,
        QNAN_NEG_PAYLOAD,
        POS_INF,
        NEG_INF,
        0.0,
        NEG_ZERO,
        MIN_SUBNORMAL,
        -MAX_SUBNORMAL,
        MAX_NORMAL,
        -1.5};

    template <std::size_t N>
    constexpr auto with_specials(const std::array<double, N> &regular) {
        std::array<double, N + SPECIALS.size()> out{};
        std::size_t i = 0;
        for (const double x : regular) out[i++] = x;
        for (const double x : SPECIALS) out[i++] = x;
        return out;
    }

    template <std::size_t N>
    constexpr auto with_special_pairs(const std::array<std::array<double, 2>, N> &regular) {
        std::array<std::array<double, 2>, N + PAIR_SPECIALS.size() * PAIR_SPECIALS.size()> out{};
        std::size_t i = 0;
        for (const auto &pair : regular) out[i++] = pair;
        for (const double a : PAIR_SPECIALS) {
            for (const double b : PAIR_SPECIALS) out[i++] = {a, b};
        }
        return out;
    }

    // sin and cos: small-argument thresholds, multiples of pi/2, the medium
    // __rem_pio2 path, and __rem_pio2_large arguments including the classic
    // worst case for argument reduction (0x1.6ac5b262ca1ffp+849).
    inline constexpr auto TRIG_INPUTS = with_specials(std::array{0x1p-1022,
        1.0e-300,
        0x1p-27,
        0x1p-26,
        -0.5,
        0.5,
        1.0,
        -1.0,
        0.78539816339744830962,
        1.5707963267948966,
        -1.5707963267948966,
        3.141592653589793,
        4.71238898038469,
        6.283185307179586,
        7.853981633974483,
        100.0,
        -1000.0,
        314159.2653589793,
        1647099.3291628,
        1.0e9,
        3.0e9,
        1.0e16,
        1.0e22,
        -1.0e22,
        0x1.6ac5b262ca1ffp+849,
        1.0e300,
        -1.0e300});

    // asin: domain edges, polynomial/sqrt split points and out-of-domain inputs.
    inline constexpr auto ASIN_INPUTS = with_specials(std::array{-1.0,
        1.0,
        0.5,
        -0.5,
        0x1p-26,
        1.0e-300,
        0.25,
        0.9749999999999999,
        0.975,
        -0.975,
        1.0 - 0x1p-53,
        -1.0 + 0x1p-53,
        1.0000000000000002,
        -1.0000000000000002,
        2.0,
        -1.5});

    // exp: overflow/underflow/subnormal result boundaries and table-reduction points.
    inline constexpr auto EXP_INPUTS = with_specials(std::array{709.782712893384,
        709.7827128933841,
        710.0,
        -708.3964185322641,
        -708.4,
        -745.1332191019411,
        -745.1332191019412,
        -746.0,
        -1080.0,
        1024.0,
        700.0,
        100.5,
        1.0,
        -1.0,
        0.5,
        0.125,
        0x1p-54,
        -0x1p-54,
        1.0e-300,
        -1.0e-8});

    // expm1: tiny-argument shortcut, ln2/2 and 3ln2/2 reduction splits, the
    // 56*ln2 saturation threshold, and the exp overflow boundary.
    inline constexpr auto EXPM1_INPUTS = with_specials(std::array{1.0e-300,
        0x1p-54,
        -0x1p-54,
        1.0e-8,
        -1.0e-8,
        0.125,
        -0.125,
        0.34657359027997264,
        1.0397207708399179,
        1.0,
        -1.0,
        38.8,
        38.9,
        -38.9,
        -40.0,
        700.0,
        -700.0,
        709.782712893384,
        709.7827128933841,
        710.0});

    // atan2 (y, x): quadrant boundaries, magnitude extremes and the |y/x| ratio
    // splits; the special cross product covers every signed zero/inf/NaN pairing.
    inline constexpr auto ATAN2_INPUTS =
        with_special_pairs(std::array<std::array<double, 2>, 14>{{{0.0, 1.0},
            {-0.0, -1.0},
            {1.0, -1.0},
            {-3.0, 4.0},
            {-0.5, -0.25},
            {1.0e-300, 1.0e300},
            {1.0e300, 1.0e-300},
            {1.0, 0x1p-60},
            {0x1p-60, -1.0},
            {2.4375, 1.0},
            {0.4375, 1.0},
            {-1.0e308, -1.0e-308},
            {MIN_SUBNORMAL, MIN_SUBNORMAL},
            {3.0, 3.0}}});

    // hypot (x, y): scaling paths for huge, tiny and subnormal operands.
    inline constexpr auto HYPOT_INPUTS =
        with_special_pairs(std::array<std::array<double, 2>, 14>{{{3.0, 4.0},
            {-3.0, -4.0},
            {1.0e300, 1.0e-300},
            {1.0e-300, 1.0e-300},
            {1.0e308, 1.0e308},
            {1.0e154, 1.0e154},
            {3.0e-160, 4.0e-160},
            {1.0, 1.0e-17},
            {0x1p-1022, 0x1p-1074},
            {MIN_NORMAL, MIN_NORMAL},
            {MAX_NORMAL, MAX_NORMAL},
            {MAX_SUBNORMAL, MAX_SUBNORMAL},
            {0x1p700, 0x1p-700},
            {1.0, 0x1p-30}}});

    // pow (x, y): integer/non-integer exponents of negative bases, signed zero
    // bases, overflow/underflow/subnormal results and near-one bases.
    inline constexpr auto POW_INPUTS =
        with_special_pairs(std::array<std::array<double, 2>, 26>{{{2.0, 10.0},
            {2.0, -3.0},
            {0.5, 0.5},
            {1.25, 2.5},
            {10.0, 0.1},
            {-2.0, 3.0},
            {-2.0, 3.5},
            {-1.0, 2.0},
            {-1.0, 3.0},
            {-8.0, 1.0 / 3.0},
            {-0.0, -3.0},
            {-0.0, 3.0},
            {-0.0, -2.0},
            {0.0, -2.0},
            {1.0, POS_INF},
            {-1.0, NEG_INF},
            {1.0, QNAN_POS},
            {QNAN_POS, 0.0},
            {2.0, 1024.0},
            {2.0, -1075.0},
            {2.0, -1074.0},
            {10.0, 308.0},
            {10.0, -320.0},
            {1.0000001, 1.0e9},
            {0.9999999, 1.0e10},
            {MIN_SUBNORMAL, 0.5}}});

    // sin and cos each consume TrigInputs.
    inline constexpr std::size_t RESULT_COUNT =
        2 * TRIG_INPUTS.size() + ASIN_INPUTS.size() + EXP_INPUTS.size() + EXPM1_INPUTS.size() +
        ATAN2_INPUTS.size() + HYPOT_INPUTS.size() + POW_INPUTS.size();
}  // namespace math_parity
