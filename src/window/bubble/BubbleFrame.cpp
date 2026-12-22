#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>

#include "window/bubble/Bubble.hpp"
#include "window/bubble/BubbleFramePrivate.hpp"
#include "window/bubble/BubbleMotion.hpp"

namespace hyprimate {
    namespace {
        void initialize_frame(BubbleFrame &frame, Vec2 size) {
            frame.size = size;
            frame.window = {};
            frame.window.half_size = {.x = size.x * .5, .y = size.y * .5};
            frame.window.visibility = 1;
            frame.shell = {};
            frame.seed = 0;
            frame.formation_count = 0;
            frame.micro_count = 0;
        }

        void apply_motion_to_formation(
            BubbleFrame &frame, Vec2 half_size, const BubbleDeformation &deformation) {
            for (auto &satellite : std::span(frame.formation).first(frame.formation_count)) {
                if (satellite.visibility > 0) {
                    satellite.centre = satellite.anchor =
                        bubble_motion_point(half_size, deformation, satellite.centre);
                }
            }
        }

    }  // namespace

    void Bubble::apply_motion(BubbleFrame &frame) const {
        if (!m_motion.stirred()) {
            return;
        }
        auto &window = frame.window;
        const auto moving = m_motion.deformation();
        auto &shape = window.motion;
        shape.drag = moving.drag;
        shape.sheen = std::max(shape.sheen, moving.sheen);
        shape.round = moving.round;
        shape.extent = moving.extent;
        shape.carry.x += moving.carry.x;
        shape.carry.y += moving.carry.y;
        for (std::size_t index = 0; index < shape.wave_cos.size(); ++index) {
            shape.wave_cos[index] += moving.wave_cos[index];
            shape.wave_sin[index] += moving.wave_sin[index];
        }
        shape.buds = moving.buds;
        apply_motion_to_formation(frame, window.half_size, moving);
        window.transparency = m_transparency;
        const Vec2 coreValue = m_motion.core();
        window.core = {.x = window.core.x + coreValue.x, .y = window.core.y + coreValue.y};
        if (window.thickness <= 0) {
            window.thickness = 450;
        }
        window.flow = m_flow;
        frame.micro_count = m_motion.microbubbles(frame.micro);
    }

    // Direct projection into caller-owned scratch: writes the surfaces, scalars and count-gated
    // array prefixes; entries beyond the counts are left untouched, so reusing a scratch needs
    // no clearing pass and no other scratch is affected.
    void Bubble::project(Vec2 size, BubbleFrame &frame) const {
        initialize_frame(frame, size);
        if (!m_active) {
            if (m_closed) {
                frame.window.visibility = 0;
            } else {
                apply_motion(frame);
            }
            return;
        }
        frame.seed = m_seed;
        if (m_opening) {
            m_formation.write_frame(frame);
            if (frame.formation_count == BUBBLE_FOAM_CAPACITY + 1) {
                for (std::size_t index = 0; index < BUBBLE_FOAM_CAPACITY; ++index) {
                    auto &satellite = frame.formation[index];
                    if (satellite.visibility <= 0) {
                        satellite = {};
                        satellite.visibility = 0;
                    }
                }
            }
            frame.window.transparency = m_transparency;
            // Movement joins a physically landed film without replacing its residual modes.
            if (m_formation.landed()) {
                apply_motion(frame);
            }
            return;
        }
        const double progress = std::clamp(m_elapsed / m_duration, 0.0, 1.0);
        if (m_close_from_opening) {
            frame.size = m_size;
            m_formation.write_frame(frame);
            if (m_close_motion_frozen) {
                apply_motion_to_formation(frame, frame.window.half_size, m_motion.deformation());
            }
            if (frame.formation_count == BUBBLE_FOAM_CAPACITY + 1) {
                for (std::size_t index = 0; index < BUBBLE_FOAM_CAPACITY; ++index) {
                    auto &satellite = frame.formation[index];
                    if (satellite.visibility <= 0) {
                        satellite = {};
                        satellite.visibility = 0;
                    }
                }
            }
        }
        if (m_close_motion_frozen) {
            frame.micro_count = m_motion.microbubbles(frame.micro);
        }
        frame.size = size;
        frame.window = m_close_window;
        const double scaleX = size.x / m_size.x;
        const double scaleY = size.y / m_size.y;
        const double scale = std::min(scaleX, scaleY);
        const auto close = [&](BubbleSurface &surface, bool spherical) {
            const double xScale = spherical ? scale : scaleX;
            const double yScale = spherical ? scale : scaleY;
            surface.half_size = {
                .x = surface.half_size.x * xScale,
                .y = surface.half_size.y * yScale,
            };
            surface.corner *= scale;
            surface.depth *= scale;
            const double damping = scale * (1 - smoothstep(0, .5, progress));
            surface.core = {.x = surface.core.x * damping, .y = surface.core.y * damping};
            surface.ripple *= scale * (1 - smoothstep(0, .35, progress));
            // The film relaxes from the movement's deformation as it starts to tear.
            auto &motion = surface.motion;
            motion.drag = {.x = motion.drag.x * damping, .y = motion.drag.y * damping};
            std::get<0>(motion.wave_cos) *= damping;
            std::get<0>(motion.wave_sin) *= damping;
            std::get<1>(motion.wave_cos) *= damping;
            std::get<1>(motion.wave_sin) *= damping;
            std::get<2>(motion.wave_cos) *= damping;
            std::get<2>(motion.wave_sin) *= damping;
            std::get<3>(motion.wave_cos) *= damping;
            std::get<3>(motion.wave_sin) *= damping;
            motion.sheen *= 1 - smoothstep(0, .5, progress);
            // A bubble that closes while contracted bursts that way: its shape is the film being
            // torn.
            motion.extent = {.x = motion.extent.x * xScale, .y = motion.extent.y * yScale};
            if (!surface.closing) {
                if (surface.visibility <= 0) {
                    return;
                }
                bubble_frame_detail::start_rupture(surface,
                    m_rupture,
                    static_cast<std::uint64_t>(m_seed * 0x1p53),
                    bubble_frame_detail::RuptureDuration{m_duration},
                    spherical);
            } else {
                for (auto &hole : std::span(surface.holes).first(surface.hole_count)) {
                    if (!spherical) {
                        hole.centre.x *= xScale;
                        hole.centre.y *= yScale;
                    }
                }
                // Flat radii use the larger scale to preserve coverage after an anisotropic resize.
                if (!spherical) {
                    surface.speed *= std::max(scaleX, scaleY);
                }
            }
            surface.clock += m_elapsed * surface.rate;
            surface.flow += m_elapsed;
            bubble_frame_detail::update_rupture(surface);
        };
        close(frame.window, false);
        close(frame.shell, true);
        for (auto &satellite : std::span(frame.formation).first(frame.formation_count)) {
            satellite.centre = {.x = satellite.centre.x * scaleX, .y = satellite.centre.y * scaleY};
            satellite.anchor = {.x = satellite.anchor.x * scaleX, .y = satellite.anchor.y * scaleY};
            satellite.radius *= scale;
            // A close cancels the air supply: companions rupture without depositing screen debris.
            satellite.collapse = std::max(satellite.collapse, smoothstep(0, .25, progress));
            satellite.visibility *= 1 - smoothstep(.15, .30, progress);
        }
        // Microbubbles on the window's film burst with it.
        for (auto &microbubble : std::span(frame.micro).first(frame.micro_count)) {
            microbubble.centre = {
                .x = microbubble.centre.x * scaleX,
                .y = microbubble.centre.y * scaleY,
            };
            microbubble.anchor = {
                .x = microbubble.anchor.x * scaleX,
                .y = microbubble.anchor.y * scaleY,
            };
            microbubble.collapse = std::max(microbubble.collapse, smoothstep(0, .25, progress));
        }
    }

