#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "window/cloth/ClothSolver.hpp"

#if defined(__wasm_simd128__)
#include <wasm_simd128.h>
#elif defined(__SSE2__)
#include <xmmintrin.h>
#elif defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace hyprimate::cloth::hinge_angle {
    // Odd-power coefficients of the Taylor series of asin through x^11.
    inline constexpr float C3 = 1.0F / 6;
    inline constexpr float C5 = 3.0F / 40;
    inline constexpr float C7 = 5.0F / 112;
    inline constexpr float C9 = 35.0F / 1152;
    inline constexpr float C11 = 63.0F / 2816;
}  // namespace hyprimate::cloth::hinge_angle

namespace hyprimate::cloth::simd {
    // Four constraints at once, one per lane. Every operation is the lane-wise form of
    // the scalar expression it replaces in ClothSolver.cpp, with the same operand order,
    // so the WASM, native and scalar builds evaluate identical equations. Comparisons
    // produce all-ones/zero lane masks and are false when either operand is NaN, exactly
    // like the scalar comparisons they stand in for.
    struct Float4 {
      public:
        static Float4 splat(float value) noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_f32x4_splat(value);
#elif defined(__SSE2__)
            result.m_value = _mm_set1_ps(value);
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vdupq_n_f32(value);
#else
            result.m_value = {value, value, value, value};
#endif
            return result;
        }

        static Float4 lanes(float a, float b, float c, float d) noexcept {
            return load({a, b, c, d});
        }

        static Float4 load(const std::array<float, 4> &values) noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_v128_load(values.data());
#elif defined(__SSE2__)
            result.m_value = _mm_loadu_ps(values.data());
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vld1q_f32(values.data());
#else
            result.m_value = values;
#endif
            return result;
        }

        std::array<float, 4> store() const noexcept {
            std::array<float, 4> values;
#if defined(__wasm_simd128__)
            wasm_v128_store(values.data(), m_value);
#elif defined(__SSE2__)
            _mm_storeu_ps(values.data(), m_value);
#elif defined(__aarch64__) && defined(__ARM_NEON)
            vst1q_f32(values.data(), m_value);
#else
            values = m_value;
#endif
            return values;
        }

        // Bit i is set when lane i's sign bit is set, as in a compare mask.
        int mask() const noexcept {
            const auto values = store();
            int result = 0;
            for (std::size_t lane = 0; lane < 4; ++lane) {
                result |= static_cast<int>(std::bit_cast<std::uint32_t>(values[lane]) >> 31)
                          << lane;
            }
            return result;
        }

        Float4 operator+(Float4 other) const noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_f32x4_add(m_value, other.m_value);
#elif defined(__SSE2__)
            result.m_value = _mm_add_ps(m_value, other.m_value);
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vaddq_f32(m_value, other.m_value);
#else
            for (std::size_t lane = 0; lane < 4; ++lane) {
                result.m_value[lane] = m_value[lane] + other.m_value[lane];
            }
#endif
            return result;
        }

        Float4 operator-(Float4 other) const noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_f32x4_sub(m_value, other.m_value);
#elif defined(__SSE2__)
            result.m_value = _mm_sub_ps(m_value, other.m_value);
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vsubq_f32(m_value, other.m_value);
#else
            for (std::size_t lane = 0; lane < 4; ++lane) {
                result.m_value[lane] = m_value[lane] - other.m_value[lane];
            }
#endif
            return result;
        }

        Float4 operator*(Float4 other) const noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_f32x4_mul(m_value, other.m_value);
#elif defined(__SSE2__)
            result.m_value = _mm_mul_ps(m_value, other.m_value);
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vmulq_f32(m_value, other.m_value);
#else
            for (std::size_t lane = 0; lane < 4; ++lane) {
                result.m_value[lane] = m_value[lane] * other.m_value[lane];
            }
#endif
            return result;
        }

        Float4 operator/(Float4 other) const noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_f32x4_div(m_value, other.m_value);
