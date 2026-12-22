#include <algorithm>
#include <cmath>
#include <numbers>

#include "PlanetScene.hpp"
#include "shared/Core.hpp"
#include "workspace/WorkspaceDirection.hpp"

namespace hyprimate::workspace::planet_hop {
    namespace {
        constexpr double CIRCLE_PI = std::numbers::pi;
        constexpr double FOCAL = 2.414213562373095;  // 45 degree vertical field of view.
        // Shared by every owner; owner-specific scaling would alias distinct cells.
        constexpr double LATTICE_SCALE = 1.7;

        double finite(double value, double fallback) {
            return std::isfinite(value) ? value : fallback;
        }
        double unit(double value) {
            return std::clamp(finite(value, 0), 0.0, 1.0);
        }
        double positive(double value, double fallback) {
            return std::max(0.001, finite(value, fallback));
        }
        double smooth(double value) {
            return value * value * value * ((value * ((value * 6) - 15)) + 10);
        }
        double travel_progress(double position, bool solar) {
            // Solar travel waits for full clearance and ends before descent.
            const double end = solar ? .68 : .90;
            const double start = solar ? .32 : .10;
            const double span = solar ? .36 : .80;
            return position >= end ? 1 : smooth(unit((position - start) / span));
        }
        double endpoint_envelope(double position) {
            return 16 * position * position * (1 - position) * (1 - position);
        }
        double spacing(const SceneOptions &options) {
            return std::max(options.planet_separation * options.planet_size,
                2 * (options.planet_size + std::abs(options.elevation)));
        }
        Vec3 hex_position(std::uint64_t placement, double separation) {
            // A durable slot, never a compositor lifetime ID, selects one disjoint hex cell.
            const std::uint64_t index = placement;
            if (index == 0) {
                return {};
            }
            auto ring =
                static_cast<std::uint64_t>(std::ceil((std::sqrt((12.L * index) + 9) - 3) / 6));
            const auto last = [](std::uint64_t value) {
                return static_cast<__uint128_t>(3) * value * (value + 1);
            };
            // Correct possible sqrt rounding at an exact ring boundary with integer arithmetic.
            if (last(ring) < index) {
                ++ring;
            } else if (ring > 1 && last(ring - 1) >= index) {
                --ring;
            }
            const auto start = static_cast<std::uint64_t>(last(ring - 1) + 1);
            auto remaining = index - start;
            auto axial_x = static_cast<std::int64_t>(ring);
            std::int64_t axial_y = 0;
            constexpr std::array<std::array<int, 2>, 6> directions{
                {{0, -1}, {-1, 0}, {-1, 1}, {0, 1}, {1, 0}, {1, -1}}};
            for (const auto &direction : directions) {
                const auto steps = std::min(remaining, ring);
                axial_x += direction[0] * static_cast<std::int64_t>(steps);
                axial_y += direction[1] * static_cast<std::int64_t>(steps);
                remaining -= steps;
            }
            return {.x = separation *
                         (static_cast<double>(axial_x) + (static_cast<double>(axial_y) * .5)),
                .y = separation * std::numbers::sqrt3 * .5 * static_cast<double>(axial_y),
                .z = 0};
        }
        double variation(std::uint64_t value) {
            // SplitMix64: durable slot bits, never population or compositor lifetime IDs.
            value += 0x9e3779b97f4a7c15ULL;
            value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
            value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
            value ^= value >> 31U;
            return (static_cast<double>(value >> 11U) * 0x1p-52) - 1;
        }
        Vec3 solar_position(const JourneyEndpoint &endpoint, const SceneOptions &options) {
            // Fermat spiral: durable slots, not inventory rank/population, choose orbits.
            // The radial scale leaves clearance between adjacent golden-angle samples.
            const auto slot = static_cast<double>(endpoint.placement);
            const double angle = std::fmod(slot * 2.399963229728653, 2 * CIRCLE_PI);
            const double cell = spacing(options) * .8 * LATTICE_SCALE;
            const double radius = cell * std::sqrt(slot + 1);
            const double height = positive(endpoint.monitor_height, 1);
            const double ownerDepth = std::tanh(finite(endpoint.monitor_x, 0) / height) -
                                      std::tanh(finite(endpoint.monitor_y, 0) / height);
            return {.x = radius * std::cos(angle),
                .y = radius * std::sin(angle) * (1 + options.solar_vertical_spread),
                .z = cell * ((.7 * variation(endpoint.placement)) + (.3 * ownerDepth))};
        }
        std::array<float, 9> rotation(double angle) {
            const auto cosine = static_cast<float>(std::cos(angle));
            const auto sine = static_cast<float>(std::sin(angle));
            return {cosine, 0, -sine, 0, 1, 0, sine, 0, cosine};
        }
        SceneOptions sanitized(SceneOptions options) {
            options.planet_size = positive(options.planet_size, 1);
            options.planet_separation = positive(options.planet_separation, 4);
            options.planet_coverage = std::clamp(finite(options.planet_coverage, .7), .001, 1.0);
            options.rotation_limit =
                std::clamp(finite(options.rotation_limit, .35), 0.0, CIRCLE_PI);
            options.elevation = finite(options.elevation, .2);
            options.solar_vertical_spread =
                std::clamp(finite(options.solar_vertical_spread, .65), 0.0, 4.0);
            return options;
        }
    }  // namespace

