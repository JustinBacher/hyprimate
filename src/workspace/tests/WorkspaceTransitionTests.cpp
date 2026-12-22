#include <array>
#include <cmath>
#include <limits>

#include "Check.hpp"
#include "shared/Core.hpp"
#include "workspace/WorkspaceTransition.hpp"

using hyprimate::workspace::Direction;
using hyprimate::workspace::Transition;

namespace {
    void positive_durations_are_not_clamped() {
        constexpr double shortest = std::numeric_limits<float>::denorm_min() / 1000.0;
        constexpr double longest = std::numeric_limits<float>::max() / 1000.0;
        for (const double seconds : {shortest, longest}) {
            Transition motion;
            CHECK(motion.begin(Direction::Forward, seconds, [](double time) { return time; }));
            motion.advance(seconds * .5);
            CHECK(motion.active() && motion.progress() == .5);
            motion.advance(seconds * .5);
            CHECK(!motion.active() && motion.progress() == 1.0);
        }
    }

    void short_return_uses_travel_distance() {
        Transition motion;
        CHECK(motion.begin(Direction::Forward, .8, [](double time) { return time; }));
        motion.advance(.0048);
        CHECK(std::abs(motion.progress() - .006) < 1e-12);
        motion.retarget(false, .8, motion.motion());
        motion.advance(.0047);
        CHECK(motion.active());
        motion.advance(.0002);
        CHECK(!motion.active());
        CHECK(motion.progress() == 0);
    }

    void linear_returns_scale_with_angular_displacement() {
        constexpr std::array positions{0., .001, .006, .05, .25, .50, .90, .95, .99, 1.};
        constexpr std::array seconds{0., .0008, .0048, .04, .20, .40, .72, .76, .792, .80};
        for (std::size_t i = 0; i < positions.size(); ++i) {
            Transition motion;
            CHECK(motion.begin(Direction::Backward, .8, [](double time) { return time; }));
            if (seconds[i] != 0) {
                motion.advance(seconds[i]);
            }
            const auto outbound = motion.motion();
            CHECK(std::abs(outbound.position - positions[i]) < 1e-12);
            motion.retarget(false, .8, outbound);
            CHECK(motion.motion().position == outbound.position);
            CHECK(motion.motion().velocity == outbound.velocity);
            CHECK(motion.direction() == Direction::Backward);
            if (seconds[i] == 0) {
                CHECK(!motion.active());
                continue;
            }
            constexpr int frames = 128;
            double previous = outbound.position;
            bool heading_back = false;
            for (int frame = 1; frame < frames; ++frame) {
                motion.advance(seconds[i] / frames);
                const double positionValue = motion.progress();
                CHECK(motion.active() && positionValue > 0 && positionValue <= 1);
                CHECK(outbound.position == 1 || positionValue < 1);  // No wrong-endpoint flash.
                CHECK(!heading_back || positionValue <= previous);
                heading_back = heading_back || positionValue < previous;
                previous = positionValue;
            }
            CHECK(heading_back);
            motion.advance((seconds[i] / frames) + 1e-12);
            CHECK(!motion.active() && motion.progress() == 0 && motion.velocity() == 0);
        }
    }

    void eased_return_uses_visual_not_elapsed_progress() {
        Transition motion;
        CHECK(motion.begin(Direction::Forward, .8, [](double time) { return time * time; }));
        motion.advance(.008);
        CHECK(std::abs(motion.progress() - .0001) < 1e-12);
        motion.retarget(false, .8, motion.motion());
        motion.advance(.000079);
        CHECK(motion.active() && motion.progress() > 0);
        motion.advance(.000002);
        CHECK(!motion.active() && motion.progress() == 0);
    }

    void second_reversal_preserves_motion_in_both_directions() {
        Transition motion;
        CHECK(motion.begin(Direction::Forward, .8, [](double time) { return time; }));
        motion.advance(.2);
        motion.retarget(false, .8, motion.motion());
        motion.advance(.08);
        const auto returnValue = motion.motion();
        CHECK(returnValue.position > 0 && returnValue.velocity < 0);
        motion.retarget(true, .8, returnValue);
        CHECK(motion.motion().position == returnValue.position &&
              motion.velocity() == returnValue.velocity);
        constexpr double step = 1e-7;
        motion.advance(step);
        CHECK(std::abs(((motion.progress() - returnValue.position) / step) - returnValue.velocity) <
              .00001);
        motion.advance(.2);
        const auto forward = motion.motion();
        CHECK(forward.velocity > 0);
        motion.retarget(false, .8, forward);
        motion.advance(step);
        CHECK(
            std::abs(((motion.progress() - forward.position) / step) - forward.velocity) < .00001);
        motion.advance(.8);
        CHECK(!motion.active() && motion.progress() == 0);
    }

