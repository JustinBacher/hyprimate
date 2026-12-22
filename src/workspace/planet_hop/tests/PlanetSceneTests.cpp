#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include "Check.hpp"
#include "workspace/planet_hop/PlanetScene.hpp"

using namespace hyprimate::workspace::planet_hop;
using hyprimate::workspace::JourneyEndpoint;

namespace planet_scene_layout_tests {
    void layouts_are_deterministic_and_locked();
    void topology_scope_and_geometry_are_independent();
    void projected_topology_preserves_native_handoff();
    void origin_and_named_handoffs_have_no_foreground_inventory();
    void solar_packing_has_no_overlap();
    void solar_paths_preserve_gaps_and_reveal_real_intermediates();
    void named_solar_cells_are_local_stable_and_disjoint();
    void distant_planets_keep_stable_coordinates_and_framing();
    void placements_survive_recreation_and_resolve_collisions();
}  // namespace planet_scene_layout_tests

namespace planet_scene_surface_tests {
    void geometry_has_native_endpoints();
    void projection_is_spherical_and_aspect_correct();
    void angular_bend_is_convex_and_stable();
    void angular_bend_normals_match_tangents_and_rotation();
}  // namespace planet_scene_surface_tests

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

    void owner_extents_have_lattice_clearance() {
        constexpr std::array<double, 5> aspects{1, 2, .5, 4, 8};
        const auto endpoint = [](std::uint64_t slot, double aspect, double offset) {
            return JourneyEndpoint{.identity = static_cast<std::int64_t>(slot + 1),
                .placement = slot,
                .owner = slot + 1,
                .monitor_x = offset,
                .monitor_y = -offset,
                .monitor_width = 1080 * aspect,
                .monitor_height = 1080};
        };
        const auto separated = [](const JourneyEndpoint &first,
                                   const JourneyEndpoint &second,
                                   const SceneOptions &options) {
            const auto a = layout_position(first, options);
            const auto b = layout_position(second, options);
            const double diameter = 2 * (options.planet_size + std::abs(options.elevation));
            return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z) >= diameter - 1e-9;
        };
        for (const auto layout : {Layout::Monitor, Layout::All, Layout::SolarSystem}) {
            SceneOptions options;
            options.planet_layout = layout;
            options.planet_separation = .1;  // Exercise the minimum clearance.
            options.solar_vertical_spread = 0;
            CHECK(separated(endpoint(1, 2, 0), endpoint(7, 1, 0), options));
            for (std::uint64_t first = 0; first < 16; ++first) {
                for (std::uint64_t second = first + 1; second < 16; ++second) {
                    for (const double firstAspect : aspects) {
                        for (const double secondAspect : aspects) {
                            for (const double offsetValue : {-10000., 0., 10000.}) {
                                CHECK(separated(endpoint(first, firstAspect, offsetValue),
                                    endpoint(second, secondAspect, -offsetValue),
                                    options));
                            }
                        }
                    }
                }
            }
        }
    }

    void motion_is_continuous_and_direct() {
        SceneOptions options;
        options.planet_layout = Layout::SolarSystem;
        const auto journey = make_journey(numbered(10, 1, 0), numbered(30, 3, 2), options);
        const auto first = evaluate(journey, 0, 1.7);
        const auto last = evaluate(journey, 1, 1.7);
        const double epsilon = 1e-5;
        const auto nearFirst = evaluate(journey, epsilon, 1.7);
        const auto nearLast = evaluate(journey, 1 - epsilon, 1.7);
        CHECK(close(first.camera_position, nearFirst.camera_position, 1e-6));
        CHECK(close(last.camera_position, nearLast.camera_position, 1e-6));
        CHECK(close(nearFirst.source_curvature / epsilon, 0, .001));
        CHECK(close(nearLast.destination_curvature / epsilon, 0, .001));
        CHECK(close(nearFirst.source_rotation[2] / epsilon, 0, .001));
        double previous = -1;
        for (int step = 0; step <= 100; ++step) {
            const double progress = step / 100.;
            const auto frame = evaluate(journey, progress, 1.7);
            CHECK(frame.travel_progress >= previous);
            previous = frame.travel_progress;
            const auto &path = journey.solar_path;
            const double normalizedX =
                frame.world_origin.x /
                std::lerp(path.from_aspect, path.to_aspect, frame.travel_progress);
            const double normalizedY = frame.world_origin.y / (1 + options.solar_vertical_spread);
            CHECK(close(std::hypot(normalizedX, normalizedY),
                std::lerp(path.from_radius, path.to_radius, frame.travel_progress)));
            const Vec3 direction{.x = journey.destination_center.x - journey.source_center.x,
                .y = journey.destination_center.y - journey.source_center.y,
                .z = 0};
            CHECK(
                (frame.camera_target.x * direction.x) + (frame.camera_target.y * direction.y) >= 0);
            if (step == 50) {
                CHECK(length(frame.camera_target) > 0);
                CHECK(std::abs(frame.view_projection[2]) + std::abs(frame.view_projection[6]) > 0);
            }
            // Identical progress during reversal reproduces every visible property exactly.
            const auto revisited = evaluate(journey, progress, 1.7);
            CHECK(revisited.view_projection == frame.view_projection);
            CHECK(revisited.source_rotation == frame.source_rotation);
            CHECK(revisited.source_curvature == frame.source_curvature);
            CHECK(revisited.destination_curvature == frame.destination_curvature);
            const std::array<double, 4> point{.1, -.2, .3, 1};
            const auto recovered =
                transform(frame.inverse_view_projection, transform(frame.view_projection, point));
            for (int component = 0; component < 4; ++component) {
                CHECK(close(recovered[component], point[component], .003));
            }
        }
        CHECK(close(evaluate(journey, -5, 1.7).camera_position, first.camera_position));
        CHECK(close(evaluate(journey, 5, 1.7).camera_position, last.camera_position));
        CHECK(
            close(evaluate(journey, std::numeric_limits<double>::quiet_NaN(), 1.7).camera_position,
                first.camera_position));
        options.rotation_enabled = false;
        const auto noRotation = evaluate(make_journey(journey.from, journey.to, options), .5, 1);
        CHECK(noRotation.source_rotation == IDENTITY);
        CHECK(noRotation.destination_rotation == IDENTITY);
    }

    void named_and_special_direction_matches_navigation() {
        SceneOptions options;
        options.planet_layout = Layout::Focused;
        const JourneyEndpoint namedA{
            .identity = 100, .numbered = {}, .special = false, .logical_order = 0};
        const JourneyEndpoint namedB{
            .identity = 1, .numbered = {}, .special = false, .logical_order = 0};
        const JourneyEndpoint specialValue{
            .identity = -1, .numbered = {}, .special = true, .logical_order = 0};
        const auto numberedValue = numbered(20, 20, 3);
        CHECK(make_journey(namedA, namedB, options).destination_center.x > 0);
        CHECK(make_journey(numberedValue, specialValue, options).destination_center.x > 0);
        CHECK(make_journey(specialValue, numberedValue, options).destination_center.x < 0);
        CHECK(evaluate(make_journey(namedA, namedB, options), .5, 1).source_rotation[2] < 0);
        CHECK(
            evaluate(make_journey(specialValue, numberedValue, options), .5, 1).source_rotation[2] >
            0);
    }

    void bending_precedes_reveal_and_approach_grows() {
        const auto journey = make_journey(numbered(1, 1, 0), numbered(2, 2, 1));
        const auto native = evaluate(journey, 0, 1.7);
        const auto bending = evaluate(journey, .10, 1.7);
        const auto earlyReveal = evaluate(journey, .16, 1.7);
        const auto reveal = evaluate(journey, .32, 1.7);
        CHECK(close(bending.world_origin, native.world_origin));
        CHECK(bending.camera_position.z > native.camera_position.z);
        CHECK(bending.source_curvature > 0);
        CHECK(earlyReveal.source_curvature == 1);
        CHECK(earlyReveal.travel_progress < .01);
        CHECK(earlyReveal.camera_position.z - native.camera_position.z <
              reveal.camera_position.z - native.camera_position.z);
        CHECK(reveal.source_curvature == 1);
        CHECK(reveal.destination_curvature == 1);
        double previous_distance = std::numeric_limits<double>::infinity();
        double previous_altitude = previous_distance;
        double previous_angular_radius = 0;
        for (int step = 32; step <= 100; ++step) {
            const auto frame = evaluate(journey, step / 100., 1.7);
            const double distance =
                length({.x = frame.destination_center.x - frame.camera_position.x,
                    .y = frame.destination_center.y - frame.camera_position.y,
                    .z = frame.destination_center.z - frame.camera_position.z});
            const double angularRadius = std::asin(frame.radius / distance);
            CHECK(distance <= previous_distance);
            CHECK(frame.camera_position.z <= previous_altitude);
            CHECK(angularRadius >= previous_angular_radius);
            previous_distance = distance;
            previous_altitude = frame.camera_position.z;
            previous_angular_radius = angularRadius;
        }
        double previous_source_angle = std::numeric_limits<double>::infinity();
        double previous_destination_angle = 0;
        for (int step = 32; step <= 68; ++step) {
            const auto frame = evaluate(journey, step / 100., 1.7);
            const double sourceDistance =
                length({.x = frame.source_center.x - frame.camera_position.x,
                    .y = frame.source_center.y - frame.camera_position.y,
                    .z = frame.source_center.z - frame.camera_position.z});
            const double destinationDistance =
                length({.x = frame.destination_center.x - frame.camera_position.x,
                    .y = frame.destination_center.y - frame.camera_position.y,
                    .z = frame.destination_center.z - frame.camera_position.z});
            const double sourceAngle = std::asin(frame.radius / sourceDistance);
            const double destinationAngle = std::asin(frame.radius / destinationDistance);
            CHECK(sourceAngle <= previous_source_angle);
            CHECK(destinationAngle >= previous_destination_angle);
            CHECK(close(frame.camera_position.z, reveal.camera_position.z));
            previous_source_angle = sourceAngle;
            previous_destination_angle = destinationAngle;
        }
        CHECK(evaluate(journey, .68, 1.7).travel_progress - reveal.travel_progress > .7);
        // Stage boundaries introduce neither position nor velocity cuts.
        const double epsilon = 1e-5;
        for (double const boundary : {.10, .12, .22, .32, .68, .78, .90}) {
            const auto before = evaluate(journey, boundary - epsilon, 1.7);
            const auto atBoundary = evaluate(journey, boundary, 1.7);
            const auto after = evaluate(journey, boundary + epsilon, 1.7);
            CHECK(close((atBoundary.world_origin.x - before.world_origin.x) / epsilon,
                (after.world_origin.x - atBoundary.world_origin.x) / epsilon,
                .01));
            CHECK(close((atBoundary.camera_position.z - before.camera_position.z) / epsilon,
                (after.camera_position.z - atBoundary.camera_position.z) / epsilon,
                .01));
            CHECK(close((atBoundary.camera_target.x - before.camera_target.x) / epsilon,
                (after.camera_target.x - atBoundary.camera_target.x) / epsilon,
                .01));
            CHECK(close((atBoundary.source_curvature - before.source_curvature) / epsilon,
                (after.source_curvature - atBoundary.source_curvature) / epsilon,
                .01));
            CHECK(close((atBoundary.destination_curvature - before.destination_curvature) / epsilon,
                (after.destination_curvature - atBoundary.destination_curvature) / epsilon,
                .01));
        }
    }

    void flattening_tracks_projected_native_coverage() {
        for (const auto layout : {Layout::Focused, Layout::SolarSystem}) {
            for (const double aspect : {.6, 1., 16. / 9, 2.4}) {
                SceneOptions options;
                options.planet_layout = layout;
                const auto journey =
                    make_journey(numbered(1, 1, 0), numbered(3, 3, 2), options, aspect);
                bool unbent = false;
                std::array<double, 2> first_bend{1, 1};
                std::array<double, 2> last_bend{};
                std::array<unsigned, 2> bend_states{};
                std::array<bool, 2> overlapping_motion{};
                for (int sample = 0; sample <= 1000; ++sample) {
                    const auto frame = evaluate(journey, sample / 1000., aspect);
                    for (int endpoint = 0; endpoint < 2; ++endpoint) {
                        const auto center =
                            endpoint == 0 ? frame.source_center : frame.destination_center;
                        const double curvature =
                            endpoint == 0 ? frame.source_curvature : frame.destination_curvature;
                        double left = 1e20, right = -1e20, bottom = 1e20, top = -1e20;
                        bool in_front = true;
                        for (const double xValue : {-aspect, aspect}) {
                            for (const double yValue : {-1., 1.}) {
                                const auto clip = transform(frame.view_projection,
                                    {center.x + xValue,
                                        center.y + yValue,
                                        center.z + frame.radius,
                                        1});
                                in_front = in_front && clip[3] > 0;
                                left = std::min(left, clip[0] / clip[3]);
                                right = std::max(right, clip[0] / clip[3]);
                                bottom = std::min(bottom, clip[1] / clip[3]);
                                top = std::max(top, clip[1] / clip[3]);
                            }
                        }
                        const double coverage = std::min(right - left, top - bottom) / 2;
                        if (curvature < .99999) {
                            CHECK(in_front);
                            CHECK(coverage > .78);
                        }
                        if (curvature < .1) {
                            CHECK(coverage > .93);
                        }
                        if (endpoint == 1 && curvature > .01 && curvature < .99) {
                            unbent = true;
                        }
                        if (curvature > .05 && curvature < .95) {
                            first_bend[endpoint] = std::min(first_bend[endpoint], sample / 1000.);
                            last_bend[endpoint] = std::max(last_bend[endpoint], sample / 1000.);
                            bend_states[endpoint] |= curvature < .3 ? 1U : curvature < .7 ? 2U : 4U;
                            overlapping_motion[endpoint] =
                                overlapping_motion[endpoint] ||
                                frame.camera_position.z > frame.radius + 2.414213562373095 + .0001;
                        }
                    }
                }
                CHECK(unbent);
                for (std::size_t endpoint = 0; endpoint < first_bend.size(); ++endpoint) {
                    CHECK(last_bend[endpoint] - first_bend[endpoint] >= .07);
                    CHECK(bend_states[endpoint] == 7);
                    CHECK(overlapping_motion[endpoint]);
                }
                CHECK(evaluate(journey, .001, aspect).source_curvature > 0);
                CHECK(evaluate(journey, .999, aspect).destination_curvature > 0);
                const double epsilon = 1e-5;
                CHECK(evaluate(journey, epsilon, aspect).source_curvature / epsilon < .001);
                CHECK(
                    evaluate(journey, 1 - epsilon, aspect).destination_curvature / epsilon < .001);
                auto translated_from = journey.from;
                auto translated_to = journey.to;
                translated_from.monitor_x += 10000;
                translated_to.monitor_x += 10000;
                const auto translated =
                    make_journey(translated_from, translated_to, options, aspect);
                CHECK(close(evaluate(journey, .5, aspect).camera_position.z,
                    evaluate(translated, .5, aspect).camera_position.z));
            }
        }
    }

    void neighbor_tint_and_floating_frame_are_shared_math() {
        // Channel placement is sequential: coincident channels accumulate.
        const auto first = neighbor_tint(0, 1, false, false, 1);
        CHECK(close(first[0], -.04) && close(first[1], -.02) && close(first[2], 0));
        // placement 5: 5 % 3 == ((5 / 3) + 1) % 3 == 2; shared shade makes the scalar .08.
        const auto overlap = neighbor_tint(5, 1, true, false, 1);
        CHECK(close(overlap[0], 0) && close(overlap[1], 0) && close(overlap[2], -.12));
        // Blend at mix .25: shade .25, scalar (.04 + .01) * .5 = .025 on placement 2.
        const auto blend = neighbor_tint(2, .25, true, false, .5);
        CHECK(close(blend[0], 0) && close(blend[1], -.0125) && close(blend[2], -.025));
        // At mix 1 the previous shade is ignored; a non-finite mix reads as 1.
        const auto notANumber = std::numeric_limits<double>::quiet_NaN();
        CHECK(neighbor_tint(2, 1, false, true, 1) == neighbor_tint(2, notANumber, false, true, 1));
        CHECK(close(neighbor_tint(2, 1, false, true, 1)[2], -.04));
        // The envelope is clamped to [0, 1]; a non-finite envelope contributes nothing.
        CHECK(close(neighbor_tint(2, 1, false, false, 4)[2], -.04));
        CHECK(close(neighbor_tint(2, 1, false, false, notANumber)[2], 0));
        // Placement wrap: UINT64_MAX % 3 == ((UINT64_MAX / 3) + 1) % 3 == 0.
        const auto wrap =
            neighbor_tint(std::numeric_limits<std::uint64_t>::max(), 1, true, false, 1);
        CHECK(close(wrap[0], -.12) && close(wrap[1], 0) && close(wrap[2], 0));

        const SurfaceProjection flat{.u = .5,
            .v = .5,
            .aspect = 2,
            .radius = 1,
            .coverage = .7,
            .curvature = 0,
            .rotation = IDENTITY,
            .center = {.x = 10, .y = 20, .z = 30},
            .elevation = .3};
        const auto flatValue = floating_window_frame(flat);
        CHECK(flatValue.has_value());
        CHECK(close(flatValue->anchor.position, Vec3{10, 20, 31}));
        CHECK(close(flatValue->right, Vec3{1, 0, 0}));
        CHECK(close(flatValue->up, Vec3{0, 1, 0}));
        // Elevation lifts only the anchor along its normal, never the tangent probes.
        auto unelevated = flat;
        unelevated.elevation = 0;
        const auto unelevatedValue = floating_window_frame(unelevated);
        CHECK(unelevatedValue.has_value() && close(unelevatedValue->right, flatValue->right) &&
              close(unelevatedValue->up, flatValue->up));

        auto curved = flat;
        curved.aspect = 1;
        curved.curvature = 1;
        const auto curvedValue = floating_window_frame(curved);
        CHECK(curvedValue.has_value() && close(curvedValue->anchor.position, Vec3{10, 20, 31.3}));
        CHECK(close(curvedValue->right, Vec3{1, 0, 0}) && close(curvedValue->up, Vec3{0, 1, 0}));
        // At the clamped u edges the probes are one-sided, but the frame stays unit
        // and its anchor remains the direct surface projection.
        for (const double edgeU : {0., 1.}) {
            auto edge = curved;
            edge.u = edgeU;
            const auto edgeValue = floating_window_frame(edge);
            CHECK(edgeValue.has_value());
            CHECK(close(edgeValue->anchor.position, project_surface(edge).position));
            CHECK(close(length(edgeValue->right), 1, 1e-9));
            CHECK(close(length(edgeValue->up), 1, 1e-3));
        }
        // A span at or below the degenerate threshold yields no frame.
        auto tiny = curved;
        tiny.radius = .001;
        tiny.coverage = .001;
        CHECK(!floating_window_frame(tiny).has_value());
    }
}  // namespace

