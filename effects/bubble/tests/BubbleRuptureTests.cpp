#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>

#include "Check.hpp"
#include "shared/Core.hpp"
#include "window/bubble/Bubble.hpp"
#include "window/bubble/BubbleCurl.hpp"
#include "window/bubble/BubbleRupture.hpp"
#include "window/bubble/BubbleRuptureEvents.hpp"
#include "window/bubble/BubbleSheets.hpp"

namespace {
    using namespace hyprimate;
    constexpr Vec2 SIZE{.x = 1000, .y = 700};

    void advance_for(Bubble &bubble, double seconds, double step = 0.01) {
        while (seconds > 1e-12) {
            const double deltaTime = std::min(seconds, step);
            bubble.advance(deltaTime);
            seconds -= deltaTime;
        }
    }
    void rupture_covers_corners() {
        for (const Vec2 sizeValue : {Vec2{.x = 1800, .y = 200}, Vec2{.x = 200, .y = 1800}, SIZE}) {
            Bubble bubble;
            bubble.begin(Transition::Close, BubbleDuration{1}, 19, sizeValue);
            auto film = bubble.frame(sizeValue).window;
            CHECK(film.visibility == 1 && bubble.frame(sizeValue).shell.visibility == 0);
            CHECK(std::get<0>(film.holes).centre.x != 0 && std::get<0>(film.holes).centre.y != 0);
            CHECK(std::get<0>(film.holes).radius == 0);
            advance_for(bubble, 0.9);
            film = bubble.frame(sizeValue).window;
            const auto &hole = std::get<0>(film.holes);
            const double farthest = std::hypot((sizeValue.x / 2) + std::abs(hole.centre.x),
                (sizeValue.y / 2) + std::abs(hole.centre.y));
            CHECK(hole.radius * .95 >= farthest);
            advance_for(bubble, 0.2);
            CHECK(bubble.closed() && !bubble.active());
            CHECK(bubble.frame(sizeValue).window.visibility == 0 &&
                  bubble.frame(sizeValue).shell.visibility == 0);
            const Box boundsValue = bubble.bounds(sizeValue);
            CHECK(boundsValue.w == 0 && boundsValue.h == 0);
        }
    }

    void localized_rupture_and_coverage() {
        for (const Vec2 size : {Vec2{.x = 1800, .y = 200}, Vec2{.x = 200, .y = 1800}, SIZE}) {
            Bubble bubble;
            bubble.begin(Transition::Close, BubbleDuration{.42}, 19, size);
            advance_for(bubble, .42 * .149);
            auto surface = bubble.frame(size).window;
            CHECK(std::get<0>(surface.holes).radius == 0);
            CHECK(std::get<0>(surface.holes).precursor > .9);
            CHECK(surface.film == 0);
            const auto *hole = std::next(surface.holes.begin());
            for (std::size_t i = 1; i < surface.hole_count; ++i, ++hole) {
                Bubble probe;
                probe.begin(Transition::Close, BubbleDuration{.42}, 19, size);
                advance_for(probe, .42 * hole->start);
                const auto atBirth = probe.frame(size).window;
                CHECK(atBirth.holes[i].start > std::get<0>(atBirth.holes).start);
                const auto priorHoles = std::span(atBirth.holes).first(i);
                const auto centreValue = atBirth.holes[i].centre;
                for (const auto &prior_hole : priorHoles) {
                    CHECK(std::hypot(centreValue.x - prior_hole.centre.x,
                              centreValue.y - prior_hole.centre.y) >
                          bubble_hole_boundary(
                              prior_hole, bubble_hole_azimuth(prior_hole, centreValue, false)));
                }
            }
            advance_for(bubble, .42 * .21);
            const auto firstValue = bubble.frame(size).window;
            advance_for(bubble, .42 * .10);
            const auto second = bubble.frame(size).window;
            CHECK(
                std::abs((std::get<0>(second.holes).radius - std::get<0>(firstValue.holes).radius) -
                         (second.speed * .1)) < second.speed * .006);
            advance_for(bubble, .42 * .151);
            surface = bubble.frame(size).window;
            for (int row = -5; row <= 5; ++row) {
                for (int col = -5; col <= 5; ++col) {
                    const Vec3 point{.x = size.x * .1 * col, .y = size.y * .1 * row, .z = 0};
                    bool covered = false;
                    for (const auto &hole : std::span(surface.holes).first(surface.hole_count)) {
                        covered |=
                            std::hypot(point.x - hole.centre.x, point.y - hole.centre.y) <=
                            bubble_hole_boundary(hole, bubble_hole_azimuth(hole, point, false));
                    }
                    CHECK(covered);
                }
            }
        }
    }

