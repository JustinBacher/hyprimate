#include <array>
#include <cmath>
#include <cstdint>

#include "Check.hpp"
#include "workspace/planet_hop/PlanetScene.hpp"

using namespace hyprimate::workspace::planet_hop;
using hyprimate::workspace::JourneyEndpoint;

namespace {
    constexpr std::array<float, 9> IDENTITY{1, 0, 0, 0, 1, 0, 0, 0, 1};
    bool close(double first, double second, double tolerance = 1e-5) {
        return std::abs(first - second) < tolerance;
    }
    bool close(Vec3 first, Vec3 second, double tolerance = 1e-5) {
        return close(first.x, second.x, tolerance) && close(first.y, second.y, tolerance) &&
               close(first.z, second.z, tolerance);
    }
    double length(Vec3 value) {
        return std::hypot(value.x, value.y, value.z);
    }
    std::array<double, 4> transform(
        const std::array<float, 16> &matrix, std::array<double, 4> point) {
        std::array<double, 4> result{};
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                result[row] += matrix[(column * 4) + row] * point[column];
            }
        }
        return result;
    }
    JourneyEndpoint numbered(std::int64_t identity, std::uint32_t number, std::uint32_t rank) {
        return {.identity = identity,
            .numbered = number,
            .special = false,
            .logical_order = rank,
            .placement = static_cast<std::uint64_t>(number) * 2};
    }
}  // namespace

namespace planet_scene_surface_tests {
    void geometry_has_native_endpoints() {
        const auto journey = make_journey(numbered(1, 1, 0), numbered(9, 9000, 2));
        for (double const aspectValue : {.5, 1., 16. / 9, 3.}) {
            for (double const progress : {0., 1.}) {
                const auto frame = evaluate(journey, progress, aspectValue);
                const double curvatureValue =
                    progress == 0 ? frame.source_curvature : frame.destination_curvature;
                CHECK(curvatureValue == 0);
                CHECK((progress == 0 ? frame.destination_curvature : frame.source_curvature) == 1);
                CHECK(frame.endpoint_envelope == 0);
                CHECK(frame.source_rotation == IDENTITY);
                CHECK(frame.destination_rotation == IDENTITY);
                const auto centerValue =
                    progress == 0 ? frame.source_center : frame.destination_center;
                for (double const coordU : {0., .3, 1.}) {
                    for (double const coordV : {0., .7, 1.}) {
                        const auto point = project_surface({.u = coordU,
                            .v = coordV,
                            .aspect = aspectValue,
                            .radius = frame.radius,
                            .coverage = frame.coverage,
                            .curvature = curvatureValue,
                            .rotation = IDENTITY,
                            .center = centerValue,
                            .elevation = 20});
                        CHECK(close(point.position,
                            {centerValue.x + (((2 * coordU) - 1) * aspectValue),
                                centerValue.y + 1 - (2 * coordV),
                                centerValue.z + frame.radius}));
                        CHECK(close(point.normal, {0, 0, 1}));
                        const auto clip = transform(frame.view_projection,
                            {point.position.x, point.position.y, point.position.z, 1});
                        CHECK(close(clip[0] / clip[3], (2 * coordU) - 1));
                        CHECK(close(clip[1] / clip[3], 1 - (2 * coordV)));
                    }
                }
            }
        }
    }