    Vec3 layout_position(
        const JourneyEndpoint &endpoint, const SceneOptions &raw_options, double /*aspect*/) {
        const auto options = sanitized(raw_options);
        const double spacingValue = spacing(options);
        if (options.planet_layout == Layout::SolarSystem) {
            return solar_position(endpoint, options);
        }
        auto position = hex_position(endpoint.placement, spacingValue * LATTICE_SCALE);
        // Offsets are bounded independently of owner aspect, leaving a clearance
        // margin around the shared lattice cells.
        position.x += spacingValue * .1 * std::tanh(finite(endpoint.monitor_x, 0) / 1080);
        position.y -= spacingValue * .1 * std::tanh(finite(endpoint.monitor_y, 0) / 1080);
        if (options.planet_layout == Layout::All) {
            // Compact tilted constellations retain identity in the image plane.
            // Never put an owner's entire inventory on the camera's landing ray.
            position.x +=
                spacingValue * .05 * std::tanh(positive(endpoint.monitor_width, 1) / 1080);
            position.y -=
                spacingValue * .05 * std::tanh(positive(endpoint.monitor_height, 1) / 1080);
            position.z = spacingValue * .5 * variation(endpoint.placement);
        } else {
            position.z = spacingValue * .25 * variation(endpoint.placement);
        }
        return position;
    }

    bool scene_member(const JourneyEndpoint &candidate,
        const JourneyEndpoint &from,
        const JourneyEndpoint &destination,
        Layout layout) {
        if (candidate.identity == from.identity || candidate.identity == destination.identity) {
            return true;
        }
        if (layout == Layout::Focused ||
            (candidate.special && !from.special && !destination.special)) {
            return false;
        }
        return layout != Layout::Monitor || candidate.owner == from.owner ||
               candidate.owner == destination.owner;
    }

    bool neighbor_visible(const Frame &frame, Vec3 center, double radius) {
        const auto &matrix = frame.view_projection;
        const auto project = [&](Vec3 point, std::size_t row) {
            return matrix[row] * point.x + matrix[4 + row] * point.y + matrix[8 + row] * point.z +
                   matrix[12 + row];
        };
        // In flight, depth testing determines occlusion. During native handoff,
        // protect the viewport from inventory in front of the endpoint desktop.
        const Vec3 *native = frame.source_curvature < 1 || frame.travel_progress == 0
                                 ? &frame.source_center
                             : frame.destination_curvature < 1 || frame.travel_progress == 1
                                 ? &frame.destination_center
                                 : nullptr;
        if (!native) {
            return true;
        }
        const double bound = std::max(0.0, finite(radius, 0)) * std::max(1.0, frame.aspect);
        const double w = project(center, 3);
        if (w - bound >= project(*native, 3)) {
            return true;
        }
        for (std::size_t row = 0; row < 2; ++row) {
            const double extent = bound * std::hypot(matrix[row], matrix[4 + row], matrix[8 + row]);
            if (std::abs(project(center, row)) > w + bound + extent) {
                return true;
            }
        }
        return false;
    }