    void precursor_and_remnants() {
        Bubble bubble;
        bubble.begin(Transition::Close, BubbleDuration{.42}, 42, SIZE);
        auto surface = bubble.frame(SIZE).window;
        CHECK(surface.film == 0 && surface.thickness >= 380 && surface.thickness <= 650);
        advance_for(bubble, .42 * .02);
        CHECK(std::get<0>(bubble.frame(SIZE).window.holes).precursor > 0);
        advance_for(bubble, .42 * .13);
        CHECK(std::get<0>(bubble.frame(SIZE).window.holes).radius < 1e-8);
        advance_for(bubble, 1.0 / 60);
        surface = bubble.frame(SIZE).window;
        CHECK(std::get<0>(surface.holes).radius <
              .05 * std::min(surface.half_size.x, surface.half_size.y));
        advance_for(bubble, .42 * .20);
        surface = bubble.frame(SIZE).window;
        std::array<BubbleParticle, K_BUBBLE_MAX_PARTICLES> particles{};
        auto count = bubble_particles(surface, particles);
        std::size_t ligaments = 0;
        for (const auto &particle : std::span(particles).first(count)) {
            ligaments += static_cast<std::size_t>(particle.tail_radius > 0);
        }
        CHECK(ligaments > 0);
        advance_for(bubble, .42 * .42);
        surface = bubble.frame(SIZE).window;
        count = bubble_particles(surface, particles);
        CHECK(count > 0);
        advance_for(bubble, .42 * .2);
        CHECK(bubble.closed());
        CHECK(bubble_particles(bubble.frame(SIZE).window, particles) == 0);
    }

    void seeded_flat_coverage() {
        for (const Vec2 size : {Vec2{.x = 1800, .y = 200}, Vec2{.x = 200, .y = 1800}, SIZE}) {
            for (std::uint64_t seed = 0; seed < 16; ++seed) {
                Bubble bubble;
                bubble.begin(Transition::Close, BubbleDuration{.42}, seed, size);
                advance_for(bubble, .42 * .62);
                const auto surface = bubble.frame(size).window;
                for (int row = -3; row <= 3; ++row) {
                    for (int col = -3; col <= 3; ++col) {
                        const Vec3 point{.x = col * size.x / 6, .y = row * size.y / 6, .z = 0};
                        bool covered = false;
                        for (const auto &hole :
                            std::span(surface.holes).first(surface.hole_count)) {
                            covered |=
                                std::hypot(point.x - hole.centre.x, point.y - hole.centre.y) <=
                                bubble_hole_boundary(hole, bubble_hole_azimuth(hole, point, false));
                        }
                        CHECK(covered);
                    }
                }
            }
        }
    }
    void impact_footprints_are_representable() {
        BubbleImpact impact{.position = {5, -3}, .radius = 2, .drift = {3, 4}};
        const auto bounds = impact.bounds({100, 50}, 0.5);
        CHECK(std::abs(bounds.w - 14.2) < 1e-12 && bounds.h == bounds.w);
        CHECK(std::abs(bounds.x + 0.5 * bounds.w - 105) < 1e-12);
        CHECK(std::abs(bounds.y + 0.5 * bounds.h - 47) < 1e-12);
        const double max = std::numeric_limits<double>::max();
        // A finite radius can still overflow the diameter or the far corner.
        impact.radius = max / 2;
        CHECK(!is_usable(impact.bounds({}, 0.5)));
        impact.radius = max / 8;
        CHECK(!is_usable(impact.bounds({max, 0}, 0.5)));
        CHECK(!is_usable(impact.bounds({0, -max}, 0.5)));
    }

    void impacts_use_animation_time() {
        Bubble bubble;
        bubble.begin(Transition::Close, BubbleDuration{.42}, 19, SIZE);
        const auto firstValue = bubble.frame(SIZE).window;
        std::array<BubbleImpact, K_BUBBLE_MAX_IMPACTS> first_impacts{};
        std::array<BubbleImpact, K_BUBBLE_MAX_IMPACTS> later_impacts{};
        const auto firstCount = bubble_impacts(firstValue, first_impacts);
        CHECK(firstCount <= K_BUBBLE_MAX_IMPACTS);
        advance_for(bubble, .01);
        const auto laterCount = bubble_impacts(bubble.frame(SIZE).window, later_impacts);
        CHECK(firstCount == laterCount);
        auto later = std::span(later_impacts).begin();
        for (const auto &first : std::span(first_impacts).first(firstCount)) {
            CHECK(std::abs((first.delay - later->delay) - .01) < 1e-10);
            CHECK(first.position.x == later->position.x && first.position.y == later->position.y);
            ++later;
        }
    }

