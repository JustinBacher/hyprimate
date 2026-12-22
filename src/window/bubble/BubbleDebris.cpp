#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <numbers>
#include <ranges>
#include <span>
#include <type_traits>

#include "shared/Core.hpp"
#include "window/bubble/Bubble.hpp"
#include "window/bubble/BubbleCurl.hpp"
#include "window/bubble/BubbleHoleGeometry.hpp"
#include "window/bubble/BubbleRupture.hpp"
#include "window/bubble/BubbleRuptureEvents.hpp"

namespace hyprimate {
    using detail::basis;
    using detail::collapse;
    using detail::PI_VALUE;
    using detail::radius_at;
    Box BubbleImpact::bounds(Vec2 frame_centre, double lifetime) const {
        if (!(radius > 0) || !(lifetime >= 0) || !std::isfinite(drift.x) ||
            !std::isfinite(drift.y)) {
            return {};
        }
        const double extent = radius * 1.3 + std::hypot(drift.x, drift.y) * lifetime + 2.0;
        const Box box{.x = (frame_centre.x + position.x) - extent,
            .y = (frame_centre.y + position.y) - extent,
            .w = extent * 2,
            .h = extent * 2};
        return is_usable(box) && std::isfinite(box.x + box.w) && std::isfinite(box.y + box.h)
                   ? box
                   : Box{};
    }

    namespace {
        struct ImpactOutput {
            std::span<BubbleImpact> impacts;
            std::span<std::uint32_t> ids;
            std::size_t count = 0;

            [[nodiscard]] bool candidate(std::uint32_t) const {
                return true;
            }
            [[nodiscard]] bool has_capacity() const {
                return count < impacts.size() && count < K_BUBBLE_MAX_IMPACTS;
            }
            void append(const BubbleImpact &impact, std::uint32_t id) {
                if (count < ids.size()) ids[count] = id;
                impacts[count++] = impact;
            }
        };

        struct ParticleOutput {
            std::span<BubbleParticle> particles;
            std::span<detail::IdentifiedParticle> identified;
            std::span<const std::uint32_t> impact_ids;
            std::size_t count = 0;

            [[nodiscard]] bool candidate(std::uint32_t id) const {
                return std::ranges::find(impact_ids, id) != impact_ids.end();
            }
            void append(const BubbleParticle &particle, std::uint32_t id) {
                if (count < particles.size()) {
                    particles[count++] = particle;
                } else if (count < identified.size()) {
                    identified[count++] = {.particle = particle, .id = id};
                }
            }
        };
    }  // namespace

