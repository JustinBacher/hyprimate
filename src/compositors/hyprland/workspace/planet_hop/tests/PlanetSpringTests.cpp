#include <array>
#include <cmath>
#include <limits>
#include <numbers>

#include "Check.hpp"
#include "compositors/hyprland/workspace/WorkspaceSpring.hpp"
#include "workspace/planet_hop/PlanetHopPolicy.hpp"

int main() {
    using hyprimate::workspace::Direction;
    using hyprimate::workspace::spring_curve;
    using hyprimate::workspace::spring_travel_seconds;
    using hyprimate::workspace::Transition;
    // Damping below, at and above critical. No premature landing followed by a
    // new departure; a redraw samples the same position irrespective of cadence.
    constexpr double seconds = .75;
    for (const float dampingValue : std::array{0.F, 8.F, 20.F, 40.F}) {
        const auto curve =
            spring_curve({.stiffness = 100, .damping = dampingValue, .mass = 1}, seconds);
        CHECK(curve && curve(0) == 0 && curve(1) == 1);
        if (!curve) {
            continue;
        }
        Transition turn;
        CHECK(turn.begin(Direction::Backward, seconds, curve));
        for (int frame = 1; frame < 96; ++frame) {
            const double before = turn.progress();
            turn.advance(seconds / 96);
            CHECK(turn.active());
            CHECK(turn.progress() >= before && turn.progress() < 1);
            CHECK(std::abs(turn.progress() - curve(frame / 96.0)) < 1e-6);
        }
        turn.advance(seconds / 96);
        CHECK(!turn.active() && turn.progress() == 1);
        CHECK(turn.begin(Direction::Forward, seconds, curve));
        turn.advance(.125);
        const double outbound = turn.progress();
        turn.retarget(false, seconds, turn.motion(), [](double position, bool destination) {
            return hyprimate::workspace::planet_hop::remaining_travel(position, destination, true);
        });
        turn.advance(.001);
        CHECK(turn.progress() >= outbound && turn.progress() - outbound < .01);
        turn.advance(.25);
        CHECK(!turn.active() && turn.progress() == 0 && turn.velocity() == 0);
    }
    // Undamped analytic first lobe (1-cos(pi*t))/2. Detect an accidental
    // linear mapping or a clamp of the native overshoot at the destination.
    const auto undamped = spring_curve({.stiffness = 100, .damping = 0, .mass = 1}, seconds);
    CHECK(std::abs(undamped(.25) - .1464466) < 1e-5);
    const auto heavy = spring_curve({.stiffness = 100, .damping = 40, .mass = 4}, seconds);
    const auto light = spring_curve({.stiffness = 100, .damping = 40, .mass = 1}, seconds);
    CHECK(std::abs(light(.25) - heavy(.25)) > .04);
    const auto longValue = spring_curve({.stiffness = 100, .damping = 20, .mass = 1}, 10);
    CHECK(longValue(.9) < longValue(.99) && longValue(.99) < 1);
    // Braking at the last representable position below one can put its
    // half-gap endpoint exactly on one through round-to-even.
    const double last = std::nextafter(1.0, 0.0);
    Transition last_gap;
    CHECK(last_gap.begin(Direction::Forward, seconds, [](double time) { return time; }));
    last_gap.retarget(
        false, seconds, {.position = last, .velocity = 1.0}, [](double position, bool destination) {
            return hyprimate::workspace::planet_hop::remaining_travel(position, destination, false);
        });
    CHECK(last_gap.progress() == last && last_gap.velocity() == 1.0);
    last_gap.advance(1.0 - last);
    CHECK(last_gap.active() && last_gap.progress() < 1.0);
    last_gap.advance(seconds);
    CHECK(!last_gap.active() && last_gap.progress() == 0.0 && last_gap.velocity() == 0.0);

    constexpr double tiny = std::numeric_limits<float>::denorm_min() / 1000.0;
    constexpr double huge = std::numeric_limits<float>::max() / 1000.0;
    for (const float dampingValue : std::array{0.F, 20.F, 40.F}) {
        const auto shortValue =
            spring_curve({.stiffness = 100, .damping = dampingValue, .mass = 1}, tiny);
        CHECK(shortValue);
        if (shortValue) {
            CHECK(shortValue(0) == 0 && shortValue(1) == 1);
            CHECK(std::abs(shortValue(.5) - .25) < 1e-6);
        }
        const auto extended =
            spring_curve({.stiffness = 100, .damping = dampingValue, .mass = 1}, huge);
        CHECK(extended);
        if (extended) {
            CHECK(extended(.9) < extended(.99) && extended(.99) < 1);
            CHECK(extended(1) == 1);
        }
    }
    const Hyprutils::Animation::SSpringCurve zeroDamping{.stiffness = 100, .damping = 0, .mass = 1};
    auto negative_damping = zeroDamping;
    negative_damping.damping = -40;
    const double firstTurn = spring_travel_seconds(zeroDamping);
    CHECK(std::abs(firstTurn - std::numbers::pi / 10.0) < 1e-6);
    CHECK(spring_travel_seconds(negative_damping) == firstTurn);
    const auto clamped = spring_curve(negative_damping, seconds);
    CHECK(clamped);
    if (clamped && undamped) {
        for (const double progress : {.25, .5, .9}) {
            CHECK(clamped(progress) == undamped(progress));
        }
    }
    for (const double invalid : {0.0,
             -1.0,
             std::numeric_limits<double>::infinity(),
             std::numeric_limits<double>::quiet_NaN()}) {
        CHECK(!spring_curve(zeroDamping, invalid));
    }

    auto overdamped = zeroDamping;
    overdamped.damping = 40;
    overdamped.valueEpsilon = .01F;
    overdamped.velocityEpsilon = .01F;
    const double nativeDuration = spring_travel_seconds(overdamped);
    CHECK(nativeDuration > .5 && nativeDuration < 4.0);
    const auto native = spring_curve(overdamped, nativeDuration);
    const auto padded = spring_curve(overdamped, huge);
    CHECK(native && padded);
    if (native && padded) {
        CHECK(std::abs(native(.5) - padded(.5)) < 1e-5);
    }
    return g_failures == 0 ? 0 : 1;
}