    void impacts_follow_droplets() {
        for (const auto seed : {42ULL, 7ULL, 99ULL, 1234ULL}) {
            for (const auto direction : {Transition::Open, Transition::Close}) {
                const bool opening = direction == Transition::Open;
                Bubble bubble;
                bubble.begin(
                    direction, BubbleDuration{opening ? .62 : .42}, seed, {.x = 900, .y = 560});
                if (opening) {
                    advance_for(bubble, .62 * .31);
                }
                auto frame = bubble.frame({.x = 900, .y = 560});
                auto surface = frame.window;
                std::array<BubbleImpact, K_BUBBLE_MAX_IMPACTS> impacts{};
                const auto count = bubble_impacts(surface, impacts);
                CHECK(count <= 2U);
                if (opening) {
                    CHECK(count == 0);
                }
                for (const auto &impact : std::span(impacts).first(count)) {
                    CHECK(impact.radius >= 1.5 && impact.radius <= 3.5);
                }
                if (count == 0U) {
                    continue;
                }
                CHECK(std::get<0>(impacts).delay > .00002);
                advance_for(bubble, std::get<0>(impacts).delay - .00001);
                frame = bubble.frame({.x = 900, .y = 560});
                surface = frame.window;
                std::array<detail::IdentifiedParticle, K_BUBBLE_MAX_PARTICLES> particles{};
                const auto before = detail::bubble_particles_with_ids(surface, particles);
                std::uint32_t source = 0;
                bool found = false;
                for (const auto &drop : std::span(particles).first(before)) {
                    if (drop.particle.blur > .95 &&
                        std::hypot(drop.particle.centre.x - std::get<0>(impacts).position.x,
                            drop.particle.centre.y - std::get<0>(impacts).position.y) < 1) {
                        source = drop.id;
                        found = true;
                        break;
                    }
                }
                CHECK(found);
                advance_for(bubble, .00002);
                frame = bubble.frame({.x = 900, .y = 560});
                surface = frame.window;
                const auto after = detail::bubble_particles_with_ids(surface, particles);
                const auto *particle = particles.begin();
                for (std::size_t i = 0; found && i < after; ++i, ++particle) {
                    CHECK(particle->id != source);
                }
            }
        }
    }

