#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <numbers>
#include <span>

#include "window/bubble/Bubble.hpp"
#include "window/bubble/BubbleCurl.hpp"
#include "window/bubble/BubbleHoleGeometry.hpp"
#include "window/bubble/BubbleRuptureEvents.hpp"
#include "window/bubble/BubbleSheets.hpp"

namespace hyprimate {
    using detail::basis;
    using detail::BurstEvent;
    using detail::collapse;
    using detail::normalize;
    using detail::PI_VALUE;
    using detail::radius_at;
    namespace {
        BubbleHole sheet_hole(
            const BubbleSurface &surface, const BubbleSheet &sheet, std::size_t index) {
            BubbleHole hole = surface.holes[index];
            hole.radius = sheet.radii[index];
            for (std::size_t mode = 0; mode < hole.amplitude.size(); ++mode) {
                hole.amplitude.at(mode) =
                    sheet.onsets[index] * (.014 - (.002 * static_cast<double>(mode)));
            }
            return hole;
        }
        Vec3 sheet_material(
            const BubbleSurface &surface, const BubbleHole &hole, double phi, double fraction) {
            const double radius = std::min(surface.half_size.x, surface.half_size.y);
            const double boundary = bubble_hole_boundary(hole, phi);
            const double widthValue =
                bubble_curl_section(surface, hole, boundary * (surface.spherical ? radius : 1), phi)
                    .width;
            const double distance =
                boundary + ((1 - fraction) * widthValue / (surface.spherical ? radius : 1));
            if (!surface.spherical) {
                return {
                    .x = hole.centre.x + (distance * std::cos(phi)),
                    .y = hole.centre.y + (distance * std::sin(phi)),
                    .z = 0,
                };
            }
            Vec3 basis_first;
            Vec3 basis_second;
            basis(hole.centre, basis_first, basis_second);
            const Vec3 dir{
                .x = (basis_first.x * std::cos(phi)) + (basis_second.x * std::sin(phi)),
                .y = (basis_first.y * std::cos(phi)) + (basis_second.y * std::sin(phi)),
                .z = (basis_first.z * std::cos(phi)) + (basis_second.z * std::sin(phi)),
            };
            return {
                .x = (hole.centre.x * std::cos(distance)) + (dir.x * std::sin(distance)),
                .y = (hole.centre.y * std::cos(distance)) + (dir.y * std::sin(distance)),
                .z = (hole.centre.z * std::cos(distance)) + (dir.z * std::sin(distance)),
            };
        }
        Vec3 rotate(Vec3 value, Vec3 axis, double angle) {
            const double cosine = std::cos(angle);
            const double sine = std::sin(angle);
            const double dotProduct = vec_dot(axis, value);
            const Vec3 crossProduct = vec_cross(axis, value);
            return {
                .x = (value.x * cosine) + (crossProduct.x * sine) +
                     (axis.x * dotProduct * (1 - cosine)),
                .y = (value.y * cosine) + (crossProduct.y * sine) +
                     (axis.y * dotProduct * (1 - cosine)),
                .z = (value.z * cosine) + (crossProduct.z * sine) +
                     (axis.z * dotProduct * (1 - cosine)),
            };
        }
    }  // namespace

