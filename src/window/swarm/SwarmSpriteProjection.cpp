#include <algorithm>
#include <cmath>
#include <numbers>

#include "shared/NumericDomain.hpp"
#include "wasm/hm_math.h"
#include "window/swarm/SwarmSprite.hpp"

namespace hyprimate {
    namespace {
        constexpr double COVER_MARGIN =
            1.06;  // core overshoots its tile slightly, so coverage is complete before lock 1
        // Geometry beyond logical desktop scale is not a meaningful sprite size.
        constexpr double MAX_SPRITE_SIZE = 1e9;
    }  // namespace

    int walk_frame(double travel, double stride, int frames) noexcept {
        if (frames <= 1 || !(stride > 0.0) || !std::isfinite(travel)) {
            return 0;
        }
        double cycles = travel / stride;
        // Beyond 2^52 a double cannot retain a fractional cycle. Reduce the distance
        // before division in this rare case, including when the quotient overflowed.
        if (std::abs(cycles) >= 0x1p52) {
            cycles = std::fmod(travel, stride) / stride;
        }
        return std::clamp(static_cast<int>((cycles - std::floor(cycles)) * frames), 0, frames - 1);
    }

    double sprite_rotation(double heading, double from, double turn) noexcept {
        return std::clamp(turn, 0.0, 1.0) * std::remainder(heading - from, 2.0 * std::numbers::pi);
    }

    double sprite_size(
        const SpriteFrame &frame, SpriteFit fit, SpriteCover cover, SpriteLock lock) noexcept {
        const double reachValue = finite_or(frame.reach, 0.0);
        const double coreValue = finite_or(frame.core, 0.0);
        const double fitValue = finite_or(fit.value, 0.0);
        if (!(reachValue > 0.0) || !(coreValue > 0.0) || !(fitValue > 0.0)) {
            return 0.0;
        }

        const double logLoose = std::log(fitValue) - std::log(reachValue);
        const double coverValue = std::max(0.0, finite_or(cover.value, 0.0));
        const double logWhole =
            coverValue > 0.0
                ? std::max(
                      logLoose, std::log(COVER_MARGIN) + std::log(coverValue) - std::log(coreValue))
                : logLoose;
        const double lockValue = std::clamp(finite_or(lock.value, 0.0), 0.0, 1.0);
        const double logSize = std::lerp(logLoose, logWhole, lockValue);
        if (logSize >= std::log(MAX_SPRITE_SIZE)) {
            return MAX_SPRITE_SIZE;
        }
        return hm_exp(logSize);
    }

}  // namespace hyprimate