    Box bubble_frame_detail::bubble_frame_bounds(const BubbleFrame &frame_value) {
        const Vec2 size = frame_value.size;
        // Each membrane's box around where it is drawn; a carried film is offset from the window.
        const auto extent = [](const BubbleSurface &surface) {
            double reach = std::hypot(surface.motion.drag.x, surface.motion.drag.y);
            reach += std::hypot(
                std::get<0>(surface.motion.wave_cos), std::get<0>(surface.motion.wave_sin));
            reach += std::hypot(
                std::get<1>(surface.motion.wave_cos), std::get<1>(surface.motion.wave_sin));
            reach += std::hypot(
                std::get<2>(surface.motion.wave_cos), std::get<2>(surface.motion.wave_sin));
            reach += std::hypot(
                std::get<3>(surface.motion.wave_cos), std::get<3>(surface.motion.wave_sin));
            double swell = 0;
            for (const auto &bud : surface.motion.buds) {
                swell = std::max(swell, bud.height);
            }
            reach += swell;
            // A contracted membrane may reach past its rectangle where its shape bulges; one
            // overshooting back swells slightly past it everywhere.
            const Vec2 roundValue = bubble_round_half(surface.half_size, surface.motion);
            reach += std::max(0.0, -surface.motion.round) *
                     std::max(surface.half_size.x, surface.half_size.y);
            const Vec2 base{
                .x = std::max(surface.half_size.x, roundValue.x),
                .y = std::max(surface.half_size.y, roundValue.y),
            };
            const double margin = 8 + std::abs(surface.ripple) + reach +
                                  (surface.closing ? 1.2 * std::min(base.x, base.y) : 0);
            const Vec2 half{.x = base.x + margin, .y = base.y + margin};
            const Vec2 carryValue = surface.motion.carry;
            return std::array<double, 4>{
                carryValue.x - half.x,
                carryValue.y - half.y,
                carryValue.x + half.x,
                carryValue.y + half.y,
            };
        };
        auto box = extent(frame_value.window);
        const auto shellValue = extent(frame_value.shell);
        std::get<0>(box) = std::min(std::get<0>(box), std::get<0>(shellValue));
        std::get<2>(box) = std::max(std::get<2>(box), std::get<2>(shellValue));
        std::get<1>(box) = std::min(std::get<1>(box), std::get<1>(shellValue));
        std::get<3>(box) = std::max(std::get<3>(box), std::get<3>(shellValue));
        const auto small = [&](const BubbleMicro &microbubble) {
            if (microbubble.visibility <= 0) {
                return;
            }
            const double radiusValue = (microbubble.radius * (1.4 + std::abs(microbubble.squash.x) +
                                                                 std::abs(microbubble.squash.y))) +
                                       3;
            box = {
                std::min(std::get<0>(box), microbubble.centre.x - radiusValue),
                std::min(std::get<1>(box), microbubble.centre.y - radiusValue),
                std::max(std::get<2>(box), microbubble.centre.x + radiusValue),
                std::max(std::get<3>(box), microbubble.centre.y + radiusValue),
            };
        };
        for (const auto &satellite :
            std::span(frame_value.formation).first(frame_value.formation_count)) {
            small(satellite);
        }
        for (const auto &microbubble :
            std::span(frame_value.micro).first(frame_value.micro_count)) {
            small(microbubble);
        }
        return {
            .x = (size.x * .5) + std::get<0>(box),
            .y = (size.y * .5) + std::get<1>(box),
            .w = std::get<2>(box) - std::get<0>(box),
            .h = std::get<3>(box) - std::get<1>(box),
        };
    }

}  // namespace hyprimate
