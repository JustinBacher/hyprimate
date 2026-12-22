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
                const double massValue = spring.mass;
                const double omegaSquared = spring.stiffness / massValue;
                omega = std::sqrt(omegaSquared);
                decay = spring.damping / (2.0 * massValue);
                frequency_squared = omegaSquared - decay * decay;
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
        const SpringResponse response{spring};
        const double limit = response.frequency_squared > 0 ? response.first_turn() : 86400.0;
        const auto settled = [&](double seconds) {
            const auto [value, velocity] = sample_spring(response.spring, seconds);
            return std::abs(1.F - value) <= spring.valueEpsilon &&
                   std::abs(velocity) <= spring.velocityEpsilon;
        };
        double lower = 0;
        double upper = std::min(.125, limit);
        while (!settled(upper)) {
            if (upper >= limit) {
                return limit;
            }
            lower = upper;
            upper = std::min(2 * upper, limit);
        }
        for (int step = 0; step < 24; ++step) {
            const double mid = (lower + upper) * .5;
            if (settled(mid)) {
                upper = mid;
            } else {
                lower = mid;
            }
        }
        return upper;
    }

    Transition::Curve spring_curve(Hyprutils::Animation::SSpringCurve spring, double seconds) {
        if (!std::isfinite(seconds) || seconds <= 0.0) {
            return {};
        }
        const SpringResponse response{spring};
        double span = std::min(seconds, response.first_turn());
        if (std::max(response.omega, response.decay) * span < 1e-3) {
            // Normalize the short-time expansion before float cancellation erases takeoff.
            const double cubic = (2.0 / 3.0) * response.decay * span;
            return
                [cubic](double time) { return time * time * (1.0 - cubic * time) / (1.0 - cubic); };
        }
        const auto position = [spring = response.spring](double elapsed) {
            return static_cast<double>(sample_spring(spring, elapsed).first);
        };
        double end = 0.0;
        if (response.frequency_squared <= 0) {
            // Stretch the approach, not the stationary tail. Bracket on the spring's
            // timescale even if the configured duration is orders of magnitude longer.
            const double settled = 1.0 - spring.valueEpsilon;
            const double deadline = span;
            double lower = 0;
            span = std::min(deadline, 1.0 / response.omega);
            end = position(span);
            while (span < deadline && end < settled) {
                lower = span;
                span = std::min(deadline, 2.0 * span);
                end = position(span);
            }
            if (end >= settled) {
                for (int step = 0; step < 32; ++step) {
                    const double mid = (lower + span) * .5;
                    const double value = position(mid);
                    if (value < settled) {
                        lower = mid;
                    } else {
                        span = mid;
                        end = value;
                    }
                }
            }
        } else {
            end = position(span);
        }
        if (!std::isfinite(end) || end <= 0) {
            return {};
        }
        return [position, span, end](
                   double time) { return std::clamp(position(span * time) / end, 0.0, 1.0); };
    }
}  // namespace hyprimate::workspace