#elif defined(__SSE2__)
            result.m_value = _mm_div_ps(m_value, other.m_value);
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vdivq_f32(m_value, other.m_value);
#else
            for (std::size_t lane = 0; lane < 4; ++lane) {
                result.m_value[lane] = m_value[lane] / other.m_value[lane];
            }
#endif
            return result;
        }

        // Negation flips only the sign bit, including for zero and NaN payloads.
        Float4 operator-() const noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_v128_xor(m_value, wasm_f32x4_splat(-0.0F));
#elif defined(__SSE2__)
            result.m_value = _mm_xor_ps(m_value, _mm_set1_ps(-0.0F));
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vreinterpretq_f32_u32(veorq_u32(
                vreinterpretq_u32_f32(m_value), vreinterpretq_u32_f32(vdupq_n_f32(-0.0F))));
#else
            for (std::size_t lane = 0; lane < 4; ++lane) {
                result.m_value[lane] = std::bit_cast<float>(
                    std::bit_cast<std::uint32_t>(m_value[lane]) ^ 0x8000'0000U);
            }
#endif
            return result;
        }

        // Bitwise or, used to combine compare masks.
        Float4 operator|(Float4 other) const noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_v128_or(m_value, other.m_value);
#elif defined(__SSE2__)
            result.m_value = _mm_or_ps(m_value, other.m_value);
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vreinterpretq_f32_u32(
                vorrq_u32(vreinterpretq_u32_f32(m_value), vreinterpretq_u32_f32(other.m_value)));
#else
            for (std::size_t lane = 0; lane < 4; ++lane) {
                result.m_value[lane] =
                    std::bit_cast<float>(std::bit_cast<std::uint32_t>(m_value[lane]) |
                                         std::bit_cast<std::uint32_t>(other.m_value[lane]));
            }
#endif
            return result;
        }

        static Float4 square_root(Float4 value) noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_f32x4_sqrt(value.m_value);
#elif defined(__SSE2__)
            result.m_value = _mm_sqrt_ps(value.m_value);
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vsqrtq_f32(value.m_value);
#else
            for (std::size_t lane = 0; lane < 4; ++lane) {
                result.m_value[lane] = std::sqrt(value.m_value[lane]);
            }
#endif
            return result;
        }

        // The operand with its sign bit cleared.
        static Float4 clear_sign(Float4 value) noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_v128_andnot(value.m_value, wasm_f32x4_splat(-0.0F));
#elif defined(__SSE2__)
            result.m_value = _mm_andnot_ps(_mm_set1_ps(-0.0F), value.m_value);
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vreinterpretq_f32_u32(vbicq_u32(
                vreinterpretq_u32_f32(value.m_value), vreinterpretq_u32_f32(vdupq_n_f32(-0.0F))));
#else
            for (std::size_t lane = 0; lane < 4; ++lane) {
                result.m_value[lane] = std::bit_cast<float>(
                    std::bit_cast<std::uint32_t>(value.m_value[lane]) & 0x7FFF'FFFFU);
            }
#endif
            return result;
        }

        static Float4 less_than(Float4 left, Float4 right) noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_f32x4_lt(left.m_value, right.m_value);
#elif defined(__SSE2__)
            result.m_value = _mm_cmplt_ps(left.m_value, right.m_value);
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vreinterpretq_f32_u32(vcltq_f32(left.m_value, right.m_value));
#else
            for (std::size_t lane = 0; lane < 4; ++lane) {
                result.m_value[lane] = std::bit_cast<float>(
                    left.m_value[lane] < right.m_value[lane] ? 0xFFFF'FFFFU : 0U);
            }
#endif
            return result;
        }

        static Float4 greater_than(Float4 left, Float4 right) noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_f32x4_gt(left.m_value, right.m_value);
