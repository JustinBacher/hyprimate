#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <span>

#include "Check.hpp"
#include "shared/Core.hpp"
#include "window/bubble/Bubble.hpp"
#include "window/bubble/BubbleFormation.hpp"

namespace {
    using namespace hyprimate;
    constexpr Vec2 SIZE{.x = 1000, .y = 700};
    void formation_during_opening() {
        for (const Vec2 windowSize :
            {Vec2{.x = 320, .y = 900}, Vec2{.x = 1100, .y = 320}, Vec2{.x = 640, .y = 640}, SIZE}) {
            Bubble bubble;
            bubble.begin(Transition::Open, BubbleDuration{1}, 42, windowSize);
            auto previous = bubble.frame(windowSize);
            const double shortHalf = std::min(windowSize.x, windowSize.y) / 2;
            bool contact = false;
            bool deformed = false;
            bool lingered = false;
            bool late_birth = false;
            bool short_first = windowSize.x == windowSize.y;
            bool early_morph = false;
            bool grew_from_companion = false;
            double emerged = -1;
            std::size_t peak_early = 0;
            std::size_t births = 0;
            double smallest = std::numeric_limits<double>::infinity();
            double largest = 0;
            for (int i = 1; i <= 1000; ++i) {
                bubble.advance(.001);
                const auto frameValue = bubble.frame(windowSize);
                CHECK(frameValue.formation_count <= frameValue.formation.size());
                CHECK(frameValue.shell.visibility == 0 && frameValue.window.hole_count == 0);
                // Visibility, size and position of the window bubble change continuously.
                CHECK(std::abs(frameValue.window.visibility - previous.window.visibility) < .05);
                CHECK(std::abs(frameValue.window.content - previous.window.content) < .05);
                if (previous.window.visibility > 0) {
                    CHECK(std::abs(frameValue.window.half_size.x - previous.window.half_size.x) <
                          windowSize.x * .03);
                    CHECK(std::abs(frameValue.window.half_size.y - previous.window.half_size.y) <
                          windowSize.y * .03);
                    CHECK(std::abs(frameValue.window.corner - previous.window.corner) <
                          std::max(windowSize.x, windowSize.y) * .03);
                }
                if (emerged < 0 && frameValue.window.visibility > 0) {
                    emerged = i / 1000.0;
                    // It is the film it grew from, drawn at the same place and size while its
                    // membrane takes over, and that film was already there a moment before.
                    const auto &origin = std::get<BUBBLE_FOAM_CAPACITY>(frameValue.formation);
                    CHECK(frameValue.formation_count == BUBBLE_FORMATION_CAPACITY &&
                          origin.visibility > .9);
                    CHECK(std::abs(origin.radius - frameValue.window.half_size.x) <
                          1e-6 * windowSize.x);
                    CHECK(origin.centre.x == frameValue.window.motion.carry.x &&
                          origin.centre.y == frameValue.window.motion.carry.y);
                    for (const auto &film :
                        std::span(previous.formation).first(previous.formation_count)) {
                        if (film.visibility <= 0) {
                            continue;
                        }
                        const double gap = std::hypot(
                            film.centre.x - origin.centre.x, film.centre.y - origin.centre.y);
                        grew_from_companion |=
                            gap < origin.radius * .2 && film.radius > origin.radius * .8;
                    }
                }
                if (frameValue.window.visibility > 0) {
                    const double xEdge =
                        frameValue.window.half_size.x + std::abs(frameValue.window.motion.carry.x);
                    const double yEdge =
                        frameValue.window.half_size.y + std::abs(frameValue.window.motion.carry.y);
                    const bool xContact = xEdge >= (windowSize.x / 2) - (shortHalf * .02);
                    const bool yContact = yEdge >= (windowSize.y / 2) - (shortHalf * .02);
                    if (!contact && (xContact || yContact)) {
                        short_first = windowSize.x == windowSize.y ||
                                      (windowSize.x < windowSize.y ? xContact : yContact);
                    }
                    contact |= xContact || yContact;
                    if (std::abs(frameValue.window.half_size.x - frameValue.window.half_size.y) >
                        shortHalf * .1) {
                        CHECK(contact);
                        deformed = true;
                    }
                    if (contact && !(xContact && yContact)) {
                        const double small =
                            std::min(frameValue.window.half_size.x, frameValue.window.half_size.y);
                        constexpr double piValue = std::numbers::pi;
                        const double area =
                            (4 * frameValue.window.half_size.x * frameValue.window.half_size.y) -
                            ((4 - piValue) * frameValue.window.corner * frameValue.window.corner);
                        // A modest amount of inflation after first contact must
                        // already flatten the ends, before the other walls arrive.
                        if (area > 1.08 * piValue * small * small) {
                            CHECK(frameValue.window.corner < .97 * small);
                            early_morph = true;
                        }
                    }
                }
                std::size_t live = 0;
                std::size_t index = 0;
                const auto *previous_film = previous.formation.begin();
                for (const auto &film :
                    std::span(frameValue.formation).first(frameValue.formation_count)) {
                    if (film.visibility > 0) {
                        ++live;
                        CHECK(film.radius > 0 && std::isfinite(film.centre.x) &&
                              std::isfinite(film.centre.y));
                        CHECK(film.thickness > 250 && film.thickness < 900);
                        if (index < previous.formation_count && previous_film->visibility > 0 &&
                            previous_film->seed == film.seed) {
                            CHECK(std::abs(film.radius - previous_film->radius) <
                                  std::max(windowSize.x, windowSize.y) * .02);
                            CHECK(std::hypot(film.centre.x - previous_film->centre.x,
                                      film.centre.y - previous_film->centre.y) <
                                  std::max(windowSize.x, windowSize.y) * .05);
                        } else {
                            ++births;
                            late_birth |= i > 300;
                        }
                        if (film.growth >= 1 && film.collapse == 0) {
                            smallest = std::min(smallest, film.radius);
                            largest = std::max(largest, film.radius);
                        }
                    }
                    ++index;
                    ++previous_film;
                }
                if (i < 500) {
                    peak_early = std::max(peak_early, live);
                }
                lingered |= bubble.landed() && live > 0;
                previous = frameValue;
            }
            // Small bubbles hold the stage for the first half; the window bubble forms late.
            CHECK(emerged >= .5 && emerged <= .72);
            CHECK(grew_from_companion);
            CHECK(peak_early >= 15 && births > peak_early && late_birth);
            CHECK(largest > smallest * 3);
            CHECK(contact && short_first && lingered);
            if (windowSize.x != windowSize.y) {
                CHECK(deformed && early_morph);
            }
            CHECK(!bubble.active() && !bubble.closed());
            CHECK(previous.window.half_size.x == windowSize.x / 2 &&
                  previous.window.half_size.y == windowSize.y / 2);
            CHECK(previous.window.corner == 0 && previous.window.depth == 0);
            CHECK(previous.window.content == 1 && previous.window.visibility == 1);
            CHECK(previous.window.core.x == 0 && previous.window.core.y == 0);
            for (const auto &film : std::span(previous.formation).first(previous.formation_count)) {
                CHECK(film.visibility == 0);
            }
        }
    }
    // Where the window bubble forms comes from the foam's own history, not a fixed point, and
    // its companions keep pushing it while it grows.
    void formation_movement_depends_on_seed() {
        std::array<Vec2, 2> origins{};
        auto *origin = origins.begin();
        for (int seed = 0; seed < 2; ++seed, ++origin) {
            Bubble bubble;
            bubble.begin(Transition::Open, BubbleDuration{1}, 40 + seed, SIZE);
            bool emerged = false;
            bool pushed = false;
            Vec2 previous{};
            for (int i = 0; i < 900; ++i) {
                bubble.advance(.001);
                const auto frameValue = bubble.frame(SIZE);
                const auto &surface = frameValue.window;
                if (surface.visibility <= 0) {
                    continue;
                }
                if (!emerged) {
                    emerged = true;
                    *origin = surface.motion.carry;
                } else if (!bubble.landed()) {
                    bool touching = false;
                    for (const auto &other : std::span(frameValue.formation)
                             .first(std::min(BUBBLE_FOAM_CAPACITY, frameValue.formation_count))) {
                        if (other.visibility <= 0) {
                            continue;
                        }
                        const double distance = std::hypot(surface.motion.carry.x - other.centre.x,
                            surface.motion.carry.y - other.centre.y);
                        touching |= distance <= std::max(surface.half_size.x, surface.half_size.y) +
                                                    other.radius;
                    }
                    const double step = std::hypot(
                        surface.motion.carry.x - previous.x, surface.motion.carry.y - previous.y);
                    pushed |= touching && step > 1e-3;
                }
                previous = surface.motion.carry;
            }
            CHECK(emerged && pushed);
        }
        CHECK(
            std::hypot(std::get<0>(origins).x - std::get<1>(origins).x,
                std::get<0>(origins).y - std::get<1>(origins).y) > .02 * std::min(SIZE.x, SIZE.y));
    }
    void pressure_changes_inflation_and_settles() {
        constexpr double piValue = std::numbers::pi;
        for (const Vec2 windowSize :
            {Vec2{.x = 320, .y = 900}, Vec2{.x = 1100, .y = 320}, Vec2{.x = 640, .y = 640}, SIZE}) {
            Bubble bubble;
            bubble.begin(Transition::Open, BubbleDuration{1}, 42, windowSize);
            const auto area = [](const BubbleSurface &surface) {
                return (4 * surface.half_size.x * surface.half_size.y) -
                       ((4 - piValue) * surface.corner * surface.corner);
            };
            double previous_area = area(bubble.frame(windowSize).window);
            double min_rate = std::numeric_limits<double>::infinity();
            double max_rate = 0;
            double peak_core = 0;
            double late_core = 0;
            bool positive = false;
            bool negative = false;
            double free_rate = 0;
            double constrained_rate = 0;
            int contact_step = 0;
            for (int i = 1; i <= 100; ++i) {
                bubble.advance(.01);
                const auto frameValue = bubble.frame(windowSize);
                // Equal integration intervals avoid mistaking substep quantisation (or
                // sqrt(area)'s changing radius rate) for variable air flow.
                if (i % 5 == 0) {
                    const double currentArea = area(frameValue.window);
                    const double rate = currentArea - previous_area;
                    if (i >= 15 && !bubble.landed() && rate > windowSize.x * windowSize.y * .001) {
                        min_rate = std::min(min_rate, rate);
                        max_rate = std::max(max_rate, rate);
                    }
                    if (std::max(windowSize.x, windowSize.y) >
                        2 * std::min(windowSize.x, windowSize.y)) {
                        const double radius = std::min(
                            (windowSize.x / 2) - std::abs(frameValue.window.motion.carry.x),
                            (windowSize.y / 2) - std::abs(frameValue.window.motion.carry.y));
                        const double contactRatio = currentArea / (piValue * radius * radius);
                        if (contact_step == 0) {
                            if (contactRatio < 1) {
                                free_rate = rate;
                            } else {
                                contact_step = i;
                            }
                        }
                        // Compare complete intervals on either side of contact.
                        if (contact_step > 0 && i == contact_step + 10) {
                            constrained_rate = rate;
                        }
                    }
                    previous_area = currentArea;
                }
                if (bubble.landed()) {
                    peak_core = std::max(
                        peak_core, std::hypot(frameValue.window.core.x, frameValue.window.core.y));
                    positive |=
                        frameValue.window.core.x > .0001 * std::min(windowSize.x, windowSize.y);
                    negative |=
                        frameValue.window.core.x < -.0001 * std::min(windowSize.x, windowSize.y);
                }
                if (i == 99) {
                    late_core = std::hypot(frameValue.window.core.x, frameValue.window.core.y);
                }
            }
            CHECK(max_rate > min_rate * 1.15);
            if (std::max(windowSize.x, windowSize.y) > 2 * std::min(windowSize.x, windowSize.y)) {
                CHECK(contact_step > 0 && free_rate > 0 && constrained_rate > 0);
                CHECK(constrained_rate > 1.3 * free_rate);
            }
            CHECK(peak_core > .002 * std::min(windowSize.x, windowSize.y));
            CHECK(positive && negative);
            CHECK(late_core < peak_core * .1);
            CHECK(bubble.frame(windowSize).window.core.x == 0 &&
                  bubble.frame(windowSize).window.core.y == 0);
        }
    }
    void formation_controls_keep_the_endpoint() {
        std::array<BubbleFormationParams, 20> cases{};
        std::get<0>(cases).count = 0;
        std::get<1>(cases).count = 1;
        std::get<2>(cases).birth_rate = .25;
        std::get<3>(cases).birth_rate = 2;
        std::get<4>(cases).size_variation = 0;
        std::get<5>(cases).size_variation = 1;
        std::get<6>(cases).growth_variation = 0;
        std::get<7>(cases).growth_variation = 1;
        std::get<8>(cases).interaction = .25;
        std::get<9>(cases).interaction = 2;
        std::get<10>(cases).damping = .5;
        std::get<11>(cases).damping = 2;
        std::get<12>(cases).buoyancy = 0;
        std::get<13>(cases).buoyancy = 2;
        std::get<14>(cases).linger = 0;
        std::get<15>(cases).linger = 1;
        std::get<16>(cases) = {.count = 4,
            .birth_rate = .25,
            .size_variation = 0,
            .growth_variation = 0,
            .interaction = .25,
            .damping = .5,
            .buoyancy = 0,
            .linger = 0};
        std::get<17>(cases) = {.count = 32,
            .birth_rate = 2,
            .size_variation = 1,
            .growth_variation = 1,
            .interaction = 2,
            .damping = 2,
            .buoyancy = 2,
            .linger = 1};
        std::get<18>(cases) = {.count = 32,
            .birth_rate = 2,
            .size_variation = 1,
            .growth_variation = 1,
            .interaction = 2,
            .damping = .5,
            .buoyancy = 2,
            .linger = 1};
        std::get<19>(cases) = {.count = 32,
            .birth_rate = .25,
            .size_variation = 0,
            .growth_variation = 0,
            .interaction = .25,
            .damping = 2,
            .buoyancy = 0,
            .linger = 1};
        for (const Vec2 windowSize :
            {Vec2{.x = 320, .y = 900}, Vec2{.x = 1100, .y = 320}, Vec2{.x = 640, .y = 640}}) {
            for (const auto &params : cases) {
                Bubble bubble;
                bubble.begin(Transition::Open, BubbleDuration{1}, 42, windowSize, params);
                for (int i = 0; i < 99; ++i) {
                    bubble.advance(.01);
                    const auto frameValue = bubble.frame(windowSize);
                    std::size_t visible = 0;
                    for (const auto &film :
                        std::span(frameValue.formation).first(frameValue.formation_count)) {
                        if (film.visibility > 0) {
                            ++visible;
                        }
                        CHECK(std::isfinite(film.centre.x) && std::isfinite(film.centre.y));
                        CHECK(std::isfinite(film.radius));
                    }
                    // The film the window bubble grew from is drawn once more while it takes over.
                    CHECK(visible <= static_cast<std::size_t>(params.count) + 1);
                    CHECK(std::isfinite(frameValue.window.core.x) &&
                          std::isfinite(frameValue.window.core.y));
                }
                const auto beforeEnd = bubble.frame(windowSize);
                // The exact native endpoint must not hide a failed inflation solver.
                CHECK(bubble.landed());
                CHECK(std::abs(beforeEnd.window.half_size.x - (windowSize.x / 2)) <
                      .001 * windowSize.x);
                CHECK(std::abs(beforeEnd.window.half_size.y - (windowSize.y / 2)) <
                      .001 * windowSize.y);
                CHECK(beforeEnd.window.corner < .001 * std::min(windowSize.x, windowSize.y));
                bubble.advance(.01);
                CHECK(!bubble.active() && bubble.frame(windowSize).formation_count == 0);
            }
        }
    }

