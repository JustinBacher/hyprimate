#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <memory>

#include "window/cloth/ClothPrivate.hpp"
#include "window/cloth/ClothRecording.hpp"

namespace hyprimate::cloth_detail {
    namespace {
        bool outside(const Run &run, std::span<const cloth::Point> positions) noexcept {
            const double width = run.window.w;
            const double height = run.window.h;
            const double lengthScale = std::sqrt(width * height);
            const double focalLength = 3 * lengthScale;
            // NOLINTNEXTLINE(readability-use-anyofallof): GCC native algorithm alternatives add
            // setup and branch work.
            for (const auto position : positions) {
                const double scale = focalLength / std::max(0.25 * focalLength,
                                                       focalLength - (position.z * lengthScale));
                const double posX = run.window.x + (width / 2) + (position.x * width * scale);
                const double posY =
                    run.window.y + (height / 2) + (((-position.y * height) - (height / 2)) * scale);
                if ((run.edge == Edge::Bottom && posY <= run.screen.y + run.screen.h) ||
                    (run.edge == Edge::Top && posY >= run.screen.y) ||
                    (run.edge == Edge::Left && posX >= run.screen.x) ||
                    (run.edge == Edge::Right && posX <= run.screen.x + run.screen.w)) {
                    return false;
                }
            }
            return true;
        }
    }  // namespace

    void allocate_recording(Run &run) {
        // Recording length is determined at runtime.
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays)
        run.samples = std::make_unique<Run::Frame[]>(static_cast<std::size_t>(run.frames));
    }

    bool record(Run &run,
        int frame,
        std::span<const cloth::Point> positions,
        std::span<const cloth::Point> velocities) noexcept {
        const double travel = run.gap + 3;
        const double positionLimit = 16 + travel + (GRAVITY * run.length * run.length) +
                                     (run.max_initial_speed * run.length);
        const double velocityLimit = 50 + (8 * travel / run.length) + (3 * GRAVITY * run.length) +
                                     (1.5 * run.max_initial_speed);
        const auto bounded = [](cloth::Point point, double limit) {
            return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z) &&
                   std::abs(point.x) <= limit && std::abs(point.y) <= limit &&
                   std::abs(point.z) <= limit;
        };
        auto &samples = run.samples[static_cast<std::size_t>(frame)];
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const auto p = positions[i];
            const auto v = velocities[i];
            if (!bounded(p, positionLimit) || !bounded(v, velocityLimit)) {
                return false;
            }
            samples[i] = {.position = {p.x, p.y, p.z}, .velocity = {v.x, v.y, v.z}};
        }
        if (run.kind == Transition::Close &&
            run.outside_frame.load(std::memory_order_relaxed) == run.frames &&
            outside(run, positions)) {
            run.outside_frame.store(frame, std::memory_order_release);
        }
        run.recorded.store(frame + 1, std::memory_order_release);
        return true;
    }
}  // namespace hyprimate::cloth_detail
