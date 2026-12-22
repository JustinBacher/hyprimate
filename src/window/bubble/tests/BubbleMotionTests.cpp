#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>

#include "Check.hpp"
#include "shared/Core.hpp"
#include "window/bubble/Bubble.hpp"
#include "window/bubble/BubbleMotion.hpp"
#include "window/bubble/BubbleWake.hpp"

namespace {
    using namespace hyprimate;
    constexpr Vec2 SIZE{.x = 900, .y = 600};
    constexpr Box BODY{.x = -440, .y = -290, .w = 880, .h = 580};
    constexpr BubbleMotionParams PARAMS{.strength = .65, .microbubbles = .5, .trail = .5};
    constexpr double TIME_STEP = 1.0 / 60.0;

    // Moves the window at velocity(t) px/s for the given time, one frame at a time.
    void travel(Bubble &bubble,
        double &time,
        double seconds,
        const std::function<Vec2(double)> &velocity,
        BubbleMotionParams params = PARAMS,
        const std::function<void(const Bubble &)> &each = {}) {
        // NOLINTNEXTLINE(bugprone-float-loop-counter,clang-analyzer-security.FloatLoopCounter):
        // Preserve the exact absolute-time FP recurrence and stopping condition.
        for (const double end = time + seconds; time < end - 1e-9; time += TIME_STEP) {
            const Vec2 velocityValue = velocity(time);
            bubble.drive({.x = velocityValue.x * TIME_STEP, .y = velocityValue.y * TIME_STEP});
            bubble.advance(TIME_STEP, SIZE, BODY, params);
            if (each) {
                each(bubble);
            }
            bubble.clear_emissions();
        }
    }
    Vec2 still([[maybe_unused]] double elapsed) {
        return {};
    }
    double drag(const Bubble &bubble) {
        return bubble.frame(SIZE).window.motion.drag.x;
    }

    void resting_window_is_untouched() {
        Bubble bubble;
        double time = 0;
        travel(bubble, time, 1, still);
        CHECK(!bubble.stirred());
        const auto frameValue = bubble.frame(SIZE);
        CHECK(frameValue.window.motion.still() && frameValue.micro_count == 0);
        CHECK(frameValue.window.core.x == 0 && frameValue.window.core.y == 0 &&
              frameValue.window.film == 0);
        CHECK(bubble.bounds(SIZE).w == SIZE.x + 16);
    }

    void acceleration_lags_steady_travel_holds_and_stopping_overshoots() {
        Bubble bubble;
        bubble.seed_motion(3);
        double time = 0;
        double peak = 0;
        // Setting off to the right: the trailing (left) film lags behind the leading edge.
        travel(
            bubble,
            time,
            .25,
            [](double) { return Vec2{.x = 1200, .y = 0}; },
            PARAMS,
            [&](const Bubble &current) { peak = std::min(peak, drag(current)); });
        CHECK(peak < -8);
        CHECK(drag(bubble) < 0);
        // Sustained travel settles into a steady stretch, smaller than the acceleration's.
        travel(bubble, time, .6, [](double) { return Vec2{.x = 1200, .y = 0}; });
        const double steady = drag(bubble);
        double spread = 0;
        travel(
            bubble,
            time,
            .3,
            [](double) { return Vec2{.x = 1200, .y = 0}; },
            PARAMS,
            [&](const Bubble &current) {
                spread = std::max(spread, std::abs(drag(current) - steady));
            });
        CHECK(steady < -2 && steady > peak);
        CHECK(spread < 1.5);
        CHECK(bubble.stirred() && bubble.frame(SIZE).window.motion.sheen > .05);
        // Stopping: the fluid carries on past the window once, then settles without snapping.
        double overshoot = 0;
        double jump = 0;
        double previous = drag(bubble);
        travel(bubble, time, 3, still, PARAMS, [&](const Bubble &current) {
            const double dragValue = drag(current);
            overshoot = std::max(overshoot, dragValue);
            jump = std::max(jump, std::abs(dragValue - previous));
            previous = dragValue;
        });
        CHECK(overshoot > 2);
        CHECK(overshoot < 2 * std::abs(peak));
        CHECK(jump < 6);
        // At rest the window is exactly its undeformed self again.
        CHECK(!bubble.stirred());
        const auto frameValue = bubble.frame(SIZE);
        CHECK(frameValue.window.motion.still() && frameValue.window.core.x == 0 &&
              frameValue.micro_count == 0);
    }

