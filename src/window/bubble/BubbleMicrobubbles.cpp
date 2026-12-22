#include <algorithm>
#include <cmath>
#include <span>

#include "window/bubble/BubbleMotion.hpp"
#include "window/bubble/BubbleMotionPrivate.hpp"

namespace hyprimate {
    using namespace bubble_motion_detail;

    double BubbleMotion::exposure(double angle) const noexcept {
        if (vec_length(m_behind) < .5) {
            return 0;
        }
        return std::max(0.0, vec_dot(outline(angle).normal, m_behind));
    }
    BubbleBud BubbleMotion::bud(const Attached &attached_bubble) const noexcept {
        const Vec2 centre{.x = m_body.x + (m_body.w * .5), .y = m_body.y + (m_body.h * .5)};
        const Vec2 half{.x = m_body.w * .5, .y = m_body.h * .5};
        const double cosine = std::cos(attached_bubble.angle);
        const double sine = std::sin(attached_bubble.angle);
        const double factor = std::pow(
            std::pow(std::abs(cosine), 12.0) + std::pow(std::abs(sine), 12.0), -1.0 / 12.0);
        BubbleBud result;
        result.foot = bubble_round_point({.x = m_size.x * .5, .y = m_size.y * .5},
            m_shape,
            vec_add(centre, Vec2{.x = half.x * cosine * factor, .y = half.y * sine * factor}));
        result.width = 1.25 * attached_bubble.radius;
        const double formed = .22 * attached_bubble.radius;
        double height = 0;
        switch (attached_bubble.stage) {
            case Stage::Bud:
                height = attached_bubble.radius *
                         ((.5 * smoothstep(0, .45, attached_bubble.growth)) -
                             (.28 * smoothstep(.45, 1, attached_bubble.growth)));
                break;
            case Stage::Ride:
                height = formed;
                break;
            case Stage::Pinch:
                height = formed + (.3 * attached_bubble.radius * attached_bubble.pinch);
                break;
            case Stage::Merge:
                height = attached_bubble.radius * attached_bubble.growth *
                         (.22 + (.5 * (1 - attached_bubble.growth)));
                break;
            case Stage::Pop:
                height = formed;
                break;
        }
        result.height = std::clamp(height * (1 - attached_bubble.collapse), 0.0, .5 * result.width);
        return result;
    }

    BubbleMicro BubbleMotion::draw(const Attached &attached_bubble) const noexcept {
        const auto outlineValue = outline(attached_bubble.angle);
        const double growthValue = smoothstep(0, 1, attached_bubble.growth);
        const double radiusValue = attached_bubble.radius * (.35 + (.65 * growthValue));
        BubbleMicro micro;
        micro.centre = vec_add(outlineValue.point,
            vec_scale(outlineValue.normal,
                radiusValue * (-.55 + (1.4 * growthValue) + (.9 * attached_bubble.pinch))));
        micro.radius = radiusValue;
        micro.growth = attached_bubble.growth;
        micro.anchor = outlineValue.point;
        micro.attach = (1 - attached_bubble.collapse) * (1 - (.8 * attached_bubble.pinch));
        micro.collapse = attached_bubble.collapse;
        micro.thickness = attached_bubble.thickness;
        micro.seed = attached_bubble.seed;
        micro.visibility =
            attached_bubble.stage == Stage::Bud     ? smoothstep(.2, .6, attached_bubble.growth)
            : attached_bubble.stage == Stage::Merge ? smoothstep(0, .5, attached_bubble.growth)
                                                    : 1.0;
        micro.squash = vec_add(attached_bubble.squash,
            vec_scale(mode(outlineValue.normal), .12 * attached_bubble.pinch));
        return micro;
    }

    std::size_t BubbleMotion::microbubbles(std::span<BubbleMicro> out) const {
        const std::size_t count = std::min(m_attached_count, out.size());
        auto attached = std::span(m_attached).first(count).begin();
        for (auto &micro : out.first(count)) {
            micro = draw(*attached++);
        }
        return count;
    }