    void projection_is_spherical_and_aspect_correct() {
        for (double const aspectValue : {.5, 1., 16. / 9, 3.}) {
            for (double const coordU : {0., .25, .5, 1.}) {
                for (double const coordV : {0., .3, .5, 1.}) {
                    const auto vertex = make_surface_vertex(coordU, coordV, aspectValue, 2, .7);
                    CHECK(close(length({vertex.sphere_position[0],
                                    vertex.sphere_position[1],
                                    vertex.sphere_position[2]}),
                        2));
                    const auto point = project_surface({.u = coordU,
                        .v = coordV,
                        .aspect = aspectValue,
                        .radius = 2,
                        .coverage = .7,
                        .curvature = 1,
                        .rotation = IDENTITY});
                    CHECK(close(length(point.position), 2));
                    CHECK(close(length(point.normal), 1));
                    const auto elevated = project_surface({.u = coordU,
                        .v = coordV,
                        .aspect = aspectValue,
                        .radius = 2,
                        .coverage = .7,
                        .curvature = 1,
                        .rotation = IDENTITY,
                        .elevation = .2});
                    CHECK(close(length(elevated.position), 2.2));
                }
            }
            const auto right = make_surface_vertex(.5001, .5, aspectValue, 1);
            const auto vertical = make_surface_vertex(.5, .4999, aspectValue, 1);
            CHECK(close(right.sphere_position[0] / vertical.sphere_position[1], aspectValue, 1e-3));
        }
        // All four material edges meet the geometric hemisphere silhouette,
        // not an interior chart boundary on a larger backing sphere.
        for (double const coord : {0., .2, .5, .8, 1.}) {
            for (const auto uv : {std::array{0., coord},
                     std::array{1., coord},
                     std::array{coord, 0.},
                     std::array{coord, 1.}}) {
                const auto edge = make_surface_vertex(uv[0], uv[1], 2, 1, .7);
                CHECK(close(edge.sphere_position[2], 0));
                CHECK(close(std::hypot(edge.sphere_position[0], edge.sphere_position[1]), 1));
            }
        }
    }

    void angular_bend_is_convex_and_stable() {
        constexpr double radiusValue = 1.3;
        constexpr double coverageValue = .7;
        for (double const aspectValue : {.5, 1., 16. / 9, 3.}) {
            for (double const curvatureValue : {0., 1e-12, .001, .05, .4, .8, 1.}) {
                for (double const coordU : {0., .2, .5, .8, 1.}) {
                    for (double const coordV : {0., .3, .5, .9, 1.}) {
                        const auto point = project_surface({.u = coordU,
                            .v = coordV,
                            .aspect = aspectValue,
                            .radius = radiusValue,
                            .coverage = coverageValue,
                            .curvature = curvatureValue,
                            .rotation = IDENTITY});
                        CHECK(std::isfinite(point.position.x) && std::isfinite(point.position.y) &&
                              std::isfinite(point.position.z));
                        CHECK(close(length(point.normal), 1, 1e-10));
                        if (curvatureValue == 0) {
                            CHECK(point.position.x == ((2 * coordU) - 1) * aspectValue);
                            CHECK(point.position.y == 1 - (2 * coordV));
                            CHECK(point.position.z == radiusValue);
                            CHECK(close(point.normal, {0, 0, 1}, 1e-12));
                        } else if (curvatureValue < 1e-10) {
                            CHECK(close(point.position,
                                {((2 * coordU) - 1) * aspectValue, 1 - (2 * coordV), radiusValue},
                                1e-9));
                        } else {
                            // The front is a graph with bounded XY; it has no
                            // extended exterior sheet or receding hidden body.
                            const double halfWidth =
                                (1 - curvatureValue) * aspectValue + curvatureValue * radiusValue;
                            const double halfHeight =
                                1 - curvatureValue + curvatureValue * radiusValue;
                            CHECK(std::abs(point.position.x) <= halfWidth + 1e-12);
                            CHECK(std::abs(point.position.y) <= halfHeight + 1e-12);
                            CHECK(point.position.z >= radiusValue * (1 - curvatureValue) - 1e-12);
                            CHECK(point.position.z <= radiusValue + 1e-12);
                            if (coordU == 0 || coordU == 1 || coordV == 0 || coordV == 1)
                                CHECK(close(
                                    point.position.z, radiusValue * (1 - curvatureValue), 1e-12));
                            if (curvatureValue == 1)
                                CHECK(close(length(point.position), radiusValue, 1e-10));
                        }
                        const auto elevated = project_surface({.u = coordU,
                            .v = coordV,
                            .aspect = aspectValue,
                            .radius = radiusValue,
                            .coverage = coverageValue,
                            .curvature = curvatureValue,
                            .rotation = IDENTITY,
                            .elevation = .2});
                        CHECK(close(elevated.position,
                            {point.position.x + (.2 * curvatureValue * point.normal.x),
                                point.position.y + (.2 * curvatureValue * point.normal.y),
                                point.position.z + (.2 * curvatureValue * point.normal.z)},
                            1e-10));
                    }
                }
            }
        }
    }

