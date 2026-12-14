#pragma once

// Shared by the benchmark and the test-only compositor adapter. Inputs and
// outputs are distinct, correctly sized, x-fastest arrays; no GL state is used.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>

namespace hyprimate::compute::fixture {
    struct Vec2 {
        float x, y;
    };
    static_assert(sizeof(Vec2) == 2 * sizeof(float));

    inline std::uint32_t hash(std::uint32_t v) noexcept {
        v ^= v >> 16U;
        v *= 0x7feb352dU;
        v ^= v >> 15U;
        v *= 0x846ca68bU;
        return v ^ (v >> 16U);
    }
    inline float random(std::uint32_t v) noexcept {
        return static_cast<float>(hash(v) >> 8U) * (1.0F / 16777216.0F);
    }
    inline void seed_stencil(std::span<float> field, unsigned width, unsigned height) {
        std::fill(field.begin(), field.end(), 0.0F);
        field[width / 3U + width * (height / 4U)] += 1.0F;
        field[2U * width / 3U + width * (3U * height / 4U)] += 0.6F;
    }
    inline void step_stencil(std::span<const float> previous,
        std::span<float> output,
        unsigned width,
        unsigned height,
        float diffusion) {
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                const auto i = static_cast<std::size_t>(y) * width + x;
                const float c = previous[i];
                const float left = x ? previous[i - 1] : 0.0F;
                const float right = x + 1 < width ? previous[i + 1] : 0.0F;
                const float down = y ? previous[i - width] : 0.0F;
                const float up = y + 1 < height ? previous[i + width] : 0.0F;
                output[i] = c + diffusion * (left + right + down + up - 4.0F * c);
            }
        }
    }
    inline void seed_particles(
        std::span<Vec2> positions, std::span<Vec2> velocities, float seed_x) {
        const auto seed = static_cast<std::uint32_t>(seed_x * 16777216.0F);
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const auto k = static_cast<std::uint32_t>(i) ^ seed;
            positions[i] = {random(k), random(k ^ 0x9e3779b9U)};
            velocities[i] = {
                (random(k ^ 0x85ebca6bU) - 0.5F) * 0.2F, (random(k ^ 0xc2b2ae35U) - 0.5F) * 0.2F};
        }
    }
    inline void step_particles(std::span<const Vec2> positions,
        std::span<const Vec2> velocities,
        std::span<Vec2> next_positions,
        std::span<Vec2> next_velocities,
        float acceleration,
        float delta) {
        const float dt = std::clamp(delta, 0.0F, 0.05F);
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const auto p = positions[i], v = velocities[i];
            const Vec2 next{std::clamp(v.x + (0.38F - p.x) * acceleration * dt, -0.45F, 0.45F),
                std::clamp(v.y + (0.61F - p.y) * acceleration * dt, -0.45F, 0.45F)};
            const float x = p.x + next.x * dt, y = p.y + next.y * dt;
            next_positions[i] = {x - std::floor(x), y - std::floor(y)};
            next_velocities[i] = next;
        }
    }
}  // namespace hyprimate::compute::fixture
