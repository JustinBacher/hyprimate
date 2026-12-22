#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "window/bubble/Bubble.hpp"
#include "window/bubble/BubbleHoleGeometry.hpp"

namespace hyprimate {

    struct BubbleCurlSection {
        double width = 0, turn = 0;
    };

    struct BubbleCurlSample {
        Vec3 position{}, normal{};
    };

    inline BubbleCurlSection bubble_curl_section(
        const BubbleSurface &surface, const BubbleHole &hole, double physical_radius, double phi) {
        constexpr double piValue = std::numbers::pi;
        const double radius = std::min(surface.half_size.x, surface.half_size.y);
        if (radius <= 0) {
            return {};
        }
        double width = std::max(0.0, std::min({64.0, .24 * radius, .45 * physical_radius})) *
                       std::clamp(surface.aureole, 0.0, 1.0);
        if (surface.spherical) {
            width = std::min(width, std::max(0.0, (piValue * radius) - physical_radius));
        }
        const double fraction =
            std::clamp(((physical_radius / radius) - .04) / (.85 - .04), 0.0, 1.0);
        return {
            .width = width,
            .turn = std::max(.8,
                1 + 3.8 * fraction * fraction * (3 - 2 * fraction) +
                    .65 * std::sin((3 * phi) + std::get<0>(hole.phase)) +
                    .35 * std::sin((7 * phi) + std::get<1>(hole.phase))),
        };
    }

    inline BubbleCurlSample bubble_curl_sample(
        Vec3 base, Vec3 outward, Vec3 normal, BubbleCurlSection section, double fraction) {
        const double theta = fraction * section.turn;
        const double arcRadius = section.turn != 0 ? section.width / section.turn : 0;
        const double along = -arcRadius * std::sin(theta);
        const double lift = arcRadius * (1 - std::cos(theta));
        const double cosine = std::cos(theta);
        const double sine = std::sin(theta);
        return {
            .position =
                {
                    .x = base.x + (outward.x * along) + (normal.x * lift),
                    .y = base.y + (outward.y * along) + (normal.y * lift),
                    .z = base.z + (outward.z * along) + (normal.z * lift),
                },
            .normal =
                {
                    .x = (normal.x * cosine) + (outward.x * sine),
                    .y = (normal.y * cosine) + (outward.y * sine),
                    .z = (normal.z * cosine) + (outward.z * sine),
                },
        };
    }

    inline BubbleCurlSample bubble_peel_sample(
        const BubbleSurface &surface, const BubbleHole &hole, double phi, double fraction) {
        const double radius = std::min(surface.half_size.x, surface.half_size.y);
        const double boundary = bubble_hole_boundary(hole, phi);
        const auto section =
            bubble_curl_section(surface, hole, boundary * (surface.spherical ? radius : 1), phi);
        Vec3 direction{.x = std::cos(phi), .y = std::sin(phi), .z = 0};
        Vec3 normal{.x = 0, .y = 0, .z = 1};
        Vec3 base{};
        if (surface.spherical && radius > 0) {
            const Vec3 centreValue = hole.centre;
            Vec3 basis_first;
            Vec3 basis_second;
            detail::spherical_hole_frame(centreValue, basis_first, basis_second, false);
            direction = {
                .x = (basis_first.x * std::cos(phi)) + (basis_second.x * std::sin(phi)),
                .y = (basis_first.y * std::cos(phi)) + (basis_second.y * std::sin(phi)),
                .z = (basis_first.z * std::cos(phi)) + (basis_second.z * std::sin(phi)),
            };
            const double root = boundary + (section.width / radius);
            normal = {
                .x = (centreValue.x * std::cos(root)) + (direction.x * std::sin(root)),
                .y = (centreValue.y * std::cos(root)) + (direction.y * std::sin(root)),
                .z = (centreValue.z * std::cos(root)) + (direction.z * std::sin(root)),
            };
            direction = {
                .x = (-centreValue.x * std::sin(root)) + (direction.x * std::cos(root)),
                .y = (-centreValue.y * std::sin(root)) + (direction.y * std::cos(root)),
                .z = (-centreValue.z * std::sin(root)) + (direction.z * std::cos(root)),
            };
            base = {.x = radius * normal.x, .y = radius * normal.y, .z = radius * normal.z};
        } else {
            base = {
                .x = hole.centre.x + (direction.x * (boundary + section.width)),
                .y = hole.centre.y + (direction.y * (boundary + section.width)),
                .z = 0,
            };
        }
        return bubble_curl_sample(base, direction, normal, section, fraction);
    }

}  // namespace hyprimate
