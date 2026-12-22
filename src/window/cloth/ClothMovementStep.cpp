#include <cmath>
#include <cstdint>
#include <numbers>

#include "shared/Core.hpp"
#include "window/cloth/ClothMovementStep.hpp"

namespace hyprimate::cloth_detail {
    double movement_phase(std::uint64_t seed, double variation) noexcept {
        std::uint64_t fixed = MOVEMENT_BASE_SEED;
        std::uint64_t random = seed;
        return 2 * std::numbers::pi *
               ((unit_draw(fixed) * (1 - variation)) + (unit_draw(random) * variation));
    }

    MovementStepper::MovementStepper(const SheetGrid &start,
        const SheetGrid &velocity,
        const Box &window,
        const ClothMovementParams &movement,
        double phase)
        : m_start(start),
          m_rest(rest_grid()),
          m_solver(m_rest, start, velocity, row_inverse_mass()),
          m_previous{.time = 0, .box = window},
          m_box(window) {
        for (std::size_t i = 0; i < GRID; ++i) {
            const double u = static_cast<double>(i) / SHEET_CELLS;
            m_pleats[i] = static_cast<float>(std::sin(8 * std::numbers::pi * u + phase));
            m_weft[i] = static_cast<float>(.37 * std::sin(10.7 * u + phase));
            m_bias[i] = static_cast<float>(std::cos(6.3 * u - phase));
        }
        if (movement.springiness > 0) {
            ClothPocket::Samples x, vx;
            for (std::size_t i = 0; i < x.size(); ++i) {
                x[i] = static_cast<float>(start[i].x);
                vx[i] = static_cast<float>(velocity[i].x * movement.springiness);
            }
            m_pocket.emplace(x, vx);
        }
    }

    // Drag opposes the local normal component of the surface velocity. A small
    // seeded tilt gives a perfectly flat sheet something to catch the air with.
    void MovementStepper::apply_air_drag(cloth::Point flow, float ripple) noexcept {
        const auto positions = m_solver.positions();
        const auto velocities = m_solver.velocities();
        for (int row = 1; row < GRID; ++row) {
            const float down = static_cast<float>(row) / SHEET_CELLS;
            const float response = cloth_inverse_mass(row) / CLOTH_INV_MASS;
            const float bias = m_bias[static_cast<std::size_t>(row)];
            const float weft = m_weft[static_cast<std::size_t>(row)];
            for (int col = 0; col < GRID; ++col) {
                const auto along = positions[index(std::min(col + 1, SHEET_CELLS), row)] -
                                   positions[index(std::max(col - 1, 0), row)];
                const auto across = positions[index(col, std::min(row + 1, SHEET_CELLS))] -
                                    positions[index(col, row - 1)];
                auto normal = cloth::cross(across, along);
                const float seed = m_pleats[static_cast<std::size_t>(col)] * (.15F + 1.15F * down) +
                                   weft + .42F * bias * (2.F * col / SHEET_CELLS - 1.F);
                normal.x += ripple * normal.z * seed;
                normal.y += ripple * normal.z * (.6F * bias - .85F * seed);
                const float square = cloth::length_squared(normal);
                if (square < 1e-18F) continue;
                normal *= 1.F / std::sqrt(square);
                auto &velocity = velocities[index(col, row)];
                const float incidence = cloth::dot(velocity + flow, normal);
                const float drag = response * (3.F + 7.F * std::min(std::abs(incidence), 3.F)) *
                                   cloth::Solver::K_TICK;
                velocity -= normal * (incidence * drag / (1.F + drag));
            }
        }
    }

    ClothPocket MovementStepper::pocket_from(std::span<const cloth::Point> positions,
        std::span<const cloth::Point> velocities) const noexcept {
        ClothPocket::Samples x, vx;
        for (std::size_t i = 0; i < x.size(); ++i) {
            x[i] = positions[i].x;
            vx[i] = velocities[i].x;
        }
        return ClothPocket{x, vx};
    }
}  // namespace hyprimate::cloth_detail
