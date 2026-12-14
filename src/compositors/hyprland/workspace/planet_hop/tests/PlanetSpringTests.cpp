#include <array>
#include <cmath>
#include <limits>
#include <numbers>

#include "Check.hpp"
#include "compositors/hyprland/workspace/WorkspaceSpring.hpp"
#include "workspace/planet_hop/PlanetScene.hpp"

int main() {
    using hyprimate::workspace::Direction;
    using hyprimate::workspace::spring_curve;
    using hyprimate::workspace::spring_travel_seconds;
    using hyprimate::workspace::Transition;
    // Damping below, at and above critical. No premature landing followed by a
    // new departure; a redraw samples the same position irrespective of cadence.
    constexpr double SECONDS = .75;
    for (const float DAMPING : std::array{0.F, 8.F, 20.F, 40.F}) {
        const auto CURVE = spring_curve({.stiffness = 100, .damping = DAMPING, .mass = 1}, SECONDS);
        CHECK(CURVE && CURVE(0) == 0 && CURVE(1) == 1);
        if (!CURVE) {
            continue;
        }
        Transition turn;
        CHECK(turn.begin(Direction::Backward, SECONDS, CURVE));
        for (int frame = 1; frame < 96; ++frame) {
            const double BEFORE = turn.progress();
            turn.advance(SECONDS / 96);
            CHECK(turn.active());
            CHECK(turn.progress() >= BEFORE && turn.progress() < 1);
            CHECK(std::abs(turn.progress() - CURVE(frame / 96.0)) < 1e-6);
        }
        turn.advance(SECONDS / 96);
        CHECK(!turn.active() && turn.progress() == 1);
        CHECK(turn.begin(Direction::Forward, SECONDS, CURVE));
        turn.advance(.125);
        const double OUTBOUND = turn.progress();
        turn.retarget(false, SECONDS, turn.motion(), [](double position, bool destination) {
            return hyprimate::workspace::planet_hop::remaining_travel(position, destination, true);
        });
        turn.advance(.001);
        CHECK(turn.progress() >= OUTBOUND && turn.progress() - OUTBOUND < .01);
        turn.advance(.25);
        CHECK(!turn.active() && turn.progress() == 0 && turn.velocity() == 0);
    }
    // Undamped analytic first lobe (1-cos(pi*t))/2. Detect an accidental
    // linear mapping or a clamp of the native overshoot at the destination.
    const auto UNDAMPED = spring_curve({.stiffness = 100, .damping = 0, .mass = 1}, SECONDS);
    CHECK(std::abs(UNDAMPED(.25) - .1464466) < 1e-5);
    const auto HEAVY = spring_curve({.stiffness = 100, .damping = 40, .mass = 4}, SECONDS);
    const auto LIGHT = spring_curve({.stiffness = 100, .damping = 40, .mass = 1}, SECONDS);
    CHECK(std::abs(LIGHT(.25) - HEAVY(.25)) > .04);
    const auto LONG = spring_curve({.stiffness = 100, .damping = 20, .mass = 1}, 10);
    CHECK(LONG(.9) < LONG(.99) && LONG(.99) < 1);
    // Braking at the last representable position below one can put its
    // half-gap endpoint exactly on one through round-to-even.
    const double LAST = std::nextafter(1.0, 0.0);
    Transition last_gap;
    CHECK(last_gap.begin(Direction::Forward, SECONDS, [](double time) { return time; }));
    last_gap.retarget(
        false, SECONDS, {.position = LAST, .velocity = 1.0}, [](double position, bool destination) {
            return hyprimate::workspace::planet_hop::remaining_travel(position, destination, false);
        });
    CHECK(last_gap.progress() == LAST && last_gap.velocity() == 1.0);
    last_gap.advance(1.0 - LAST);
    CHECK(last_gap.active() && last_gap.progress() < 1.0);
    last_gap.advance(SECONDS);
    CHECK(!last_gap.active() && last_gap.progress() == 0.0 && last_gap.velocity() == 0.0);

    constexpr double TINY = std::numeric_limits<float>::denorm_min() / 1000.0;
    constexpr double HUGE = std::numeric_limits<float>::max() / 1000.0;
    for (const float DAMPING : std::array{0.F, 20.F, 40.F}) {
        const auto SHORT = spring_curve({.stiffness = 100, .damping = DAMPING, .mass = 1}, TINY);
        CHECK(SHORT);
        if (SHORT) {
            CHECK(SHORT(0) == 0 && SHORT(1) == 1);
            CHECK(std::abs(SHORT(.5) - .25) < 1e-6);
        }
        const auto EXTENDED = spring_curve({.stiffness = 100, .damping = DAMPING, .mass = 1}, HUGE);
        CHECK(EXTENDED);
        if (EXTENDED) {
            CHECK(EXTENDED(.9) < EXTENDED(.99) && EXTENDED(.99) < 1);
            CHECK(EXTENDED(1) == 1);
        }
    }
    const Hyprutils::Animation::SSpringCurve ZERO_DAMPING{
        .stiffness = 100, .damping = 0, .mass = 1};
    auto negative_damping = ZERO_DAMPING;
    negative_damping.damping = -40;
    const double FIRST_TURN = spring_travel_seconds(ZERO_DAMPING);
    CHECK(std::abs(FIRST_TURN - std::numbers::pi / 10.0) < 1e-6);
    CHECK(spring_travel_seconds(negative_damping) == FIRST_TURN);
    const auto CLAMPED = spring_curve(negative_damping, SECONDS);
    CHECK(CLAMPED);
    if (CLAMPED && UNDAMPED) {
        for (double progress : {.25, .5, .9}) {
            CHECK(CLAMPED(progress) == UNDAMPED(progress));
        }
    }
    for (double invalid : {0.0,
             -1.0,
             std::numeric_limits<double>::infinity(),
             std::numeric_limits<double>::quiet_NaN()}) {
        CHECK(!spring_curve(ZERO_DAMPING, invalid));
    }

    auto overdamped = ZERO_DAMPING;
    overdamped.damping = 40;
    overdamped.valueEpsilon = .01F;
    overdamped.velocityEpsilon = .01F;
    const double NATIVE_DURATION = spring_travel_seconds(overdamped);
    CHECK(NATIVE_DURATION > .5 && NATIVE_DURATION < 4.0);
    const auto NATIVE = spring_curve(overdamped, NATIVE_DURATION);
    const auto PADDED = spring_curve(overdamped, HUGE);
    CHECK(NATIVE && PADDED);
    if (NATIVE && PADDED) {
        CHECK(std::abs(NATIVE(.5) - PADDED(.5)) < 1e-5);
    }
    return g_failures == 0 ? 0 : 1;
}