    // The final foam slot must not prevent the window bubble from emerging.
    void single_companion_cannot_block_emergence() {
        constexpr int deadlineTick = 245;  // first simulation tick at or after .68
        const BubbleFormationParams params{.count = 1, .birth_rate = 2, .linger = 1};
        BubbleFormation formation;
        // Before reserving a slot, seed 255 stranded the only film away from the inlet.
        formation.begin(SIZE, 255, params);
        formation.advance(deadlineTick / 360.0, SIZE);
        BubbleFrame deadline{.size = SIZE};
        formation.write_frame(deadline);
        // At emergence the window membrane fades in from zero; geometry, rather than
        // incidental companion films, identifies the primary at the deadline.
        CHECK(deadline.window.half_size.x > 0 && deadline.window.half_size.y > 0);

        formation.advance(.78, SIZE);
        BubbleFrame visible{.size = SIZE};
        formation.write_frame(visible);
        CHECK(visible.window.visibility > 0 && visible.window.content > 0);
    }

    void deferred_size_preserves_seed() {
        const BubbleFormationParams params{.count = 40};
        BubbleFormation direct;
        BubbleFormation deferred;
        BubbleFormation zero_seed;
        direct.begin(SIZE, 255, params);
        deferred.begin({}, 255, params);
        zero_seed.begin(SIZE, 0, params);
        direct.advance(.2, SIZE);
        deferred.advance(.2, SIZE);
        zero_seed.advance(.2, SIZE);
        BubbleFrame expected{.size = SIZE};
        BubbleFrame actual{.size = SIZE};
        BubbleFrame other{.size = SIZE};
        direct.write_frame(expected);
        deferred.write_frame(actual);
        zero_seed.write_frame(other);
        // Before emergence the inlet position is exposed as the window's carry.
        // Also show that this observation distinguishes the requested seed from zero.
        CHECK(expected.window.motion.carry.x != other.window.motion.carry.x ||
              expected.window.motion.carry.y != other.window.motion.carry.y);
        CHECK(actual.window.motion.carry.x == expected.window.motion.carry.x);
        CHECK(actual.window.motion.carry.y == expected.window.motion.carry.y);
    }

