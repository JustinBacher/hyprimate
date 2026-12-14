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
          m_box(window),
          m_phase(phase) {
        int column = 0;
        for (auto &pleat : m_pleats) {
            pleat = std::sin((8 * std::numbers::pi * column++ / SHEET_CELLS) + phase);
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