    void reversal_keeps_momentum() {
        Bubble bubble;
        bubble.seed_motion(5);
        double time = 0;
        travel(bubble, time, .8, [](double) { return Vec2{.x = 1000, .y = 0}; });
        const double before = drag(bubble);
        CHECK(before < 0);
        // The window turns back; the fluid keeps going right for a moment.
        double first = 0;
        bool sampled = false;
        bool flipped = false;
        double jump = 0;
        double previous = before;
        travel(
            bubble,
            time,
            .6,
            [](double) { return Vec2{.x = -1000, .y = 0}; },
            PARAMS,
            [&](const Bubble &current) {
                const double dragValue = drag(current);
                if (!sampled) {
                    first = dragValue, sampled = true;
                }
                flipped |= dragValue > 4;
                jump = std::max(jump, std::abs(dragValue - previous));
                previous = dragValue;
            });
        CHECK(std::abs(first - before) < 6);  // no reset at the turn
        CHECK(flipped);  // trailing film is now on the right
        CHECK(jump < 6);
        double waves = 0;
        const auto &deformation = bubble.frame(SIZE).window.motion;
        auto sine = std::span(deformation.wave_sin).begin();
        for (const double cosine : deformation.wave_cos) {
            waves += std::hypot(cosine, *sine++);
        }
        CHECK(waves > 0);
    }

    void zero_strength_moves_undeformed() {
        Bubble bubble;
        double time = 0;
        travel(
            bubble,
            time,
            .5,
            [](double) { return Vec2{.x = 1500, .y = 0}; },
            {.strength = 0, .microbubbles = 1, .trail = 1},
            [&](const Bubble &current) {
                const auto frameValue = current.frame(SIZE);
                CHECK(frameValue.window.motion.drag.x == 0 && frameValue.window.motion.sheen == 0 &&
                      frameValue.micro_count == 0);
                CHECK(current.motion().trail().empty() && current.motion().releases().empty());
            });
    }

    void offset_keeps_the_leading_edge() {
        BubbleDeformation deformation;
        deformation.drag = {.x = -20, .y = 0};
        const Vec2 half{.x = SIZE.x / 2, .y = SIZE.y / 2};
        const auto leading = bubble_motion_offset(half, deformation, {.x = half.x, .y = 0});
        const auto trailing = bubble_motion_offset(half, deformation, {.x = -half.x, .y = 0});
        // The leading face is pressed back a little by the air; its corners stay put.
        CHECK(leading.x < 0 && leading.x > -.5 * 20 && std::abs(leading.y) < 1e-9);
        const auto leadingCorner =
            bubble_motion_offset(half, deformation, {.x = half.x, .y = half.y});
        CHECK(std::abs(leadingCorner.x) < 1e-9 && std::abs(leadingCorner.y) < 1e-9);
        CHECK(std::abs(trailing.x + 20) < 1e-9);
        // The trailing film narrows across the motion.
        const auto corner = bubble_motion_offset(half, deformation, {.x = -half.x, .y = half.y});
        CHECK(corner.y < 0);
        const auto none = bubble_motion_offset(half, {}, {.x = 123, .y = -45});
        CHECK(none.x == 0 && none.y == 0);
        // Capillary modes move the outline, not the centre.
        BubbleDeformation wave;
        wave.wave_cos.front() = 3;
        const auto centre = bubble_motion_offset(half, wave, {.x = 0, .y = 0});
        const auto edge = bubble_motion_offset(half, wave, {.x = half.x, .y = 0});
        CHECK(centre.x == 0 && centre.y == 0);
        CHECK(std::abs(edge.x - 3) < 1e-9);
    }

