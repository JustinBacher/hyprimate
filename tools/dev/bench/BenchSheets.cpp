// Cloth and swarm workloads.
#include <cmath>
#include <memory>
#include <stdexcept>
#include <vector>

#include "Bench.hpp"
#include "window/cloth/ClothMovementStep.hpp"
#include "window/cloth/ClothTransitionStep.hpp"
#include "window/shared/SheetFrame.hpp"
#include "window/shared/SheetMesh.hpp"
#include "window/swarm/Swarm.hpp"

namespace {
    using namespace hyprimate;
    constexpr Box SCREEN{.x = 0, .y = 0, .w = 1920, .h = 1080};
    constexpr Box WINDOW{.x = 400, .y = 200, .w = 900, .h = 600};

    // Synchronous Open transition solve + frame projection using the shared guest solver.
    double cloth_solve_open() {
        const ClothParams params{};
        SheetGrid start{};
        SheetGrid velocity{};
        const double gap = cloth_detail::edge_gap(WINDOW, WINDOW, Edge::Bottom);
        cloth_detail::open_start(Edge::Bottom, gap, start, velocity);
        double max_speed = 0;
        for (const auto &v : velocity) {
            max_speed = std::max(max_speed, std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z));
        }
        const auto drive = cloth_detail::transition_drive(params, 7);
        cloth_detail::TransitionStepper stepper(
            Transition::Open, Edge::Bottom, start, velocity, gap, max_speed, drive, {});
        const int frames = cloth_detail::transition_frames(Transition::Open);
        double sum = 0;
        SheetGrid world{};
        SheetFrame out;
        for (int step = 1; step < frames; ++step) {
            if (!stepper.step(step)) {
                throw std::runtime_error("cloth.solve_open: solver step failed");
            }
            const auto pos = stepper.positions();
            const double length_scale = std::sqrt(WINDOW.w * WINDOW.h);
            for (std::size_t i = 0; i < world.size(); ++i) {
                world[i] = {
                    .x = pos[i].x * WINDOW.w,
                    .y = (-pos[i].y * WINDOW.h) - (WINDOW.h / 2.0),
                    .z = pos[i].z * length_scale,
                };
            }
            project_sheet(world, {WINDOW.w, WINDOW.h}, params.shading, out, params.shine);
            sum += out.position[200].x + static_cast<double>(out.order[1]);
        }
        return sum;
    }

    // Synchronous translated movement solve + projection using the shared MovementStepper.
    double cloth_move_step() {
        const ClothMovementParams params{};
        const SheetGrid start = cloth_detail::rest_grid();
        const SheetGrid velocity{};
        const double phase = cloth_detail::movement_phase(7, params.variation);
        cloth_detail::MovementStepper stepper(start, velocity, WINDOW, params, phase);
        Box box = WINDOW;
        double time = 0;
        double sum = 0;
        SheetGrid world{};
        SheetFrame out;
        const double length_scale = std::sqrt(WINDOW.w * WINDOW.h);
        for (int i = 0; i < 60; ++i) {
            time += 1.0 / 60.0;
            box.x += 6.0;
            const auto result = stepper.advance_to(
                {.time = time, .box = box, .movement = params},
                [&](double,
                    std::span<const cloth::Point> pos,
                    std::span<const cloth::Point>,
                    Vec3,
                    Vec3) {
                    for (std::size_t k = 0; k < world.size(); ++k) {
                        world[k] = {
                            .x = pos[k].x * box.w,
                            .y = (-pos[k].y * box.h) - (box.h / 2.0),
                            .z = pos[k].z * length_scale,
                        };
                    }
                    project_sheet(world, {box.w, box.h}, params.shading, out, params.shine);
                    sum += out.position[200].x + static_cast<double>(out.order[1]);
                    return cloth_detail::TerminalReason::Running;
                },
                [] { return false; });
            if (result != cloth_detail::TerminalReason::Running) {
                throw std::runtime_error("cloth.move_step: movement step failed");
            }
        }
        return sum;
    }

    // Project once, then measure only construction into reused compositor-style buffers.
    double cloth_unshaded_mesh() {
        static const SheetFrame frame = [] {
            SheetGrid world{};
            for (std::size_t vertex = 0; vertex < world.size(); ++vertex) {
                const auto uv = sheet_uv(vertex);
                world[vertex] = {.x = (uv.x - 0.5) * WINDOW.w,
                    .y = (uv.y - 0.5) * WINDOW.h,
                    .z = (uv.x - 0.5) * (uv.y - 0.5) * 100};
            }
            SheetFrame projected;
            project_sheet(world, {WINDOW.w, WINDOW.h}, 0, projected);
            return projected;
        }();
        static animation::MeshBuffers<animation::MeshVertex> buffers;
        const animation::MeshTarget<animation::MeshVertex> target{.source = WINDOW,
            .output = SCREEN,
            .image_origin = {WINDOW.x, WINDOW.y},
            .image_size = {WINDOW.w, WINDOW.h},
            .scale = 1,
            .buffers = &buffers};
        double sum = 0;
        for (int i = 0; i < 90; ++i) {
            const auto mesh = fill_sheet_mesh(frame, target, false, 1.F);
            bench::keep(mesh.window->data());
            sum += (*mesh.window)[static_cast<std::size_t>(i)].x;
        }
        return sum;
    }

    SwarmPlacement placement(double shift) {
        return {.capture = {.x = 380 + shift, .y = 180, .w = 940, .h = 640},
            .body = {.x = 400 + shift, .y = 200, .w = 900, .h = 600},
            .screen = SCREEN};
    }

    double swarm_open() {
        Swarm swarm;
        EdgeSet sides;
        sides.add(Edge::Left);
        sides.add(Edge::Bottom);
        swarm.begin(Transition::Open, {}, 11, placement(0), sides);
        double sum = 0;
        for (int i = 0; i < 120 && swarm.advance(1.0 / 144.0); ++i) {
            sum += swarm.bounds().w + swarm.rounding();
        }
        return sum;
    }

    double swarm_movement() {
        Swarm swarm;
        swarm.begin_movement({}, 11, placement(0));
        double sum = 0;
        for (int i = 0; i < 240; ++i) {
            if (i < 60) {
                swarm.update_movement(placement(i * 15.0));
            }
            swarm.advance(1.0 / 144.0, i < 60);
            sum += swarm.agents()[10].home.x + swarm.rounding();
        }
        return sum;
    }
    double swarm_sprint() {
        constexpr int FRAMES = 5;
        constexpr int MAX_STEPS = 30;
        constexpr std::uint64_t COUNT_BASE = MAX_STEPS + 1;
        SwarmParams params;
        params.count = SWARM_MAX_AGENTS;
        params.speed = 100.0;
        EdgeSet sides;
        sides.add(Edge::Left);
        Swarm swarm;
        swarm.begin(Transition::Open, params, 11, placement(0), sides, 1000.0);

        // Base-31 digits preserve the directly decodable actual step count for every frame.
        std::uint64_t checksum = 0;
        for (int frame = 0; frame < FRAMES; ++frame) {
            const double BEFORE = swarm.agents().front().due;
            const bool ACTIVE = swarm.advance(0.2);
            const double ELAPSED = BEFORE - swarm.agents().front().due;
            const int STEPS = static_cast<int>(std::lround(ELAPSED * 120.0));
            if (STEPS < 0 || STEPS > MAX_STEPS || (frame < FRAMES - 1 && STEPS != MAX_STEPS) ||
                (frame == FRAMES - 1 && STEPS != 0) || (ACTIVE != (frame < FRAMES - 1))) {
                throw std::runtime_error(
                    "swarm.sprint: unexpected substep count or transition state");
            }
            checksum = (checksum * COUNT_BASE) + static_cast<std::uint64_t>(STEPS);
        }
        return static_cast<double>(checksum);
    }
}  // namespace

namespace bench {
    void register_sheets(Registry &registry) {
        registry.push_back({"cloth.solve_open",
            "Cloth Open TransitionStepper + sheet projection",
            120,
            cloth_solve_open});
        registry.push_back({"cloth.move_step",
            "Cloth MovementStepper 60-frame drag + projection",
            60,
            cloth_move_step});
        registry.push_back({"cloth.unshaded_mesh",
            "Unshaded mesh projection into reusable buffers",
            90,
            cloth_unshaded_mesh});
        registry.push_back({"swarm.open", "Swarm 250 agents opening", 120, swarm_open});
        registry.push_back(
            {"swarm.move_settle", "Swarm 250 agents drag then settle", 240, swarm_movement});
        registry.push_back({"swarm.sprint",
            "Swarm 400 agents with timed catch-up capped at 30 steps/frame",
            5,
            swarm_sprint});
    }
}  // namespace bench
