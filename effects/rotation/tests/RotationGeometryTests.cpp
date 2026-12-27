#include <array>
#include <cmath>
#include <limits>

#include "Check.hpp"
#include "workspace/rotation/RotationGeometry.hpp"
using hyprimate::workspace::Direction;
using namespace hyprimate::workspace::rotation;
namespace {
    bool near(double first, double second, double epsilon = 1e-4) {
        return std::abs(first - second) < epsilon;
    }
    std::array<double, 2> apply(const std::array<float, 9> &matrix, double pos_x, double pos_y) {
        return {(matrix[0] * pos_x) + (matrix[3] * pos_y) + matrix[6],
            (matrix[1] * pos_x) + (matrix[4] * pos_y) + matrix[7]};
    }
    void run() {
        constexpr int widthValue = 800;
        constexpr int heightValue = 600;
        const double step = 2 * std::atan(0.25);
        for (int i = 0; i <= 100; ++i) {
            const double progress = i / 100.0;
            const auto forward = make_frame(
                {.width = widthValue, .height = heightValue}, progress, Direction::Forward);
            const auto backward = make_frame(
                {.width = widthValue, .height = heightValue}, progress, Direction::Backward);
            CHECK(near(forward.source_angle, -backward.source_angle));
            CHECK(near(forward.destination_angle, -backward.destination_angle));
            CHECK(near(forward.source_angle, -step * progress));
            CHECK(near(forward.destination_angle, step * (1 - progress)));
            for (const auto &matrix :
                {forward.source, forward.destination, backward.source, backward.destination}) {
                const auto first = apply(matrix, 100, 100);
                const auto secondValue = apply(matrix, 400, 500);
                CHECK(near(
                    std::hypot(first[0] - secondValue[0], first[1] - secondValue[1]), 500, 0.001));
                const auto center =
                    apply(matrix, widthValue / 2.0, heightValue + (2.0 * widthValue));
                CHECK(near(center[0], widthValue / 2.0, 0.001));
                CHECK(near(center[1], heightValue + (2.0 * widthValue), 0.001));
            }
        }
        for (const auto extent :
            {std::array{1920, 1080}, std::array{1080, 1920}, std::array{3440, 1440}}) {
            const double radius = 2.0 * extent[0];
            const double centerX = extent[0] / 2.0;
            const double centerY = extent[1] + radius;
            for (int i = 0; i <= 20; ++i) {
                const auto frame = make_frame(
                    {.width = extent[0], .height = extent[1]}, i / 20.0, Direction::Forward);
                for (const auto &pair : {std::pair{frame.source, frame.source_angle},
                         std::pair{frame.destination, frame.destination_angle}}) {
                    const auto &matrix = pair.first;
                    const double angle = pair.second;
                    const double posX = centerX + (radius * std::sin(angle));
                    const double posY = centerY - (radius * std::cos(angle));
                    const auto midpoint = apply(matrix, posX, posY);
                    CHECK(near(midpoint[0], centerX, 0.002));
                    CHECK(near(midpoint[1], extent[1], 0.002));
                    // The tangent maps to the canonical horizontal bottom edge, with unit scale.
                    const auto tangent =
                        apply(matrix, posX + std::cos(angle), posY + std::sin(angle));
                    CHECK(near(tangent[0] - midpoint[0], 1.0));
                    CHECK(near(tangent[1] - midpoint[1], 0.0));
                    CHECK(near(std::hypot(posX - centerX, posY - centerY), radius));
                }
            }
        }
        const auto first =
            make_frame({.width = widthValue, .height = heightValue}, 0, Direction::Forward);
        const auto last =
            make_frame({.width = widthValue, .height = heightValue}, 1, Direction::Forward);
        const auto start = apply(first.source, 123, 456);
        const auto end = apply(last.destination, 123, 456);
        CHECK(near(start[0], 123) && near(start[1], 456));
        CHECK(near(end[0], 123) && near(end[1], 456));
        CHECK((make_frame({.width = widthValue, .height = heightValue}, -1, Direction::Forward)
                   .source_angle == 0));
        CHECK((make_frame({.width = widthValue, .height = heightValue},
                   std::numeric_limits<double>::quiet_NaN(),
                   Direction::Forward)
                   .source_angle == 0));
    }
}  // namespace
int main() {
    run();
    return g_failures == 0 ? 0 : 1;
}
