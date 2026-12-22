#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <numbers>
#include <span>

#include "Check.hpp"
#include "shared/Core.hpp"
#include "window/bubble/Bubble.hpp"
#include "window/bubble/BubbleCurl.hpp"
#include "window/bubble/BubbleFoam.hpp"
#include "window/bubble/BubbleFormation.hpp"
#include "window/bubble/BubbleRupture.hpp"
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

    void check_surface_continuity(const BubbleSurface &before, const BubbleSurface &after) {
        CHECK(before.half_size.x == after.half_size.x && before.half_size.y == after.half_size.y);
        CHECK(before.corner == after.corner && before.depth == after.depth);
        CHECK(before.core.x == after.core.x && before.core.y == after.core.y);
        CHECK(before.content == after.content && before.film == after.film);
        CHECK(before.visibility == after.visibility && before.ripple == after.ripple);
        if (before.closing) {
            CHECK(before.rupture_visibility == after.rupture_visibility);
            CHECK(before.clock == after.clock);
            CHECK(before.hole_count == after.hole_count);
            auto after_hole = std::span(after.holes).begin();
            for (const auto &before_hole : std::span(before.holes).first(before.hole_count)) {
                CHECK(before_hole.radius == after_hole->radius);
                ++after_hole;
            }
        }
    }

    void interrupted_close_is_continuous() {
        for (const double time : {0.0, 0.2, 0.38, 0.44, 0.55, 0.62, 0.85, 0.9}) {
            Bubble bubble;
            bubble.begin(Transition::Open, BubbleDuration{1}, 9, SIZE);
            advance_for(bubble, time);
            const auto before = bubble.frame(SIZE);
            bubble.begin(Transition::Close, BubbleDuration{.42}, 11, SIZE);
            const auto after = bubble.frame(SIZE);
            CHECK(bubble.active() && !bubble.opening());
            CHECK(before.seed == after.seed);
            check_surface_continuity(before.window, after.window);
            CHECK(after.window.rupture_visibility == before.window.visibility);
            CHECK(after.formation_count == before.formation_count);
            const auto *after_film = after.formation.begin();
            for (const auto &film : std::span(before.formation)
                     .first(std::min(before.formation_count, after.formation_count))) {
                CHECK(
                    film.centre.x == after_film->centre.x && film.centre.y == after_film->centre.y);
                CHECK(
                    film.radius == after_film->radius && film.visibility == after_film->visibility);
                CHECK(film.collapse == after_film->collapse &&
                      film.thickness == after_film->thickness);
                ++after_film;
            }
            advance_for(bubble, .05);
            const auto progressing = bubble.frame(SIZE);
            CHECK(std::get<0>(progressing.window.holes).radius >=
                  std::get<0>(after.window.holes).radius);
            advance_for(bubble, .5);
            CHECK(bubble.closed() && !bubble.active());
            const auto closedValue = bubble.frame(SIZE);
            for (const auto &film :
                std::span(closedValue.formation).first(closedValue.formation_count)) {
                CHECK(film.visibility == 0);
            }
        }
    }

    void interrupted_resize_keeps_window_rupture() {
        Bubble bubble;
        bubble.begin(Transition::Open, BubbleDuration{1}, 9, SIZE);
        advance_for(bubble, 0.44);
        bubble.begin(Transition::Close, BubbleDuration{1}, 11, SIZE);
        BubbleFrame original{};
        bubble.frame(SIZE, original);
        BubbleFrame resized{};
        bubble.frame({.x = SIZE.x * 1.5, .y = SIZE.y * 0.5}, resized);
        CHECK(resized.window.half_size.x == original.window.half_size.x * 1.5);
        CHECK(resized.window.half_size.y == original.window.half_size.y * 0.5);
        CHECK(std::get<0>(resized.window.holes).centre.x ==
              std::get<0>(original.window.holes).centre.x * 1.5);
        CHECK(std::get<0>(resized.window.holes).centre.y ==
              std::get<0>(original.window.holes).centre.y * .5);
        CHECK(resized.window.speed == original.window.speed * 1.5);
        BubbleFrame restored{};
        bubble.frame(SIZE, restored);
        CHECK(
            std::get<0>(restored.window.holes).radius == std::get<0>(original.window.holes).radius);
    }

    void check_surface_bounds(const Box &box, Vec2 size, const BubbleSurface &surface) {
        if (surface.visibility <= 0) {
            return;
        }
        const Vec2 centre{
            .x = (size.x / 2) + surface.motion.carry.x, .y = (size.y / 2) + surface.motion.carry.y};
        CHECK(box.x <= centre.x - surface.half_size.x - std::abs(surface.ripple));
        CHECK(box.y <= centre.y - surface.half_size.y - std::abs(surface.ripple));
        CHECK(box.x + box.w >= centre.x + surface.half_size.x + std::abs(surface.ripple));
        CHECK(box.y + box.h >= centre.y + surface.half_size.y + std::abs(surface.ripple));
    }

    void bounds_contain_the_surfaces() {
        for (const Vec2 windowSize :
            {Vec2{.x = 320, .y = 900}, Vec2{.x = 1100, .y = 320}, Vec2{.x = 640, .y = 640}, SIZE}) {
            const auto verify = [&](Transition direction) {
                Bubble bubble;
                bubble.begin(direction, BubbleDuration{1}, 8, windowSize);
                CHECK(bubble.bounds(windowSize).w > 0 && bubble.bounds(windowSize).h > 0);
                for (int i = 0; i < 100; ++i) {
                    const auto frameValue = bubble.frame(windowSize);
                    const auto box = bubble.bounds(windowSize);
                    check_surface_bounds(box, windowSize, frameValue.window);
                    check_surface_bounds(box, windowSize, frameValue.shell);
                    for (const auto &film :
                        std::span(frameValue.formation).first(frameValue.formation_count)) {
                        if (film.visibility <= 0) {
                            continue;
                        }
                        const double reach =
                            film.radius * (1 + std::abs(film.squash.x) + std::abs(film.squash.y));
                        CHECK(box.x <= (windowSize.x / 2) + film.centre.x - reach);
                        CHECK(box.y <= (windowSize.y / 2) + film.centre.y - reach);
                        CHECK(box.x + box.w >= (windowSize.x / 2) + film.centre.x + reach);
                        CHECK(box.y + box.h >= (windowSize.y / 2) + film.centre.y + reach);
                    }
                    std::array<BubbleParticle, K_BUBBLE_MAX_PARTICLES> particles{};
                    for (const auto *surface : {&frameValue.window, &frameValue.shell}) {
                        const auto count = bubble_particles(*surface, particles);
                        for (const auto &particle : std::span(particles).first(count)) {
                            CHECK(
                                box.x <= (windowSize.x / 2) + particle.centre.x - particle.radius);
                            CHECK(box.x + box.w >=
                                  (windowSize.x / 2) + particle.centre.x + particle.radius);
                            CHECK(
                                box.y <= (windowSize.y / 2) + particle.centre.y - particle.radius);
                            CHECK(box.y + box.h >=
                                  (windowSize.y / 2) + particle.centre.y + particle.radius);
                            CHECK(box.x <=
                                  (windowSize.x / 2) + particle.tail.x - particle.tail_radius);
                            CHECK(box.x + box.w >=
                                  (windowSize.x / 2) + particle.tail.x + particle.tail_radius);
                            CHECK(box.y <=
                                  (windowSize.y / 2) + particle.tail.y - particle.tail_radius);
                            CHECK(box.y + box.h >=
                                  (windowSize.y / 2) + particle.tail.y + particle.tail_radius);
                        }
                    }
                    bubble.advance(0.01);
                }
            };
            verify(Transition::Open);
            verify(Transition::Close);
        }
    }

    void wide_windows_keep_tight_vertical_bounds() {
        Bubble normal;
        Bubble wide;
        normal.begin(Transition::Close, BubbleDuration{1}, 8, {.x = 600, .y = 200});
        wide.begin(Transition::Close, BubbleDuration{1}, 8, {.x = 1800, .y = 200});
        advance_for(normal, 0.6);
        advance_for(wide, 0.6);
        CHECK(normal.bounds({600, 200}).h == wide.bounds({1800, 200}).h);
    }

    void deterministic_and_invalid_input() {
        Bubble first_bubble;
        Bubble bubble;
        first_bubble.begin(Transition::Open, BubbleDuration{1}, 55, SIZE);
        bubble.begin(Transition::Open, BubbleDuration{1}, 55, SIZE);
        advance_for(first_bubble, 0.84, 0.01);
        advance_for(bubble, 0.84, 0.02);
        const auto firstFrame = first_bubble.frame(SIZE);
        const auto secondFrame = bubble.frame(SIZE);
        CHECK(std::abs(firstFrame.window.half_size.x - secondFrame.window.half_size.x) < 1e-9);
        CHECK(std::abs(firstFrame.window.depth - secondFrame.window.depth) < 1e-9 &&
              firstFrame.seed == secondFrame.seed);
        CHECK(std::abs(firstFrame.window.core.x - secondFrame.window.core.x) < 1e-9 &&
              std::abs(firstFrame.window.core.y - secondFrame.window.core.y) < 1e-9);
        CHECK(firstFrame.formation_count == secondFrame.formation_count);
        const auto *second_film = secondFrame.formation.begin();
        for (const auto &film : std::span(firstFrame.formation)
                 .first(std::min(firstFrame.formation_count, secondFrame.formation_count))) {
            CHECK(std::abs(film.radius - second_film->radius) < 1e-9);
            CHECK(std::abs(film.centre.x - second_film->centre.x) < 1e-9);
            CHECK(std::abs(film.centre.y - second_film->centre.y) < 1e-9);
            CHECK(std::abs(film.visibility - second_film->visibility) < 1e-9);
            ++second_film;
        }
        first_bubble.advance(-1);
        first_bubble.advance(std::numeric_limits<double>::quiet_NaN());
        CHECK(first_bubble.frame(SIZE).window.half_size.x == firstFrame.window.half_size.x);
        first_bubble.advance(30);
        CHECK(std::isfinite(first_bubble.frame(SIZE).window.half_size.x));
        first_bubble.reset();
        CHECK(!first_bubble.active() && !first_bubble.closed());
        first_bubble.begin(Transition::Close, BubbleDuration{0}, 1, SIZE);
        CHECK(!first_bubble.active() && !first_bubble.closed());
        first_bubble.begin(Transition::Open, BubbleDuration{1}, 1, {.x = 0, .y = 100});
        CHECK(!first_bubble.active());
        const Box invalid =
            first_bubble.bounds({.x = std::numeric_limits<double>::infinity(), .y = 2});
        CHECK(invalid.w == 0 && invalid.h == 0);
    }
    void seeded_rupture_draw_order() {
        for (std::uint64_t input = 0; input < 64; ++input) {
            auto random = input;
            const double material = unit_draw(random);
            const double xMagnitude = .16 + (.12 * unit_draw(random));
            const double x = xMagnitude * (unit_draw(random) < .5 ? -1 : 1);
            const double yMagnitude = .12 + (.12 * unit_draw(random));
            const double y = yMagnitude * (unit_draw(random) < .5 ? -1 : 1);
            Bubble bubble;
            bubble.begin(Transition::Close, BubbleDuration{1}, input, SIZE);
            BubbleFrame frame{};
            bubble.frame(SIZE, frame);
            CHECK(frame.seed == material);
            CHECK(frame.window.holes[0].centre.x == x * SIZE.x * .5);
            CHECK(frame.window.holes[0].centre.y == -std::abs(y) * SIZE.y * .5);
        }
    }
    void numeric_duration_and_resize_frames_are_finite() {
        const double inf = std::numeric_limits<double>::infinity();
        const double nanValue = std::numeric_limits<double>::quiet_NaN();
        const double tiny = std::numeric_limits<double>::denorm_min();
        const double huge = std::numeric_limits<double>::max();
        for (const double duration : {nanValue, inf, -inf, tiny, huge}) {
            Bubble bubble;
            bubble.begin(Transition::Close, BubbleDuration{duration}, 7, SIZE);
            const auto frameValue2 = bubble.frame(SIZE);
            CHECK(std::isfinite(frameValue2.window.clock));
            CHECK(std::isfinite(frameValue2.window.rate));
            CHECK(std::isfinite(frameValue2.window.half_size.x));
            for (const auto &hole :
                std::span(frameValue2.window.holes).first(frameValue2.window.hole_count)) {
                CHECK(std::isfinite(hole.radius) && std::isfinite(hole.rim));
            }
        }
        for (const double side : {nanValue, inf, -inf, tiny, huge}) {
            Bubble bubble;
            bubble.begin(Transition::Close, BubbleDuration{1}, 7, {.x = side, .y = 100});
            const auto frameValue2 = bubble.frame({.x = 100, .y = 100});
            CHECK(std::isfinite(frameValue2.window.half_size.x));
            CHECK(std::isfinite(frameValue2.window.motion.extent.x));
            for (const auto &hole :
                std::span(frameValue2.window.holes).first(frameValue2.window.hole_count)) {
                CHECK(std::isfinite(hole.centre.x));
            }
        }
    }

    void frames_are_independent_snapshots() {
        Bubble first;
        Bubble second;
        first.begin(Transition::Close, BubbleDuration{1}, 9, SIZE);
        second.begin(Transition::Close, BubbleDuration{1}, 13, SIZE);
        advance_for(first, .5);
        advance_for(second, .5);
        BubbleFrame first_frame{};
        BubbleFrame second_frame{};
        first.frame(SIZE, first_frame);
        second.frame(SIZE, second_frame);
        const double firstHalf = first_frame.window.half_size.x;
        const double secondHalf = second_frame.window.half_size.x;
        CHECK(firstHalf > 0 && secondHalf > 0);
        // Projecting the other bubble, and the same bubble at another size into its own
        // scratch, must not disturb a retained scratch or by-value frame.
        const auto retained = first.frame(SIZE);
        second.frame({.x = SIZE.x * 2, .y = SIZE.y}, second_frame);
        CHECK(first_frame.window.half_size.x == firstHalf);
        CHECK(retained.window.half_size.x == firstHalf);
        CHECK(second_frame.window.half_size.x > secondHalf);
        // The by-value convenience and the scratch overload agree exactly.
        BubbleFrame again{};
        first.frame(SIZE, again);
        CHECK(again.window.half_size.x == retained.window.half_size.x &&
              again.seed == retained.seed &&
              again.window.holes[0].radius == retained.window.holes[0].radius);
    }

}  // namespace

int main() {
    interrupted_close_is_continuous();
    interrupted_resize_keeps_window_rupture();
    bounds_contain_the_surfaces();
    wide_windows_keep_tight_vertical_bounds();
    deterministic_and_invalid_input();
    seeded_rupture_draw_order();
    numeric_duration_and_resize_frames_are_finite();
    frames_are_independent_snapshots();
    return g_failures == 0 ? 0 : 1;
}