    void overshooting_configuration_does_not_land_early_on_return() {
        Transition motion;
        CHECK(motion.begin(
            Direction::Forward, .8, [](double time) { return time + (3 * time * (1 - time)); }));
        motion.advance(.08);
        motion.retarget(false, .8, motion.motion());
        motion.advance(.18);
        CHECK(motion.active() && motion.progress() > 0);
        motion.advance(.12);
        CHECK(!motion.active() && motion.progress() == 0);
    }

}  // namespace

int main() {
    positive_durations_are_not_clamped();
    short_return_uses_travel_distance();
    linear_returns_scale_with_angular_displacement();
    eased_return_uses_visual_not_elapsed_progress();
    second_reversal_preserves_motion_in_both_directions();
    overshooting_configuration_does_not_land_early_on_return();
    Transition first;
    Transition second;
    const auto linear = [](double time) { return time; };
    const auto quadratic = [](double time) { return time * time; };
    Transition shaped;
    CHECK(shaped.begin(Direction::Forward, 1.0, quadratic));
    shaped.advance(0.25);
    CHECK(std::abs(shaped.progress() - 0.0625) < 1e-6);
    CHECK(shaped.active());
    shaped.advance(0.25);
    CHECK(std::abs(shaped.progress() - 0.25) < 1e-6);
    Transition overshoot;
    CHECK(overshoot.begin(Direction::Forward, 1.0, [](double time) { return 4.0 * time; }));
    overshoot.advance(0.25);
    overshoot.advance(0.1);
    CHECK(overshoot.progress() == 1.0);
    CHECK(overshoot.velocity() == 0.0);
    CHECK(overshoot.active());
    Transition uniform;
    CHECK(uniform.begin(Direction::Forward, 2.0, linear));
    uniform.advance(0.25);
    uniform.advance(0.25);
    CHECK(std::abs(uniform.progress() - 0.25) < 1e-6);
    const double beforeReverse = uniform.progress();
    const double beforeVelocity = uniform.velocity();
    uniform.retarget(false, 1.0, uniform.motion());
    CHECK(uniform.progress() == beforeReverse);
    CHECK(uniform.velocity() == beforeVelocity);
    uniform.advance(0.001);
    CHECK(uniform.progress() > beforeReverse);
    for (int i = 0; i < 200 && uniform.active(); ++i) {
        uniform.advance(0.01);
        CHECK(uniform.progress() >= 0.0 && uniform.progress() <= 1.0);
    }
    CHECK(uniform.progress() == 0.0);
    CHECK(!first.active());
    CHECK(first.begin(Direction::Forward, 0.6));
    CHECK(second.begin(Direction::Backward, 0.6));
    first.advance(0.2);
    CHECK(first.progress() > 0.0 && first.progress() < 1.0);
    CHECK(first.velocity() > 0.0);
    CHECK(second.progress() == 0.0);
    const double position = first.progress();
    const double velocityValue = first.velocity();
    first.retarget(false, 0.6, first.motion());
    CHECK(first.progress() == position);
    CHECK(first.velocity() == velocityValue);
    first.advance(0.001);
    CHECK(first.progress() > position);
    for (int i = 0; i < 100 && first.active(); ++i) {
        first.advance(0.01);
        CHECK(first.progress() >= 0.0 && first.progress() <= 1.0);
    }
    CHECK(!first.active());
    CHECK(first.progress() == 0.0);
    CHECK(first.velocity() == 0.0);
    CHECK(second.active());

    CHECK(first.begin(Direction::Forward, 0.6));
    first.advance(0.2);
    first.retarget(false, 0.6, first.motion());
    first.advance(0.2);
    const double reversedPosition = first.progress();
    const double reversedVelocity = first.velocity();
    first.retarget(true, 0.6, first.motion());
    CHECK(first.progress() == reversedPosition);
    CHECK(first.velocity() == reversedVelocity);
    for (int i = 0; i < 100 && first.active(); ++i) {
        first.advance(0.01);
        CHECK(first.progress() >= 0.0 && first.progress() <= 1.0);
    }
    CHECK(first.progress() == 1.0);
    CHECK(!first.begin(Direction::Forward, 0.0));
    CHECK(!first.begin(Direction::Forward, std::numeric_limits<double>::quiet_NaN()));
    CHECK(first.begin(Direction::Forward, 1.0));
    first.advance(std::numeric_limits<double>::infinity());
    CHECK(!first.active());
    CHECK(first.progress() == 1.0);
    CHECK(first.begin(Direction::Forward, 1.0));
    first.advance(0.32);
    CHECK(first.active());
    CHECK(first.progress() > 0 && first.progress() < 1);
    return g_failures == 0 ? 0 : 1;
}
