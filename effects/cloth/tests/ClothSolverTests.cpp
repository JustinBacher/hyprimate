#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <span>

#include "Check.hpp"
#include "window/cloth/ClothMovementStep.hpp"
#include "window/cloth/ClothPocket.hpp"
#include "window/cloth/ClothSolver.hpp"
#include "window/shared/SheetFrame.hpp"

namespace {
    using namespace hyprimate;
    using namespace hyprimate::cloth;

    constexpr int GRID = SHEET_CELLS + 1;

    constexpr std::size_t index(int column, int row) {
        return (static_cast<std::size_t>(row) * static_cast<std::size_t>(GRID)) +
               static_cast<std::size_t>(column);
    }

    SheetGrid rest_grid() {
        SheetGrid rest{};
        for (int row = 0; row < GRID; ++row) {
            for (int column = 0; column < GRID; ++column) {
                rest[index(column, row)] = {
                    (static_cast<float>(column) / SHEET_CELLS) - .5F,
                    .5F - (static_cast<float>(row) / SHEET_CELLS),
                    0.0,
                };
            }
        }
        return rest;
    }

    std::array<Point, SHEET_GRID_VERTICES> point_grid(const SheetGrid &rest) {
        std::array<Point, SHEET_GRID_VERTICES> points{};
        for (std::size_t vertex = 0; vertex < points.size(); ++vertex) {
            points[vertex] = {static_cast<float>(rest[vertex].x),
                static_cast<float>(rest[vertex].y),
                static_cast<float>(rest[vertex].z)};
        }
        return points;
    }

    bool finite(Point point) {
        return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
    }

    void bounded_movement_preserves_segment_origin() {
        using namespace cloth_detail;
        const SheetGrid start = cloth_detail::rest_grid(), velocity{};
        const hyprimate::Box initial{100, 100, 640, 360};
        const ClothMovementParams params{};
        MovementStepper whole(start, velocity, initial, params, 0);
        MovementStepper sliced(start, velocity, initial, params, 0);
        const auto publish =
            [](double, std::span<const Point>, std::span<const Point>, Vec3, Vec3) {
                return TerminalReason::Running;
            };
        const auto stopped = [] { return false; };
        const std::array targets{
            MovementTarget{.time = 5 * STEP_SECONDS, .box = {60, 80, 680, 380}, .movement = params},
            MovementTarget{
                .time = 9 * STEP_SECONDS, .box = {90, 110, 650, 350}, .movement = params},
        };
        for (const auto &target : targets) {
            CHECK(whole.advance_to(target, publish, stopped) == TerminalReason::Running);
            for (unsigned attempt = 0; attempt < 8 && sliced.previous().time != target.time;
                ++attempt)
                CHECK(sliced.advance_to(target, publish, stopped, 2) == TerminalReason::Running);
            CHECK(sliced.previous().time == target.time);
        }
        CHECK(whole.time() == sliced.time());
        for (std::size_t i = 0; i < start.size(); ++i) {
            const auto a = whole.positions()[i], b = sliced.positions()[i];
            const auto va = whole.velocities()[i], vb = sliced.velocities()[i];
            CHECK(a.x == b.x && a.y == b.y && a.z == b.z);
            CHECK(va.x == vb.x && va.y == vb.y && va.z == vb.z);
        }
    }