    Journey make_journey(
        JourneyEndpoint from, JourneyEndpoint destination, SceneOptions options, double aspect) {
        options = sanitized(options);
        aspect = positive(aspect, 1);
        Journey result{.from = from,
            .to = destination,
            .options = options,
            .source_center = layout_position(from, options, aspect),
            .destination_center = layout_position(destination, options, aspect),
            .aspect = aspect};
        if (options.planet_layout == Layout::Focused) {
            // Endpoint-only flight follows the same navigation semantics as WorkspaceTurn.
            const double sign =
                direction_between(
                    from.numbered, destination.numbered, from.special, destination.special) ==
                        Direction::Forward
                    ? 1.0
                    : -1.0;
            result.source_center = {};
            result.destination_center = from.identity == destination.identity
                                            ? Vec3{}
                                            : Vec3{.x = sign * spacing(options), .y = 0, .z = 0};
        }
        if (from.identity == destination.identity) {
            result.destination_center = result.source_center;
        }
        if (options.planet_layout == Layout::SolarSystem) {
            auto &path = result.solar_path;
            path.from_aspect = 1;
            path.to_aspect = 1;
            const Vec3 first{result.source_center.x / path.from_aspect,
                result.source_center.y / (1 + options.solar_vertical_spread),
                0};
            const Vec3 last{result.destination_center.x / path.to_aspect,
                result.destination_center.y / (1 + options.solar_vertical_spread),
                0};
            path.from_angle = std::atan2(first.y, first.x);
            path.angle_delta =
                std::remainder(std::atan2(last.y, last.x) - path.from_angle, 2 * CIRCLE_PI);
            path.from_radius = hyprimate::vec_length(first);
            path.to_radius = hyprimate::vec_length(last);
        }
        if (options.planet_layout == Layout::Monitor || options.planet_layout == Layout::All) {
            // A vertical leg still needs its neighboring horizontal hex column
            // in view, particularly on portrait outputs.
            result.neighborhood_width =
                FOCAL * spacing(options) * 1.65 *
                std::max({1.0,
                    positive(from.monitor_width, 1) / positive(from.monitor_height, 1),
                    positive(destination.monitor_width, 1) /
                        positive(destination.monitor_height, 1)});
        }
        return result;
    }

    double remaining_travel(double progress, bool destination, bool solar) {
        // Measure toward either endpoint directly; 1 minus a rounded cumulative
        // value would lose small but nonzero motion near the landing endpoint.
        const double position = unit(destination ? 1.0 - progress : progress);
        const double envelope = endpoint_envelope(position);
        // Half the budget measures cruise; the other half measures departure
        // and arrival, where camera translation alone can be stationary.
        return (.5 * travel_progress(position, solar)) +
               (.25 * (position <= .5 ? envelope : 2 - envelope));
    }