#elif defined(__SSE2__)
            result.m_value = _mm_cmpgt_ps(left.m_value, right.m_value);
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vreinterpretq_f32_u32(vcgtq_f32(left.m_value, right.m_value));
#else
            for (std::size_t lane = 0; lane < 4; ++lane) {
                result.m_value[lane] = std::bit_cast<float>(
                    left.m_value[lane] > right.m_value[lane] ? 0xFFFF'FFFFU : 0U);
            }
#endif
            return result;
        }

        static Float4 greater_equal(Float4 left, Float4 right) noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_f32x4_ge(left.m_value, right.m_value);
#elif defined(__SSE2__)
            result.m_value = _mm_cmpge_ps(left.m_value, right.m_value);
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vreinterpretq_f32_u32(vcgeq_f32(left.m_value, right.m_value));
#else
            for (std::size_t lane = 0; lane < 4; ++lane) {
                result.m_value[lane] = std::bit_cast<float>(
                    left.m_value[lane] >= right.m_value[lane] ? 0xFFFF'FFFFU : 0U);
            }
#endif
            return result;
        }

        static Float4 equal_to(Float4 left, Float4 right) noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_f32x4_eq(left.m_value, right.m_value);
#elif defined(__SSE2__)
            result.m_value = _mm_cmpeq_ps(left.m_value, right.m_value);
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value = vreinterpretq_f32_u32(vceqq_f32(left.m_value, right.m_value));
#else
            for (std::size_t lane = 0; lane < 4; ++lane) {
                result.m_value[lane] = std::bit_cast<float>(
                    left.m_value[lane] == right.m_value[lane] ? 0xFFFF'FFFFU : 0U);
            }
#endif
            return result;
        }

        // Lane-wise (mask & yes) | (~mask & no), with mask a compare result.
        static Float4 select(Float4 mask, Float4 yes, Float4 no) noexcept {
            Float4 result;
#if defined(__wasm_simd128__)
            result.m_value = wasm_v128_bitselect(yes.m_value, no.m_value, mask.m_value);
#elif defined(__SSE2__)
            result.m_value = _mm_or_ps(
                _mm_and_ps(mask.m_value, yes.m_value), _mm_andnot_ps(mask.m_value, no.m_value));
#elif defined(__aarch64__) && defined(__ARM_NEON)
            result.m_value =
                vbslq_f32(vreinterpretq_u32_f32(mask.m_value), yes.m_value, no.m_value);
#else
            for (std::size_t lane = 0; lane < 4; ++lane) {
                const auto mask_bits = std::bit_cast<std::uint32_t>(mask.m_value[lane]);
                result.m_value[lane] = std::bit_cast<float>(
                    (mask_bits & std::bit_cast<std::uint32_t>(yes.m_value[lane])) |
                    (~mask_bits & std::bit_cast<std::uint32_t>(no.m_value[lane])));
            }
#endif
            return result;
        }

      private:
#if defined(__wasm_simd128__)
        v128_t m_value;
#elif defined(__SSE2__)
        __m128 m_value;
#elif defined(__aarch64__) && defined(__ARM_NEON)
        float32x4_t m_value;
#else
        std::array<float, 4> m_value;