    void pinned_motion_is_exact_and_unaffected_by_dynamic_settings() {
        const auto rest = rest_grid();
        auto positions = point_grid(rest);
        std::array<Point, SHEET_GRID_VERTICES> velocities{};
        std::array<float, SHEET_GRID_VERTICES> inverse_masses{};
        constexpr auto pin = index(GRID / 2, 0);
        positions[pin] = {.12F, .34F, -.08F};
        velocities[pin] = {.75F, -1.25F, .5F};
        Solver solver(rest, positions, velocities, inverse_masses);
        const StepSettings settings{
            .gravity = 30.0F,
            .damping = 15.0F,
            .speed_cap = .01F,
            .backing = {{0.0F, 0.0F, 1.0F}, 10.0F},
            .radius = .5F,
            .friction = 1.0F,
        };

        for (int tick = 1; tick <= 120; ++tick) {
            solver.step(settings);
            const float time = static_cast<float>(tick) * Solver::K_TICK;
            const auto actual = solver.positions()[pin];
            const auto velocity = solver.velocities()[pin];
            CHECK(std::abs(actual.x - (positions[pin].x + (velocities[pin].x * time))) < 2e-5F);
            CHECK(std::abs(actual.y - (positions[pin].y + (velocities[pin].y * time))) < 2e-5F);
            CHECK(std::abs(actual.z - (positions[pin].z + (velocities[pin].z * time))) < 2e-5F);
            CHECK(velocity.x == velocities[pin].x);
            CHECK(velocity.y == velocities[pin].y);
            CHECK(velocity.z == velocities[pin].z);
        }
    }

    void deformation_stays_finite_with_bounded_stretch() {
        const auto rest = rest_grid();
        auto positions = point_grid(rest);
        std::array<Point, SHEET_GRID_VERTICES> velocities{};
        std::array<float, SHEET_GRID_VERTICES> inverse_masses{};
        inverse_masses.fill(1.0F);
        for (int column = 0; column < GRID; ++column) {
            inverse_masses[index(column, 0)] = 0.0F;
        }
        constexpr auto kick = index(GRID / 2, GRID / 2);
        velocities[kick].z = 1.0F;
        Solver solver(rest, positions, velocities, inverse_masses);
        const StepSettings settings{.gravity = -1.5F, .damping = .25F, .speed_cap = 3.0F};

        for (int tick = 0; tick < 120; ++tick) {
            solver.step(settings);
        }

        float maximum_edge_ratio = 0.0F;
        const auto measureEdge = [&](std::size_t first_vertex, std::size_t second_vertex) {
            const auto delta = solver.positions()[second_vertex] - solver.positions()[first_vertex];
            const float distance = std::sqrt(length_squared(delta));
            const Point restDelta{static_cast<float>(rest[second_vertex].x - rest[first_vertex].x),
                static_cast<float>(rest[second_vertex].y - rest[first_vertex].y),
                static_cast<float>(rest[second_vertex].z - rest[first_vertex].z)};
            const float restDistance = std::sqrt(length_squared(restDelta));
            maximum_edge_ratio = std::max(maximum_edge_ratio, distance / restDistance);
        };
        for (int row = 0; row < GRID; ++row) {
            for (int column = 0; column < GRID; ++column) {
                const auto vertex = index(column, row);
                CHECK(finite(solver.positions()[vertex]));
                CHECK(finite(solver.velocities()[vertex]));
                if (column + 1 < GRID) {
                    measureEdge(vertex, index(column + 1, row));
                }
                if (row + 1 < GRID) {
                    measureEdge(vertex, index(column, row + 1));
                }
            }
        }
        CHECK(maximum_edge_ratio < 2.0F);
        CHECK(std::abs(solver.positions()[kick].z) < .75F);
    }

    void a_rigid_fold_relaxes_from_bending() {
        const auto rest = rest_grid();
        auto positions = point_grid(rest);
        const std::array<Point, SHEET_GRID_VERTICES> velocities{};
        std::array<float, SHEET_GRID_VERTICES> inverse_masses{};
        inverse_masses.fill(1.0F);
        // A right-angle fold preserves every rest length: only the hinges have
        // a meaningful correction on the first substep.
        for (int row = GRID / 2 + 1; row < GRID; ++row) {
            for (int column = 0; column < GRID; ++column) {
                auto &point = positions[index(column, row)];
                point.z = -point.y;
                point.y = 0;
            }
        }
        Solver solver(rest, positions, velocities, inverse_masses);
        solver.step({});
        constexpr auto fold = index(GRID / 2, GRID / 2);
        CHECK(length_squared(solver.positions()[fold] - positions[fold]) > 1e-8F);
    }