    Frame evaluate(const Journey &journey, double progress, double aspect) {
        const double position = unit(progress);
        const auto &options = journey.options;
        const bool solar = options.planet_layout == Layout::SolarSystem;
        const double travel = travel_progress(position, solar);
        // Polynomial bump has zero position/rotation/curvature velocity at both native endpoints.
        const double envelope = endpoint_envelope(position);
        const double aspectValue = positive(aspect, 1);
        const double radiusValue = options.planet_size;
        auto center = hyprimate::vec_add(hyprimate::vec_scale(journey.source_center, 1 - travel),
            hyprimate::vec_scale(journey.destination_center, travel));
        if (solar && travel > 0 && travel < 1) {
            const auto &path = journey.solar_path;
            const double ANGLE = path.from_angle + path.angle_delta * travel;
            const double radial = std::lerp(path.from_radius, path.to_radius, travel);
            center.x =
                radial * std::cos(ANGLE) * std::lerp(path.from_aspect, path.to_aspect, travel);
            center.y = radial * std::sin(ANGLE) * (1 + options.solar_vertical_spread);
        }
        const Vec3 centerValue = center;
        const Vec3 delta = hyprimate::vec_add(
            journey.destination_center, hyprimate::vec_scale(journey.source_center, -1));
        const double reveal = smooth(unit((position - .09) / .23));
        // Evaluate from the landing endpoint rather than subtracting a nearly-one
        // polynomial: tiny cancellation errors become visible on very long world legs.
        const double approach = smooth(unit((1 - position - .09) / .23));
        // Hold flight altitude while crossing the direct leg (.32-.68), so the outgoing
        // sphere recedes while the incoming sphere grows. Only then descend onto the endpoint.
        const double fit = std::max(journey.neighborhood_width / aspectValue,
            FOCAL * .65 *
                std::max({std::abs(delta.x) / aspectValue, std::abs(delta.y), std::abs(delta.z)}));
        // Cruise clearance is local and translation-invariant, never proportional
        // to an absolute orbital radius or a distant workspace number.
        const double localAltitude =
            ((6 * radiusValue) + (2 * std::abs(options.elevation)) + (3 * spacing(options))) *
            std::max(1.0, 1 / aspectValue);
        const double pullback =
            reveal * approach * (solar ? localAltitude : (2 * radiusValue) + fit);
        // A bounded sideways orbital arc makes small solar hops genuinely spatial,
        // while preserving exact native endpoint projection and reversible evaluation.
        const Vec3 lateral = hyprimate::vec_normalized(
            Vec3{.x = -delta.y, .y = delta.x, .z = 0}, 1e-12, Vec3{.x = 0, .y = 0, .z = 1});
        const double arc = solar ? spacing(options) * .65 * reveal * approach : 0;
        const Vec3 camera{
            .x = lateral.x * arc, .y = lateral.y * arc, .z = radiusValue + FOCAL + pullback};
        // The near-camera phase reserves real time for bending/unbending, while
        // the coverage floor prevents any small distant body becoming a plate.
        // Both motions overlap and both endpoint ages use the same quintic law.
        const auto curvature = [&](Vec3 anchor, double age) {
            const Vec3 relative = hyprimate::vec_add(anchor, hyprimate::vec_scale(centerValue, -1));
            const double distance = hyprimate::vec_length(
                hyprimate::vec_add(camera, hyprimate::vec_scale(relative, -1)));
            const double coverage = FOCAL / std::max(.001, distance - radiusValue);
            return std::max(smooth(unit((1 - coverage) / .18)), smooth(unit(age / .15)));
        };
        const double sourceCurvature = curvature(journey.source_center, position);
        const double destinationCurvature = curvature(journey.destination_center, 1 - position);
        const double aim = .30 + (.70 * smooth(unit((position - .32) / .36)));
        const Vec3 remaining =
            hyprimate::vec_add(journey.destination_center, hyprimate::vec_scale(centerValue, -1));
        const double lead = solar ? std::min(1.0,
                                        .4 * spacing(options) * std::min(1.0, aspectValue) /
                                            std::max(hyprimate::vec_length(remaining), .001))
                                  : 1;
        const Vec3 target = solar ? hyprimate::vec_scale(remaining, aim * reveal * lead)
                                  : hyprimate::vec_scale(delta, aim * (1 - travel) * reveal);
        const double sign = direction_between(journey.from.numbered,
                                journey.to.numbered,
                                journey.from.special,
                                journey.to.special) == Direction::Forward
                                ? 1.0
                                : -1.0;
        const double ANGLE =
            options.rotation_enabled ? options.rotation_limit * envelope * sign : 0;
        const double near = .01 + (pullback * .01);
        const double far = std::max(100.0, 4 * (radiusValue + pullback + FOCAL));
        const auto sourceRotation = rotation(ANGLE);
        auto destination_rotation = sourceRotation;
        destination_rotation[2] = -destination_rotation[2];
        destination_rotation[6] = -destination_rotation[6];
        const double depthA = -(far + near) / (far - near);
        const double depthB = -2 * far * near / (far - near);
        const auto scalar = [](double value) { return static_cast<float>(value); };
        const Vec3 back =
            hyprimate::vec_normalized(hyprimate::vec_add(camera, hyprimate::vec_scale(target, -1)),
                1e-12,
                Vec3{.x = 0, .y = 0, .z = 1});
        const Vec3 right =
            hyprimate::vec_normalized(hyprimate::vec_cross({.x = 0, .y = 1, .z = 0}, back),
                1e-12,
                Vec3{.x = 0, .y = 0, .z = 1});
        const Vec3 vertical = hyprimate::vec_cross(back, right);
        const double translateX = -hyprimate::vec_dot(right, camera);
        const double translateY = -hyprimate::vec_dot(vertical, camera);
        const double translateZ = -hyprimate::vec_dot(back, camera);
        // Perspective * look-at; only the aim leads, never the direct translation.
        const std::array<float, 16> viewProjection{scalar(FOCAL / aspectValue * right.x),
            scalar(FOCAL * vertical.x),
            scalar(depthA * back.x),
            scalar(-back.x),
            scalar(FOCAL / aspectValue * right.y),
            scalar(FOCAL * vertical.y),
            scalar(depthA * back.y),
            scalar(-back.y),
            scalar(FOCAL / aspectValue * right.z),
            scalar(FOCAL * vertical.z),
            scalar(depthA * back.z),
            scalar(-back.z),
            scalar(FOCAL / aspectValue * translateX),
            scalar(FOCAL * translateY),
            scalar((depthA * translateZ) + depthB),
            scalar(-translateZ)};
        // camera-to-world * inverse(perspective), analytic even while the aim changes.
        const std::array<float, 16> inverse{scalar(aspectValue / FOCAL * right.x),
            scalar(aspectValue / FOCAL * right.y),
            scalar(aspectValue / FOCAL * right.z),
            0,
            scalar(vertical.x / FOCAL),
            scalar(vertical.y / FOCAL),
            scalar(vertical.z / FOCAL),
            0,
            scalar(camera.x / depthB),
            scalar(camera.y / depthB),
            scalar(camera.z / depthB),
            scalar(1 / depthB),
            scalar(-back.x + (camera.x * depthA / depthB)),
            scalar(-back.y + (camera.y * depthA / depthB)),
            scalar(-back.z + (camera.z * depthA / depthB)),
            scalar(depthA / depthB)};
        return {.world_origin = centerValue,
            .camera_position = camera,
            .camera_target = target,
            .source_center =
                hyprimate::vec_add(journey.source_center, hyprimate::vec_scale(centerValue, -1)),
            .destination_center = hyprimate::vec_add(
                journey.destination_center, hyprimate::vec_scale(centerValue, -1)),
            .view_projection = viewProjection,
            .inverse_view_projection = inverse,
            .source_rotation = sourceRotation,
            .destination_rotation = destination_rotation,
            .source_curvature = sourceCurvature,
            .destination_curvature = destinationCurvature,
            .endpoint_envelope = envelope,
            .travel_progress = travel,
            .radius = radiusValue,
            .coverage = options.planet_coverage,
            .aspect = aspectValue};
    }