    void microbubbles_form_migrate_and_detach() {
        Bubble moving_bubble;
        moving_bubble.seed_motion(11);
        double time = 0;
        std::size_t most = 0;
        std::size_t releases = 0;
        std::size_t trail = 0;
        std::size_t trailing = 0;
        std::size_t fast_frames = 0;
        std::size_t joined = 0;
        bool grew = false;
        bool rode_out = false;
        bool swelled = false;
        travel(
            moving_bubble,
            time,
            4,
            [](double elapsed) {
                return Vec2{
                    .x = 1500 * std::cos(elapsed * 1.6),
                    .y = 500 * std::sin(elapsed * 2.3),
                };
            },
            {.strength = .65, .microbubbles = 1, .trail = 1},
            [&](const Bubble &current) {
                const auto frameValue = current.frame(SIZE);
                most = std::max(most, frameValue.micro_count);
                for (const auto &microbubble :
                    std::span(frameValue.micro).first(frameValue.micro_count)) {
                    grew |= microbubble.growth > 0 && microbubble.growth < 1;
                    // A formed bubble sits outside the film it grew from, joined to it by its neck.
                    if (microbubble.growth >= 1 && microbubble.collapse == 0) {
                        rode_out |= std::abs(microbubble.centre.x) > BODY.w / 2 ||
                                    std::abs(microbubble.centre.y) > BODY.h / 2;
                    }
                    CHECK(microbubble.radius > 0 && microbubble.radius <= 40 &&
                          microbubble.attach > 0);
                }
                // The film swells where a bubble grows out of it.
                for (const auto &bud : frameValue.window.motion.buds) {
                    swelled |= bud.height > 0;
                    CHECK(bud.height <= (.5 * bud.width) + 1e-9);
                }
                const auto &motion = current.motion();
                for (const auto &release : motion.releases()) {
                    ++releases;
                    // The same bubble, its neck still narrowing as it lets go.
                    CHECK(
                        release.micro.attach < .5 && release.life > 0 && release.micro.radius > 0);
                    // Released bubbles inherit the window's motion but fall behind it.
                    CHECK(std::hypot(release.velocity.x, release.velocity.y) <
                          (motion.speed() * 1.2) + 120);
                }
                if (motion.speed() > 400) {
                    ++fast_frames;
                }
                if (motion.speed() > 400 && !motion.trail().empty()) {
                    ++joined;
                }
                for (const auto &point : motion.trail()) {
                    ++trail;
                    CHECK(point.half_width > 0 && point.thickness > 0 && point.strand > 0);
                    // The film comes off the trailing side and keeps some of the window's motion.
                    if ((point.position.x * point.velocity.x) +
                            (point.position.y * point.velocity.y) <
                        0) {
                        ++trailing;
                    }
                }
            });
        CHECK(most > 0 && most <= K_BUBBLE_MICRO_CAPACITY);
        CHECK(grew && rode_out && swelled);
        CHECK(releases > 0);
        CHECK(trail > 20 && trailing > trail * 9 / 10);
        // Strands stay joined to the moving film: while it moves fast, every frame moves them on.
        CHECK(fast_frames > 60 && joined > fast_frames * 9 / 10);
        // Without movement nothing new forms once the window has come to a stop, and every bubble
        // ends.
        travel(moving_bubble, time, .3, still, {.strength = .65, .microbubbles = 1, .trail = 1});
        travel(moving_bubble,
            time,
            4,
            still,
            {.strength = .65, .microbubbles = 1, .trail = 1},
            [&](const Bubble &current) {
                CHECK(current.motion().trail().empty() && current.motion().releases().empty());
            });
        CHECK(!moving_bubble.stirred() && moving_bubble.frame(SIZE).micro_count == 0);
    }

    void slow_movement_leaves_no_trail() {
        Bubble bubble;
        double time = 0;
        std::size_t points = 0;
        travel(
            bubble,
            time,
            1,
            [](double) { return Vec2{.x = 90, .y = 0}; },
            PARAMS,
            [&](const Bubble &current) {
                points += current.motion().trail().size() + current.motion().releases().size();
            });
        CHECK(points == 0);
    }

    void close_inherits_the_deformation() {
        Bubble bubble;
        double time = 0;
        travel(bubble, time, .3, [](double) { return Vec2{.x = 1400, .y = 0}; });
        const auto before = bubble.frame(SIZE);
        CHECK(before.window.motion.drag.x < 0);
        bubble.begin(Transition::Close, BubbleDuration{.42}, 9, SIZE);
        const auto after = bubble.frame(SIZE);
        CHECK(after.window.motion.drag.x == before.window.motion.drag.x);
        CHECK(after.window.core.x == before.window.core.x);
        CHECK(after.micro_count == before.micro_count);
        bubble.advance(.42 * .55);
        const auto relaxed = bubble.frame(SIZE);
        CHECK(relaxed.window.motion.drag.x == 0 && relaxed.window.motion.sheen == 0);
        const auto boundsValue = bubble.bounds(SIZE);
        CHECK(boundsValue.w > 0);
    }

    void opening_hands_over_to_movement() {
        Bubble bubble;
        bubble.seed_motion(2);
        bubble.begin(Transition::Open, BubbleDuration{.62}, 4, SIZE);
        double time = 0;
        while (!bubble.landed()) {
            bubble.advance(TIME_STEP, SIZE, BODY, PARAMS);
            time += TIME_STEP;
        }
        CHECK(bubble.active() && bubble.opening());
        const auto landedValue = bubble.frame(SIZE);
        // Movement adds to the settling core instead of replacing it.
        travel(bubble, time, .1, [](double) { return Vec2{.x = 1200, .y = 0}; });
        const auto moving = bubble.frame(SIZE);
        CHECK(moving.window.motion.drag.x < 0);
        CHECK(moving.window.half_size.x > 0 &&
              landedValue.window.thickness == moving.window.thickness);
        travel(bubble, time, 3, still);
        CHECK(!bubble.active() && !bubble.stirred());
        const auto rest = bubble.frame(SIZE);
        CHECK(rest.window.motion.still() && rest.window.core.x == 0 && rest.window.film == 0);
    }