#endif
    };

    namespace detail {
        struct Vec3 {
            Float4 x, y, z;
        };

        inline Vec3 operator+(Vec3 a, Vec3 b) noexcept {
            return {a.x + b.x, a.y + b.y, a.z + b.z};
        }

        inline Vec3 operator-(Vec3 a, Vec3 b) noexcept {
            return {a.x - b.x, a.y - b.y, a.z - b.z};
        }

        inline Vec3 operator*(Vec3 a, Float4 b) noexcept {
            return {a.x * b, a.y * b, a.z * b};
        }

        inline Vec3 operator/(Vec3 a, Float4 b) noexcept {
            return {a.x / b, a.y / b, a.z / b};
        }

        inline Float4 dot(Vec3 a, Vec3 b) noexcept {
            return (a.x * b.x + a.y * b.y) + a.z * b.z;
        }

        inline Vec3 cross(Vec3 a, Vec3 b) noexcept {
            return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
        }

        template <typename Constraint>
        inline Vec3 gather_positions(std::span<Point> positions,
            std::span<const Constraint, 4> constraints,
            std::size_t vertex) noexcept {
            const Point &a = positions[constraints[0].vertices[vertex]];
            const Point &b = positions[constraints[1].vertices[vertex]];
            const Point &c = positions[constraints[2].vertices[vertex]];
            const Point &d = positions[constraints[3].vertices[vertex]];
            return {Float4::lanes(a.x, b.x, c.x, d.x),
                Float4::lanes(a.y, b.y, c.y, d.y),
                Float4::lanes(a.z, b.z, c.z, d.z)};
        }

        template <typename Constraint>
        inline Float4 gather_masses(std::span<const float> masses,
            std::span<const Constraint, 4> constraints,
            std::size_t vertex) noexcept {
            return Float4::lanes(masses[constraints[0].vertices[vertex]],
                masses[constraints[1].vertices[vertex]],
                masses[constraints[2].vertices[vertex]],
                masses[constraints[3].vertices[vertex]]);
        }

        template <typename Constraint>
        inline void scatter_positions(std::span<Point> positions,
            std::span<const Constraint, 4> constraints,
            std::size_t vertex,
            Vec3 value,
            int active) noexcept {
            const auto x = value.x.store();
            const auto y = value.y.store();
            const auto z = value.z.store();
            for (std::size_t lane = 0; lane < 4; ++lane) {
                if ((active & (1 << lane)) != 0) {
                    positions[constraints[lane].vertices[vertex]] = {x[lane], y[lane], z[lane]};
                }
            }
        }
    }  // namespace detail

    // All four hinges must have disjoint vertices, including within each hinge.
    template <typename Hinge>
    inline void solve_hinges4(std::span<Point> positions,
        std::span<const float> inverse_masses,
        std::span<const Hinge, 4> hinges,
        float bend_alpha,
        float pi) noexcept {
        using namespace detail;
        const Float4 zero = Float4::splat(0.0F);
        const Float4 one = Float4::splat(1.0F);
        const Vec3 low = gather_positions(positions, hinges, 0);
        const Vec3 high = gather_positions(positions, hinges, 1);
        const Vec3 left = gather_positions(positions, hinges, 2);
        const Vec3 right = gather_positions(positions, hinges, 3);
        const Vec3 edge = high - low;
        const Vec3 left_tip = left - high;
        const Vec3 right_tip = right - high;
        Vec3 left_normal = cross(left - low, left_tip);
        Vec3 right_normal = cross(right_tip, right - low);
        const Float4 left_area = dot(left_normal, left_normal);
        const Float4 right_area = dot(right_normal, right_normal);
        const Float4 area_product = left_area * right_area;
        const Float4 length = Float4::square_root(dot(edge, edge));
        const Float4 invalid = Float4::less_than(length, Float4::splat(1e-6F)) |
                               Float4::less_than(area_product, Float4::splat(1e-24F));
        if (invalid.mask() == 15) {
            return;
        }

        const Float4 cosine = dot(left_normal, right_normal) /
                              Float4::square_root(Float4::select(invalid, one, area_product));
        // std::min(abs(cosine), 1) in the scalar solver is 1 < a ? 1 : a, so a NaN
        // cosine stays NaN rather than taking a hardware minimum's other operand.
        const Float4 cleared = Float4::clear_sign(cosine);
        const Float4 abs_cosine = Float4::select(Float4::less_than(one, cleared), one, cleared);
        using namespace hinge_angle;
        const Float4 s = (one - abs_cosine) * Float4::splat(.5F);
        Float4 series = Float4::splat(C11);
        series = Float4::splat(C9) + s * series;
        series = Float4::splat(C7) + s * series;
        series = Float4::splat(C5) + s * series;
        series = Float4::splat(C3) + s * series;
        series = one + s * series;
        const Float4 magnitude = (Float4::splat(2.0F) * Float4::square_root(s)) * series;
        const Float4 sign =
            Float4::select(Float4::less_than(dot(cross(right_normal, left_normal), edge), zero),
                Float4::splat(-1.0F),
                one);
        const Float4 angle =
            sign * Float4::select(
                       Float4::less_than(cosine, zero), Float4::splat(pi) - magnitude, magnitude);
        Float4 bend = angle - Float4::lanes(hinges[0].restAngle,
                                  hinges[1].restAngle,
                                  hinges[2].restAngle,
                                  hinges[3].restAngle);
        const Float4 two_pi = Float4::splat(2 * pi);
        const Float4 above = Float4::greater_than(bend, Float4::splat(pi));
        const Float4 below = Float4::less_than(bend, Float4::splat(-pi));
        bend = Float4::select(above, bend - two_pi, Float4::select(below, bend + two_pi, bend));
        const Float4 inactive = invalid | Float4::equal_to(bend, zero);
        const int active = (~inactive.mask()) & 15;
        if (active == 0) {
            return;
        }

        left_normal = left_normal / Float4::select(inactive, one, left_area);
        right_normal = right_normal / Float4::select(inactive, one, right_area);
        const Vec3 left_grad = left_normal * length;
        const Vec3 right_grad = right_normal * length;
        const Vec3 low_grad =
            (left_normal * dot(left_tip, edge) + right_normal * dot(right_tip, edge)) /
            Float4::select(inactive, one, length);
        const Vec3 high_grad = Vec3{zero, zero, zero} - low_grad - left_grad - right_grad;
        const Float4 inv_low = gather_masses(inverse_masses, hinges, 0);
        const Float4 inv_high = gather_masses(inverse_masses, hinges, 1);
        const Float4 inv_left = gather_masses(inverse_masses, hinges, 2);
        const Float4 inv_right = gather_masses(inverse_masses, hinges, 3);
        // Keep the scalar XPBD denominator's left-to-right reduction in each lane.
        Float4 denominator = inv_low * dot(low_grad, low_grad);
        denominator = denominator + inv_high * dot(high_grad, high_grad);
        denominator = denominator + inv_left * dot(left_grad, left_grad);
        denominator = denominator + inv_right * dot(right_grad, right_grad);
        denominator = denominator + Float4::splat(bend_alpha);
        const Float4 scale = -bend / Float4::select(inactive, one, denominator);
        scatter_positions(positions, hinges, 0, low + low_grad * (scale * inv_low), active);
        scatter_positions(positions, hinges, 1, high + high_grad * (scale * inv_high), active);
        scatter_positions(positions, hinges, 2, left + left_grad * (scale * inv_left), active);
        scatter_positions(positions, hinges, 3, right + right_grad * (scale * inv_right), active);
    }

    // All four edges must have disjoint vertices, including within each edge.
    template <typename Edge>
    inline void solve_edges4(std::span<Point> positions,
        std::span<const float> inverse_masses,
        std::span<const Edge, 4> edges,
        float edge_alpha) noexcept {
        using namespace detail;
        const Vec3 low = gather_positions(positions, edges, 0);
        const Vec3 high = gather_positions(positions, edges, 1);
        const Vec3 delta = high - low;
        const Float4 length = Float4::square_root(dot(delta, delta));
        const Float4 inv_low = gather_masses(inverse_masses, edges, 0);
        const Float4 inv_high = gather_masses(inverse_masses, edges, 1);
        const Float4 denominator = length * ((inv_low + inv_high) + Float4::splat(edge_alpha));
        const Float4 active_mask = Float4::greater_equal(denominator, Float4::splat(1e-12F));
        const int active = active_mask.mask();
        if (active == 0) {
            return;
        }

        const Float4 rest_length = Float4::lanes(
            edges[0].restLength, edges[1].restLength, edges[2].restLength, edges[3].restLength);
        // The original division runs in every lane; scatter writes only active lanes.
        const Vec3 correction = (delta * (length - rest_length)) / denominator;
        scatter_positions(positions, edges, 0, low + correction * inv_low, active);
        scatter_positions(positions, edges, 1, high - (correction * inv_high), active);
    }
}  // namespace hyprimate::cloth::simd