    void doubled_panel_separates_without_moving_the_header() {
        const auto rest = rest_grid();
        auto positions = point_grid(rest);
        std::array<float, SHEET_GRID_VERTICES> inverse_masses{};
        inverse_masses.fill(1.F);
        std::fill_n(inverse_masses.begin(), GRID, 0.F);
        // Fold the lower half back over the upper half. Far from the hinge the
        // panel is unstrained, so only self-contact can separate the two layers.
        constexpr float cell = 1.F / SHEET_CELLS;
        for (int row = GRID / 2 + 1; row < GRID; ++row) {
            for (int col = 0; col < GRID; ++col) {
                auto &p = positions[index(col, row)];
                p.y = -p.y;
                p.z = .5F * cell;
            }
        }
        const std::array<Point, SHEET_GRID_VERTICES> velocities{};
        Solver solver(rest, positions, velocities, inverse_masses);
        solver.step({});
        const auto after = solver.positions();
        constexpr auto top = index(GRID / 2, 0);
        CHECK(length_squared(after[top] - positions[top]) == 0);
        CHECK(after[index(GRID / 2, SHEET_CELLS)].z > .8F * cell);
        CHECK(
            after[index(GRID / 2, SHEET_CELLS - 12)].z - after[index(GRID / 2, 12)].z > .8F * cell);
    }

    void swept_box_contact_prevents_a_fast_vertex_from_tunneling() {
        const auto rest = rest_grid();
        auto positions = point_grid(rest);
        std::array<Point, SHEET_GRID_VERTICES> velocities{};
        std::array<float, SHEET_GRID_VERTICES> inverse_masses{};
        inverse_masses.fill(1.0F);
        for (auto &position : positions) {
            position.x -= .65F;
        }
        for (auto &velocity : velocities) {
            velocity.x = 60.0F;
        }
        const hyprimate::cloth::Obstacle obstacle{{0, 0, 0}, {.05F, 2.0F, 2.0F}};
        Solver solver(rest, positions, velocities, inverse_masses);
        const StepSettings settings{
            .damping = 0.0F, .boxes = std::span(&obstacle, 1), .radius = .01F, .friction = 0.0F};

        solver.step(settings);
        solver.step(settings);
        float maximum_x = -1e9F;
        for (const auto &position : solver.positions()) {
            CHECK(finite(position));
            maximum_x = std::max(maximum_x, position.x);
        }
        CHECK(solver.positions()[index(GRID / 2, GRID / 2)].x < .1F);
        CHECK(maximum_x < .2F);
    }

    void a_thin_box_cannot_be_crossed_in_two_substeps() {
        const auto rest = rest_grid();
        auto positions = point_grid(rest);
        std::array<Point, SHEET_GRID_VERTICES> velocities{};
        std::array<float, SHEET_GRID_VERTICES> inverse_masses{};
        inverse_masses.fill(1.0F);
        for (auto &point : positions) {
            point.x += .001F;
        }
        for (auto &velocity : velocities) {
            velocity.x = 9.6F;
        }
        // The current material bounds do not admit this obstacle to the first tick's
        // plane cache. The leading vertex enters it before exiting on the next substep.
        constexpr hyprimate::cloth::Obstacle thinBox{{.509F, 0, 0}, {.005F, 2, 2}};
        Solver solver(rest, positions, velocities, inverse_masses);
        solver.step({.boxes = std::span(&thinBox, 1), .radius = .002F});
        CHECK(solver.positions()[index(GRID - 1, GRID / 2)].x <= .502001F);
    }

    void adjacent_obstacles_do_not_trap_the_sheet_at_the_seam() {
        const auto rest = rest_grid();
        const auto positionsValue = point_grid(rest);
        const std::array<Point, SHEET_GRID_VERTICES> velocities{};
        std::array<float, SHEET_GRID_VERTICES> inverse_masses{};
        inverse_masses.fill(1.0F);
        constexpr std::array<hyprimate::cloth::Obstacle, 2> obstacles{{
            {{-1, 0, -.485F}, {1, 2, .515F}},
            {{1, 0, -.485F}, {1, 2, .515F}},
        }};
        Solver solver(rest, positionsValue, velocities, inverse_masses);
        solver.step({.boxes = obstacles, .backing = {{0, 0, 1}, -.004F}, .radius = .002F});
        constexpr auto seam = index(GRID / 2, GRID / 2);
        CHECK(solver.positions()[seam].z >= .032F - 1e-6F);
    }