    bool bubble_sheet_contains(
        const BubbleSurface &surface, const BubbleSheet &sheet, Vec3 material) {
        if (sheet.hole >= std::min(surface.hole_count, K_BUBBLE_HOLES)) {
            return false;
        }
        const auto holeValue = sheet_hole(surface, sheet, sheet.hole);
        const double radiusValue = std::min(surface.half_size.x, surface.half_size.y);
        if (radiusValue <= 0) {
            return false;
        }
        const double phiValue = bubble_hole_azimuth(holeValue, material, surface.spherical);
        const double holeBoundary = bubble_hole_boundary(holeValue, phiValue);
        const double holeDistance =
            surface.spherical
                ? std::acos(std::clamp(vec_dot(material, holeValue.centre), -1.0, 1.0))
                : std::hypot(material.x - holeValue.centre.x, material.y - holeValue.centre.y);
        const double curlWidth = bubble_curl_section(
            surface, holeValue, holeBoundary * (surface.spherical ? radiusValue : 1), phiValue)
                                     .width;
        if (curlWidth <= 0) {
            return false;
        }
        const double fraction =
            1 - ((holeDistance - holeBoundary) * (surface.spherical ? radiusValue : 1) / curlWidth);
        if (fraction < 0 || fraction > 1) {
            return false;
        }
        const double limit =
            sheet.half_angle *
            (.82 + (.14 * std::sin(PI_VALUE * fraction)) +
                (.04 * std::sin((3 * PI_VALUE * fraction) + holeValue.phase.front())));
        if (std::abs(std::remainder(phiValue - sheet.phi, 2 * PI_VALUE)) > limit) {
            return false;
        }
        const double ownRank = 1 - fraction;
        const auto *radius = sheet.radii.data();
        for (std::size_t i = 0; i < std::min(surface.hole_count, K_BUBBLE_HOLES); ++i, ++radius) {
            if (i == sheet.hole || *radius <= 0) {
                continue;
            }
            const auto other = sheet_hole(surface, sheet, i);
            const double otherPhi = bubble_hole_azimuth(other, material, surface.spherical);
            const double boundary = bubble_hole_boundary(other, otherPhi);
            const double distance =
                surface.spherical
                    ? std::acos(std::clamp(vec_dot(material, other.centre), -1.0, 1.0))
                    : std::hypot(material.x - other.centre.x, material.y - other.centre.y);
            const double widthValue = bubble_curl_section(
                surface, other, boundary * (surface.spherical ? radiusValue : 1), otherPhi)
                                          .width;
            if (widthValue <= 0) {
                continue;
            }
            const double rank =
                (distance - boundary) * (surface.spherical ? radiusValue : 1) / widthValue;
            if (rank >= 0 && rank <= 1 && (rank < ownRank || (rank == ownRank && i < sheet.hole))) {
                return false;
            }
        }
        return true;
    }