    void numeric_dimensions_keep_geometry_finite() {
        const double inf = std::numeric_limits<double>::infinity();
        const double nanValue = std::numeric_limits<double>::quiet_NaN();
        const double tiny = std::numeric_limits<double>::denorm_min();
        const double huge = std::numeric_limits<double>::max();
        for (const double side : {nanValue, inf, -inf, tiny, huge}) {
            BubbleFormation formation;
            formation.begin({.x = side, .y = 100}, 42, {.count = 0});
            formation.advance(.2, {.x = 100, .y = 100});
            BubbleFrame frame{.size = {.x = 100, .y = 100}};
            formation.write_frame(frame);
            CHECK(std::isfinite(frame.window.half_size.x));
            CHECK(std::isfinite(frame.window.half_size.y));
            CHECK(std::isfinite(frame.window.motion.carry.x));
            CHECK(std::isfinite(frame.window.motion.carry.y));

            BubbleFormation sampled;
            sampled.begin(SIZE, 42, {.count = 0});
            sampled.advance(.2, SIZE);
            BubbleFrame unusual{.size = {.x = side, .y = 100}};
            sampled.write_frame(unusual);
            CHECK(std::isfinite(unusual.window.half_size.x));
            CHECK(std::isfinite(unusual.window.half_size.y));
            CHECK(std::isfinite(unusual.window.motion.carry.x));
            CHECK(std::isfinite(unusual.window.motion.carry.y));
        }
    }