    SurfaceVertex make_surface_vertex(
        double coord_u, double coord_v, double aspect, double radius, double coverage) {
        coord_u = unit(coord_u);
        coord_v = unit(coord_v);
        aspect = positive(aspect, 1);
        radius = positive(radius, 1);
        coverage = std::clamp(finite(coverage, .7), .001, 1.0);
        const auto sphere = project_surface({.u = coord_u,
            .v = coord_v,
            .aspect = aspect,
            .radius = radius,
            .coverage = coverage,
            .curvature = 1,
            .rotation = {1, 0, 0, 0, 1, 0, 0, 0, 1}});
        return {.flat_position = {static_cast<float>(((2 * coord_u) - 1) * aspect),
                    static_cast<float>(1 - (2 * coord_v)),
                    static_cast<float>(radius)},
            .sphere_position = {static_cast<float>(sphere.position.x),
                static_cast<float>(sphere.position.y),
                static_cast<float>(sphere.position.z)},
            .uv = {static_cast<float>(coord_u), static_cast<float>(coord_v)}};
    }

    SurfacePoint project_surface(const SurfaceProjection &projection) {
        const double coordU = unit(projection.u);
        const double coordV = unit(projection.v);
        const double aspectValue = positive(projection.aspect, 1);
        const double radiusValue = positive(projection.radius, 1);
        const double coverageValue = std::clamp(finite(projection.coverage, .7), .001, 1.0);
        const auto &rotation_matrix = projection.rotation;
        const double curvatureValue = unit(projection.curvature);
        const double nativeX = (2 * coordU) - 1;
        const double nativeY = 1 - (2 * coordV);
        // Monotone cubic redistribution preserves coverage and the desktop's
        // centre aspect without introducing an interior material boundary.
        const double cx = coverageValue * std::min(1.0, aspectValue);
        const double cy = coverageValue * std::min(1.0, 1 / aspectValue);
        const double xValue = nativeX * (cx + (1 - cx) * nativeX * nativeX);
        const double yValue = nativeY * (cy + (1 - cy) * nativeY * nativeY);
        const double rootX = std::sqrt(std::max(0.0, 1 - (.5 * yValue * yValue)));
        const double rootY = std::sqrt(std::max(0.0, 1 - (.5 * xValue * xValue)));
        const double zValue =
            std::sqrt(std::max(0.0, (1 - xValue * xValue) * (1 - yValue * yValue)));
        const Vec3 sphere{.x = radiusValue * xValue * rootX,
            .y = radiusValue * yValue * rootY,
            .z = radiusValue * zValue};
        const Vec3 surface{
            .x = ((1 - curvatureValue) * aspectValue * nativeX) + curvatureValue * sphere.x,
            .y = ((1 - curvatureValue) * nativeY) + curvatureValue * sphere.y,
            .z = radiusValue * (1 - curvatureValue + curvatureValue * zValue)};
        const double dx = cx + (3 * (1 - cx) * nativeX * nativeX);
        const double dy = cy + (3 * (1 - cy) * nativeY * nativeY);
        const double xx =
            ((1 - curvatureValue) * aspectValue) + (curvatureValue * radiusValue * dx * rootX);
        const double xy = -curvatureValue * radiusValue * xValue * yValue * dy / (2 * rootX);
        const double yx = -curvatureValue * radiusValue * yValue * xValue * dx / (2 * rootY);
        const double yy = (1 - curvatureValue) + (curvatureValue * radiusValue * dy * rootY);
        const double zx = -curvatureValue * radiusValue * xValue * (1 - yValue * yValue) * dx;
        const double zy = -curvatureValue * radiusValue * yValue * (1 - xValue * xValue) * dy;
        const Vec3 crossed{.x = (yx * zy) - (zx * yy),
            .y = (zx * xy) - (xx * zy),
            .z = ((xx * yy) - (yx * xy)) * zValue};
        const Vec3 normalValue =
            curvatureValue == 0
                ? Vec3{.z = 1}
                : (hyprimate::vec_length(crossed) > 1e-6
                          ? hyprimate::vec_normalized(crossed, 1e-12, Vec3{.x = 0, .y = 0, .z = 1})
                          : hyprimate::vec_normalized(sphere, 1e-12, Vec3{.x = 0, .y = 0, .z = 1}));
        // The material's orientation is a Y rotation; bend and orientation share one amount.
        const double angle = std::atan2(rotation_matrix[6], rotation_matrix[0]) * curvatureValue;
        const double cosine = std::cos(angle);
        const double sine = std::sin(angle);
        const auto rotate = [cosine, sine](Vec3 point) {
            return Vec3{.x = (cosine * point.x) + (sine * point.z),
                .y = point.y,
                .z = (-sine * point.x) + (cosine * point.z)};
        };
        const Vec3 worldNormal = rotate(normalValue);
        return {.position = hyprimate::vec_add(projection.center,
                    hyprimate::vec_add(rotate(surface),
                        hyprimate::vec_scale(
                            worldNormal, finite(projection.elevation, 0) * curvatureValue))),
            .normal = worldNormal};
    }