    void wake_dries_and_ends() {
        BubbleWake wake(7);
        CHECK(wake.done() && wake.bounds().w == 0);
        for (int i = 0; i < 20; ++i) {
            BubbleTrailPoint point;
            point.position = {.x = -450, .y = 0};
            point.velocity = {.x = 300, .y = 0};
            point.half_width = 16;
            point.thickness = 600;
            point.strand = 1;
            CHECK(wake.extend(point, {.x = 100.0 + (i * 20), .y = 300}));
        }
        BubbleRelease bubble_release;
        bubble_release.micro.radius = 9;
        bubble_release.micro.thickness = 500;
        bubble_release.micro.attach = .2;
        bubble_release.velocity = {.x = 600, .y = 0};
        bubble_release.life = .6;
        CHECK(wake.release(bubble_release, {.x = 500, .y = 300}));
        const auto first = wake.bounds();
        CHECK(first.w > 380 && first.h >= 30);
        BubbleWakeView view;
        wake.view(view);
        CHECK(view.node_count == 20 && view.segment_count == 1 && view.bubble_count >= 1);
        CHECK(std::abs(view.size.x - first.w) < 1e-9);
        CHECK(std::get<19>(view.nodes).arc > std::get<0>(view.nodes).arc);
        // A free bubble drifts on a little, then slows.
        double moved = 0;
        // Screen position of the first bubble: views are relative to the wake's bounds.
        const auto screenX = [&] {
            BubbleWakeView bubble_view;
            wake.view(bubble_view);
            const Box box = wake.bounds();
            return bubble_view.bubbles.front().centre.x + box.x + (box.w * .5);
        };
        for (int i = 0; i < 12; ++i) {
            const double startX = screenX();
            wake.advance(TIME_STEP);
            moved = screenX() - startX;
        }
        CHECK(moved > 0 && moved < 600 * TIME_STEP);
        // The film dries patch by patch at its own pace: some of it is gone while some remains,
        // and what remains has lost liquid.
        bool partly = false;
        for (int i = 0; i < 300 && !wake.done(); ++i) {
            wake.advance(TIME_STEP);
            BubbleWakeView mid;
            wake.view(mid);
            if (mid.node_count > 0 && mid.node_count < 20) {
                partly = true;
                CHECK(mid.nodes.front().evaporated > 0);
            }
        }
        CHECK(partly);
        CHECK(wake.done() && wake.bounds().w == 0);

        // A strand's newest point follows the window until it is fixed, then a new one is laid.
        BubbleWake head(3);
        BubbleTrailPoint point;
        point.half_width = 8;
        point.thickness = 500;
        point.strand = 4;
        CHECK(head.extend(point, {.x = 0, .y = 0}));
        point.provisional = true;
        for (int i = 1; i < 10; ++i) {
            CHECK(head.extend(point, {.x = static_cast<double>(i * 3), .y = 0}));
        }
        BubbleWakeView joined;
        head.view(joined);
        CHECK(joined.node_count == 2 && std::abs(std::get<1>(joined.nodes).arc - 27) < 1e-9);
        // A wake holds a bounded number of strands; another one goes to a new wake.
        for (std::uint32_t id = 10; id < 10 + K_BUBBLE_WAKE_STRANDS - 1; ++id) {
            point.strand = id;
            CHECK(head.extend(point, {.x = 0, .y = 0}));
        }
        point.strand = 99;
        CHECK(!head.extend(point, {.x = 0, .y = 0}));
    }

    constexpr BubbleMotionParams ROUND{
        .strength = .65,
        .microbubbles = .5,
        .trail = .5,
        .roundness = 1,
        .shape = BubbleShape::Circle,
        .shape_speed = 1200,
    };
    double roundness(const Bubble &bubble) {
        return bubble.frame(SIZE).window.motion.round;
    }
    // Where contraction carries a point of the membrane's outline.
    Vec2 shaped(const BubbleDeformation &motion, Vec2 point) {
        return bubble_round_point({.x = SIZE.x / 2, .y = SIZE.y / 2}, motion, point);
    }
    // Distance from the centre of a rounded point of the membrane's outline.
    double reach(const BubbleDeformation &motion, Vec2 point) {
        const auto pointValue = shaped(motion, point);
        return std::hypot(pointValue.x, pointValue.y);
    }

    void rounds_up_while_moving_and_spreads_back() {
        Bubble bubble;
        bubble.seed_motion(8);
        double time = 0;
        double jump = 0;
        double previous = 0;
        const auto smooth = [&](const Bubble &current) {
            jump = std::max(jump, std::abs(roundness(current) - previous));
            previous = roundness(current);
        };
        // A quick flick already rounds the window visibly.
        travel(bubble, time, .15, [](double) { return Vec2{.x = 1500, .y = 0}; }, ROUND, smooth);
        CHECK(roundness(bubble) > .25);
        travel(bubble, time, 1, [](double) { return Vec2{.x = 1500, .y = 0}; }, ROUND, smooth);
        const auto motionValue = bubble.frame(SIZE).window.motion;
        CHECK(motionValue.round > .85 && motionValue.round < 1);
        // Nearly circular: the corners have pulled in to the edges' distance, wide as it is.
        const double side = reach(motionValue, {.x = SIZE.x / 2, .y = 0});
        const double top = reach(motionValue, {.x = 0, .y = SIZE.y / 2});
        const double corner = reach(motionValue, {.x = SIZE.x / 2, .y = SIZE.y / 2});
        CHECK(std::abs(side - top) < .08 * side && std::abs(corner - side) < .12 * side);
        CHECK(side < SIZE.x / 2);
        const auto boundsValue = bubble.bounds(SIZE);
        CHECK(boundsValue.h >= 2 * top && boundsValue.w >= 2 * side);
        // Stopping spreads it back out, past the rectangle a little, then exactly to it.
        double least = 1;
        travel(bubble, time, 3, still, ROUND, [&](const Bubble &current) {
            smooth(current);
            least = std::min(least, roundness(current));
        });
        CHECK(least < 0 && least > -.12);
        CHECK(jump < .08);
        CHECK(!bubble.stirred() && bubble.frame(SIZE).window.motion.still());
    }