    void pocket_spacing_survives_a_direction_reversal() {
        ClothPocket::Samples positions{};
        ClothPocket::Samples velocities{};
        for (int column = 0; column < GRID; ++column) {
            positions[static_cast<std::size_t>(column)] =
                (static_cast<float>(column) / SHEET_CELLS) - .5F;
            velocities[static_cast<std::size_t>(column)] = 4.0F;
        }
        ClothPocket pocket(positions, velocities);
        for (int tick = 0; tick < 36; ++tick) {
            CHECK(pocket.update(0.0, .05, 0.0, 1.0));
        }
        for (int tick = 0; tick < 48; ++tick) {
            CHECK(pocket.update(0.0, -.05, 0.0, 1.0));
        }
        for (int column = 0; column < GRID; ++column) {
            const float positionValue = pocket.position(column);
            CHECK(std::isfinite(positionValue));
            CHECK(positionValue >= -.498F && positionValue <= .498F);
            if (column + 1 < GRID) {
                const float spacing = pocket.position(column + 1) - positionValue;
                CHECK(spacing >= .0039F);
                CHECK(spacing <= 1.005F);
            }
        }
    }

    Solver mutable_solver(
        const SheetGrid &rest, const SheetGrid &positions, const SheetGrid &velocities) {
        std::array<float, SHEET_GRID_VERTICES> free_mass{};
        free_mass.fill(1.0F);
        return Solver(rest, positions, velocities, free_mass, MutablePins{});
    }

    void mutable_pins_hold_row_zero_while_lower_rows_sag() {
        const auto rest = rest_grid();
        SheetGrid positions = rest, velocities{};
        for (int column = 0; column < GRID; ++column) {
            velocities[index(column, 0)] = {0.5F, -0.2F, 0.1F};
        }
        Solver solver = mutable_solver(rest, positions, velocities);
        for (int column = 0; column < GRID; ++column) {
            CHECK(!solver.pinned(index(column, 0)));
        }
        for (int column = 0; column < GRID; ++column) {
            solver.pin(index(column, 0));
            solver.pin(index(column, 0));
        }
        CHECK(!solver.pinned(index(GRID / 2, 1)));
        const auto bottom = index(GRID / 2, GRID - 1);
        const float bottomY = solver.positions()[bottom].y;
        const StepSettings settings{.gravity = -2.0F, .damping = 0.5F};
        for (int tick = 1; tick <= 20; ++tick) {
            solver.step(settings);
            const float time = static_cast<float>(tick) * Solver::K_TICK;
            for (int column = 0; column < GRID; ++column) {
                const auto vertex = index(column, 0);
                const auto position = solver.positions()[vertex];
                CHECK(std::abs(position.x - (positions[vertex].x + 0.5F * time)) < 2e-5F);
                CHECK(std::abs(position.y - (positions[vertex].y - 0.2F * time)) < 2e-5F);
                CHECK(std::abs(position.z - (positions[vertex].z + 0.1F * time)) < 2e-5F);
                CHECK(solver.velocities()[vertex].x == 0.5F);
                CHECK(solver.velocities()[vertex].y == -0.2F);
                CHECK(solver.velocities()[vertex].z == 0.1F);
                CHECK(solver.pinned(vertex));
            }
        }
        CHECK(solver.positions()[bottom].y < bottomY - 0.01F);
    }