    void particle_continuity_and_evaporation() {
        Bubble bubble;
        bubble.begin(Transition::Close, BubbleDuration{.42}, 19, SIZE);
        std::array<detail::IdentifiedParticle, K_BUBBLE_MAX_PARTICLES> previous{};
        std::array<detail::IdentifiedParticle, K_BUBBLE_MAX_PARTICLES> current{};
        std::size_t old_count = 0;
        std::size_t peak = 0;
        bool burst = false;
        for (int frame = 0; frame < 101; ++frame) {
            const auto surface = bubble.frame(SIZE).window;
            const auto count = detail::bubble_particles_with_ids(surface, current);
            peak = std::max(peak, count);
            for (const auto &current_particle : std::span(current).first(count)) {
                burst |= current_particle.id >= 1000 && current_particle.id < 2000;
                for (const auto &previous_particle : std::span(previous).first(old_count)) {
                    if (previous_particle.id != current_particle.id) {
                        continue;
                    }
                    const auto &prior_particle = previous_particle.particle;
                    const bool attached = current_particle.id >= 2000 && current_particle.id < 3000;
                    // Attached ligaments follow the rolling film, not just the puncture front.
                    const double speedLimit = surface.speed * (attached ? 2 : 1);
                    CHECK(std::hypot(current_particle.particle.centre.x - prior_particle.centre.x,
                              current_particle.particle.centre.y - prior_particle.centre.y) <=
                          (speedLimit * .01) + 2);
                    if (attached) {
                        CHECK(current_particle.particle.radius + 1e-9 >= prior_particle.radius);
                    } else if (current_particle.particle.blur == 0 && prior_particle.blur == 0) {
                        CHECK(current_particle.particle.radius <= prior_particle.radius + 1e-9);
                    }
                }
            }
            previous = current;
            old_count = count;
            bubble.advance(.0042);
        }
        CHECK(peak > 0 && peak <= K_BUBBLE_MAX_PARTICLES);
        CHECK(burst);
        CHECK(old_count == 0);
    }
    void fingers_start_gradually() {
        Bubble bubble;
        bubble.begin(Transition::Close, BubbleDuration{.42}, 42, SIZE);
        advance_for(bubble, .42 * .17);
        auto surface = bubble.frame(SIZE).window;
        CHECK(std::get<0>(surface.holes).radius < std::max(24.0, .08 * surface.half_size.y));
        std::array<detail::IdentifiedParticle, K_BUBBLE_MAX_PARTICLES> particles{};
        CHECK(detail::bubble_particles_with_ids(surface, particles) == 0);
        Bubble shell;
        shell.begin(Transition::Open, BubbleDuration{.62}, 42, SIZE);
        advance_for(shell, .62 * .32);
        const auto earlyShell = shell.frame(SIZE).shell;
        CHECK(std::get<0>(earlyShell.holes).radius * earlyShell.half_size.x <
              std::max(24.0, .08 * earlyShell.half_size.x));
        CHECK(detail::bubble_particles_with_ids(earlyShell, particles) == 0);
        bool varied = false;
        bool satellite = false;
        for (int frame = 0; frame < 20; ++frame) {
            bubble.advance(.005);
            surface = bubble.frame(SIZE).window;
            const auto count = detail::bubble_particles_with_ids(surface, particles);
            double shortest = 1e9;
            double longest = 0;
            std::size_t forming = 0;
            const auto *particle = particles.begin();
            for (std::size_t i = 0; i < count; ++i, ++particle) {
                if (particle->id >= 10000) {
                    const auto source = (particle->id - 10000) / 2;
                    const auto *candidate = particles.begin();
                    for (std::size_t j = 0; j < count; ++j, ++candidate) {
                        if (candidate->id != source) {
                            continue;
                        }
                        satellite = true;
                        CHECK(particle->particle.radius < candidate->particle.radius);
                    }
                }
                const auto &drop = *particle;
                if (drop.id < 2000 || drop.id >= 3000) {
                    continue;
                }
                ++forming;
                CHECK(drop.particle.radius > drop.particle.tail_radius);
                const double length = std::hypot(drop.particle.centre.x - drop.particle.tail.x,
                    drop.particle.centre.y - drop.particle.tail.y);
                shortest = std::min(shortest, length);
                longest = std::max(longest, length);
            }
            varied |= forming >= 3 && longest - shortest > 3;
        }
        CHECK(varied && satellite);
    }

    void curled_geometry_and_attachments() {
        BubbleSurface surface;
        surface.half_size = {.x = 300, .y = 200};
        surface.aureole = 1;
        BubbleHole hole;
        hole.phase = {.2, -.4, 0, 0};
        const auto section = bubble_curl_section(surface, hole, 100, .7);
        const Vec3 base{.x = 100, .y = 20, .z = 0};
        const Vec3 outward{.x = 1, .y = 0, .z = 0};
        const Vec3 normalValue{.x = 0, .y = 0, .z = 1};
        const auto root = bubble_curl_sample(base, outward, normalValue, section, 0);
        CHECK(root.position.x == base.x && root.position.y == base.y && root.position.z == base.z);
        CHECK(root.normal.x == 0 && root.normal.y == 0 && root.normal.z == 1);
        for (int i = 0; i <= 20; ++i) {
            const auto sample = bubble_curl_sample(base, outward, normalValue, section, i / 20.0);
            CHECK(std::abs(std::hypot(sample.normal.x, sample.normal.z) - 1) < 1e-12);
            CHECK(std::hypot(sample.position.x - base.x, sample.position.z - base.z) <=
                  section.width + 1e-9);
        }
        Bubble bubble;
        bubble.begin(Transition::Close, BubbleDuration{.42}, 42, SIZE);
        std::array<detail::IdentifiedParticle, K_BUBBLE_MAX_PARTICLES> particles{};
        bool attached = false;
        for (int frame = 0; frame < 90; ++frame) {
            const auto surfaceValue = bubble.frame(SIZE).window;
            const auto count = detail::bubble_particles_with_ids(surfaceValue, particles);
            for (const auto &drop : std::span(particles).first(count)) {
                if (drop.id < 2000 || drop.id >= 3000) {
                    continue;
                }
                const std::size_t holeIndex = (drop.id - 2000) / 104;
                const auto &source_hole = surfaceValue.holes[holeIndex];
                const double phi = std::atan2(drop.particle.tail.y - source_hole.centre.y,
                    drop.particle.tail.x - source_hole.centre.x);
                const auto expected = bubble_peel_sample(surfaceValue, source_hole, phi, 1);
                CHECK(std::hypot(expected.position.x - drop.particle.tail.x,
                          expected.position.y - drop.particle.tail.y) < 1e-6);
                attached = true;
            }
            bubble.advance(.0042);
        }
        CHECK(attached);
    }