    void BubbleMotion::nucleate(double elapsed, Vec2 acceleration) {
        if (m_params.microbubbles <= 0 || m_params.strength <= 0) {
            return;
        }
        const double limit = drag_limit();
        const double stretchValue = limit > 0 ? std::clamp(vec_length(m_lag) / limit, 0.0, 1.0) : 0;
        const double travel = std::clamp((m_speed - 120) / 1100, 0.0, 1.5);
        const double jolt =
            m_speed > 60 ? std::clamp(vec_length(acceleration) / 14000, 0.0, 1.0) : 0;
        if (travel <= 0 && jolt <= 0) {
            return;
        }
        const double turn = turning(m_velocity, m_speed, acceleration);
        m_spawn += m_params.microbubbles * 40 *
                   ((travel * (.35 + stretchValue + turn)) + (.8 * jolt)) * elapsed;
        while (m_spawn >= m_threshold) {
            m_spawn -= m_threshold;
            m_threshold = -std::log(1 - draw01());
            if (m_attached_count >= m_attached.size()) {
                continue;
            }
            Attached attached;
            attached.radius = std::clamp(
                13 * std::exp(.45 * gauss()) * std::clamp(reference() / 600, .85, 1.5), 4.0, 34.0);
            double best = 0;
            double total = 0;
            for (int i = 0; i < 6; ++i) {
                const double angleValue = TAU * draw01();
                const double exposureValue = exposure(angleValue);
                const double weight = .12 + (1.6 * exposureValue * exposureValue) +
                                      (.5 * std::pow(std::abs(std::sin(2 * angleValue)), 8.0));
                total += weight;
                if (draw01() * total < weight) {
                    best = angleValue;
                }
            }
            attached.angle = best;
            const auto here = outline(attached.angle);
            const bool crowded = std::ranges::any_of(
                std::span(m_attached).first(m_attached_count), [&](const Attached &other) {
                    return std::abs(std::remainder(other.angle - attached.angle, TAU)) *
                               here.stretch <
                           .8 * (other.radius + attached.radius);
                });
            if (crowded) {
                continue;
            }
            attached.grow = (.16 + (.3 * draw01())) * std::pow(attached.radius / 8, .3);
            attached.patience = .35 + (1.2 * draw01());
            attached.hold = .25 + (.85 * draw01());
            attached.pinch_rate = 1 / (.1 + (.14 * draw01()));
            attached.thickness = 300 + (550 * draw01());
            attached.seed = draw01();
            attached.pops = draw01() < .35;
            m_attached[m_attached_count++] = attached;
        }
    }

    void BubbleMotion::release(const Attached &attached) {
        if (m_release_count >= m_releases.size()) {
            return;
        }
        const auto outlineValue = outline(attached.angle);
        BubbleRelease result;
        result.micro = draw(attached);
        result.velocity =
            vec_add(vec_add(vec_scale(m_velocity, .5 + (.3 * draw01())),
                        vec_scale(outlineValue.tangent, attached.slip * outlineValue.stretch)),
                vec_scale(outlineValue.normal, 25 + (35 * draw01())));
        result.squash_rate = vec_add(
            vec_scale(attached.squash_rate, 1.0), vec_scale(mode(outlineValue.normal), -2.5));
        result.life = .5 + (.9 * draw01());
        m_releases[m_release_count++] = result;
        const auto footValue = bud(attached).foot;
        const Vec2 half = bubble_round_half({.x = m_size.x * .5, .y = m_size.y * .5}, m_shape);
        const double theta =
            std::atan2(footValue.y / std::max(half.y, 1.0), footValue.x / std::max(half.x, 1.0));
        auto *rate = m_wave_rate.data();
        std::size_t index = 0;
        for (const double modeValue : MODES) {
            const double amplitude =
                -5 * attached.radius * m_params.strength / static_cast<double>(index + 1);
            *rate = vec_add(*rate,
                Vec2{.x = amplitude * std::cos(modeValue * theta),
                    .y = amplitude * std::sin(modeValue * theta)});
            ++rate;
            ++index;
        }
        const double thickness = 380 + (200 * draw01());
        const double reach = 20 + (40 * draw01());
        start_strand(attached.angle, std::max(1.0, .22 * attached.radius), thickness, reach);
    }