    void pillow_and_ellipse_keep_the_windows_proportions() {
        for (const auto shapeValue : {BubbleShape::Pillow, BubbleShape::Ellipse}) {
            Bubble bubble;
            double time = 0;
            travel(bubble,
                time,
                1.2,
                [](double) { return Vec2{.x = 1500, .y = 0}; },
                {.strength = .65,
                    .microbubbles = .5,
                    .trail = .5,
                    .roundness = 1,
                    .shape = shapeValue});
            const auto motionValue = bubble.frame(SIZE).window.motion;
            const auto side = shaped(motionValue, {.x = SIZE.x / 2, .y = 0});
            const auto top = shaped(motionValue, {.x = 0, .y = SIZE.y / 2});
            const auto corner = shaped(motionValue, {.x = SIZE.x / 2, .y = SIZE.y / 2});
            // As wide for its height as the window. The pillow draws in slightly; the ellipse's
            // sides bow gently outward.
            CHECK(std::abs((side.x / top.y) - (SIZE.x / SIZE.y)) < .02);
            if (shapeValue == BubbleShape::Pillow) {
                CHECK(side.x < SIZE.x / 2 && side.x > .9 * SIZE.x / 2);
            } else {
                CHECK(side.x > SIZE.x / 2 && side.x < SIZE.x / 2 * 1.12);
            }
            // The corners pull in: much more for the ellipse than for the pillow.
            const double pulled = 1 - (corner.x / (SIZE.x / 2));
            if (shapeValue == BubbleShape::Pillow) {
                CHECK(pulled > .08 && pulled < .25);
            } else {
                CHECK(pulled > .18);
            }
            // A pillow's sides stay nearly straight well toward its corners.
            if (shapeValue == BubbleShape::Pillow) {
                CHECK(shaped(motionValue, {SIZE.x / 2, SIZE.y / 4}).x > .9 * SIZE.x / 2);
            }
            const auto boundsValue = bubble.bounds(SIZE);
            CHECK(boundsValue.w >= 2 * side.x && boundsValue.h >= 2 * top.y);
        }
    }

    void contraction_follows_speed() {
        const auto settle = [](double speed) {
            Bubble settling_bubble;
            double elapsed = 0;
            travel(
                settling_bubble,
                elapsed,
                1.2,
                [=](double) { return Vec2{.x = speed, .y = 0}; },
                ROUND);
            return roundness(settling_bubble);
        };
        const double slow = settle(300);
        const double brisk = settle(700);
        const double fast = settle(1500);
        CHECK(slow > 0 && slow < brisk && brisk < fast);
        CHECK(slow < .3 * fast);
        // Slowing down without stopping relaxes it as it goes.
        Bubble bubble;
        double time = 0;
        travel(bubble, time, 1, [](double) { return Vec2{.x = 1500, .y = 0}; }, ROUND);
        travel(bubble, time, 1.2, [](double) { return Vec2{.x = 300, .y = 0}; }, ROUND);
        CHECK(roundness(bubble) < .5 * fast && roundness(bubble) > .5 * slow);
        // The speed of full contraction is the setting's.
        Bubble comparison;
        time = 0;
        auto lazy = ROUND;
        lazy.shape_speed = 4000;
        travel(comparison, time, 1.2, [](double) { return Vec2{.x = 1500, .y = 0}; }, lazy);
        CHECK(roundness(comparison) < .6 * fast);
    }

