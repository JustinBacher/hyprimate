#include <algorithm>
#include <array>
#include <cmath>
#include <ranges>

#include "window/bubble/BubbleDeformation.hpp"
#include "window/bubble/BubbleMotionPrivate.hpp"

namespace hyprimate {
    using namespace bubble_motion_detail;
    bool BubbleDeformation::still() const noexcept {
        return drag.x == 0 && drag.y == 0 && sheen == 0 && round == 0 && carry.x == 0 &&
               carry.y == 0 &&
               std::ranges::all_of(wave_cos, [](double component) { return component == 0; }) &&
               std::ranges::all_of(wave_sin, [](double value) { return value == 0; }) &&
               std::ranges::all_of(buds, [](const BubbleBud &bud) { return bud.height == 0; });
    }

    Vec2 bubble_round_half(Vec2 half_size, const BubbleDeformation &deformation) {
        const Vec2 half{.x = std::max(half_size.x, 1.0), .y = std::max(half_size.y, 1.0)};
        const Vec2 extentValue{
            .x = std::max(deformation.extent.x, 1.0),
            .y = std::max(deformation.extent.y, 1.0),
        };
        return {
            .x = half.x + ((extentValue.x - half.x) * deformation.round),
            .y = half.y + ((extentValue.y - half.y) * deformation.round),
        };
    }

    Vec2 bubble_round_point(Vec2 half_size, const BubbleDeformation &deformation, Vec2 point) {
        if (deformation.round == 0) {
            return point;
        }
        const Vec2 half{.x = std::max(half_size.x, 1.0), .y = std::max(half_size.y, 1.0)};
        const double normX = std::clamp(point.x / half.x, -1.5, 1.5);
        const double normY = std::clamp(point.y / half.y, -1.5, 1.5);
        const Vec2 disc{
            .x = deformation.extent.x * normX * std::sqrt(std::max(0.0, 1 - normY * normY * .5)),
            .y = deformation.extent.y * normY * std::sqrt(std::max(0.0, 1 - normX * normX * .5)),
        };
        return vec_add(point, vec_scale(vec_subtract(disc, point), deformation.round));
    }

    Vec2 bubble_motion_point(Vec2 half_size, const BubbleDeformation &deformation, Vec2 point) {
        const Vec2 rounded = bubble_round_point(half_size, deformation, point);
        return vec_add(vec_add(rounded,
                           bubble_motion_offset(
                               bubble_round_half(half_size, deformation), deformation, rounded)),
            deformation.carry);
    }

    Vec2 bubble_motion_offset(Vec2 half_size, const BubbleDeformation &deformation, Vec2 point) {
        const Vec2 half{.x = std::max(half_size.x, 1.0), .y = std::max(half_size.y, 1.0)};
        Vec2 offset{};
        const double dragValue = vec_length(deformation.drag);
        if (dragValue > 1e-6) {
            const Vec2 dir = vec_scale(deformation.drag, 1 / dragValue);
            const double reach = (std::abs(dir.x) * half.x) + (std::abs(dir.y) * half.y);
            const double breadth = (std::abs(dir.y) * half.x) + (std::abs(dir.x) * half.y);
            const double along = vec_dot(point, dir);
            const double weight = smoothstep(-1.0, 1.0, std::clamp(along / reach, -1.0, 1.0));
            const double lead = smoothstep(0.0, 1.0, std::clamp(-along / reach, 0.0, 1.0));
            const Vec2 across = vec_subtract(point, vec_scale(dir, along));
            // The middle of the trailing side lags most, so it bows out like a drop's tail while
            // the corners stay closer to the frame; the middle of the leading face is pressed back.
            const double side = std::min(1.0, vec_dot(across, across) / (breadth * breadth));
            offset = vec_subtract(
                vec_scale(deformation.drag,
                    (weight * (1 - (.55 * side))) + (LEAD_FLATTEN * lead * (1 - side))),
                vec_scale(across, .35 * dragValue / reach * weight));
        }
        // Ripples run normal to the outline: a rounded rectangle's, turning into a circle's.
        const double roundValue = std::clamp(deformation.round, 0.0, 1.0);
        const Vec2 normalized{.x = point.x / half.x, .y = point.y / half.y};
        const Vec2 squared{.x = normalized.x * normalized.x, .y = normalized.y * normalized.y};
        const double rhO4 = vec_dot(squared, squared);
        if (rhO4 > 1e-12) {
            const double rho =
                std::min((std::sqrt(std::sqrt(rhO4)) * (1 - roundValue)) +
                             (std::sqrt(vec_dot(normalized, normalized)) * roundValue),
                    1.25);
            const double phi = std::atan2(normalized.y, normalized.x);
            double radial = 0;
            const auto *cosine = deformation.wave_cos.data();
            const auto *sine = deformation.wave_sin.data();
            for (const double mode : MODES) {
                radial += (*cosine++ * std::cos(mode * phi)) + (*sine++ * std::sin(mode * phi));
            }
            const Vec2 gradient = outward(half, roundValue, point);
            const double gradientLength = vec_length(gradient);
            if (gradientLength > 0) {
                offset =
                    vec_add(offset, vec_scale(gradient, radial * rho * rho * rho / gradientLength));
            }
        }
        // Buds: the film swells outward around each foot, along the outline's normal there.
        for (const auto &bud : deformation.buds) {
            if (!(bud.height > 0) || !(bud.width > 0)) {
                continue;
            }
            const Vec2 delta = vec_subtract(point, bud.foot);
            const double factor = std::exp(-vec_dot(delta, delta) / (bud.width * bud.width));
            if (factor < 1e-4) {
                continue;
            }
            const Vec2 normal = outward(half, roundValue, bud.foot);
            const double normalLength = vec_length(normal);
            if (normalLength > 0) {
                offset = vec_add(offset, vec_scale(normal, bud.height * factor / normalLength));
            }
        }
        return offset;
    }

}  // namespace hyprimate
