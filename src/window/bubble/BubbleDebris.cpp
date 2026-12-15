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
        constexpr bool IMPACT = std::is_same_v<Output, ImpactOutput>;
        if (!surface.closing || surface.speed <= 0 || surface.rate <= 0 ||
            surface.half_size.x <= 0 || surface.half_size.y <= 0) {
            return 0;
        }
        if constexpr (!IMPACT) {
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
            const std::size_t HOLE_INDEX = hole_index++;
            const double MIN_HALF = std::min(surface.half_size.x, surface.half_size.y);
            const double THRESHOLD =
                std::max(24.0, .08 * MIN_HALF) / (surface.spherical ? surface.half_size.x : 1);
            if (!IMPACT && hole.radius < THRESHOLD) {
                continue;
            }
            const double TRANSIENT = surface.spherical ? .05 : .075;
            const double UNITS_PER_PIXEL = surface.spherical ? 1 / surface.half_size.x : 1;
            std::uint64_t hole_rng =
                surface.debris ^ (HOLE_INDEX * 0x9e3779b97f4a7c15ULL) ^ 0x94d049bb133111ebULL;
            const int FINGER_COUNT = 14 + static_cast<int>(13 * unit_draw(hole_rng));
            Vec3 basis_first{};
            Vec3 basis_second{};
            if (surface.spherical) {
                basis(hole.centre, basis_first, basis_second);
            }
            for (int finger = 0; finger < FINGER_COUNT; ++finger) {
                if (IMPACT && output.count >= (surface.spherical ? 3U : 2U)) {
                    break;
                }
                std::uint64_t rng = surface.debris ^ (HOLE_INDEX * 0x9e3779b97f4a7c15ULL) ^
                                    (finger * 0xbf58476d1ce4e5b9ULL);
                if (unit_draw(rng) < .27) {
                    continue;
                }
                const double PHI =
                    2 * PI_VALUE * (finger + (.9 * (unit_draw(rng) - .5))) / FINGER_COUNT;
                const int ORDER = static_cast<int>(FINGER_COUNT * unit_draw(rng));
                const double SITE_RADIUS =
                    std::max(THRESHOLD, (ORDER + 1) * 50 / (2 * PI_VALUE) * UNITS_PER_PIXEL);
                if (!IMPACT && hole.radius < SITE_RADIUS) {
                    continue;
                }
                const double TARGET = SITE_RADIUS / surface.speed;
                double onset_age = TARGET + TRANSIENT;
                for (int i = 0; i < 4; ++i) {
                    const double EXP_AGE = std::exp(-onset_age / TRANSIENT);
                    onset_age -= (onset_age - (TRANSIENT * (1 - EXP_AGE)) - TARGET) / (1 - EXP_AGE);
                }
                const double FINGER_START = hole.start + onset_age;
                const double DELAY = .08 * surface.rate * unit_draw(rng);
                const double PERIOD = (.05 + (.04 * unit_draw(rng))) * surface.rate;
                const double LENGTH = 6 + (16 * unit_draw(rng));
                const double THREAD_RADIUS = .4 + (.5 * unit_draw(rng));
                const double TILT = .7 * (unit_draw(rng) - .5);
                const double COS_PHI = std::cos(PHI);
                const double SIN_PHI = std::sin(PHI);
                const Vec3 DIRECTION =
                    surface.spherical ? Vec3{.x = (basis_first.x * COS_PHI) + (basis_second.x * SIN_PHI),
                                      .y = (basis_first.y * COS_PHI) + (basis_second.y * SIN_PHI),
                                      .z = (basis_first.z * COS_PHI) + (basis_second.z * SIN_PHI),}
                                : Vec3{.x = COS_PHI, .y = SIN_PHI, .z = 0};
                double corrugation = 0;
                double current_corrugation = 0;
                const auto *phase = hole.phase.data();
                const auto *amplitude = hole.amplitude.data();
                std::size_t rim_mode = 0;
                for (const auto MODE : K_BUBBLE_RIM_MODES) {
                    const double WAVE = std::cos((MODE * PHI) + *phase++);
                    corrugation += (.014 - (.002 * static_cast<double>(rim_mode++))) * WAVE;
                    current_corrugation += *amplitude++ * WAVE;
                }
                const auto POINT_AT = [&](double radius) {
                    if (!surface.spherical) {
                        return Vec3{
                            .x = hole.centre.x + (DIRECTION.x * radius),
                            .y = hole.centre.y + (DIRECTION.y * radius),
                            .z = 0,
                        };
                    }
                    const double RADIUS_COSINE = std::cos(radius);
                    const double RADIUS_SINE = std::sin(radius);
                    const double SCALE = surface.half_size.x;
                    return Vec3{
                        .x =
                            SCALE * ((hole.centre.x * RADIUS_COSINE) + (DIRECTION.x * RADIUS_SINE)),
                        .y =
                            SCALE * ((hole.centre.y * RADIUS_COSINE) + (DIRECTION.y * RADIUS_SINE)),
                        .z =
                            SCALE * ((hole.centre.z * RADIUS_COSINE) + (DIRECTION.z * RADIUS_SINE)),
                    };
                };
                const auto EDGE = [&](double boundary) {
                    BubbleHole frozen = hole;
                    frozen.radius = boundary;
                    frozen.amplitude = {};
                    return bubble_peel_sample(surface, frozen, PHI, 1).position;
                };
                const auto TIP_AT = [&](double boundary, Vec3 root) {
                    const Vec3 BASE = POINT_AT(boundary);
                    const Vec3 TIP = POINT_AT(std::max(0.0, boundary - (LENGTH * UNITS_PER_PIXEL)));
                    const double BEAD_DELTA_X = TIP.x - BASE.x;
                    const double BEAD_DELTA_Y = TIP.y - BASE.y;
                    return Vec3{
                        .x = root.x + (BEAD_DELTA_X * std::cos(TILT)) -
                             (BEAD_DELTA_Y * std::sin(TILT)),
                        .y = root.y + (BEAD_DELTA_X * std::sin(TILT)) +
                             (BEAD_DELTA_Y * std::cos(TILT)),
                        .z = root.z + TIP.z - BASE.z,
                    };
                };
                const double FACTOR = .55 + (.4 * unit_draw(rng));
                const bool BEAD = unit_draw(rng) < .13;
                const double SIZE =
                    BEAD ? 2.5 + (1.5 * unit_draw(rng)) : .8 + (1.7 * unit_draw(rng));
                const double MAX_LIFETIME =
                    (BEAD ? .18 + (.12 * unit_draw(rng)) : .08 + (.07 * unit_draw(rng))) *
                    surface.rate;
                const int SATELLITES = 1 + static_cast<int>(unit_draw(rng) < .85);
                const double SATELLITE_SCALE = .3 + (.2 * unit_draw(rng));
                const double SCATTER = .04 + (.08 * unit_draw(rng));
                for (int drop = 0; drop < 4; ++drop) {
                    const double FIRST_DELAY = std::max(DELAY, PERIOD * .35);
                    const double FORMING = std::min(PERIOD * .65, FIRST_DELAY + (drop * PERIOD));
                    const double BIRTH = FINGER_START + FIRST_DELAY + (drop * PERIOD);
                    const double LIFETIME = std::min(MAX_LIFETIME, .995 - BIRTH);
                    if (LIFETIME <= 0) {
                        continue;
                    }
                    const double AGE = surface.clock - BIRTH;
                    if constexpr (!IMPACT) {
                        if (AGE >= -FORMING && AGE < 0 && hole.radius > 0) {
                            const double CURRENT_RADIUS = hole.radius * (1 + current_corrugation);
                            const Vec3 ROOT = POINT_AT(CURRENT_RADIUS);
                            bool on_film = surface.spherical
                                               ? CURRENT_RADIUS < PI_VALUE
                                               : std::abs(ROOT.x) <= surface.half_size.x &&
                                                     std::abs(ROOT.y) <= surface.half_size.y;
                            const Vec3 POSITION = surface.spherical ? Vec3{.x = ROOT.x / surface.half_size.x,
                                                                .y = ROOT.y / surface.half_size.x,
                                                                .z = ROOT.z / surface.half_size.x,}
                                                          : ROOT;
                            const auto *prior_hole = surface.holes.data();
                            for (std::size_t other = 0;
                                on_film && other < std::min(surface.hole_count, K_BUBBLE_HOLES);
                                ++other, ++prior_hole) {
                                if (other == HOLE_INDEX || prior_hole->radius <= 0) {
                                    continue;
                                }
                                const auto &prior = *prior_hole;
                                if (surface.spherical) {
                                    const double ALIGNMENT = vec_dot(POSITION, prior.centre);
                                    if (prior.radius * .94 >= PI_VALUE ||
                                        (prior.radius * .94 < PI_VALUE &&
                                            ALIGNMENT > std::cos(prior.radius * .94)) ||
                                        ((prior.radius * 1.06 >= PI_VALUE ||
                                             ALIGNMENT > std::cos(prior.radius * 1.06)) &&
                                            ALIGNMENT > std::cos(std::min(PI_VALUE,
                                                            bubble_hole_boundary(prior,
                                                                bubble_hole_azimuth(
                                                                    prior, POSITION, true)))))) {
                                        on_film = false;
                                    }
                                } else {
                                    const double ROOT_DELTA_X = ROOT.x - prior.centre.x;
                                    const double ROOT_DELTA_Y = ROOT.y - prior.centre.y;
                                    const double DISTANCE = std::hypot(ROOT_DELTA_X, ROOT_DELTA_Y);
                                    if (DISTANCE < prior.radius * 1.06 &&
                                        DISTANCE <
                                            bubble_hole_boundary(prior,
                                                bubble_hole_azimuth(prior, POSITION, false))) {
                                        on_film = false;
                                    }
                                }
                            }
                            if (on_film) {
                                const double PROGRESS = 1 + (AGE / FORMING);
                                const double BEHIND = surface.spherical
                                                          ? LENGTH * PROGRESS / surface.half_size.x
                                                          : LENGTH * PROGRESS;
                                const Vec3 BASE_TIP =
                                    POINT_AT(std::max(0.0, CURRENT_RADIUS - BEHIND));
                                const Vec3 CURLED = EDGE(CURRENT_RADIUS);
                                const double TIP_DELTA_X = BASE_TIP.x - ROOT.x;
                                const double TIP_DELTA_Y = BASE_TIP.y - ROOT.y;
                                BubbleParticle ligament;
                                ligament.centre = {
                                    .x = CURLED.x + (TIP_DELTA_X * std::cos(TILT)) -
                                         (TIP_DELTA_Y * std::sin(TILT)),
                                    .y = CURLED.y + (TIP_DELTA_X * std::sin(TILT)) +
                                         (TIP_DELTA_Y * std::cos(TILT)),
                                };
                                ligament.tail = {.x = CURLED.x, .y = CURLED.y};
                                ligament.radius =
                                    std::max(THREAD_RADIUS * 1.25, SIZE * (.6 + (.4 * PROGRESS)));
                                ligament.tail_radius = THREAD_RADIUS;
                                ligament.depth = (CURLED.z + BASE_TIP.z - ROOT.z) / MIN_HALF;
                                output.append(ligament,
                                    static_cast<std::uint32_t>(
                                        2000 + (HOLE_INDEX * 104) +
                                        (static_cast<std::size_t>(finger) * 4) + drop));
                            }
                        }
                    }
                    if (IMPACT ? drop != 0 : (AGE < 0 || AGE >= LIFETIME)) {
                        continue;
                    }
                    const double RADIUS = radius_at(surface, hole, BIRTH);
                    if (surface.spherical && RADIUS >= PI_VALUE) {
                        continue;
                    }
                    const double ONSET = smoothstep(.012, .045, BIRTH - hole.start);
                    const double BOUNDARY = RADIUS * (1 + (ONSET * corrugation));
                    if (surface.spherical && BOUNDARY >= PI_VALUE) {
                        continue;
                    }
                    const Vec3 BASE = POINT_AT(BOUNDARY);
                    if (!surface.spherical && (std::abs(BASE.x) > surface.half_size.x ||
                                                  std::abs(BASE.y) > surface.half_size.y)) {
                        continue;
                    }
                    bool consumed = false;
                    std::size_t other = 0;
                    for (const auto &source : std::span(surface.holes)
                             .first(std::min(surface.hole_count, K_BUBBLE_HOLES))) {
                        const std::size_t SOURCE_INDEX = other++;
                        if (SOURCE_INDEX == HOLE_INDEX || BIRTH <= source.start) {
                            continue;
                        }
                        const Vec3 POSITION = surface.spherical ? Vec3{.x = BASE.x / surface.half_size.x,
                                                                .y = BASE.y / surface.half_size.x,
                                                                .z = BASE.z / surface.half_size.x,}
                                                          : BASE;
                        const double UPPER = surface.speed * (BIRTH - source.start) * 1.06;
                        const double DELTA_X = BASE.x - source.centre.x;
                        const double DELTA_Y = BASE.y - source.centre.y;
                        if (!surface.spherical &&
                            (DELTA_X * DELTA_X) + (DELTA_Y * DELTA_Y) >= UPPER * UPPER) {
                            continue;
                        }
                        if (surface.spherical && UPPER < PI_VALUE &&
                            vec_dot(POSITION, source.centre) <= std::cos(UPPER)) {
                            continue;
                        }
                        BubbleHole prior = source;
                        prior.radius = radius_at(surface, prior, BIRTH);
                        const double PRIOR_ONSET = smoothstep(.012, .045, BIRTH - prior.start);
                        std::size_t mode = 0;
                        for (auto &amplitude : prior.amplitude) {
                            amplitude = PRIOR_ONSET * (.014 - (.002 * static_cast<double>(mode++)));
                        }
                        const double DISTANCE =
                            surface.spherical
                                ? 0
                                : std::sqrt((DELTA_X * DELTA_X) + (DELTA_Y * DELTA_Y));
                        const double ALIGNMENT =
                            surface.spherical ? vec_dot(POSITION, prior.centre) : 0;
                        const bool INSIDE =
                            surface.spherical
                                ? (prior.radius * .94 >= PI_VALUE ||
                                      ALIGNMENT >
                                          std::cos(std::min(PI_VALUE, prior.radius * .94)) ||
                                      ((prior.radius * 1.06 >= PI_VALUE ||
                                           ALIGNMENT > std::cos(prior.radius * 1.06)) &&
                                          ALIGNMENT > std::cos(std::min(PI_VALUE,
                                                          bubble_hole_boundary(prior,
                                                              bubble_hole_azimuth(
                                                                  prior, POSITION, true))))))
                                : (DISTANCE < prior.radius * 1.06 &&
                                      DISTANCE < bubble_hole_boundary(prior,
                                                     bubble_hole_azimuth(prior, POSITION, false)));
                        if (INSIDE) {
                            consumed = true;
                            break;
                        }
                    }
                    if (consumed) {
                        continue;
                    }
                    const Vec3 POINT = TIP_AT(BOUNDARY, EDGE(BOUNDARY));
                    const double TRANSIENT = surface.spherical ? .05 : .075;
                    const double RIM_VELOCITY =
                        surface.speed *
                        ((BIRTH - hole.start - (RADIUS / surface.speed)) / TRANSIENT) *
                        (1 + (ONSET * corrugation));
                    const double VELOCITY = RIM_VELOCITY * FACTOR;
                    const double COSINE = surface.spherical ? std::cos(BOUNDARY) : 1;
                    const double SINE = surface.spherical ? std::sin(BOUNDARY) : 0;
                    const double SCALE = surface.spherical ? surface.half_size.x : 1;
                    const Vec3 TANGENT{
                        .x = SCALE * ((DIRECTION.x * COSINE) - (hole.centre.x * SINE)),
                        .y = SCALE * ((DIRECTION.y * COSINE) - (hole.centre.y * SINE)),
                        .z = SCALE * ((DIRECTION.z * COSINE) - (hole.centre.z * SINE)),
                    };
                    const double VELOCITY_X = TANGENT.x * VELOCITY;
                    const double VELOCITY_Y = TANGENT.y * VELOCITY;
                    const double MIN_HALF = std::min(surface.half_size.x, surface.half_size.y);
                    const double MAGNITUDE =
                        surface.spherical ? std::hypot(VELOCITY_X, VELOCITY_Y) : VELOCITY;
                    const double TAU =
                        MAGNITUDE > 0 ? std::min(.13, .35 * MIN_HALF / MAGNITUDE) : .13;
                    const double MAX_WIDTH =
                        std::min(48.0, .18 * MIN_HALF) * std::clamp(surface.aureole, 0.0, 1.0);
                    const double PLANE = (surface.spherical ? MIN_HALF * 1.01 : MIN_HALF * .10) +
                                         (2 * MAX_WIDTH / 1.7);
                    const double DISTANCE = PLANE - POINT.z;
                    const auto SOURCE_ID = static_cast<std::uint32_t>(
                        (HOLE_INDEX * 104) + (static_cast<std::size_t>(finger) * 4) + drop);
                    const bool CANDIDATE = drop == 0 && output.candidate(SOURCE_ID);
                    double impact_velocity_factor = .3;
                    if (CANDIDATE) {
                        impact_velocity_factor = surface.spherical ? 2.8 : 1.4;
                    }
                    const double VELOCITY_Z =
                        (TANGENT.z * VELOCITY) + (MAGNITUDE * impact_velocity_factor);
                    const double FRACTION =
                        CANDIDATE && VELOCITY_Z > 0 ? DISTANCE / (VELOCITY_Z * TAU) : 2;
                    const double HIT_AGE =
                        FRACTION > 0 && FRACTION < 1 ? -TAU * std::log1p(-FRACTION) : LIFETIME + 1;
                    const double HIT_RADIUS = SIZE * (1 - (HIT_AGE / LIFETIME)) * 1.5;
                    const bool HITS = HIT_AGE < LIFETIME && HIT_RADIUS >= 1.5 && HIT_RADIUS <= 3.5;
                    if constexpr (IMPACT) {
                        if (HITS && output.has_capacity()) {
                            const double TRAVEL = TAU * (1 - std::exp(-HIT_AGE / TAU));
                            const double SAG_LIMIT = .05 * MIN_HALF;
                            const double SAG =
                                SAG_LIMIT * (1 - std::exp(-120 * HIT_AGE * HIT_AGE / SAG_LIMIT));
                            output.append(
                                {
                                    .position =
                                        {
                                            .x = POINT.x + (VELOCITY_X * TRAVEL),
                                            .y = POINT.y + (VELOCITY_Y * TRAVEL) + SAG,
                                        },
                                    .radius = HIT_RADIUS,
                                    .delay = (BIRTH + HIT_AGE - surface.clock) / surface.rate,
                                    .drift = {.x = 0, .y = SIZE * 2},
                                },
                                SOURCE_ID);
                        }
                    } else {
                        const double DRAG = TAU * (1 - std::exp(-AGE / TAU));
                        const double SAG_LIMIT = .05 * MIN_HALF;
                        const double SAG =
                            SAG_LIMIT > 0 ? SAG_LIMIT * (1 - std::exp(-120 * AGE * AGE / SAG_LIMIT))
                                          : 0;
                        BubbleParticle particle;
                        particle.centre = {
                            .x = POINT.x + (VELOCITY_X * DRAG),
                            .y = POINT.y + (VELOCITY_Y * DRAG) + SAG,
                        };
                        particle.radius = SIZE * (1 - (AGE / LIFETIME));
                        particle.depth = (POINT.z + (VELOCITY_Z * DRAG)) / MIN_HALF;
                        if (HITS) {
                            const double APPROACH = std::clamp(AGE / HIT_AGE, 0.0, 1.0);
                            particle.radius *= 1 + (.5 * APPROACH * APPROACH);
                            particle.blur = APPROACH * APPROACH;
                        }
                        const double DETACH = .04 * surface.rate;
                        const double CURRENT_BOUNDARY = hole.radius * (1 + current_corrugation);
                        const Vec3 TAIL_BASE = POINT_AT(CURRENT_BOUNDARY);
                        bool tail_on_film = surface.spherical
                                                ? CURRENT_BOUNDARY < PI_VALUE
                                                : std::abs(TAIL_BASE.x) <= surface.half_size.x &&
                                                      std::abs(TAIL_BASE.y) <= surface.half_size.y;
                        const Vec3 TAIL_POSITION = surface.spherical ? Vec3{.x = TAIL_BASE.x / surface.half_size.x,
                                                                 .y = TAIL_BASE.y / surface.half_size.x,
                                                                 .z = TAIL_BASE.z / surface.half_size.x,}
                                                           : TAIL_BASE;
                        const auto *prior_hole = surface.holes.data();
                        for (std::size_t other = 0;
                            tail_on_film && other < std::min(surface.hole_count, K_BUBBLE_HOLES);
                            ++other, ++prior_hole) {
                            if (other == HOLE_INDEX || prior_hole->radius <= 0) {
                                continue;
                            }
                            const auto &prior = *prior_hole;
                            const double DISTANCE =
                                surface.spherical
                                    ? std::acos(std::clamp(
                                          vec_dot(TAIL_POSITION, prior.centre), -1.0, 1.0))
                                    : std::hypot(TAIL_BASE.x - prior.centre.x,
                                          TAIL_BASE.y - prior.centre.y);
                            if (DISTANCE <
                                bubble_hole_boundary(prior,
                                    bubble_hole_azimuth(prior, TAIL_POSITION, surface.spherical))) {
                                tail_on_film = false;
                            }
                        }
                        const Vec3 TAIL =
                            AGE < DETACH && tail_on_film ? EDGE(CURRENT_BOUNDARY) : POINT;
                        particle.tail = AGE < DETACH && tail_on_film
                                            ? Vec2{.x = TAIL.x, .y = TAIL.y}
                                            : particle.centre;
                        particle.tail_radius = AGE < DETACH && tail_on_film
                                                   ? SIZE * .3 * std::max(0.0, 1 - (AGE / DETACH))
                                                   : 0;
                        if (!HITS || AGE < HIT_AGE) {
                            output.append(particle, SOURCE_ID);
                        }
                        for (int satellite = 0; satellite < SATELLITES; ++satellite) {
                            const double SATELLITE_LIFE = LIFETIME * (.7 + (.1 * satellite));
                            if (AGE >= SATELLITE_LIFE) {
                                continue;
                            }
                            const double LATERAL = satellite == 0 ? SCATTER : -SCATTER;
                            const double SVX = (.8 * VELOCITY_X) - (LATERAL * VELOCITY_Y);
                            const double SVY = (.8 * VELOCITY_Y) + (LATERAL * VELOCITY_X);
                            const double SPEED = std::hypot(SVX, SVY);
                            const double STAU =
                                SPEED > 0 ? std::min(.13, .35 * MIN_HALF / SPEED) : .13;
                            const double TRAVEL = STAU * (1 - std::exp(-AGE / STAU));
                            BubbleParticle small;
                            small.centre = {
                                .x = POINT.x + (SVX * TRAVEL) - (TANGENT.x / SCALE * .5),
                                .y = POINT.y + (SVY * TRAVEL) - (TANGENT.y / SCALE * .5) + SAG,
                            };
                            small.tail = small.centre;
                            small.radius = SIZE * SATELLITE_SCALE * (1 - (AGE / SATELLITE_LIFE));
                            small.depth = (POINT.z + (.8 * VELOCITY_Z * TRAVEL)) / MIN_HALF;
                            output.append(small, 10000 + (SOURCE_ID * 2) + satellite);
                        }
                    }
                }
            }
        }
        if constexpr (!IMPACT) {
            if (surface.hole_count != 0U) {
                const auto BURST = [&](double birth, Vec3 origin, std::uint32_t particle_id) {
                    const double AGE = surface.clock - birth;
                    const double LIFE = std::min(.22 * surface.rate, .995 - birth);
                    if (AGE < 0 || AGE >= LIFE) {
                        return;
                    }
                    const double REACH = .12 * std::min(surface.half_size.x, surface.half_size.y);
                    for (std::uint32_t i = 0; i < 4; ++i) {
                        const double PHI = 2 * PI_VALUE * (i + (.13 * (particle_id % 7))) / 4;
                        const double MOTION = REACH * (1 - std::exp(-AGE / .09));
                        BubbleParticle new_particle;
                        new_particle.centre = {
                            .x = origin.x + (MOTION * std::cos(PHI)),
                            .y = origin.y + (MOTION * std::sin(PHI)) + (REACH * .1 * AGE),
                        };
                        new_particle.tail = new_particle.centre;
                        new_particle.radius = (2.5 + (.35 * i)) * (1 - (AGE / LIFE));
                        new_particle.depth = surface.spherical ? origin.z / surface.half_size.x : 0;
                        output.append(new_particle, particle_id + i);
                    }
                };
                const auto &events = collapse(surface);
                for (const auto &merge : std::span(events.merges).first(events.merge_count)) {
                    BURST(merge.time, merge.position, merge.id);
                }
                BURST(events.time, events.position, 1200);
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
            const auto HOLE_COUNT = std::min(surface.hole_count, K_BUBBLE_HOLES);
            bool same = entry.valid && entry.key.speed == surface.speed &&
                        entry.key.rate == surface.rate && entry.key.debris == surface.debris &&
                        entry.key.aureole == surface.aureole &&
                        entry.key.hole_count == surface.hole_count &&
                        entry.key.half_size.x == surface.half_size.x &&
                        entry.key.half_size.y == surface.half_size.y;
            const auto *cached = entry.key.holes.data();
            const auto *current = surface.holes.data();
            for (std::size_t i = 0; same && i < HOLE_COUNT; ++i) {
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
        const auto OUTPUT_COUNT = std::min(out.size(), entry.count);
        auto impact = std::span(entry.impacts).first(OUTPUT_COUNT).begin();
        for (auto &output : out.first(OUTPUT_COUNT)) {
            output = *impact++;
            output.delay -= surface.clock / surface.rate;
        }
        return OUTPUT_COUNT;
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