    void angular_bend_normals_match_tangents_and_rotation() {
        constexpr double angle = .7;
        const auto cosine = static_cast<float>(std::cos(angle));
        const auto sine = static_cast<float>(std::sin(angle));
        const std::array<float, 9> rotationValue{cosine, 0, -sine, 0, 1, 0, sine, 0, cosine};
        const double matrixAngle = std::atan2(rotationValue[6], rotationValue[0]);
        for (double const curvatureValue : {0., .05, .4, .8, 1.}) {
            const auto center = project_surface({.u = .5,
                .v = .5,
                .aspect = 1.7,
                .radius = 1.3,
                .coverage = .7,
                .curvature = curvatureValue,
                .rotation = rotationValue});
            CHECK(close(center.position,
                {1.3 * std::sin(matrixAngle * curvatureValue),
                    0,
                    1.3 * std::cos(matrixAngle * curvatureValue)},
                1e-10));
            CHECK(close(center.normal,
                {std::sin(matrixAngle * curvatureValue), 0, std::cos(matrixAngle * curvatureValue)},
                1e-10));
            for (double const coordU : {.2, .5, .8}) {
                for (double const coordV : {.2, .5, .8}) {
                    const auto point = project_surface({.u = coordU,
                        .v = coordV,
                        .aspect = 1.7,
                        .radius = 1.3,
                        .coverage = .7,
                        .curvature = curvatureValue,
                        .rotation = rotationValue});
                    const double epsilon = 1e-5;
                    const auto left = project_surface({.u = coordU - epsilon,
                        .v = coordV,
                        .aspect = 1.7,
                        .radius = 1.3,
                        .coverage = .7,
                        .curvature = curvatureValue,
                        .rotation = rotationValue});
                    const auto right = project_surface({.u = coordU + epsilon,
                        .v = coordV,
                        .aspect = 1.7,
                        .radius = 1.3,
                        .coverage = .7,
                        .curvature = curvatureValue,
                        .rotation = rotationValue});
                    const auto above = project_surface({.u = coordU,
                        .v = coordV - epsilon,
                        .aspect = 1.7,
                        .radius = 1.3,
                        .coverage = .7,
                        .curvature = curvatureValue,
                        .rotation = rotationValue});
                    const auto down = project_surface({.u = coordU,
                        .v = coordV + epsilon,
                        .aspect = 1.7,
                        .radius = 1.3,
                        .coverage = .7,
                        .curvature = curvatureValue,
                        .rotation = rotationValue});
                    const Vec3 tangentU{.x = right.position.x - left.position.x,
                        .y = right.position.y - left.position.y,
                        .z = right.position.z - left.position.z};
                    const Vec3 tangentV{.x = down.position.x - above.position.x,
                        .y = down.position.y - above.position.y,
                        .z = down.position.z - above.position.z};
                    const Vec3 cross{.x = (tangentV.y * tangentU.z) - (tangentV.z * tangentU.y),
                        .y = (tangentV.z * tangentU.x) - (tangentV.x * tangentU.z),
                        .z = (tangentV.x * tangentU.y) - (tangentV.y * tangentU.x)};
                    const double lengthValue = length(cross);
                    CHECK(lengthValue > 0);
                    CHECK(close(point.normal,
                        {cross.x / lengthValue, cross.y / lengthValue, cross.z / lengthValue},
                        1e-5));
                }
            }
        }
    }
}  // namespace planet_scene_surface_tests