int main() {
    planet_scene_layout_tests::layouts_are_deterministic_and_locked();
    owner_extents_have_lattice_clearance();
    planet_scene_layout_tests::topology_scope_and_geometry_are_independent();
    planet_scene_layout_tests::projected_topology_preserves_native_handoff();
    planet_scene_layout_tests::origin_and_named_handoffs_have_no_foreground_inventory();
    planet_scene_surface_tests::geometry_has_native_endpoints();
    planet_scene_surface_tests::projection_is_spherical_and_aspect_correct();
    motion_is_continuous_and_direct();
    planet_scene_layout_tests::solar_packing_has_no_overlap();
    planet_scene_layout_tests::solar_paths_preserve_gaps_and_reveal_real_intermediates();
    planet_scene_layout_tests::named_solar_cells_are_local_stable_and_disjoint();
    planet_scene_layout_tests::distant_planets_keep_stable_coordinates_and_framing();
    named_and_special_direction_matches_navigation();
    bending_precedes_reveal_and_approach_grows();
    flattening_tracks_projected_native_coverage();
    planet_scene_layout_tests::placements_survive_recreation_and_resolve_collisions();
    planet_scene_surface_tests::angular_bend_is_convex_and_stable();
    planet_scene_surface_tests::angular_bend_normals_match_tangents_and_rotation();
    neighbor_tint_and_floating_frame_are_shared_math();
    return g_failures == 0 ? 0 : 1;
}