    void spherical_peel_azimuth_round_trip() {
        BubbleSurface surface;
        surface.spherical = true;
        surface.half_size = {.x = 200, .y = 200};
        surface.aureole = .8;
        surface.hole_count = 4;
        const std::array<double, 4> heights{.2, -.899, .9, -.96};
        for (std::size_t i = 0; i < surface.hole_count; ++i) {
            auto &hole = surface.holes[i];
            const double zValue = heights[i];
            hole.centre = {.x = std::sqrt(1 - (zValue * zValue)), .y = 0, .z = zValue};
            hole.radius = .45 + (.03 * static_cast<double>(i));
            hole.amplitude = {.03, -.02, .01, .005};
            hole.phase = {.2, -.4, .7, -1.1};
        }
        // Expected tangent signs for the four fixed centres, including z == .9.
        const std::array<double, 4> tangentY{1, 1, -1, 1};
        for (std::size_t i = 0; i < surface.hole_count; ++i) {
            const auto &hole = surface.holes[i];
            for (const double phi : std::array{-3.0, -1.2, 0.0, .7, 2.8}) {
                const auto sample = bubble_peel_sample(surface, hole, phi, 0);
                const double actual = bubble_hole_azimuth(hole, sample.position, true);
                CHECK(std::abs(std::remainder(actual - phi, 2 * std::numbers::pi)) < 1e-12);
                const double boundary = bubble_hole_boundary(hole, phi);
                const auto section = bubble_curl_section(surface, hole, boundary * 200, phi);
                const double root = boundary + (section.width / 200);
                // These centres lie in the x-z plane. Independently, z-axis cross centre
                // points along +y; x-axis cross centre points along -sign(z) y.
                const double tangentYValue = tangentY[i];
                const double radial = 200 * std::sin(root);
                const double axialDistance = 200 * std::cos(root);
                const Vec3 expected{
                    .x = (hole.centre.x * axialDistance) -
                         (hole.centre.z * tangentYValue * std::sin(phi) * radial),
                    .y = tangentYValue * std::cos(phi) * radial,
                    .z = (hole.centre.z * axialDistance) +
                         (hole.centre.x * tangentYValue * std::sin(phi) * radial),
                };
                CHECK(std::abs(sample.position.x - expected.x) < 1e-10);
                CHECK(std::abs(sample.position.y - expected.y) < 1e-10);
                CHECK(std::abs(sample.position.z - expected.z) < 1e-10);
                const double expectedAzimuth = bubble_hole_azimuth(hole, expected, true);
                CHECK(
                    std::abs(std::remainder(expectedAzimuth - phi, 2 * std::numbers::pi)) < 1e-12);
                const double axial =
                    ((hole.centre.x * sample.position.x) + (hole.centre.y * sample.position.y) +
                        (hole.centre.z * sample.position.z)) /
                    200;
                CHECK(std::abs(axial - std::cos(root)) < 1e-12);
                CHECK(std::abs(std::hypot(sample.position.x, sample.position.y, sample.position.z) -
                               200) < 1e-10);
                CHECK(std::abs(sample.normal.x - (sample.position.x / 200)) < 1e-12);
                CHECK(std::abs(sample.normal.y - (sample.position.y / 200)) < 1e-12);
                CHECK(std::abs(sample.normal.z - (sample.position.z / 200)) < 1e-12);
            }
        }
    }

