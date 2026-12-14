#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <span>
#include <thread>

#include "shared/Core.hpp"
#include "window/cloth/ClothFlutter.hpp"
#include "window/cloth/ClothPlayback.hpp"
#include "window/cloth/ClothPrivate.hpp"
#include "window/shared/SheetFrame.hpp"

namespace hyprimate {
    namespace {
        using cloth_detail::add;
        using cloth_detail::consumable_movement_snapshots;
        using cloth_detail::FALLBACK_LENGTH;
        using cloth_detail::fallback_movement_vertex;
        using cloth_detail::fallback_progress;
        using cloth_detail::GRID;
        using cloth_detail::held_movement_time;
        using cloth_detail::interpolate_movement_vertex;
        using cloth_detail::lerp;
        using cloth_detail::movement_blend;
        using cloth_detail::mul;
        using cloth_detail::rest_grid;
        using cloth_detail::rotate_movement_pair;
        using cloth_detail::STEP_SECONDS;
        using cloth_detail::sub;

    }  // namespace

    bool cloth_detail::consume_movement(
        Run &run, ClothFlutter::MovementPlayback &playback, double wanted) noexcept {
        const unsigned START = run.output_tail.load(std::memory_order_relaxed);
        const unsigned START_INDEX = run.output_read_index;
        const unsigned HEAD = run.output_head.load(std::memory_order_acquire);
        const bool PROGRESSED = START != HEAD && playback.b().time < wanted;
        const unsigned CONSUMED = consumable_movement_snapshots(
            playback.b().time, wanted, HEAD - START, [&](unsigned relative) {
                return run.snapshots.at((START_INDEX + relative) % Run::OUTPUT_CAPACITY).time;
            });
        // A starved worker holds the newest pose.
        rotate_movement_pair(playback.snapshots,
            playback.newest,
            CONSUMED,
            [&](unsigned relative) -> const Run::Snapshot & {
                return run.snapshots.at((START_INDEX + relative) % Run::OUTPUT_CAPACITY);
            });
        run.output_read_index = (START_INDEX + CONSUMED) % Run::OUTPUT_CAPACITY;
        run.output_tail.store(START + CONSUMED, std::memory_order_release);
        playback.time = held_movement_time(wanted, playback.b().time);
        return PROGRESSED;
    }

    void ClothFlutter::Run::sample(
        SheetGrid &positions, double time_seconds, SheetGrid &velocities) const noexcept {
        const int count = recorded.load(std::memory_order_acquire);
        if (count < 2) {
            positions = start;
            velocities = velocity;
            return;
        }
        cloth_detail::sample_transition(
            {samples.get(), static_cast<std::size_t>(count)}, time_seconds, positions, velocities);
    }

