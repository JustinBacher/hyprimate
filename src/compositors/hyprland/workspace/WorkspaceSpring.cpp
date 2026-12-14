#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

#include "compositors/hyprland/workspace/WorkspaceSpring.hpp"

namespace hyprimate::workspace {
    namespace {
        using Hyprutils::Animation::SSpringCurve;

        struct SpringResponse {
            SSpringCurve spring;
            double omega;
            double decay;
            double frequency_squared;

            explicit SpringResponse(SSpringCurve curve) : spring(curve) {
                spring.mass = std::max(spring.mass, .0001F);
                spring.stiffness = std::max(spring.stiffness, .0001F);
                spring.damping = std::max(spring.damping, 0.F);
                const double MASS = spring.mass;
                const double OMEGA_SQUARED = spring.stiffness / MASS;
                omega = std::sqrt(OMEGA_SQUARED);
                decay = spring.damping / (2.0 * MASS);
                frequency_squared = OMEGA_SQUARED - decay * decay;
            }

            double first_turn() const {
                return frequency_squared > 0 ? std::numbers::pi / std::sqrt(frequency_squared)
                                             : std::numeric_limits<double>::infinity();
            }
        };

        std::pair<float, float> sample_spring(const SSpringCurve &spring, double seconds) {
            float value = 0;
            float velocity = 0;
            Hyprutils::Animation::advanceSpring(
                value, velocity, spring, std::chrono::duration<float>{static_cast<float>(seconds)});
            return {value, velocity};
        }
    }  // namespace

    double spring_travel_seconds(const Hyprutils::Animation::SSpringCurve &spring) {
        const SpringResponse RESPONSE{spring};
        const double LIMIT = RESPONSE.frequency_squared > 0 ? RESPONSE.first_turn() : 86400.0;
        const auto SETTLED = [&](double seconds) {
            const auto [value, velocity] = sample_spring(RESPONSE.spring, seconds);
            return std::abs(1.F - value) <= spring.valueEpsilon &&
                   std::abs(velocity) <= spring.velocityEpsilon;
        };
        double lower = 0;
        double upper = std::min(.125, LIMIT);
        while (!SETTLED(upper)) {
            if (upper >= LIMIT) {
                return LIMIT;
            }
            lower = upper;
            upper = std::min(2 * upper, LIMIT);
        }
        for (int step = 0; step < 24; ++step) {
            const double MID = (lower + upper) * .5;
            if (SETTLED(MID)) {
                upper = MID;
            } else {
                lower = MID;
            }
        }
        return upper;
    }

    Transition::Curve spring_curve(Hyprutils::Animation::SSpringCurve spring, double seconds) {
        if (!std::isfinite(seconds) || seconds <= 0.0) {
            return {};
        }
        const SpringResponse RESPONSE{spring};
        double span = std::min(seconds, RESPONSE.first_turn());
        if (std::max(RESPONSE.omega, RESPONSE.decay) * span < 1e-3) {
            // Normalize the short-time expansion before float cancellation erases takeoff.
            const double CUBIC = (2.0 / 3.0) * RESPONSE.decay * span;
            return
                [CUBIC](double time) { return time * time * (1.0 - CUBIC * time) / (1.0 - CUBIC); };
        }
        const auto POSITION = [spring = RESPONSE.spring](double elapsed) {
            return static_cast<double>(sample_spring(spring, elapsed).first);
        };
        double end;
        if (RESPONSE.frequency_squared <= 0) {
            // Stretch the approach, not the stationary tail. Bracket on the spring's
            // timescale even if the configured duration is orders of magnitude longer.
            const double SETTLED = 1.0 - spring.valueEpsilon;
            const double DEADLINE = span;
            double lower = 0;
            span = std::min(DEADLINE, 1.0 / RESPONSE.omega);
            end = POSITION(span);
            while (span < DEADLINE && end < SETTLED) {
                lower = span;
                span = std::min(DEADLINE, 2.0 * span);
                end = POSITION(span);
            }
            if (end >= SETTLED) {
                for (int step = 0; step < 32; ++step) {
                    const double MID = (lower + span) * .5;
                    const double VALUE = POSITION(MID);
                    if (VALUE < SETTLED) {
                        lower = MID;
                    } else {
                        span = MID;
                        end = VALUE;
                    }
                }
            }
        } else {
            end = POSITION(span);
        }
        if (!std::isfinite(end) || end <= 0) {
            return {};
        }
        return [POSITION, span, end](
                   double time) { return std::clamp(POSITION(span * time) / end, 0.0, 1.0); };
    }
}  // namespace hyprimate::workspace
