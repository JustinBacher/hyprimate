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
        using cloth_detail::consume_movement_pair;
        using cloth_detail::FALLBACK_LENGTH;
        using cloth_detail::fallback_progress;
        using cloth_detail::mul;
        using cloth_detail::sample_movement_fallback;
        using cloth_detail::sample_movement_snapshots;
        using cloth_detail::sample_rest_grid;

    }  // namespace

    bool cloth_detail::consume_movement(
        Run &run, ClothFlutter::MovementPlayback &playback, double wanted) noexcept {
        const unsigned start = run.output_tail.load(std::memory_order_relaxed);
        const unsigned startIndex = run.output_read_index;
        const unsigned head = run.output_head.load(std::memory_order_acquire);
        const bool progressed = start != head && playback.b().time < wanted;
        // A starved worker holds the newest pose.
        consume_movement_pair(
            playback.snapshots,
            playback.newest,
            playback.time,
            playback.b().time,
            wanted,
            head - start,
            [&](unsigned relative) {
                return run.snapshots.at((startIndex + relative) % Run::OUTPUT_CAPACITY).time;
            },
            [&](unsigned relative) -> const Run::Snapshot & {
                return run.snapshots.at((startIndex + relative) % Run::OUTPUT_CAPACITY);
            },
            [&](unsigned consumed) {
                run.output_read_index = (startIndex + consumed) % Run::OUTPUT_CAPACITY;
                run.output_tail.store(start + consumed, std::memory_order_release);
            });
        return progressed;
    }

    void ClothFlutter::Run::sample(
        SheetGrid &positions, double time_seconds, SheetGrid &velocities) const noexcept {
        const int count = recorded.load(std::memory_order_acquire);
        // Inherited Close uses the exact captured pose at time zero, independent of the worker.
        if (count < 2 || (solver_input && time_seconds <= 0)) {
            positions = start;
            velocities = velocity;
            return;
        }
        cloth_detail::sample_transition(
            {samples.get(), static_cast<std::size_t>(count)}, time_seconds, positions, velocities);
    }

    void ClothFlutter::sample_vertices(SheetGrid &positions, SheetGrid &velocities) const noexcept {
        if (!active()) {
            sample_rest_grid(positions, velocities);
            return;
        }
        if (m_fallback) {
            if (m_phase != Phase::Closing) {
                // A common convex return keeps the sleeve ordered and inside the rod even
                // without a worker.
                const bool applyRigid = m_phase == Phase::Movement && m_movement;
                sample_movement_fallback(positions,
                    velocities,
                    m_fallback->positions,
                    m_fallback->velocities,
                    m_fallback_time,
                    applyRigid ? m_movement->rigid_velocity : Vec3{},
                    applyRigid);
                return;
            }
            const double progress = fallback_progress(m_fallback_time);
            const double progressSquared = progress * progress;
            const auto *start = m_fallback->positions.begin();
            const auto *speed = m_fallback->velocities.begin();
            auto *velocity = velocities.begin();
            for (Vec3 &position : positions) {
                const Vec3 startPos = *start++;
                const Vec3 speedValue = *speed++;
                Vec3 &current_velocity = *velocity;
                ++velocity;
                position = add(startPos,
                    mul(speedValue, FALLBACK_LENGTH * (progress - (0.5 * progressSquared))));
                current_velocity = mul(speedValue, 1 - progress);
            }
            return;
        }
        if (m_phase == Phase::Movement && m_movement) {
            sample_movement_snapshots(positions,
                velocities,
                m_movement->a(),
                m_movement->b(),
                m_movement->time,
                m_movement->rigid_velocity);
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
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::duration<double>(timeout_seconds);
        while (!m_run->finished() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return m_run->recorded.load(std::memory_order_acquire) == m_run->frames;
    }
    bool ClothFlutter::wait_for_snapshots(int count, double timeout_seconds) const noexcept {
        if (!m_run || count < 0 || (!m_run->live && count > m_run->frames) ||
            !std::isfinite(timeout_seconds) || timeout_seconds < 0) {
            return false;
        }
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::duration<double>(timeout_seconds);
        while (m_run->recorded.load(std::memory_order_acquire) < count && !m_run->finished() &&
               std::chrono::steady_clock::now() < deadline) {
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
        const double width = std::isfinite(size.x) && size.x > 0 ? size.x : 1;
        const double height = std::isfinite(size.y) && size.y > 0 ? size.y : 1;
        const double lengthScale = std::sqrt(width * height);
        for (auto &position : world) {
            // Worker checkpoints retain binary32 samples; use the identical
            // sampled pose for native and package projection.
            position = {static_cast<float>(position.x),
                static_cast<float>(position.y),
                static_cast<float>(position.z)};
            position = {
                .x = position.x * width,
                .y = (-position.y * height) - (height / 2),
                .z = position.z * lengthScale,
            };
        }
        project_sheet(world, {.x = width, .y = height}, m_params.shading, out, m_params.shine);
    }
}  // namespace hyprimate