    void ClothFlutter::sample_vertices(SheetGrid &positions, SheetGrid &velocities) const noexcept {
        if (!active()) {
            positions = rest_grid();
            velocities = {};
            return;
        }
        if (m_fallback) {
            const double PROGRESS = fallback_progress(m_fallback_time);
            const double PROGRESS_SQUARED = PROGRESS * PROGRESS;
            const SheetGrid &REST = rest_grid();
            const auto *start = m_fallback->positions.begin();
            const auto *speed = m_fallback->velocities.begin();
            const auto *rest = REST.begin();
            auto *velocity = velocities.begin();
            std::size_t vertex_index = 0;
            for (Vec3 &position : positions) {
                const Vec3 START_POS = *start++;
                const Vec3 SPEED = *speed++;
                const Vec3 &rest_position = *rest++;
                Vec3 &current_velocity = *velocity;
                ++velocity;
                if (m_phase != Phase::Closing) {
                    // A common convex return keeps the sleeve ordered and inside the rod even
                    // without a worker.
                    const auto SAMPLE = fallback_movement_vertex(
                        START_POS, SPEED, rest_position, PROGRESS, vertex_index < GRID);
                    position = SAMPLE.position;
                    current_velocity = SAMPLE.velocity;
                    if (m_phase == Phase::Movement && m_movement) {
                        current_velocity = add(current_velocity, m_movement->rigid_velocity);
                    }
                } else {
                    position = add(START_POS,
                        mul(SPEED, FALLBACK_LENGTH * (PROGRESS - (0.5 * PROGRESS_SQUARED))));
                    current_velocity = mul(SPEED, 1 - PROGRESS);
                }
                ++vertex_index;
            }
            return;
        }
        if (m_phase == Phase::Movement && m_movement) {
            const auto &previous = m_movement->a();
            const auto &next = m_movement->b();
            const double BLEND = movement_blend(m_movement->time, previous.time, next.time);
            const Vec3 SNAPSHOT_RIGID = lerp(previous.rigid_velocity, next.rigid_velocity, BLEND);
            const auto *previous_sample_it = previous.values.begin();
            const auto *next_sample_it = next.values.begin();
            auto *velocity = velocities.begin();
            for (Vec3 &position : positions) {
                const auto &previous_sample = *previous_sample_it++;
                const auto &next_sample = *next_sample_it++;
                const Vec3 PREVIOUS_POS{
                    .x = previous_sample.position.x,
                    .y = previous_sample.position.y,
                    .z = previous_sample.position.z,
                };
                const Vec3 NEXT_POS{
                    .x = next_sample.position.x,
                    .y = next_sample.position.y,
                    .z = next_sample.position.z,
                };
                const Vec3 PREVIOUS_VEL{
                    .x = previous_sample.velocity.x,
                    .y = previous_sample.velocity.y,
                    .z = previous_sample.velocity.z,
                };
                const Vec3 NEXT_VEL{
                    .x = next_sample.velocity.x,
                    .y = next_sample.velocity.y,
                    .z = next_sample.velocity.z,
                };
                const auto SAMPLE = interpolate_movement_vertex(PREVIOUS_POS,
                    NEXT_POS,
                    PREVIOUS_VEL,
                    NEXT_VEL,
                    BLEND,
                    SNAPSHOT_RIGID,
                    m_movement->rigid_velocity);
                *velocity = SAMPLE.velocity;
                ++velocity;
                position = SAMPLE.position;
            }
            return;
        }
        m_run->sample(positions, m_t, velocities);
        if (m_phase == Phase::Opening) {
            cloth_detail::settle_open(positions, velocities, m_t, m_run->length);
        }
        for (auto &speed : velocities) {
            speed = m_transition_held ? Vec3{} : mul(speed, m_rate);
        }
    }
    bool ClothFlutter::wait_for_recording(double timeout_seconds) const noexcept {
        if (!m_run || m_run->live || !std::isfinite(timeout_seconds) || timeout_seconds < 0) {
            return false;
        }
        const auto DEADLINE =
            std::chrono::steady_clock::now() + std::chrono::duration<double>(timeout_seconds);
        while (!m_run->finished() && std::chrono::steady_clock::now() < DEADLINE) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return m_run->recorded.load(std::memory_order_acquire) == m_run->frames;
    }
    bool ClothFlutter::wait_for_snapshots(int count, double timeout_seconds) const noexcept {
        if (!m_run || count < 0 || (!m_run->live && count > m_run->frames) ||
            !std::isfinite(timeout_seconds) || timeout_seconds < 0) {
            return false;
        }
        const auto DEADLINE =
            std::chrono::steady_clock::now() + std::chrono::duration<double>(timeout_seconds);
        while (m_run->recorded.load(std::memory_order_acquire) < count && !m_run->finished() &&
               std::chrono::steady_clock::now() < DEADLINE) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return m_run->recorded.load(std::memory_order_acquire) >= count;
    }
    void ClothFlutter::frame(Vec2 size, SheetFrame &out) const noexcept {
        if (!active()) {
            flat_sheet(out);
            return;
        }
        SheetGrid world;
        SheetGrid velocity;  // sample_vertices writes both
        sample_vertices(world, velocity);
        const double WIDTH = std::isfinite(size.x) && size.x > 0 ? size.x : 1;
        const double HEIGHT = std::isfinite(size.y) && size.y > 0 ? size.y : 1;
        const double LENGTH_SCALE = std::sqrt(WIDTH * HEIGHT);
        for (auto &position : world) {
            // Worker checkpoints retain binary32 samples; use the identical
            // sampled pose for native and package projection.
            position = {static_cast<float>(position.x),
                static_cast<float>(position.y),
                static_cast<float>(position.z)};
            position = {
                .x = position.x * WIDTH,
                .y = (-position.y * HEIGHT) - (HEIGHT / 2),
                .z = position.z * LENGTH_SCALE,
            };
        }
        project_sheet(world, {.x = WIDTH, .y = HEIGHT}, m_params.shading, out, m_params.shine);
    }
}  // namespace hyprimate