    void free_and_repin_a_vertex() {
        const auto rest = rest_grid();
        SheetGrid positions = rest, velocities{};
        constexpr auto vertex = index(GRID / 2, GRID / 2);
        velocities[vertex] = {0.4F, -0.3F, 0.2F};
        Solver solver = mutable_solver(rest, positions, velocities);
        solver.pin(vertex);
        solver.pin(vertex);
        CHECK(solver.pinned(vertex));
        const StepSettings settings{.gravity = -3.0F, .damping = 1.0F};
        solver.step(settings);
        CHECK(std::abs(solver.positions()[vertex].x -
                       (positions[vertex].x + 0.4F * Solver::K_TICK)) < 2e-5F);
        CHECK(std::abs(solver.positions()[vertex].y -
                       (positions[vertex].y - 0.3F * Solver::K_TICK)) < 2e-5F);
        CHECK(solver.velocities()[vertex].x == 0.4F);
        solver.free(vertex);
        solver.free(vertex);
        CHECK(!solver.pinned(vertex));
        solver.velocities()[vertex] = {};
        const float beforeY = solver.positions()[vertex].y;
        for (int tick = 0; tick < 20; ++tick) {
            solver.step(settings);
        }
        CHECK(solver.positions()[vertex].y < beforeY);
        CHECK(solver.velocities()[vertex].y < 0.0F);
        solver.velocities()[vertex] = {1.0F, 0.5F, -0.25F};
        solver.pin(vertex);
        solver.pin(vertex);
        const auto start = solver.positions()[vertex];
        solver.step(settings);
        CHECK(std::abs(solver.positions()[vertex].x - (start.x + 1.0F * Solver::K_TICK)) < 2e-5F);
        CHECK(std::abs(solver.positions()[vertex].y - (start.y + 0.5F * Solver::K_TICK)) < 2e-5F);
        CHECK(std::abs(solver.positions()[vertex].z - (start.z - 0.25F * Solver::K_TICK)) < 2e-5F);
        CHECK(solver.velocities()[vertex].x == 1.0F);
        CHECK(solver.velocities()[vertex].y == 0.5F);
        CHECK(solver.velocities()[vertex].z == -0.25F);
    }

    void freeing_a_former_pin_keeps_its_edges() {
        const auto rest = rest_grid();
        SheetGrid positions = rest, velocities{};
        constexpr auto stretched = index(GRID / 2, GRID / 2);
        constexpr auto neighbour = index(GRID / 2 + 1, GRID / 2);
        Solver solver = mutable_solver(rest, positions, velocities);
        solver.pin(stretched);
        solver.free(stretched);
        CHECK(!solver.pinned(stretched));
        solver.positions()[stretched].x += 0.1F;
        const float restDistance = 1.0F / SHEET_CELLS;
        solver.step({});
        const auto delta = solver.positions()[neighbour] - solver.positions()[stretched];
        const float distance = std::sqrt(length_squared(delta));
        CHECK(distance < restDistance + 0.1F);
        CHECK(solver.positions()[stretched].x < positions[stretched].x + 0.1F - 0.005F);
    }

    void rod_constrains_rings_in_both_directions() {
        const auto rest = rest_grid();
        std::array<std::uint16_t, GRID> order{};
        std::array<std::uint16_t, GRID> reversed{};
        for (int column = 0; column < GRID; ++column) {
            order[static_cast<std::size_t>(column)] = static_cast<std::uint16_t>(index(column, 0));
            reversed[static_cast<std::size_t>(column)] =
                static_cast<std::uint16_t>(index(GRID - 1 - column, 0));
        }
        for (const float directionValue : {1.0F, -1.0F}) {
            SheetGrid positions = rest, velocities{};
            for (int column = 0; column < GRID; ++column) {
                positions[index(column, 0)].z = 0.3F;
                velocities[index(column, 0)] = {directionValue, 2.0F, 1.0F};
            }
            Solver solver = mutable_solver(rest, positions, velocities);
            StepSettings settings{};
            settings.rod = Rod{.order = std::span(directionValue > 0 ? order : reversed),
                .y = 0.4F,
                .z_min = -0.1F,
                .z_max = 0.1F,
                .friction = 0.0F,
                .gap = 0.02F,
                .direction = directionValue};
            const auto before = solver.positions()[index(GRID / 2, 0)];
            solver.step(settings);
            solver.step(settings);
            for (int column = 0; column < GRID; ++column) {
                const auto vertex = index(column, 0);
                CHECK(std::abs(solver.positions()[vertex].y - 0.4F) < 1e-6F);
                CHECK(
                    solver.positions()[vertex].z >= -0.1F && solver.positions()[vertex].z <= 0.1F);
                CHECK(solver.velocities()[vertex].y == 0.0F);
                CHECK(finite(solver.positions()[vertex]));
            }
            const auto &order_value = directionValue > 0 ? order : reversed;
            for (std::size_t i = 1; i < order_value.size(); ++i) {
                const float gapValue =
                    directionValue * (solver.positions()[order_value[i]].x -
                                         solver.positions()[order_value[i - 1]].x);
                CHECK(gapValue >= 0.02F - 1e-6F);
            }
            CHECK(directionValue * (solver.positions()[index(GRID / 2, 0)].x - before.x) > 0.0F);
        }
    }