    // The same trajectory math feeds two consumers with distinct output contracts.
    // Callers run the cache's impact traversal first and pass its IDs to the particle traversal.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): Preserve RNG and FP order.
    template <class Output>
    static std::size_t debris(const BubbleSurface &surface, Output output) {
        constexpr bool impact = std::is_same_v<Output, ImpactOutput>;
        if (!surface.closing || surface.speed <= 0 || surface.rate <= 0 ||
            surface.half_size.x <= 0 || surface.half_size.y <= 0) {
            return 0;
        }
        if constexpr (!impact) {
            bool started = false;
            for (const auto &hole :
                std::span(surface.holes).first(std::min(surface.hole_count, K_BUBBLE_HOLES))) {
                started |= surface.clock > hole.start;
            }
            if (!started) {
                return 0;
            }
        }
        std::size_t hole_index = 0;
        for (const auto &hole :
            std::span(surface.holes).first(std::min(surface.hole_count, K_BUBBLE_HOLES))) {
            const std::size_t holeIndex = hole_index++;
            const double minHalf = std::min(surface.half_size.x, surface.half_size.y);
            const double threshold =
                std::max(24.0, .08 * minHalf) / (surface.spherical ? surface.half_size.x : 1);
            if (!impact && hole.radius < threshold) {
                continue;
            }
            const double transientValue = surface.spherical ? .05 : .075;
            const double unitsPerPixel = surface.spherical ? 1 / surface.half_size.x : 1;
            std::uint64_t hole_rng =
                surface.debris ^ (holeIndex * 0x9e3779b97f4a7c15ULL) ^ 0x94d049bb133111ebULL;
            const int fingerCount = 14 + static_cast<int>(13 * unit_draw(hole_rng));
            Vec3 basis_first{};
            Vec3 basis_second{};
            if (surface.spherical) {
                basis(hole.centre, basis_first, basis_second);
            }
            for (int finger = 0; finger < fingerCount; ++finger) {
                if (impact && output.count >= (surface.spherical ? 3U : 2U)) {
                    break;
                }
                std::uint64_t rng = surface.debris ^ (holeIndex * 0x9e3779b97f4a7c15ULL) ^
                                    (finger * 0xbf58476d1ce4e5b9ULL);
                if (unit_draw(rng) < .27) {
                    continue;
                }
                const double phiValue =
                    2 * PI_VALUE * (finger + (.9 * (unit_draw(rng) - .5))) / fingerCount;
                const int order = static_cast<int>(fingerCount * unit_draw(rng));
                const double siteRadius =
                    std::max(threshold, (order + 1) * 50 / (2 * PI_VALUE) * unitsPerPixel);
                if (!impact && hole.radius < siteRadius) {
                    continue;
                }
                const double target = siteRadius / surface.speed;
                double onset_age = target + transientValue;
                for (int i = 0; i < 4; ++i) {
                    const double expAge = std::exp(-onset_age / transientValue);
                    onset_age -=
                        (onset_age - (transientValue * (1 - expAge)) - target) / (1 - expAge);
                }
                const double fingerStart = hole.start + onset_age;
                const double delayValue = .08 * surface.rate * unit_draw(rng);
                const double period = (.05 + (.04 * unit_draw(rng))) * surface.rate;
                const double length = 6 + (16 * unit_draw(rng));
                const double threadRadius = .4 + (.5 * unit_draw(rng));
                const double tilt = .7 * (unit_draw(rng) - .5);
                const double cosPhi = std::cos(phiValue);
                const double sinPhi = std::sin(phiValue);
                const Vec3 direction =
                    surface.spherical ? Vec3{.x = (basis_first.x * cosPhi) + (basis_second.x * sinPhi),
                                      .y = (basis_first.y * cosPhi) + (basis_second.y * sinPhi),
                                      .z = (basis_first.z * cosPhi) + (basis_second.z * sinPhi),}
                                : Vec3{.x = cosPhi, .y = sinPhi, .z = 0};
                double corrugation = 0;
                double current_corrugation = 0;
                const auto *phase = hole.phase.data();
                const auto *amplitude = hole.amplitude.data();
                std::size_t rim_mode = 0;
                for (const auto modeValue : K_BUBBLE_RIM_MODES) {
                    const double wave = std::cos((modeValue * phiValue) + *phase++);
                    corrugation += (.014 - (.002 * static_cast<double>(rim_mode++))) * wave;
                    current_corrugation += *amplitude++ * wave;
                }
                const auto pointAt = [&](double radius) {
                    if (!surface.spherical) {
                        return Vec3{
                            .x = hole.centre.x + (direction.x * radius),
                            .y = hole.centre.y + (direction.y * radius),
                            .z = 0,
                        };
                    }
                    const double radiusCosine = std::cos(radius);
                    const double radiusSine = std::sin(radius);
                    const double scale = surface.half_size.x;
                    return Vec3{
                        .x = scale * ((hole.centre.x * radiusCosine) + (direction.x * radiusSine)),
                        .y = scale * ((hole.centre.y * radiusCosine) + (direction.y * radiusSine)),
                        .z = scale * ((hole.centre.z * radiusCosine) + (direction.z * radiusSine)),
                    };
                };
                const auto edge = [&](double boundary) {
                    BubbleHole frozen = hole;
                    frozen.radius = boundary;
                    frozen.amplitude = {};
                    return bubble_peel_sample(surface, frozen, phiValue, 1).position;
                };
                const auto tipAt = [&](double boundary, Vec3 root) {
                    const Vec3 base = pointAt(boundary);
                    const Vec3 tip = pointAt(std::max(0.0, boundary - (length * unitsPerPixel)));
                    const double beadDeltaX = tip.x - base.x;
                    const double beadDeltaY = tip.y - base.y;
                    return Vec3{
                        .x = root.x + (beadDeltaX * std::cos(tilt)) - (beadDeltaY * std::sin(tilt)),
                        .y = root.y + (beadDeltaX * std::sin(tilt)) + (beadDeltaY * std::cos(tilt)),
                        .z = root.z + tip.z - base.z,
                    };
                };
                const double factor = .55 + (.4 * unit_draw(rng));
                const bool bead = unit_draw(rng) < .13;
                const double size =
                    bead ? 2.5 + (1.5 * unit_draw(rng)) : .8 + (1.7 * unit_draw(rng));
                const double maxLifetime =
                    (bead ? .18 + (.12 * unit_draw(rng)) : .08 + (.07 * unit_draw(rng))) *
                    surface.rate;
                const int satellites = 1 + static_cast<int>(unit_draw(rng) < .85);
                const double satelliteScale = .3 + (.2 * unit_draw(rng));
                const double scatter = .04 + (.08 * unit_draw(rng));
                for (int drop = 0; drop < 4; ++drop) {
                    const double firstDelay = std::max(delayValue, period * .35);
                    const double forming = std::min(period * .65, firstDelay + (drop * period));
                    const double birthValue = fingerStart + firstDelay + (drop * period);
                    const double lifetime = std::min(maxLifetime, .995 - birthValue);
                    if (lifetime <= 0) {
                        continue;
                    }
                    const double ageValue = surface.clock - birthValue;
                    if constexpr (!impact) {
                        if (ageValue >= -forming && ageValue < 0 && hole.radius > 0) {
                            const double currentRadius = hole.radius * (1 + current_corrugation);
                            const Vec3 rootValue = pointAt(currentRadius);
                            bool on_film = surface.spherical
                                               ? currentRadius < PI_VALUE
                                               : std::abs(rootValue.x) <= surface.half_size.x &&
                                                     std::abs(rootValue.y) <= surface.half_size.y;
                            const Vec3 positionValue = surface.spherical ? Vec3{.x = rootValue.x / surface.half_size.x,
                                                                .y = rootValue.y / surface.half_size.x,
                                                                .z = rootValue.z / surface.half_size.x,}
                                                          : rootValue;
                            const auto *prior_hole = surface.holes.data();
                            for (std::size_t other = 0;
                                on_film && other < std::min(surface.hole_count, K_BUBBLE_HOLES);
                                ++other, ++prior_hole) {
                                if (other == holeIndex || prior_hole->radius <= 0) {
                                    continue;
                                }
                                const auto &prior = *prior_hole;
                                if (surface.spherical) {
                                    const double alignment = vec_dot(positionValue, prior.centre);
                                    if (prior.radius * .94 >= PI_VALUE ||
                                        (prior.radius * .94 < PI_VALUE &&
                                            alignment > std::cos(prior.radius * .94)) ||
                                        ((prior.radius * 1.06 >= PI_VALUE ||
                                             alignment > std::cos(prior.radius * 1.06)) &&
                                            alignment >
                                                std::cos(std::min(PI_VALUE,
                                                    bubble_hole_boundary(prior,
                                                        bubble_hole_azimuth(
                                                            prior, positionValue, true)))))) {
                                        on_film = false;
                                    }
                                } else {
                                    const double rootDeltaX = rootValue.x - prior.centre.x;
                                    const double rootDeltaY = rootValue.y - prior.centre.y;
                                    const double distance = std::hypot(rootDeltaX, rootDeltaY);
                                    if (distance < prior.radius * 1.06 &&
                                        distance <
                                            bubble_hole_boundary(prior,
                                                bubble_hole_azimuth(prior, positionValue, false))) {
                                        on_film = false;
                                    }
                                }
                            }
                            if (on_film) {
                                const double progress = 1 + (ageValue / forming);
                                const double behind = surface.spherical
                                                          ? length * progress / surface.half_size.x
                                                          : length * progress;
                                const Vec3 baseTip = pointAt(std::max(0.0, currentRadius - behind));
                                const Vec3 curled = edge(currentRadius);
                                const double tipDeltaX = baseTip.x - rootValue.x;
                                const double tipDeltaY = baseTip.y - rootValue.y;
                                BubbleParticle ligament;
                                ligament.centre = {
                                    .x = curled.x + (tipDeltaX * std::cos(tilt)) -
                                         (tipDeltaY * std::sin(tilt)),
                                    .y = curled.y + (tipDeltaX * std::sin(tilt)) +
                                         (tipDeltaY * std::cos(tilt)),
                                };
                                ligament.tail = {.x = curled.x, .y = curled.y};
                                ligament.radius =
                                    std::max(threadRadius * 1.25, size * (.6 + (.4 * progress)));
                                ligament.tail_radius = threadRadius;
                                ligament.depth = (curled.z + baseTip.z - rootValue.z) / minHalf;
                                output.append(ligament,
                                    static_cast<std::uint32_t>(
                                        2000 + (holeIndex * 104) +
                                        (static_cast<std::size_t>(finger) * 4) + drop));
                            }
                        }
                    }
                    if (impact ? drop != 0 : (ageValue < 0 || ageValue >= lifetime)) {
                        continue;
                    }
                    const double radiusValue = radius_at(surface, hole, birthValue);
                    if (surface.spherical && radiusValue >= PI_VALUE) {
                        continue;
                    }
                    const double onset = smoothstep(.012, .045, birthValue - hole.start);
                    const double boundaryValue = radiusValue * (1 + (onset * corrugation));
                    if (surface.spherical && boundaryValue >= PI_VALUE) {
                        continue;
                    }
                    const Vec3 baseValue = pointAt(boundaryValue);
                    if (!surface.spherical && (std::abs(baseValue.x) > surface.half_size.x ||
                                                  std::abs(baseValue.y) > surface.half_size.y)) {
                        continue;
                    }
                    bool consumed = false;
                    std::size_t other = 0;
                    for (const auto &source : std::span(surface.holes)
                             .first(std::min(surface.hole_count, K_BUBBLE_HOLES))) {
                        const std::size_t sourceIndex = other++;
                        if (sourceIndex == holeIndex || birthValue <= source.start) {
                            continue;
                        }
                        const Vec3 positionValue2 = surface.spherical ? Vec3{.x = baseValue.x / surface.half_size.x,
                                                                .y = baseValue.y / surface.half_size.x,
                                                                .z = baseValue.z / surface.half_size.x,}
                                                          : baseValue;
                        const double upper = surface.speed * (birthValue - source.start) * 1.06;
                        const double deltaX = baseValue.x - source.centre.x;
                        const double deltaY = baseValue.y - source.centre.y;
                        if (!surface.spherical &&
                            (deltaX * deltaX) + (deltaY * deltaY) >= upper * upper) {
                            continue;
                        }
                        if (surface.spherical && upper < PI_VALUE &&
                            vec_dot(positionValue2, source.centre) <= std::cos(upper)) {
                            continue;
                        }
                        BubbleHole prior = source;
                        prior.radius = radius_at(surface, prior, birthValue);
                        const double priorOnset = smoothstep(.012, .045, birthValue - prior.start);
                        std::size_t mode = 0;
                        for (auto &amplitude : prior.amplitude) {
                            amplitude = priorOnset * (.014 - (.002 * static_cast<double>(mode++)));
                        }
                        const double distanceValue =
                            surface.spherical ? 0
                                              : std::sqrt((deltaX * deltaX) + (deltaY * deltaY));
                        const double alignmentValue =
                            surface.spherical ? vec_dot(positionValue2, prior.centre) : 0;
                        const bool inside =
                            surface.spherical
                                ? (prior.radius * .94 >= PI_VALUE ||
                                      alignmentValue >
                                          std::cos(std::min(PI_VALUE, prior.radius * .94)) ||
                                      ((prior.radius * 1.06 >= PI_VALUE ||
                                           alignmentValue > std::cos(prior.radius * 1.06)) &&
                                          alignmentValue >
                                              std::cos(std::min(PI_VALUE,
                                                  bubble_hole_boundary(prior,
                                                      bubble_hole_azimuth(
                                                          prior, positionValue2, true))))))
                                : (distanceValue < prior.radius * 1.06 &&
                                      distanceValue <
                                          bubble_hole_boundary(prior,
                                              bubble_hole_azimuth(prior, positionValue2, false)));
                        if (inside) {
                            consumed = true;
                            break;
                        }
                    }
                    if (consumed) {
                        continue;
                    }
                    const Vec3 point = tipAt(boundaryValue, edge(boundaryValue));
                    const double transient = surface.spherical ? .05 : .075;
                    const double rimVelocity =
                        surface.speed *
                        ((birthValue - hole.start - (radiusValue / surface.speed)) / transient) *
                        (1 + (onset * corrugation));
                    const double velocity = rimVelocity * factor;
                    const double cosine = surface.spherical ? std::cos(boundaryValue) : 1;
                    const double sine = surface.spherical ? std::sin(boundaryValue) : 0;
                    const double scaleValue = surface.spherical ? surface.half_size.x : 1;
                    const Vec3 tangent{
                        .x = scaleValue * ((direction.x * cosine) - (hole.centre.x * sine)),
                        .y = scaleValue * ((direction.y * cosine) - (hole.centre.y * sine)),
                        .z = scaleValue * ((direction.z * cosine) - (hole.centre.z * sine)),
                    };
                    const double velocityX = tangent.x * velocity;
                    const double velocityY = tangent.y * velocity;
                    const double minHalf = std::min(surface.half_size.x, surface.half_size.y);
                    const double magnitude =
                        surface.spherical ? std::hypot(velocityX, velocityY) : velocity;
                    const double tau =
                        magnitude > 0 ? std::min(.13, .35 * minHalf / magnitude) : .13;
                    const double maxWidth =
                        std::min(48.0, .18 * minHalf) * std::clamp(surface.aureole, 0.0, 1.0);
                    const double plane =
                        (surface.spherical ? minHalf * 1.01 : minHalf * .10) + (2 * maxWidth / 1.7);
                    const double distanceValue3 = plane - point.z;
                    const auto sourceId = static_cast<std::uint32_t>(
                        (holeIndex * 104) + (static_cast<std::size_t>(finger) * 4) + drop);
                    const bool candidateValue = drop == 0 && output.candidate(sourceId);
                    double impact_velocity_factor = .3;
                    if (candidateValue) {
                        impact_velocity_factor = surface.spherical ? 2.8 : 1.4;
                    }
                    const double velocityZ =
                        (tangent.z * velocity) + (magnitude * impact_velocity_factor);
                    const double fraction =
                        candidateValue && velocityZ > 0 ? distanceValue3 / (velocityZ * tau) : 2;
                    const double hitAge =
                        fraction > 0 && fraction < 1 ? -tau * std::log1p(-fraction) : lifetime + 1;
                    const double hitRadius = size * (1 - (hitAge / lifetime)) * 1.5;
                    const bool hits = hitAge < lifetime && hitRadius >= 1.5 && hitRadius <= 3.5;
                    if constexpr (impact) {
                        if (hits && output.has_capacity()) {
                            const double travel = tau * (1 - std::exp(-hitAge / tau));
                            const double sagLimit = .05 * minHalf;
                            const double sag =
                                sagLimit * (1 - std::exp(-120 * hitAge * hitAge / sagLimit));
                            output.append(
                                {
                                    .position =
                                        {
                                            .x = point.x + (velocityX * travel),
                                            .y = point.y + (velocityY * travel) + sag,
                                        },
                                    .radius = hitRadius,
                                    .delay = (birthValue + hitAge - surface.clock) / surface.rate,
                                    .drift = {.x = 0, .y = size * 2},
                                },
                                sourceId);
                        }
                    } else {
                        const double drag = tau * (1 - std::exp(-ageValue / tau));
                        const double sagLimitValue = .05 * minHalf;
                        const double sagValue =
                            sagLimitValue > 0
                                ? sagLimitValue *
                                      (1 - std::exp(-120 * ageValue * ageValue / sagLimitValue))
                                : 0;
                        BubbleParticle particle;
                        particle.centre = {
                            .x = point.x + (velocityX * drag),
                            .y = point.y + (velocityY * drag) + sagValue,
                        };
                        particle.radius = size * (1 - (ageValue / lifetime));
                        particle.depth = (point.z + (velocityZ * drag)) / minHalf;
                        if (hits) {
                            const double approach = std::clamp(ageValue / hitAge, 0.0, 1.0);
                            particle.radius *= 1 + (.5 * approach * approach);
                            particle.blur = approach * approach;
                        }
                        const double detach = .04 * surface.rate;
                        const double currentBoundary = hole.radius * (1 + current_corrugation);
                        const Vec3 tailBase = pointAt(currentBoundary);
                        bool tail_on_film = surface.spherical
                                                ? currentBoundary < PI_VALUE
                                                : std::abs(tailBase.x) <= surface.half_size.x &&
                                                      std::abs(tailBase.y) <= surface.half_size.y;
                        const Vec3 tailPosition = surface.spherical ? Vec3{.x = tailBase.x / surface.half_size.x,
                                                                 .y = tailBase.y / surface.half_size.x,
                                                                 .z = tailBase.z / surface.half_size.x,}
                                                           : tailBase;
                        const auto *prior_hole = surface.holes.data();
                        for (std::size_t other = 0;
                            tail_on_film && other < std::min(surface.hole_count, K_BUBBLE_HOLES);
                            ++other, ++prior_hole) {
                            if (other == holeIndex || prior_hole->radius <= 0) {
                                continue;
                            }
                            const auto &prior = *prior_hole;
                            const double distanceValue2 =
                                surface.spherical
                                    ? std::acos(std::clamp(
                                          vec_dot(tailPosition, prior.centre), -1.0, 1.0))
                                    : std::hypot(
                                          tailBase.x - prior.centre.x, tailBase.y - prior.centre.y);
                            if (distanceValue2 <
                                bubble_hole_boundary(prior,
                                    bubble_hole_azimuth(prior, tailPosition, surface.spherical))) {
                                tail_on_film = false;
                            }
                        }
                        const Vec3 tailValue =
                            ageValue < detach && tail_on_film ? edge(currentBoundary) : point;
                        particle.tail = ageValue < detach && tail_on_film
                                            ? Vec2{.x = tailValue.x, .y = tailValue.y}
                                            : particle.centre;
                        particle.tail_radius =
                            ageValue < detach && tail_on_film
                                ? size * .3 * std::max(0.0, 1 - (ageValue / detach))
                                : 0;
                        if (!hits || ageValue < hitAge) {
                            output.append(particle, sourceId);
                        }
                        for (int satellite = 0; satellite < satellites; ++satellite) {
                            const double satelliteLife = lifetime * (.7 + (.1 * satellite));
                            if (ageValue >= satelliteLife) {
                                continue;
                            }
                            const double lateral = satellite == 0 ? scatter : -scatter;
                            const double svx = (.8 * velocityX) - (lateral * velocityY);
                            const double svy = (.8 * velocityY) + (lateral * velocityX);
                            const double speedValue = std::hypot(svx, svy);
                            const double stau =
                                speedValue > 0 ? std::min(.13, .35 * minHalf / speedValue) : .13;
                            const double travelValue = stau * (1 - std::exp(-ageValue / stau));
                            BubbleParticle small;
                            small.centre = {
                                .x = point.x + (svx * travelValue) - (tangent.x / scaleValue * .5),
                                .y = point.y + (svy * travelValue) - (tangent.y / scaleValue * .5) +
                                     sagValue,
                            };
                            small.tail = small.centre;
                            small.radius = size * satelliteScale * (1 - (ageValue / satelliteLife));
                            small.depth = (point.z + (.8 * velocityZ * travelValue)) / minHalf;
                            output.append(small, 10000 + (sourceId * 2) + satellite);
                        }
                    }
                }
            }
        }
        if constexpr (!impact) {
            if (surface.hole_count != 0U) {
                const auto burst = [&](double birth, Vec3 origin, std::uint32_t particle_id) {
                    const double age = surface.clock - birth;
                    const double life = std::min(.22 * surface.rate, .995 - birth);
                    if (age < 0 || age >= life) {
                        return;
                    }
                    const double reach = .12 * std::min(surface.half_size.x, surface.half_size.y);
                    for (std::uint32_t i = 0; i < 4; ++i) {
                        const double phi = 2 * PI_VALUE * (i + (.13 * (particle_id % 7))) / 4;
                        const double motion = reach * (1 - std::exp(-age / .09));
                        BubbleParticle new_particle;
                        new_particle.centre = {
                            .x = origin.x + (motion * std::cos(phi)),
                            .y = origin.y + (motion * std::sin(phi)) + (reach * .1 * age),
                        };
                        new_particle.tail = new_particle.centre;
                        new_particle.radius = (2.5 + (.35 * i)) * (1 - (age / life));
                        new_particle.depth = surface.spherical ? origin.z / surface.half_size.x : 0;
                        output.append(new_particle, particle_id + i);
                    }
                };
                const auto &events = collapse(surface);
                for (const auto &merge : std::span(events.merges).first(events.merge_count)) {
                    burst(merge.time, merge.position, merge.id);
                }
                burst(events.time, events.position, 1200);
            }
        }
        return output.count;
    }