    void BubbleMotion::migrate(double elapsed, Vec2 acceleration) {
        const double turn = turning(m_velocity, m_speed, acceleration);
        const double slow = m_speed < 80 ? 1 : 0;
        std::size_t kept = 0;
        // NOLINTNEXTLINE(misc-const-correctness): The cursor writes retained bubbles below.
        auto *destination = m_attached.data();
        for (const auto &current : std::span(m_attached).first(m_attached_count)) {
            auto attached = current;
            attached.age += elapsed;
            const auto outlineValue = outline(attached.angle);
            // In the window's frame the bubble feels the opposite of its acceleration, and the air
            // the film moves through combs it back; sharp corners trap it.
            const Vec2 force =
                vec_subtract(vec_scale(acceleration, -.05), vec_scale(m_velocity, 1.1));
            const double trap =
                3.2 + (40 * std::min(1.0, outlineValue.curvature * attached.radius));
            attached.slip += vec_dot(force, outlineValue.tangent) /
                             std::max(outlineValue.stretch, 1.0) * elapsed;
            attached.slip = std::clamp(attached.slip * std::exp(-trap * elapsed), -3.0, 3.0);
            attached.angle += attached.slip * elapsed;

            const double sliding = std::clamp(attached.slip * outlineValue.stretch / 900, -.1, .1);
            const Vec2 target = vec_add(vec_scale(mode(outlineValue.tangent), std::abs(sliding)),
                vec_scale(mode(outlineValue.normal), -.05));
            const double frequency =
                TAU * std::clamp(12 * std::sqrt(8 / std::max(attached.radius, 1.0)), 6.0, 22.0);
            ring(attached.squash, attached.squash_rate, target, frequency, .3, elapsed);
            bool gone = false;
            switch (attached.stage) {
                case Stage::Bud:
                    attached.growth = std::min(1.0, attached.age / attached.grow);
                    if (attached.growth >= 1) {
                        attached.stage = Stage::Ride;
                    }
                    break;
                case Stage::Ride: {
                    attached.patience -= elapsed * (slow != 0 ? 2.5 : .5);
                    if (attached.patience <= 0) {
                        attached.stage = attached.pops ? Stage::Pop : Stage::Merge;
                        break;
                    }
                    const double instability = (m_speed / 700 * std::sqrt(attached.radius / 8) *
                                                   (.25 + exposure(attached.angle))) +
                                               (vec_length(acceleration) / 9000) + (.5 * turn);
                    if (instability > attached.hold &&
                        draw01() < 9 * (instability - attached.hold) * elapsed) {
                        attached.stage = Stage::Pinch;
                    }
                    break;
                }
                case Stage::Pinch:
                    attached.pinch =
                        std::min(1.0, attached.pinch + (attached.pinch_rate * elapsed));
                    if (attached.pinch >= 1) {
                        release(attached);
                        gone = true;
                    }
                    break;
                case Stage::Merge:
                    attached.growth -= elapsed / .28;
                    gone = attached.growth <= 0;
                    break;
                case Stage::Pop:
                    attached.collapse += elapsed / .09;
                    gone = attached.collapse >= 1;
                    break;
            }
            if (!gone) {
                *destination++ = attached;
                ++kept;
            }
        }
        m_attached_count = kept;
        // Neighbours push apart; formed bubbles can coalesce.
        const auto active = std::span(m_attached).first(m_attached_count);
        for (auto first = active.begin(); first != active.end(); ++first) {
            auto &first_bubble = *first;
            if (first_bubble.stage != Stage::Ride && first_bubble.stage != Stage::Bud) {
                continue;
            }
            for (auto second = first + 1; second != active.end(); ++second) {
                auto &second_bubble = *second;
                if (second_bubble.stage != Stage::Ride && second_bubble.stage != Stage::Bud) {
                    continue;
                }
                const double gap = std::remainder(second_bubble.angle - first_bubble.angle, TAU);
                const double stretchValue = std::max(outline(first_bubble.angle).stretch, 1.0);
                const double firstRadius =
                    first_bubble.radius * (.35 + (.65 * first_bubble.growth));
                const double secondRadius =
                    second_bubble.radius * (.35 + (.65 * second_bubble.growth));
                const double overlap =
                    (.95 * (firstRadius + secondRadius)) - (std::abs(gap) * stretchValue);
                if (overlap <= 0) {
                    continue;
                }
                if (first_bubble.stage == Stage::Ride && second_bubble.stage == Stage::Ride &&
                    draw01() < 4 * elapsed * overlap / (firstRadius + secondRadius)) {
                    auto &big =
                        first_bubble.radius >= second_bubble.radius ? first_bubble : second_bubble;
                    auto &small = &big == &first_bubble ? second_bubble : first_bubble;
                    big.radius = std::max(big.radius,
                        std::min(40.0,
                            std::cbrt((big.radius * big.radius * big.radius) +
                                      (small.radius * small.radius * small.radius))));
                    big.squash_rate =
                        vec_add(big.squash_rate, vec_scale(mode(outline(big.angle).tangent), 3));
                    small.stage = Stage::Merge;
                    continue;
                }
                const double push = 6 * overlap / stretchValue * elapsed;
                first_bubble.slip -= std::copysign(push, gap);
                second_bubble.slip += std::copysign(push, gap);
            }
        }
    }
}  // namespace hyprimate