    BubbleCurlSample bubble_sheet_sample(
        const BubbleSurface &surface, const BubbleSheet &sheet, double phi, double fraction) {
        auto sample =
            bubble_peel_sample(surface, sheet_hole(surface, sheet, sheet.hole), phi, fraction);
        Vec3 relative{
            .x = sample.position.x - sheet.pivot.x,
            .y = sample.position.y - sheet.pivot.y,
            .z = sample.position.z - sheet.pivot.z,
        };
        relative = rotate(relative, sheet.axis, sheet.rotation);
        sample.position = {
            .x = sheet.pivot.x + sheet.translation.x + (relative.x * sheet.scale),
            .y = sheet.pivot.y + sheet.translation.y + (relative.y * sheet.scale),
            .z = sheet.pivot.z + sheet.translation.z + (relative.z * sheet.scale),
        };
        sample.normal = rotate(sample.normal, sheet.axis, sheet.rotation);
        return sample;
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): Preserve candidate order and sheet
    // geometry FP evaluation.
    std::size_t bubble_sheets(const BubbleSurface &surface, std::span<BubbleSheet> out) {
        const std::size_t holeCount = std::min(surface.hole_count, K_BUBBLE_HOLES);
        const double radiusValue = std::min(surface.half_size.x, surface.half_size.y);
        if (!surface.closing || holeCount == 0 || surface.speed <= 0 || surface.rate <= 0 ||
            radiusValue <= 0 || out.empty()) {
            return 0;
        }
        const auto &events = collapse(surface);
        struct Candidate {
            const BurstEvent *event;
            double birth;
            std::size_t source, other;
        };
        const auto candidateFor = [&](const BurstEvent &event) {
            const Vec3 point = surface.spherical ? normalize(event.position) : event.position;
            std::size_t source = 0;
            std::size_t other = holeCount;
            if (event.id != 1200) {
                source = (event.id - 1000) / 20;
                other = ((event.id - 1000) % 20) / 5;
            } else {
                double first = 1e100;
                std::size_t index = 0;
                for (const auto &hole : std::span(surface.holes).first(holeCount)) {
                    const std::size_t holeIndex = index++;
                    const double arrivalDistance =
                        surface.spherical
                            ? std::acos(std::clamp(vec_dot(point, hole.centre), -1.0, 1.0))
                            : std::hypot(point.x - hole.centre.x, point.y - hole.centre.y);
                    const double arrival = hole.start + (arrivalDistance / surface.speed);
                    if (arrival < first) {
                        first = arrival;
                        source = holeIndex;
                    }
                }
            }
            const auto widthAt = [&](std::size_t hole_index) {
                BubbleHole current_hole = surface.holes[hole_index];
                current_hole.radius = radius_at(surface, current_hole, event.time);
                const double onset = smoothstep(.012, .045, event.time - current_hole.start);
                for (std::size_t mode = 0; mode < current_hole.amplitude.size(); ++mode) {
                    current_hole.amplitude.at(mode) =
                        onset * (.014 - (.002 * static_cast<double>(mode)));
                }
                const double phi = bubble_hole_azimuth(current_hole, point, surface.spherical);
                return bubble_curl_section(surface,
                    current_hole,
                    bubble_hole_boundary(current_hole, phi) * (surface.spherical ? radiusValue : 1),
                    phi)
                    .width;
            };
            double width = widthAt(source);
            if (other < holeCount) {
                width = .5 * (width + widthAt(other));
            }
            const double birthValue = std::max(surface.holes[source].start,
                event.time -
                    (.55 * width / (surface.speed * (surface.spherical ? radiusValue : 1))));
            return Candidate{
                .event = &event, .birth = birthValue, .source = source, .other = other};
        };
        std::array<Candidate, K_BUBBLE_MAX_SHEETS> candidates{};
        std::size_t total = 0;
        const auto insert = [&](const BurstEvent &event) {
            const auto candidate = candidateFor(event);
            auto *cursor = std::next(candidates.data(), static_cast<std::ptrdiff_t>(total++));
            while (cursor != candidates.data()) {
                auto *const previous = std::prev(cursor);
                if (previous->birth > candidate.birth ||
                    (previous->birth == candidate.birth &&
                        previous->event->id > candidate.event->id)) {
                    *cursor = *previous;
                    cursor = previous;
                } else {
                    break;
                }
            }
            *cursor = candidate;
        };
        for (const auto &merge :
            std::span(events.merges).first(std::min(events.merge_count, events.merges.size()))) {
            insert(merge);
        }
        const BurstEvent final{.position = events.position, .time = events.time, .id = 1200};
        insert(final);
        const auto sheets = out.first(std::min(out.size(), K_BUBBLE_MAX_SHEETS));
        std::size_t count = 0;
        auto sheet_out = sheets.begin();
        // Try the other side of a neck only if the first owns no visible material.
        for (std::size_t attempt = 0; attempt < total * 2 && count < sheets.size(); ++attempt) {
            const auto &candidate = candidates[attempt / 2];
            const auto &event = *candidate.event;
            const bool alternate = attempt % 2 != 0;
            if (alternate &&
                (event.id == 1200 || (count > 0 && std::prev(sheet_out)->id == event.id))) {
                continue;
            }
            const Vec3 pointValue = surface.spherical ? normalize(event.position) : event.position;
            const std::size_t sourceValue = alternate ? candidate.other : candidate.source;
            double phi =
                bubble_hole_azimuth(surface.holes[sourceValue], pointValue, surface.spherical);
            BubbleSheet sheet;
            sheet.id = event.id;
            sheet.hole = sourceValue;
            sheet.birth = candidate.birth;
            if (sheet.birth > surface.clock || sheet.birth >= 1) {
                continue;
            }
            sheet.phi = phi;
            auto *radius = sheet.radii.data();
            auto *onset = sheet.onsets.data();
            for (const auto &hole : std::span(surface.holes).first(holeCount)) {
                *radius = radius_at(surface, hole, sheet.birth);
                ++radius;
                *onset = smoothstep(.012, .045, sheet.birth - hole.start);
                ++onset;
            }
            const auto holeValue = sheet_hole(surface, sheet, sourceValue);
            const double boundary = bubble_hole_boundary(holeValue, phi);
            const double widthValue = bubble_curl_section(
                surface, holeValue, boundary * (surface.spherical ? radiusValue : 1), phi)
                                          .width;
            if (widthValue <= 0 || (surface.spherical && boundary >= PI_VALUE)) {
                continue;
            }
            sheet.half_angle = std::min(.35,
                std::clamp(.11 * radiusValue, 16.0, 40.0) /
                    std::max((boundary * (surface.spherical ? radiusValue : 1)) + (.5 * widthValue),
                        1.0));
            bool available = false;
            // Centre the piece on surviving material, not on an occluded sliver's empty pivot.
            for (const double offset : {0.0, -1.0 / 3, 1.0 / 3, -2.0 / 3, 2.0 / 3}) {
                const double trialPhi = phi + (sheet.half_angle * offset);
                const Vec3 materialPoint = sheet_material(surface, holeValue, trialPhi, .5);
                if (!surface.spherical) {
                    const double cornerValue = std::clamp(surface.corner, 0.0, radiusValue);
                    const double cornerX = std::max(
                        std::abs(materialPoint.x) - (surface.half_size.x - cornerValue), 0.0);
                    const double cornerY = std::max(
                        std::abs(materialPoint.y) - (surface.half_size.y - cornerValue), 0.0);
                    if (std::abs(materialPoint.x) > surface.half_size.x ||
                        std::abs(materialPoint.y) > surface.half_size.y ||
                        (cornerX * cornerX) + (cornerY * cornerY) > cornerValue * cornerValue) {
                        continue;
                    }
                }
                bool valid = bubble_sheet_contains(surface, sheet, materialPoint);
                const auto *radius = sheet.radii.data();
                for (std::size_t i = 0; i < holeCount && valid; ++i, ++radius) {
                    if (i == sourceValue || *radius <= 0) {
                        continue;
                    }
                    const auto priorValue = sheet_hole(surface, sheet, i);
                    const double distance =
                        surface.spherical
                            ? std::acos(
                                  std::clamp(vec_dot(materialPoint, priorValue.centre), -1.0, 1.0))
                            : std::hypot(materialPoint.x - priorValue.centre.x,
                                  materialPoint.y - priorValue.centre.y);
                    const double priorPhi =
                        bubble_hole_azimuth(priorValue, materialPoint, surface.spherical);
                    if (distance < bubble_hole_boundary(priorValue, priorPhi)) {
                        valid = false;
                    }
                }
                auto prior = sheets.begin();
                for (std::size_t i = 0; i < count && valid; ++i, ++prior) {
                    if (prior->birth <= sheet.birth &&
                        bubble_sheet_contains(surface, *prior, materialPoint)) {
                        valid = false;
                    }
                }
                if (valid) {
                    phi = sheet.phi = trialPhi;
                    available = true;
                    break;
                }
            }
            if (!available) {
                continue;
            }
            sheet.pivot = bubble_peel_sample(surface, holeValue, phi, .5).position;
            const Vec3 before = bubble_peel_sample(surface, holeValue, phi - .001, .5).position;
            const Vec3 after = bubble_peel_sample(surface, holeValue, phi + .001, .5).position;
            sheet.axis = normalize(
                {.x = after.x - before.x, .y = after.y - before.y, .z = after.z - before.z});
            sheet.age = std::max(0.0, (surface.clock - sheet.birth) / surface.rate);
            sheet.life = std::min(.16, (1 - sheet.birth) / surface.rate);
            const double lifeFraction =
                sheet.life > 0 ? std::clamp(sheet.age / sheet.life, 0.0, 1.0) : 1;
            sheet.scale = 1 - smoothstep(0, 1, lifeFraction);
            sheet.rotation = 2.2 * lifeFraction;
            const auto root = bubble_peel_sample(surface, holeValue, phi, 0).position;
            const Vec3 outward = normalize({
                .x = root.x -
                     (surface.spherical ? holeValue.centre.x * radiusValue : holeValue.centre.x),
                .y = root.y -
                     (surface.spherical ? holeValue.centre.y * radiusValue : holeValue.centre.y),
                .z = surface.spherical ? root.z - (holeValue.centre.z * radiusValue) : 0,
            });
            const double travel =
                std::min(.16 * radiusValue, 80.0) * (1 - std::exp(-sheet.age / .08));
            sheet.translation = {
                .x = outward.x * travel,
                .y = (outward.y * travel) + (.04 * radiusValue * lifeFraction * lifeFraction),
                .z = (outward.z * travel) + (.05 * radiusValue * lifeFraction),
            };
            *sheet_out++ = sheet;
            ++count;
        }
        return count;
    }

}  // namespace hyprimate