    void rod_pinned_entry_bounds_following_rings_and_friction_slows_rings() {
        const auto rest = rest_grid();
        std::array<std::uint16_t, 4> order{static_cast<std::uint16_t>(index(10, 0)),
            static_cast<std::uint16_t>(index(11, 0)),
            static_cast<std::uint16_t>(index(12, 0)),
            static_cast<std::uint16_t>(index(13, 0))};
        SheetGrid positions = rest, velocities{};
        positions[index(10, 0)].x = -0.4F;
        positions[index(11, 0)].x = -0.39F;
        positions[index(12, 0)].x = -0.385F;
        positions[index(13, 0)].x = -0.38F;
        Solver solver = mutable_solver(rest, positions, velocities);
        solver.pin(order[1]);
        const float pinnedX = solver.positions()[order[1]].x;
        StepSettings settings{};
        settings.rod = Rod{.order = std::span(order),
            .y = 0.5F,
            .z_min = -0.1F,
            .z_max = 0.1F,
            .friction = 0.0F,
            .gap = 0.02F,
            .direction = 1.0F};
        solver.step(settings);
        CHECK(solver.positions()[order[1]].x == pinnedX);
        CHECK(solver.positions()[order[2]].x >= pinnedX + 0.02F - 1e-6F);
        CHECK(solver.positions()[order[3]].x >= solver.positions()[order[2]].x + 0.02F - 1e-6F);

        SheetGrid plain_positions = rest, plain_velocities{};
        for (int column = 0; column < GRID; ++column) {
            plain_velocities[index(column, 0)].x = 1.0F;
        }
        const auto run = [&](float friction) {
            Solver plain = mutable_solver(rest, plain_positions, plain_velocities);
            StepSettings settings_value{};
            settings_value.rod = Rod{.order = std::span<const std::uint16_t>{},
                .y = 0.5F,
                .z_min = -0.1F,
                .z_max = 0.1F,
                .friction = friction,
                .gap = 0.02F,
                .direction = 1.0F};
            std::array<std::uint16_t, GRID> all{};
            for (int column = 0; column < GRID; ++column) {
                all[static_cast<std::size_t>(column)] =
                    static_cast<std::uint16_t>(index(column, 0));
            }
            settings_value.rod.order = std::span(all);
            plain.step(settings_value);
            return plain.positions()[index(0, 0)].x;
        };
        CHECK(run(0.5F) < run(0.0F) - 1e-6F);
    }

    void row_inverse_mass_pins_row_zero_and_limits_extension() {
        const auto rest = rest_grid();
        SheetGrid positions = rest, velocities{};
        Solver::RowInverseMass row_masses{};
        row_masses.fill(1.0F);
        row_masses[0] = 0.0F;
        Solver solver(rest, positions, velocities, row_masses);
        for (int column = 0; column < GRID; ++column) {
            CHECK(solver.pinned(index(column, 0)));
            CHECK(!solver.pinned(index(column, 1)));
        }
        constexpr auto bottom = index(GRID / 2, GRID - 1);
        solver.positions()[bottom].x += 0.5F;
        solver.step({});
        const auto delta = solver.positions()[bottom] - solver.positions()[index(GRID / 2, 0)];
        CHECK(std::sqrt(length_squared(delta)) <= 1.0F + 1e-4F);
        CHECK(solver.positions()[index(GRID / 2, 0)].x == positions[index(GRID / 2, 0)].x);
    }