    void all_pairwise_merges_fit() {
        static_assert(K_BUBBLE_MAX_MERGES == 6);
        static_assert(K_BUBBLE_MAX_SHEETS == K_BUBBLE_MAX_MERGES + 1);
        BubbleSurface surface;
        surface.half_size = {.x = 200, .y = 200};
        surface.speed = 300;
        surface.hole_count = K_BUBBLE_HOLES;
        const double offset = std::sqrt(5000.0);
        surface.holes[0].centre = {0, -offset, 0};
        surface.holes[1].centre = {offset, 0, 0};
        surface.holes[2].centre = {0, offset, 0};
        surface.holes[3].centre = {-offset, 0, 0};
        // The four fronts nearly meet at the centre. Recede there so both diagonal
        // merges survive. The first farthest corner belongs to holes 0 and 3; recede
        // there as well, leaving visible material inside the rectangular boundary.
        for (std::size_t i = 0; i < surface.holes.size(); ++i) {
            auto &hole = surface.holes[i];
            const double phi = std::atan2(-hole.centre.y, -hole.centre.x);
            const double cornerPhi = std::atan2(-200 - hole.centre.y, -200 - hole.centre.x);
            const double delta =
                (i == 0 || i == 3) ? std::remainder(cornerPhi - phi, 2 * std::numbers::pi) : 0;
            for (std::size_t mode = 0; mode < K_BUBBLE_RIM_MODES.size(); ++mode) {
                const double half = K_BUBBLE_RIM_MODES[mode] * delta * .5;
                hole.phase[mode] = std::numbers::pi - (K_BUBBLE_RIM_MODES[mode] * phi) - half +
                                   (std::cos(half) < 0 ? std::numbers::pi : 0);
            }
        }
        const auto &events_value = detail::collapse(surface);
        CHECK(events_value.merge_count == K_BUBBLE_MAX_MERGES);
        const std::array<std::uint32_t, K_BUBBLE_MAX_MERGES> expected{
            1005, 1010, 1015, 1030, 1035, 1055};
        for (std::size_t i = 0; i < expected.size(); ++i) {
            CHECK(events_value.merges[i].id == expected[i]);
            CHECK(events_value.merges[i].time > 0 && events_value.merges[i].time < 1);
            CHECK(std::isfinite(events_value.merges[i].position.x));
            CHECK(std::isfinite(events_value.merges[i].position.y));
        }
        surface.closing = true;
        surface.aureole = 1;
        surface.clock = 1;
        std::array<BubbleSheet, K_BUBBLE_MAX_SHEETS> sheets{};
        const auto count = bubble_sheets(surface, sheets);
        CHECK(count == K_BUBBLE_MAX_SHEETS);
        const auto actual = std::span(sheets).first(count);
        for (const auto idValue : expected) {
            CHECK(std::ranges::any_of(
                actual, [idValue](const BubbleSheet &sheet) { return sheet.id == idValue; }));
        }
        CHECK(
            std::ranges::any_of(actual, [](const BubbleSheet &sheet) { return sheet.id == 1200; }));
    }

    void collapse_cache_retains_alternating_surfaces() {
        // Regression for the former two-slot collapse cache: one key per membrane kind, so
        // alternating flat surfaces evicted each other every frame. Retention is visible
        // through the returned references: A/B/A must hand back A's original entry with
        // identical results while B's entry still yields B's results.
        BubbleSurface flat;
        flat.half_size = {.x = 200, .y = 150};
        flat.speed = 300;
        flat.hole_count = K_BUBBLE_HOLES;
        flat.holes[0].centre = {.x = 0, .y = -70, .z = 0};
        flat.holes[1].centre = {.x = 70, .y = 0, .z = 0};
        flat.holes[2].centre = {.x = 0, .y = 70, .z = 0};
        flat.holes[3].centre = {.x = -70, .y = 0, .z = 0};

        const auto &first_flat = detail::collapse(flat);
        const auto flatSnapshot = first_flat;
        BubbleSurface other = flat;
        other.speed = 150;
        const auto &first_other = detail::collapse(other);
        const auto otherSnapshot = first_other;
        CHECK(&first_other != &first_flat);
        CHECK(otherSnapshot.time != flatSnapshot.time);

        const auto &again_flat = detail::collapse(flat);
        CHECK(&again_flat == &first_flat);
        CHECK(again_flat.time == flatSnapshot.time &&
              again_flat.position == flatSnapshot.position &&
              again_flat.merge_count == flatSnapshot.merge_count);
        CHECK(first_other.time == otherSnapshot.time &&
              first_other.position == otherSnapshot.position);

        // `spherical` is part of the key: a twin differing only there neither false-hits
        // the flat entry nor evicts it.
        BubbleSurface spherical_twin = flat;
        spherical_twin.spherical = true;
        const auto &spherical = detail::collapse(spherical_twin);
        CHECK(&spherical != &first_flat);
        CHECK(spherical.time != flatSnapshot.time ||
              spherical.position.x != flatSnapshot.position.x ||
              spherical.position.y != flatSnapshot.position.y);
        CHECK(&detail::collapse(flat) == &first_flat);

        // Frame-advancing fields collapse never reads must not defeat reuse.
        BubbleSurface advanced = flat;
        advanced.clock = 1;
        advanced.holes[0].radius = 123;
        advanced.holes[0].amplitude.fill(1);
        advanced.holes[1].precursor = .5;
        CHECK(&detail::collapse(advanced) == &first_flat);

        // A keyed generation field (rim phase) must miss to a different retained entry.
        BubbleSurface phased = flat;
        phased.holes[0].phase[0] += 1;
        CHECK(&detail::collapse(phased) != &first_flat);
        CHECK(&detail::collapse(flat) == &first_flat);
    }