    void pauses_and_resumptions_do_not_snap() {
        Bubble moving_bubble;
        double time = 0;
        double jump = 0;
        double previous = 0;
        double lowest = 1;
        const auto watch = [&](const Bubble &current) {
            jump = std::max(jump, std::abs(roundness(current) - previous));
            previous = roundness(current);
        };
        travel(
            moving_bubble, time, .8, [](double) { return Vec2{.x = 0, .y = 1500}; }, ROUND, watch);
        // A brief pause keeps the bubble round.
        travel(moving_bubble, time, .12, still, ROUND, [&](const Bubble &current) {
            watch(current);
            lowest = std::min(lowest, roundness(current));
        });
        CHECK(lowest > .8);
        // A longer one lets it spread; moving again pulls it back from wherever it got to.
        travel(moving_bubble, time, .45, still, ROUND, watch);
        const double spread = roundness(moving_bubble);
        CHECK(spread < .6);
        travel(
            moving_bubble, time, .5, [](double) { return Vec2{.x = -1500, .y = 0}; }, ROUND, watch);
        CHECK(roundness(moving_bubble) > spread + .2);
        CHECK(jump < .08);
    }

    void roundness_zero_keeps_the_rectangle() {
        Bubble bubble;
        double time = 0;
        travel(
            bubble,
            time,
            .8,
            [](double) { return Vec2{.x = 1500, .y = 0}; },
            PARAMS,
            [](const Bubble &current) { CHECK(roundness(current) == 0); });
        Bubble comparison;
        travel(
            comparison,
            time,
            .8,
            [](double) { return Vec2{.x = 1500, .y = 0}; },
            {.strength = 0, .microbubbles = 1, .trail = 1, .roundness = 1},
            [](const Bubble &current) { CHECK(roundness(current) == 0); });
    }

    void microbubbles_ride_the_rounded_film() {
        Bubble bubble;
        bubble.seed_motion(13);
        double time = 0;
        const BubbleMotionParams params{
            .strength = .65,
            .microbubbles = 1,
            .trail = 1,
            .roundness = 1,
            .shape = BubbleShape::Circle,
            .shape_speed = 1200,
        };
        travel(bubble, time, .8, [](double) { return Vec2{.x = 1400, .y = 0}; }, params);
        bool seen = false;
        travel(
            bubble,
            time,
            1.5,
            [](double elapsed) { return Vec2{.x = 1400 * std::cos(elapsed), .y = 600}; },
            params,
            [&](const Bubble &current) {
                const auto frameValue = current.frame(SIZE);
                if (frameValue.window.motion.round < .8) {
                    return;
                }
                const double filmRadius = frameValue.window.motion.extent.x;
                for (const auto &microbubble :
                    std::span(frameValue.micro).first(frameValue.micro_count)) {
                    const double anchorRadius =
                        std::hypot(microbubble.anchor.x, microbubble.anchor.y);
                    CHECK(anchorRadius > .8 * filmRadius && anchorRadius < 1.2 * filmRadius);
                    seen = true;
                }
                // Film is shed from the rounded outline, not from the rectangle's.
                for (const auto &point : current.motion().trail()) {
                    CHECK(std::hypot(point.position.x, point.position.y) < 1.2 * filmRadius);
                }
            });
        CHECK(seen);
    }

    void layout_moves_carry_the_film() {
        Bubble bubble;
        bubble.seed_motion(21);
        const BubbleMotionParams params{
            .strength = .65,
            .microbubbles = .5,
            .trail = .5,
            .roundness = 1,
        };
        // The layout swaps the window 640 px to the right within a tenth of a second.
        double drawn = 0;
        double previous = -1e9;
        double longest = 0;
        double arrived = -1;
        bool monotonic = true;
        bool contracted = false;
        bool covered = true;
        for (int frame = 0; frame < 240; ++frame) {
            if (frame < 6) {
                bubble.drive({.x = 640.0 / 6, .y = 0}, true);
            }
            bubble.advance(TIME_STEP, SIZE, BODY, params);
            const auto motionValue = bubble.frame(SIZE).window.motion;
            // Where the window's centre is drawn, relative to its real place.
            drawn = motionValue.carry.x;
            if (frame == 0) {
                CHECK(drawn < -640.0 / 6 * .9);
            }
            // Once the layout has placed the window, the film only closes in on it.
            if (frame >= 6) {
                monotonic = monotonic && drawn >= previous - 1e-9 && drawn <= 1e-9;
            }
            previous = drawn;
            contracted = contracted || motionValue.round > .1;
            const auto boundsValue = bubble.bounds(SIZE);
            covered = covered && boundsValue.x <= (SIZE.x / 2) + drawn - (BODY.w / 2) &&
                      boundsValue.x + boundsValue.w >= (SIZE.x / 2) + drawn + (BODY.w / 2);
            longest = std::max(longest, -drawn);
            if (arrived < 0 && drawn > -.05 * 640) {
                arrived = frame * TIME_STEP;
            }
            bubble.clear_emissions();
        }
        // It sets off from where the window was, travels over without overshooting, contracting
        // as it goes, and arrives within about half a second.
        CHECK(longest > 500 && monotonic && contracted && covered);
        CHECK(arrived > .3 && arrived < .7);
        CHECK(!bubble.stirred() && bubble.frame(SIZE).window.motion.still());
    }