    namespace {
        // The slot for one membrane kind in a caller-owned cache; recomputed only when the fields
        // the impact traversal reads differ from the key. Entries hold clock-zero impacts and
        // bubble_impacts re-bases delays on copy-out, exactly as the former shared cache did.
        // Hits copy nothing; a miss stores the key (one surface copy) and recomputes.
        BubbleImpactCache::Entry &impact_entry(
            const BubbleSurface &surface, BubbleImpactCache &cache) {
            auto &entry = cache.entries[surface.spherical ? 1 : 0];
            const auto holeCount = std::min(surface.hole_count, K_BUBBLE_HOLES);
            bool same = entry.valid && entry.key.speed == surface.speed &&
                        entry.key.rate == surface.rate && entry.key.debris == surface.debris &&
                        entry.key.aureole == surface.aureole &&
                        entry.key.hole_count == surface.hole_count &&
                        entry.key.half_size.x == surface.half_size.x &&
                        entry.key.half_size.y == surface.half_size.y;
            const auto *cached = entry.key.holes.data();
            const auto *current = surface.holes.data();
            for (std::size_t i = 0; same && i < holeCount; ++i) {
                const auto &cached_hole = *cached++;
                const auto &current_hole = *current++;
                same = cached_hole.start == current_hole.start &&
                       cached_hole.centre.x == current_hole.centre.x &&
                       cached_hole.centre.y == current_hole.centre.y &&
                       cached_hole.centre.z == current_hole.centre.z &&
                       cached_hole.phase == current_hole.phase;
            }
            if (!same) {
                entry.key = surface;
                BubbleSurface at_zero = surface;
                at_zero.clock = 0;
                entry.count = debris(at_zero, ImpactOutput{entry.impacts, entry.ids});
                entry.valid = true;
            }
            return entry;
        }