    void sheets_contract() {
        Bubble bubble;
        bubble.begin(Transition::Close, BubbleDuration{2.0}, 19, SIZE);
        std::array<BubbleSheet, K_BUBBLE_MAX_SHEETS> sheets{};
        std::array<BubbleSheet, K_BUBBLE_MAX_SHEETS> again{};
        bool born = false;
        bool moved = false;
        bool expired = false;
        std::array<std::uint32_t, K_BUBBLE_MAX_SHEETS> retired{};
        std::size_t retired_count = 0;
        for (int frame = 0; frame < 999; ++frame) {
            const auto surface = bubble.frame(SIZE).window;
            const auto count = bubble_sheets(surface, sheets);
            CHECK(count <= K_BUBBLE_MAX_SHEETS);
            CHECK(bubble_sheets(surface, again) == count);
            const auto *sheet_it = sheets.begin();
            auto again_it = std::span(again).begin();
            for (std::size_t i = 0; i < count; ++i, ++sheet_it, ++again_it) {
                const auto &sheet = *sheet_it;
                CHECK(sheet.id == again_it->id && sheet.birth == again_it->birth);
                for (const auto retiredId : std::span(retired).first(retired_count)) {
                    if (retiredId == sheet.id) {
                        CHECK(sheet.scale == 0);
                    }
                }
                const auto retiredIds = std::span(retired).first(retired_count);
                if (sheet.scale == 0 &&
                    std::ranges::find(retiredIds, sheet.id) == retiredIds.end()) {
                    retired[retired_count++] = sheet.id;
                }
                CHECK(sheet.half_angle > 0 && sheet.half_angle <= .35);
                CHECK(sheet.scale >= 0 && sheet.scale <= 1);
                auto birth = surface;
                birth.clock = sheet.birth;
                std::array<BubbleSheet, K_BUBBLE_MAX_SHEETS> at_birth{};
                const auto birthCount = bubble_sheets(birth, at_birth);
                for (const auto &birth_sheet : std::span(at_birth).first(birthCount)) {
                    if (birth_sheet.id != sheet.id) {
                        continue;
                    }
                    auto birth_hole = birth.holes[sheet.hole];
                    birth_hole.radius = sheet.radii[sheet.hole];
                    std::size_t mode = 0;
                    for (auto &amplitude : birth_hole.amplitude) {
                        amplitude =
                            sheet.onsets[sheet.hole] * (.014 - (.002 * static_cast<double>(mode)));
                        ++mode;
                    }
                    const auto source = bubble_peel_sample(birth, birth_hole, sheet.phi, .5);
                    const auto detached = bubble_sheet_sample(birth, birth_sheet, sheet.phi, .5);
                    CHECK(std::hypot(source.position.x - detached.position.x,
                              source.position.y - detached.position.y) < 1e-8);
                    CHECK(std::abs(source.position.z - detached.position.z) < 1e-8);
                    CHECK(std::abs(source.normal.x - detached.normal.x) < 1e-8);
                    CHECK(std::abs(source.normal.y - detached.normal.y) < 1e-8);
                    CHECK(std::abs(source.normal.z - detached.normal.z) < 1e-8);
                    const double boundary = bubble_hole_boundary(birth_hole, sheet.phi);
                    const double widthValue =
                        bubble_curl_section(birth, birth_hole, boundary, sheet.phi).width;
                    const Vec3 material{
                        .x = birth_hole.centre.x +
                             ((boundary + (widthValue * .5)) * std::cos(sheet.phi)),
                        .y = birth_hole.centre.y +
                             ((boundary + (widthValue * .5)) * std::sin(sheet.phi)),
                        .z = 0,
                    };
                    CHECK(bubble_sheet_contains(birth, sheet, material));
                    born = true;
                }
                moved |= sheet.age > 0 && sheet.scale < 1 && sheet.scale > 0 &&
                         std::hypot(sheet.translation.x, sheet.translation.y) > 0;
                expired |= sheet.scale == 0;
                const auto box = bubble.bounds(SIZE);
                for (const double offset : {-1.0, 0.0, 1.0}) {
                    for (const double fraction : {0.0, .5, 1.0}) {
                        const auto point = bubble_sheet_sample(
                            surface, sheet, sheet.phi + (offset * sheet.half_angle), fraction)
                                               .position;
                        CHECK(point.x + (SIZE.x * .5) >= box.x &&
                              point.x + (SIZE.x * .5) <= box.x + box.w);
                        CHECK(point.y + (SIZE.y * .5) >= box.y &&
                              point.y + (SIZE.y * .5) <= box.y + box.h);
                    }
                }
            }
            bubble.advance(.002);
        }
        CHECK(born && moved && expired);
    }