    void seeded_motion_sets_first_microbubble_size() {
        BubbleMotion motion;
        // This seed gives a zero initial birth threshold and separates the first two births.
        motion.seed(0xE8EA9F60838B9397ULL);
        motion.drive({.x = 64, .y = 0});
        motion.advance(TIME_STEP, SIZE, BODY, {.strength = .65, .microbubbles = 1});
        std::array<BubbleMicro, 2> micro{};
        CHECK(motion.microbubbles(micro) == 1);
        // Pin the rendered radius and downstream appearance sample to the shipped stream.
        CHECK(std::abs(micro.front().radius - 3.196374534726992) < 1e-12);
        CHECK(std::abs(micro.front().seed - .9295340685764947) < 1e-12);
    }

    void seeded_strand_draws_follow_shipped_order() {
        BubbleMotion motion;
        // Microbubbles off, so the strand draws are the first after seeding. This seed passes
        // both strand gates on the first advance, and the pinned values lock the shipping WASI
        // draw-to-field assignment (sheet half-width before reach; thread half-width, thickness,
        // then reach) so a native build cannot swap the fields.
        motion.seed(63670);
        motion.drive({.x = 100, .y = 0});
        motion.advance(TIME_STEP, SIZE, BODY, {.strength = .65, .microbubbles = 0, .trail = 1});
        const auto trail = motion.trail();
        CHECK(trail.size() == 2);
        if (trail.size() == 2) {
            CHECK(std::abs(trail[0].half_width - 28.155751426580675) < 1e-6);
            CHECK(std::abs(trail[0].thickness - 770.6767949954532) < 1e-6);
            CHECK(std::abs(trail[1].half_width - 3.402129454007005) < 1e-6);
            CHECK(std::abs(trail[1].thickness - 530.4757464738022) < 1e-6);
            CHECK(trail[0].strand != trail[1].strand);
        }
    }

    void deterministic_motion() {
        Bubble first_bubble;
        Bubble bubble;
        first_bubble.seed_motion(42);
        bubble.seed_motion(42);
        double first_time = 0;
        double second_time = 0;
        const auto velocity = [](double elapsed) {
            return Vec2{.x = 1300 * std::cos(elapsed * 2), .y = 400};
        };
        travel(first_bubble,
            first_time,
            1.5,
            velocity,
            {.strength = .65, .microbubbles = 1, .trail = 1});
        travel(
            bubble, second_time, 1.5, velocity, {.strength = .65, .microbubbles = 1, .trail = 1});
        const auto firstFrame = first_bubble.frame(SIZE);
        const auto secondFrame = bubble.frame(SIZE);
        CHECK(firstFrame.window.motion.drag.x == secondFrame.window.motion.drag.x &&
              firstFrame.micro_count == secondFrame.micro_count);
        first_bubble.drive({.x = std::nan(""), .y = 0});
        first_bubble.advance(TIME_STEP, SIZE, BODY, PARAMS);
        CHECK(std::isfinite(first_bubble.frame(SIZE).window.motion.drag.x));
        first_bubble.stop_motion();
        CHECK(!first_bubble.stirred() && first_bubble.frame(SIZE).window.motion.still());
    }
    void wake_rejoins_after_input_resumes() {
        BubbleWake wake(7);
        BubbleTrailPoint point{
            .position = {.x = 0, .y = 0}, .half_width = 10, .thickness = 500, .strand = 1};
        CHECK(wake.extend(point, {}));
        point.position.x = 200;
        point.provisional = true;
        CHECK(wake.extend(point, {}));
        // The producer pauses longer than the wake's idle timeout, then resumes.
        wake.advance(.12);
        point.position.x = 300;
        CHECK(wake.extend(point, {}));
        wake.advance(.02);
        BubbleWakeView view;
        wake.view(view);
        CHECK(view.segment_count == 1);
        if (view.segment_count == 1) {
            const auto &segment = view.segments[0];
            const auto &last = view.nodes[segment.first + segment.count - 1];
            // A resumed provisional head is still attached to the window.
            CHECK(std::abs(segment.to - last.arc) < 1e-9);
        }
    }

