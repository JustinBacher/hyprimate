#pragma once

#include <cmath>
#include <cstddef>
#include <span>

#include "shared/Core.hpp"
#include "wasm/hm_math.h"

namespace hyprimate::paper::math {
    inline double sin(double x) {
        return hm_sin(x);
    }
    inline double cos(double x) {
        return hm_cos(x);
    }
    inline double asin(double x) {
        return hm_asin(x);
    }
    inline double exp(double x) {
        return hm_exp(x);
    }
    inline double expm1(double x) {
        return hm_expm1(x);
    }
    inline double pow(double x, double y) {
        return hm_pow(x, y);
    }
    inline double atan2(double y, double x) {
        return hm_atan2(y, x);
    }
    inline double hypot(double x, double y) {
        return hm_hypot(x, y);
    }

    // Batch atan2 for interleaved (y, x) pairs: packed[2*i] is y and
    // packed[2*i+1] is x for each output[i].
    //
    // Caller precondition: output.size() == packed.size() / 2.
    // The packed and output buffers must be disjoint.
    inline void atan2_batch(std::span<const double> packed, std::span<double> output) {
        for (std::size_t i = 0; i < output.size(); ++i) {
            output[i] = atan2(packed[2 * i], packed[2 * i + 1]);
        }
    }

    inline double hypot(double x, double y, double z) {
        // Match the scaled three-dimensional norm on both targets without
        // requiring a separate musl hypot3 operation.
        x = std::abs(x);
        y = std::abs(y);
        z = std::abs(z);
        const double scale = x < y ? (y < z ? z : y) : (x < z ? z : x);
        if (scale == 0) return 0;
        return scale * std::sqrt((x / scale) * (x / scale) + (y / scale) * (y / scale) +
                                 (z / scale) * (z / scale));
    }

    // Vector lengths go through the scalar overloads above (not hyprimate::vec_length) so
    // the guest/host scaling behaviour of the three-argument hypot is preserved.
    inline double length(Vec2 value) noexcept {
        return hypot(value.x, value.y);
    }
    inline double length(Vec3 value) noexcept {
        return hypot(value.x, value.y, value.z);
    }
}  // namespace hyprimate::paper::math
