#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "window/cloth/ClothSolver.hpp"
#include "window/shared/SheetFrame.hpp"

// Thread-free definitions shared by the native recorder/worker and the guest-side movement step.
namespace hyprimate {
    struct ClothParams {
        double duration = 1.0, flutter = 0.5, shading = 0.7, variation = 0.5, shine = 0.0;
        bool operator==(const ClothParams &) const = default;
    };
    struct ClothMovementParams {
        double strength = 0.65, flutter = 0.5, shading = 0.7, variation = 0.5, shine = 0.0,
               springiness = 0.0, gravity = 1.0;
        bool operator==(const ClothMovementParams &) const = default;
    };
}  // namespace hyprimate

namespace hyprimate::cloth_detail {
    inline constexpr int GRID = SHEET_CELLS + 1;
    inline constexpr double STEP_SECONDS = 1.0 / 120.0;
    // Simulated transition lengths at a 1.0 s cloth duration (playback rate = length / duration).
    inline constexpr double OPEN_LENGTH = 1.0;
    inline constexpr double CLOSE_LENGTH = 0.9;
    inline constexpr double GRAVITY = 9.81;
    inline constexpr double FALLBACK_LENGTH = 0.18;
    inline constexpr float CLOTH_INV_MASS = 4.0F;

    enum class TerminalReason : std::uint8_t {
        Running,
        Completed,
        Cancelled,
        QueueOverflow,
        SolverFailure,
        RecordingFailure,
        RecordingAllocationFailure,
    };

    inline Vec3 add(Vec3 left, Vec3 right) noexcept {
        return {.x = left.x + right.x, .y = left.y + right.y, .z = left.z + right.z};
    }
    inline Vec3 mul(Vec3 vector, double factor) noexcept {
        return {.x = vector.x * factor, .y = vector.y * factor, .z = vector.z * factor};
    }
    inline Vec3 sub(Vec3 left, Vec3 right) noexcept {
        return add(left, mul(right, -1));
    }
    inline Vec3 lerp(Vec3 start, Vec3 end, double fraction) noexcept {
        return add(mul(start, 1 - fraction), mul(end, fraction));
    }
    // Built once with the exact original expressions. Callers needing ownership copy from the
    // returned reference; read-only callers should not.
    inline const SheetGrid &rest_grid() noexcept {
        static const SheetGrid CACHED = [] {
            SheetGrid out{};
            auto *vertex = out.data();
            for (int j = 0; j < GRID; ++j) {
                for (int i = 0; i < GRID; ++i) {
                    *vertex = {
                        .x = (static_cast<double>(i) / SHEET_CELLS) - 0.5,
                        .y = -static_cast<double>(j) / SHEET_CELLS,
                        .z = 0,
                    };
                    ++vertex;
                }
            }
            return out;
        }();
        return CACHED;
    }

    inline cloth::Point to_point(Vec3 point) noexcept {
        return {
            static_cast<float>(point.x), static_cast<float>(point.y), static_cast<float>(point.z)};
    }
    inline std::size_t index(int column, int row) noexcept {
        return (static_cast<std::size_t>(row) * GRID) + column;
    }
    inline bool pinned_row(int row) noexcept {
        return row == 0;
    }
    inline float cloth_inverse_mass(int row) noexcept {
        // A sewn hem carries extra inertia without turning the whole panel into a heavy rubber
        // membrane.
        return CLOTH_INV_MASS /
               static_cast<float>(
                   1 + (2 * smoothstep(.92, 1, static_cast<double>(row) / SHEET_CELLS)));
    }
    inline const cloth::Solver::RowInverseMass &row_inverse_mass() noexcept {
        static const auto masses = [] {
            cloth::Solver::RowInverseMass out;
            for (int row = 0; row < GRID; ++row)
                out[static_cast<std::size_t>(row)] = pinned_row(row) ? 0 : cloth_inverse_mass(row);
            return out;
        }();
        return masses;
    }
    inline bool sanitize_movement(ClothMovementParams &params) noexcept {
        if (!std::isfinite(params.strength) || !std::isfinite(params.flutter) ||
            !std::isfinite(params.shading) || !std::isfinite(params.variation) ||
            !std::isfinite(params.shine) || !std::isfinite(params.springiness) ||
            !std::isfinite(params.gravity)) {
            return false;
        }
        params.strength = std::clamp(params.strength, 0.0, 1.5);
        params.flutter = std::clamp(params.flutter, 0.0, 1.0);
        params.shading = std::clamp(params.shading, 0.0, 1.0);
        params.variation = std::clamp(params.variation, 0.0, 1.0);
        params.shine = std::clamp(params.shine, 0.0, 1.0);
        params.springiness = std::clamp(params.springiness, 0.0, 1.0);
        params.gravity = std::clamp(params.gravity, 0.0, 3.0);
        return true;
    }
    inline bool valid_box(const Box &box) noexcept {
        // Logical desktop geometry is far smaller than these bounds. Reject values that cannot
        // safely pass through float collision geometry and pixel-space projection, even
        // when the original doubles are finite.
        return std::isfinite(box.x) && std::isfinite(box.y) && std::isfinite(box.w) &&
               std::isfinite(box.h) && std::abs(box.x) <= 1e9 && std::abs(box.y) <= 1e9 &&
               box.w >= 1 && box.h >= 1 && box.w <= 1e7 && box.h <= 1e7;
    }
}  // namespace hyprimate::cloth_detail