    void wake_releases_keep_geometry_finite() {
        const double inf = std::numeric_limits<double>::infinity();
        const double nanValue = std::numeric_limits<double>::quiet_NaN();
        const double tiny = std::numeric_limits<double>::denorm_min();
        const double huge = std::numeric_limits<double>::max();
        for (const double value : {inf, -inf, nanValue, tiny, huge}) {
            BubbleWake wake(91);
            BubbleRelease release;
            release.micro.radius = 9;
            release.micro.thickness = 500;
            release.micro.flow = value;
            release.micro.squash = {.x = value, .y = 0};
            release.micro.attach = .5;
            release.micro.anchor = {.x = 5, .y = 3};
            release.velocity = {.x = 10, .y = 0};
            release.life = .5;
            CHECK(wake.release(release, {}));
            const Box boundsValue2 = wake.bounds();
            CHECK(std::isfinite(boundsValue2.x) && std::isfinite(boundsValue2.y));
            CHECK(std::isfinite(boundsValue2.w) && std::isfinite(boundsValue2.h));
            BubbleWakeView view;
            wake.view(view);
            for (const auto &bubble : std::span(view.bubbles).first(view.bubble_count)) {
                CHECK(std::isfinite(bubble.centre.x) && std::isfinite(bubble.centre.y));
                CHECK(std::isfinite(bubble.anchor.x) && std::isfinite(bubble.anchor.y));
                CHECK(std::isfinite(bubble.flow));
                CHECK(std::isfinite(bubble.squash.x) && std::isfinite(bubble.squash.y));
                CHECK(std::isfinite(bubble.radius) && std::isfinite(bubble.thickness));
            }
        }
        for (const double value : {inf, -inf, nanValue, tiny, huge}) {
            BubbleWake wake(92);
            BubbleRelease release;
            release.micro.radius = 9;
            release.micro.thickness = value;
            release.micro.flow = 1;
            release.micro.attach = .5;
            release.micro.anchor = {.x = 5, .y = 3};
            release.velocity = {.x = 10, .y = 0};
            release.life = .5;
            CHECK(wake.release(release, {}));
            BubbleWakeView view;
            wake.view(view);
            for (const auto &bubble : std::span(view.bubbles).first(view.bubble_count)) {
                CHECK(std::isfinite(bubble.thickness));
            }
            const Box boundsValue2 = wake.bounds();
            CHECK(std::isfinite(boundsValue2.x) && std::isfinite(boundsValue2.y));
            CHECK(std::isfinite(boundsValue2.w) && std::isfinite(boundsValue2.h));
        }
        for (const double value : {inf, -inf, nanValue, tiny, huge}) {
            BubbleWake wake(94);
            BubbleRelease release;
            release.micro.radius = 9;
            release.micro.thickness = 500;
            release.micro.attach = value;
            release.micro.anchor = {.x = 5, .y = 3};
            release.velocity = {.x = 10, .y = 0};
            release.life = .5;
            CHECK(wake.release(release, {}));
            BubbleWakeView view;
            wake.view(view);
            for (const auto &bubble : std::span(view.bubbles).first(view.bubble_count)) {
                CHECK(std::isfinite(bubble.attach));
                CHECK(std::isfinite(bubble.anchor.x) && std::isfinite(bubble.anchor.y));
            }
        }
        for (const double radiusValue : {tiny, huge}) {
            BubbleWake wake(95);
            BubbleRelease release;
            release.micro.radius = radiusValue;
            release.micro.thickness = 500;
            release.life = .5;
            CHECK(wake.release(release, {}));
            const Box radiusBounds = wake.bounds();
            CHECK(std::isfinite(radiusBounds.x) && std::isfinite(radiusBounds.y));
            CHECK(std::isfinite(radiusBounds.w) && std::isfinite(radiusBounds.h));
            BubbleWakeView view;
            wake.view(view);
            for (const auto &bubble : std::span(view.bubbles).first(view.bubble_count)) {
                CHECK(std::isfinite(bubble.radius));
                CHECK(std::isfinite(bubble.centre.x) && std::isfinite(bubble.centre.y));
            }
        }
        BubbleWake wake(93);
        BubbleRelease release;
        release.micro.radius = 9;
        release.micro.thickness = 500;
        release.micro.attach = 1;
        release.micro.anchor = {.x = huge, .y = huge};
        CHECK(wake.release(release, {.x = huge, .y = huge}));
        const Box boundsValue2 = wake.bounds();
        CHECK(std::isfinite(boundsValue2.x) && std::isfinite(boundsValue2.y));
        CHECK(std::isfinite(boundsValue2.w) && std::isfinite(boundsValue2.h));
    }

}  // namespace

int main() {
    resting_window_is_untouched();
    acceleration_lags_steady_travel_holds_and_stopping_overshoots();
    reversal_keeps_momentum();
    zero_strength_moves_undeformed();
    offset_keeps_the_leading_edge();
    microbubbles_form_migrate_and_detach();
    slow_movement_leaves_no_trail();
    close_inherits_the_deformation();
    opening_hands_over_to_movement();
    wake_dries_and_ends();
    seeded_motion_sets_first_microbubble_size();
    seeded_strand_draws_follow_shipped_order();
    deterministic_motion();
    rounds_up_while_moving_and_spreads_back();
    pillow_and_ellipse_keep_the_windows_proportions();
    contraction_follows_speed();
    pauses_and_resumptions_do_not_snap();
    roundness_zero_keeps_the_rectangle();
    microbubbles_ride_the_rounded_film();
    layout_moves_carry_the_film();
    wake_rejoins_after_input_resumes();
    wake_releases_keep_geometry_finite();
    return g_failures == 0 ? 0 : 1;
}
