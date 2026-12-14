#pragma once

#include <cmath>
#include <cstddef>
#include <span>

#include "shared/Core.hpp"

#ifdef __wasi__
#include "hyprimate_math_v1.h"
#endif

namespace hyprimate::paper::math {
#ifdef __wasi__
    inline double sin(double x) {
        return hyprimate_math_sin(x);
    }
    inline double cos(double x) {
        return hyprimate_math_cos(x);
    }
    inline double exp(double x) {
        return hyprimate_math_exp(x);
    }
    inline double expm1(double x) {
        return hyprimate_math_expm1(x);
    }
    inline double pow(double x, double y) {
        return hyprimate_math_pow(x, y);
    }
    inline double atan2(double y, double x) {
        return hyprimate_math_atan2(y, x);
    }
    inline double hypot(double x, double y) {
        return hyprimate_math_hypot(x, y);
    }
#else
    inline double sin(double x) {
        return std::sin(x);
    }
    inline double cos(double x) {
        return std::cos(x);
    }
    inline double exp(double x) {
        return std::exp(x);
    }
    inline double atan2(double y, double x) {
        return std::atan2(y, x);
    }
    inline double expm1(double x) {
        return std::expm1(x);
    }
    inline double pow(double x, double y) {
        return std::pow(x, y);
    }
    inline double hypot(double x, double y) {
        return std::hypot(x, y);
    }
#endif

    // Batch atan2 for interleaved (y, x) pairs: packed[2*i] is y and
    // packed[2*i+1] is x for each output[i].
    //
    // Caller precondition: output.size() == packed.size() / 2.
    // The packed and output buffers must be disjoint; the host rejects
    // overlap between them.
    //
    // The host evaluates the same scalar op per element (WasmRuntime
    // evaluate_math), so results are bit-identical to repeated
    // math::atan2; chunking only bounds the import call.
    inline void atan2_batch(std::span<const double> packed, std::span<double> output) {
#ifdef __wasi__
        std::size_t done = 0;
        while (done < output.size()) {
            std::size_t chunk = output.size() - done;
            if (chunk > static_cast<std::size_t>(HYPRIMATE_MATH_BATCH_MAX)) {
                chunk = static_cast<std::size_t>(HYPRIMATE_MATH_BATCH_MAX);
            }
            hyprimate_math_batch(
                HYPRIMATE_MATH_ATAN2, packed.data() + 2 * done, output.data() + done, chunk);
            done += chunk;
        }
#else
        for (std::size_t i = 0; i < output.size(); ++i) {
            output[i] = std::atan2(packed[2 * i], packed[2 * i + 1]);
        }
#endif
    }

    inline double hypot(double x, double y, double z) {
        // Match the scaled three-dimensional norm on both targets without
        // crossing the guest/host boundary for every constraint evaluation.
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