    std::array<float, 3> neighbor_tint(std::uint64_t placement,
        double live_mix,
        bool current_shared,
        bool previous_shared,
        double envelope) {
        const double mix = std::clamp(finite(live_mix, 1), 0.0, 1.0);
        const double current = current_shared ? 1 : 0;
        const double previous = previous_shared ? 1 : 0;
        const double shade = mix < 1 ? (previous * (1 - mix)) + (current * mix) : current;
        const double scalar = (.04 + (.04 * shade)) * unit(envelope);
        std::array<double, 3> tint{};
        tint[placement % 3] = -scalar;
        tint[((placement / 3) + 1) % 3] -= scalar * .5;
        return {
            static_cast<float>(tint[0]), static_cast<float>(tint[1]), static_cast<float>(tint[2])};
    }

    std::optional<FloatingWindowFrame> floating_window_frame(const SurfaceProjection &projection) {
        const auto anchorValue = project_surface(projection);
        auto east_projection = projection;
        east_projection.u += .001;
        east_projection.elevation = 0;
        auto west_projection = projection;
        west_projection.u -= .001;
        west_projection.elevation = 0;
        const Vec3 span = hyprimate::vec_subtract(
            project_surface(east_projection).position, project_surface(west_projection).position);
        const double length = hyprimate::vec_length(span);
        if (length <= 1e-6) {
            return std::nullopt;
        }
        const Vec3 rightValue = hyprimate::vec_scale(span, 1 / length);
        return FloatingWindowFrame{.anchor = anchorValue,
            .right = rightValue,
            .up = hyprimate::vec_cross(anchorValue.normal, rightValue)};
    }
}  // namespace hyprimate::workspace::planet_hop