    void pinch_birth_is_continuous() {
        Bubble bubble;
        bubble.begin(Transition::Close, BubbleDuration{.42}, 42, SIZE);
        std::array<detail::IdentifiedParticle, K_BUBBLE_MAX_PARTICLES> previous{};
        std::array<detail::IdentifiedParticle, K_BUBBLE_MAX_PARTICLES> current{};
        std::size_t old_count = 0;
        bool observed = false;
        for (int frame = 0; frame < 2000; ++frame) {
            const auto surface = bubble.frame(SIZE).window;
            const auto count = detail::bubble_particles_with_ids(surface, current);
            for (const auto &current_entry : std::span(current).first(count)) {
                if (current_entry.id >= 2000) {
                    continue;
                }
                for (const auto &previous_particle : std::span(previous).first(old_count)) {
                    if (previous_particle.id != current_entry.id + 2000) {
                        continue;
                    }
                    const auto &prior_particle = previous_particle.particle;
                    const auto &current_particle = current_entry.particle;
                    CHECK(std::hypot(prior_particle.centre.x - current_particle.centre.x,
                              prior_particle.centre.y - current_particle.centre.y) <
                          (surface.speed * surface.rate * .00021) + 1);
                    CHECK(std::hypot(prior_particle.tail.x - current_particle.tail.x,
                              prior_particle.tail.y - current_particle.tail.y) <
                          (surface.speed * surface.rate * .00021) + 1);
                    observed = true;
                }
            }
            previous = current;
            old_count = count;
            bubble.advance(.00021);
        }
        CHECK(observed);
    }

    void sheets_keep_their_source_material() {
        BubbleSurface surface;
        surface.half_size = {.x = 200, .y = 200};
        surface.hole_count = 2;
        surface.aureole = 1;
        std::get<1>(surface.holes).centre = {.x = 20, .y = 0, .z = 0};
        BubbleSheet sheet;
        sheet.hole = 0;
        sheet.half_angle = .35;
        sheet.radii = {100, 100, 0, 0};
        // Both annuli cover this point, but the second hole owns it.
        CHECK(!bubble_sheet_contains(surface, sheet, {125, 0, 0}));
        sheet.phi = std::numbers::pi;
        CHECK(bubble_sheet_contains(surface, sheet, {-125, 0, 0}));
        // Later front motion cannot change which original material detached.
        std::get<0>(surface.holes).radius = 500;
        std::get<1>(surface.holes).radius = 0;
        CHECK(bubble_sheet_contains(surface, sheet, {-125, 0, 0}));
        sheet.phi = 0;
        CHECK(!bubble_sheet_contains(surface, sheet, {125, 0, 0}));
    }
}  // namespace

int main() {
    rupture_covers_corners();
    localized_rupture_and_coverage();
    precursor_and_remnants();
    seeded_flat_coverage();
    impact_footprints_are_representable();
    impacts_use_animation_time();
    impacts_follow_droplets();
    particle_continuity_and_evaporation();
    fingers_start_gradually();
    curled_geometry_and_attachments();
    spherical_peel_azimuth_round_trip();
    all_pairwise_merges_fit();
    collapse_cache_retains_alternating_surfaces();
    sheets_contract();
    pinch_birth_is_continuous();
    sheets_keep_their_source_material();
    return g_failures == 0 ? 0 : 1;
}