        // Impact data first, then debris against it: the emitting traversal never triggers an
        // impact traversal, and the entry stays valid for the whole call because the cache is
        // the caller's own and nothing here re-enters it.
        std::size_t emit_particles(const BubbleSurface &surface,
            std::span<BubbleParticle> out,
            std::span<detail::IdentifiedParticle> identified,
            BubbleImpactCache &cache) {
            auto &entry = impact_entry(surface, cache);
            return debris(surface,
                ParticleOutput{out,
                    identified,
                    std::span(entry.ids).first(std::min(entry.count, entry.ids.size()))});
        }
    }  // namespace

    std::size_t bubble_particles(
        const BubbleSurface &surface, std::span<BubbleParticle> out, BubbleImpactCache &cache) {
        return emit_particles(surface, out, {}, cache);
    }

    std::size_t bubble_particles(const BubbleSurface &surface, std::span<BubbleParticle> out) {
        BubbleImpactCache cache{};
        return bubble_particles(surface, out, cache);
    }

    std::size_t bubble_impacts(
        const BubbleSurface &surface, std::span<BubbleImpact> out, BubbleImpactCache &cache) {
        if (!surface.closing || surface.speed <= 0 || surface.rate <= 0 ||
            surface.half_size.x <= 0 || surface.half_size.y <= 0) {
            return 0;
        }
        const auto &entry = impact_entry(surface, cache);
        const auto outputCount = std::min(out.size(), entry.count);
        auto impact = std::span(entry.impacts).first(outputCount).begin();
        for (auto &output : out.first(outputCount)) {
            output = *impact++;
            output.delay -= surface.clock / surface.rate;
        }
        return outputCount;
    }

    std::size_t bubble_impacts(const BubbleSurface &surface, std::span<BubbleImpact> out) {
        BubbleImpactCache cache{};
        return bubble_impacts(surface, out, cache);
    }

    std::size_t detail::bubble_particles_with_ids(
        const BubbleSurface &surface, std::span<IdentifiedParticle> out) {
        BubbleImpactCache cache{};
        return emit_particles(surface, {}, out, cache);
    }

}  // namespace hyprimate