    std::size_t g_allocations = 0;
    bool g_count_allocations = false;

    void *allocate(std::size_t size, std::size_t alignment = alignof(std::max_align_t)) {
        if (g_count_allocations) {
            ++g_allocations;
        }
        void *pointer = nullptr;
        if (alignment <= alignof(std::max_align_t)) {
            pointer = std::malloc(size == 0 ? 1 : size);
        } else if (posix_memalign(&pointer, alignment, size == 0 ? alignment : size) != 0) {
            pointer = nullptr;
        }
        if (pointer == nullptr) {
            throw std::bad_alloc{};
        }
        return pointer;
    }

    void deallocate(void *pointer) noexcept {
        std::free(pointer);
    }
}  // namespace

void *operator new(std::size_t size) {
    return allocate(size);
}
void *operator new[](std::size_t size) {
    return allocate(size);
}
void *operator new(std::size_t size, std::align_val_t alignment) {
    return allocate(size, static_cast<std::size_t>(alignment));
}
void *operator new[](std::size_t size, std::align_val_t alignment) {
    return allocate(size, static_cast<std::size_t>(alignment));
}
void operator delete(void *pointer) noexcept {
    deallocate(pointer);
}
void operator delete[](void *pointer) noexcept {
    deallocate(pointer);
}
void operator delete(void *pointer, std::size_t) noexcept {
    deallocate(pointer);
}
void operator delete[](void *pointer, std::size_t) noexcept {
    deallocate(pointer);
}
void operator delete(void *pointer, std::align_val_t) noexcept {
    deallocate(pointer);
}
void operator delete[](void *pointer, std::align_val_t) noexcept {
    deallocate(pointer);
}
void operator delete(void *pointer, std::size_t, std::align_val_t) noexcept {
    deallocate(pointer);
}
void operator delete[](void *pointer, std::size_t, std::align_val_t) noexcept {
    deallocate(pointer);
}

int main() {
    bounded_movement_preserves_segment_origin();
    pinned_motion_is_exact_and_unaffected_by_dynamic_settings();
    deformation_stays_finite_with_bounded_stretch();
    a_rigid_fold_relaxes_from_bending();
    doubled_panel_separates_without_moving_the_header();
    swept_box_contact_prevents_a_fast_vertex_from_tunneling();
    a_thin_box_cannot_be_crossed_in_two_substeps();
    adjacent_obstacles_do_not_trap_the_sheet_at_the_seam();
    pocket_spacing_survives_a_direction_reversal();
    mutable_pins_hold_row_zero_while_lower_rows_sag();
    free_and_repin_a_vertex();
    freeing_a_former_pin_keeps_its_edges();
    rod_constrains_rings_in_both_directions();
    rod_pinned_entry_bounds_following_rings_and_friction_slows_rings();
    row_inverse_mass_pins_row_zero_and_limits_extension();

    const auto rest = rest_grid();
    auto positions = point_grid(rest);
    std::array<Point, SHEET_GRID_VERTICES> velocities{};
    std::array<float, SHEET_GRID_VERTICES> inverse_masses{};
    inverse_masses.fill(1.0F);
    Solver solver(rest, positions, velocities, inverse_masses);
    const StepSettings settings{.gravity = -1.0F, .damping = .1F};
    g_allocations = 0;
    g_count_allocations = true;
    for (int tick = 0; tick < 8; ++tick) {
        solver.step(settings);
    }
    g_count_allocations = false;
    CHECK(g_allocations == 0);

    if (g_failures != 0) {
        return 1;
    }
    std::puts("cloth solver tests passed");
    return 0;
}