    void formation_sample_reproduces_native_opening() {
        for (int step = 0; step <= BUBBLE_FORMATION_STEPS; ++step) {
            const BubbleFormationSample sample{42, SIZE, step};
            CHECK(static_cast<int>(std::floor(
                      double(sample.progress()) * BUBBLE_FORMATION_STEPS + 1e-9)) == step);
        }
        constexpr std::uint64_t inputSeed = 42;
        Bubble bubble;
        bubble.begin(Transition::Open, BubbleDuration{1}, inputSeed, SIZE);
        const auto initial = bubble.formation_sample();
        auto expected_seed = inputSeed;
        for (int draw = 0; draw < 5; ++draw) static_cast<void>(splitmix64(expected_seed));
        CHECK(initial.seed == expected_seed);
        CHECK(initial.size.x == SIZE.x && initial.size.y == SIZE.y && initial.step == 0);
        BubbleFormation guest;
        guest.begin(initial.size, initial.seed);
        for (int tick = 0; tick < 300 && bubble.opening(); ++tick) {
            bubble.advance(.003);
            const auto sample = bubble.formation_sample();
            guest.advance(sample.progress(), sample.size);
            BubbleFrame expected{.size = SIZE};
            guest.write_frame(expected);
            const auto &actual = bubble.frame(SIZE);
            CHECK(actual.formation_count == expected.formation_count);
            for (std::size_t i = 0; i < actual.formation_count; ++i) {
                const auto &a = actual.formation[i];
                const auto &b = expected.formation[i];
                if (a.visibility > 0 || b.visibility > 0) {
                    CHECK(a.centre.x == b.centre.x && a.centre.y == b.centre.y);
                    CHECK(a.radius == b.radius && a.visibility == b.visibility);
                    CHECK(a.thickness == b.thickness && a.flow == b.flow && a.seed == b.seed);
                }
            }
        }
    }

}  // namespace

int main() {
    formation_during_opening();
    formation_movement_depends_on_seed();
    pressure_changes_inflation_and_settles();
    formation_controls_keep_the_endpoint();
    single_companion_cannot_block_emergence();
    deferred_size_preserves_seed();
    numeric_dimensions_keep_geometry_finite();
    formation_sample_reproduces_native_opening();
    return g_failures == 0 ? 0 : 1;
}
