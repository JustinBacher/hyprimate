#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "shared/Core.hpp"
#include "window/bubble/BubbleMotion.hpp"
#include "window/bubble/BubbleMotionPrivate.hpp"

namespace hyprimate {
    using namespace bubble_motion_detail;
    static constexpr double SUBSTEP_SECONDS = 1.0 / 240.0;

    void BubbleMotion::drive(Vec2 displacement, bool carried) noexcept {
        if (!finite(displacement)) {
            return;
        }
        m_pending = vec_add(m_pending, displacement);
        if (!carried) {
            return;
        }
        m_carry = vec_subtract(m_carry, displacement);
        const double carryLength = vec_length(m_carry);
        if (carryLength > MAX_CARRY) {
            m_carry = vec_scale(m_carry, MAX_CARRY / carryLength);
        }
    }

    void BubbleMotion::seed(std::uint64_t seed) noexcept {
        m_random = seed;
        for (double &phase : m_phase) {
            phase = TAU * draw01();
        }
        m_threshold = -std::log(1 - draw01());
    }

    void BubbleMotion::reset() noexcept {
        const auto random = m_random;
        const auto phase = m_phase;
        const auto threshold = m_threshold;
        const auto strand = m_next_strand;
        m_params = {};
        m_size = {};
        m_body = {};
        m_pending = {};
        m_response = {};
        m_velocity = {};
        m_behind = {};
        m_speed = 0;
        m_clock = 0;
        m_substep = 0;
        m_lag = {};
        m_lag_rate = {};
        m_wave.fill({});
        m_wave_rate.fill({});
        m_pressure = {};
        m_pressure_rate = {};
        m_sheen = 0;
        m_round = 0;
        m_round_rate = 0;
        m_hold = 0;
        m_idle = 0;
        m_carry = {};
        m_carry_rate = {};
        m_carry_mark = {};
        m_shape = {};
        m_spawn = 0;
        m_attached.fill({});
        m_attached_count = 0;
        m_strands.fill({});
        m_thread_hazard = 0;
        m_trail.fill({});
        m_trail_count = 0;
        m_releases.fill({});
        m_release_count = 0;
        m_stirred = false;
        m_random = random;
        m_phase = phase;
        m_threshold = threshold;
        m_next_strand = strand;
    }

    double BubbleMotion::draw01() noexcept {
        return unit_draw(m_random);
    }

    double BubbleMotion::gauss() noexcept {
        // Irwin–Hall: close enough to normal for size spreads, and bounded.
        double sum = draw01();
        sum += draw01();
        sum += draw01();
        sum += draw01();
        return (sum - 2) * std::sqrt(3.0);
    }

    double BubbleMotion::reference() const noexcept {
        return std::max(1.0, std::min(m_size.x, m_size.y));
    }

    double BubbleMotion::drag_limit() const noexcept {
        return m_params.strength * std::clamp(.09 * reference(), 6.0, 64.0);
    }

    bool BubbleMotion::stirred() const noexcept {
        // A translation not yet advanced already counts: the window must keep stepping to feel it.
        return m_stirred || m_pending.x != 0 || m_pending.y != 0;
    }

    double BubbleMotion::speed() const noexcept {
        return m_speed;
    }

    BubbleDeformation BubbleMotion::deformation() const noexcept {
        return m_shape;
    }

    Vec2 BubbleMotion::core() const noexcept {
        if (!m_stirred) {
            return {};
        }
        const double amount = .035 * reference() * m_params.strength;
        return {.x = amount * std::tanh(m_pressure.x), .y = .5 * amount * std::tanh(m_pressure.y)};
    }

    void BubbleMotion::reshape() noexcept {
        m_shape = {};
        if (!m_stirred) {
            return;
        }
        m_shape.drag = soften(m_lag, drag_limit());
        const double cap = std::clamp(.035 * reference(), 1.0, 24.0);
        auto *cosine = m_shape.wave_cos.data();
        auto *sine = m_shape.wave_sin.data();
        for (const Vec2 shapeWave : m_wave) {
            const Vec2 wave = soften(shapeWave, cap);
            *cosine = wave.x;
            ++cosine;
            *sine = wave.y;
            ++sine;
        }
        m_shape.sheen = m_sheen;
        m_shape.carry = m_carry;
        // Each shape is shown short of where its square-to-ellipse map would fold the corners: the
        // pillow keeps the rectangle's straight run along each side and draws in slightly, the
        // ellipse and disc nearly lose it. A spring overshooting back past the rectangle is
        // softened to a small outward swell.
        const double roundness =
            m_round < 0 ? -.1 * std::tanh(-m_round / .1) : std::min(m_round, 1.06);
        const Vec2 half{.x = m_size.x * .5, .y = m_size.y * .5};
        switch (m_params.shape) {
            case BubbleShape::Pillow:
                m_shape.round = PILLOW_ROUND * roundness;
                m_shape.extent = vec_scale(half, PILLOW_EXTENT);
                break;
            case BubbleShape::Ellipse:
                m_shape.round = .92 * roundness;
                m_shape.extent = vec_scale(half, 1.1);
                break;
            case BubbleShape::Circle: {
                m_shape.round = .92 * roundness;
                const double radius = .37 * std::sqrt(m_size.x * m_size.y);
                m_shape.extent = {.x = radius, .y = radius};
                break;
            }
        }
        // The bubbles pressing hardest on the film swell it; the rest are too small to show.
        std::array<BubbleBud, K_BUBBLE_MICRO_CAPACITY> buds{};
        // NOLINTNEXTLINE(misc-const-correctness): The cursor writes each bud below.
        auto *next_bud = buds.data();
        for (const auto &attached : std::span(m_attached).first(m_attached_count)) {
            *next_bud++ = bud(attached);
        }
        std::partial_sort(buds.begin(),
            buds.begin() + K_BUBBLE_BUDS,
            buds.end(),
            [](const BubbleBud &left, const BubbleBud &right) {
                return left.height > right.height;
            });
        std::copy_n(buds.begin(), K_BUBBLE_BUDS, m_shape.buds.begin());
    }

    void BubbleMotion::advance(
        double elapsed, Vec2 size, Box body, const BubbleMotionParams &params) {
        if (!std::isfinite(elapsed) || elapsed <= 0) {
            return;
        }
        if (!std::isfinite(size.x) || !std::isfinite(size.y) || !(size.x > 0) || !(size.y > 0)) {
            reset();
            return;
        }
        m_size = size;
        m_body = is_usable(body)
                     ? body
                     : Box{.x = -size.x * .5, .y = -size.y * .5, .w = size.x, .h = size.y};
        m_params = {
            .strength = std::max(0.0, params.strength),
            .microbubbles = std::clamp(params.microbubbles, 0.0, 1.0),
            .trail = std::clamp(params.trail, 0.0, 1.0),
            .roundness = std::clamp(params.roundness, 0.0, 1.0),
            .shape = params.shape,
            .shape_speed = std::max(params.shape_speed, 100.0),
        };
        const double deltaTime = std::min(elapsed, STALL_SECONDS);
        // The film behind a layout-animated window closes in on it; what the window is seen to do
        // is its own translation plus how far the film moved toward it.
        if (m_carry.x != 0 || m_carry.y != 0 || m_carry_rate.x != 0 || m_carry_rate.y != 0) {
            const double frequency = CARRY_FREQUENCY;
            const double decay = std::exp(-frequency * deltaTime);
            const Vec2 carryTerm = vec_add(m_carry_rate, vec_scale(m_carry, frequency));
            m_carry = vec_scale(vec_add(m_carry, vec_scale(carryTerm, deltaTime)), decay);
            m_carry_rate = vec_scale(
                vec_subtract(m_carry_rate, vec_scale(carryTerm, frequency * deltaTime)), decay);
        }
        Vec2 observed =
            vec_scale(vec_add(m_pending, vec_subtract(m_carry, m_carry_mark)), 1 / deltaTime);
        m_carry_mark = m_carry;
        m_pending = {};
        if (!finite(observed)) {
            observed = {};
        }
        if (vec_length(observed) > MAX_SPEED) {
            observed = vec_scale(observed, MAX_SPEED / vec_length(observed));
        }
        if (!m_stirred && vec_length(observed) == 0 && m_carry.x == 0 && m_carry.y == 0) {
            return;
        }
        m_stirred = true;

        const double blend = 1 - std::exp(-deltaTime / VELOCITY_SMOOTHING);
        const Vec2 previous = m_velocity;
        const double previousSpeed = m_speed;
        m_response = vec_add(m_response, vec_scale(vec_subtract(observed, m_response), blend));
        m_velocity = vec_add(m_velocity, vec_scale(vec_subtract(m_response, m_velocity), blend));
        m_speed = vec_length(m_velocity);
        const Vec2 acceleration = vec_scale(vec_subtract(m_velocity, previous), 1 / deltaTime);
        const double speedRate = (m_speed - previousSpeed) / deltaTime;
        if (m_speed > 20) {
            const Vec2 back = vec_scale(m_velocity, -1 / m_speed);
            if (vec_length(m_behind) < .5) {
                m_behind = back;
            } else {
                const double turn = std::atan2((m_behind.x * back.y) - (m_behind.y * back.x),
                                        vec_dot(m_behind, back)) *
                                    (1 - std::exp(-deltaTime / BEHIND_TURN));
                const double cosine = std::cos(turn);
                const double sine = std::sin(turn);
                m_behind = {.x = (m_behind.x * cosine) - (m_behind.y * sine),
                    .y = (m_behind.x * sine) + (m_behind.y * cosine)};
            }
        }

        // The faster the window travels the further it contracts. Slowing down lets it relax as
        // it goes; a pause only lets it spread out once it has lasted, so brief stops in a drag do
        // not flicker between shapes.
        const double ask =
            m_params.strength > 0
                ? m_params.roundness * smoothstep(PAUSE_SPEED, m_params.shape_speed, m_speed)
                : 0.0;
        if (ask >= m_hold) {
            m_hold = ask;
            m_idle = 0;
        } else if (m_speed > PAUSE_SPEED) {
            m_hold += (ask - m_hold) * (1 - std::exp(-deltaTime / .3));
            m_idle = 0;
        } else {
            m_idle += deltaTime;
            if (m_idle > .16) {
                m_hold = std::max(ask, m_hold - (deltaTime / .22));
            }
        }

        m_substep += deltaTime;
        while (m_substep >= SUBSTEP_SECONDS) {
            step(SUBSTEP_SECONDS, acceleration, speedRate);
            m_substep -= SUBSTEP_SECONDS;
        }
        m_clock += deltaTime;

        // Stress brings colour into the film quickly; it drains away more slowly once released.
        const double limit = drag_limit();
        double waves = 0;
        for (const auto &wave : m_wave) {
            waves += vec_length(wave);
        }
        const double stress = (limit > 0 ? vec_length(m_lag) / limit : 0) +
                              (.35 * waves / std::max(1.0, .02 * reference())) +
                              (.3 * std::abs(m_pressure.x));
        const double target = m_params.strength > 0 ? .6 * std::clamp(stress, 0.0, 1.0) : 0.0;
        m_sheen += (target - m_sheen) * (1 - std::exp(-deltaTime / (target > m_sheen ? .06 : .3)));

        reshape();
        nucleate(deltaTime, acceleration);
        migrate(deltaTime, acceleration);
        emit_trail(deltaTime, acceleration);
        reshape();

        double wave_rest = 0;
        double wave_rate = 0;
        const auto *rate = m_wave_rate.data();
        for (const Vec2 shapeWave : m_wave) {
            wave_rest = std::max(wave_rest, vec_length(shapeWave));
            wave_rate = std::max(wave_rate, vec_length(*rate++));
        }
        const bool strands =
            std::ranges::any_of(m_strands, [](const Strand &strand) { return strand.live; });
        const bool quiet = m_speed < 2 && vec_length(m_response) < 2 && vec_length(m_lag) < .05 &&
                           vec_length(m_lag_rate) < .5 && wave_rest < .02 && wave_rate < .5 &&
                           vec_length(m_pressure) < 1e-3 && vec_length(m_pressure_rate) < 1e-2 &&
                           m_sheen < .003 && m_attached_count == 0 && !strands && m_hold == 0 &&
                           std::abs(m_round) < 1e-3 && std::abs(m_round_rate) < 1e-2 &&
                           vec_length(m_carry) < .05 && vec_length(m_carry_rate) < .5;
        if (quiet) {
            // Every remaining disturbance is far below a pixel: come to rest exactly.
            const auto trailValue = m_trail;
            const auto trailCount = m_trail_count;
            const auto releases = m_releases;
            const auto releaseCount = m_release_count;
            reset();
            m_trail = trailValue;
            m_trail_count = trailCount;
            m_releases = releases;
            m_release_count = releaseCount;
        }
    }

    void BubbleMotion::step(double step_seconds, Vec2 acceleration, double speed_rate) {
        const double strengthValue = m_params.strength;
        const double referenceValue = reference();
        // The trailing fluid: dragged along by the film at a steady speed, thrown back by
        // acceleration and carried forward by its own momentum when the window stops.
        Vec2 target{};
        if (m_speed > 1e-6) {
            target = vec_scale(m_velocity,
                -strengthValue * std::clamp(.05 * referenceValue, 4.0, 32.0) *
                    std::tanh(m_speed / 1600) / m_speed);
        }
        const double lagFrequencySquared = LAG_FREQUENCY * LAG_FREQUENCY;
        const Vec2 lagForce =
            vec_subtract(vec_subtract(vec_scale(vec_subtract(m_lag, target), -lagFrequencySquared),
                             vec_scale(m_lag_rate, 2 * LAG_DAMPING * LAG_FREQUENCY)),
                vec_scale(acceleration, .45 * strengthValue));
        m_lag_rate = vec_add(m_lag_rate, vec_scale(lagForce, step_seconds));
        m_lag = vec_add(m_lag, vec_scale(m_lag_rate, step_seconds));

        // The sloshing interior pushes on the outline in its own direction; air buffets a moving
        // film off resonance, so sustained travel keeps a faint, irregular ripple.
        const double slosh = vec_length(m_lag_rate);
        const double theta = std::atan2(m_lag_rate.y, m_lag_rate.x);
        const double scale = strengthValue * referenceValue / 600;
        const double buffet = scale * std::clamp(m_speed / 1600, 0.0, 1.5);
        constexpr std::array<double, 4> gainValue{8.0, 21.0, 30.0, 40.0};
        constexpr std::array<double, 4> gustValue{150.0, 340.0, 460.0, 520.0};
        const double time = m_clock + m_substep;
        const auto *mode = MODES.data();
        const auto *gain = gainValue.data();
        const auto *gust = gustValue.data();
        const auto *phase = m_phase.data();
        auto *rate = m_wave_rate.data();
        std::size_t wave_index = 0;
        for (auto &wave : m_wave) {
            const double modeValue = *mode++;
            const double frequency = mode_frequency(modeValue);
            const double decay = mode_decay(wave_index);
            const double drift = (.43 * frequency * time) + *phase++;
            const Vec2 force{
                .x = (*gain * scale * slosh * std::cos(modeValue * theta)) +
                     (buffet * *gust * std::sin(drift)),
                .y = (*gain * scale * slosh * std::sin(modeValue * theta)) +
                     (buffet * *gust * std::cos((1.13 * drift) + m_phase[(wave_index + 1) % 4])),
            };
            const Vec2 accel =
                vec_subtract(vec_subtract(force, vec_scale(wave, frequency * frequency)),
                    vec_scale(*rate, 2 * decay));
            *rate = vec_add(*rate, vec_scale(accel, step_seconds));
            wave = vec_add(wave, vec_scale(*rate, step_seconds));
            ++gain;
            ++gust;
            ++rate;
            ++wave_index;
        }

        // The fluid compresses while the window gathers speed and rebounds when it sheds it.
        const double drive = std::clamp(speed_rate / 9000, -1.5, 1.5);
        const double pressureFrequency = CORE_PRESSURE_FREQUENCY;
        const double pressureRate = 1.7 * CORE_PRESSURE_FREQUENCY;
        m_pressure_rate.x += ((-pressureFrequency * pressureFrequency * (m_pressure.x - drive)) -
                                 (2 * PRESSURE_DAMPING * pressureFrequency * m_pressure_rate.x)) *
                             step_seconds;
        m_pressure_rate.y += ((-pressureRate * pressureRate * (m_pressure.y - (.5 * drive))) -
                                 (2 * .4 * pressureRate * m_pressure_rate.y)) *
                             step_seconds;
        m_pressure = vec_add(m_pressure, vec_scale(m_pressure_rate, step_seconds));

        // Surface tension draws the moving film in nearly without overshoot; spreading back into
        // the frame is softer and swells past it once before the rectangle settles.
        const bool contracting = m_hold > m_round;
        const double roundFrequency = TAU * (contracting ? 1.6 : 1.3);
        const double roundDamping = contracting ? .75 : .6;
        m_round_rate += ((-roundFrequency * roundFrequency * (m_round - m_hold)) -
                            (2 * roundDamping * roundFrequency * m_round_rate)) *
                        step_seconds;
        m_round += m_round_rate * step_seconds;
    }

    BubbleMotion::Outline BubbleMotion::outline(double angle) const noexcept {
        const Vec2 centre{.x = m_body.x + (m_body.w * .5), .y = m_body.y + (m_body.h * .5)};
        const Vec2 half{.x = m_body.w * .5, .y = m_body.h * .5};
        const Vec2 membrane{.x = m_size.x * .5, .y = m_size.y * .5};
        const auto pointAt = [&](double sample_angle) {
            const double cosine = std::cos(sample_angle);
            const double sine = std::sin(sample_angle);
            // A steep superellipse: the body's straight sides with softly rounded corners.
            const double factor = std::pow(
                std::pow(std::abs(cosine), 12.0) + std::pow(std::abs(sine), 12.0), -1.0 / 12.0);
            const Vec2 point =
                vec_add(centre, Vec2{.x = half.x * cosine * factor, .y = half.y * sine * factor});
            return bubble_motion_point(membrane, m_shape, point);
        };
        constexpr double epsilon = .01;
        Outline outline_result;
        outline_result.point = pointAt(angle);
        const Vec2 before = pointAt(angle - epsilon);
        const Vec2 after = pointAt(angle + epsilon);
        const Vec2 span = vec_subtract(after, before);
        const double spanLength = vec_length(span);
        outline_result.stretch = spanLength / (2 * epsilon);
        outline_result.tangent = spanLength > 0 ? vec_scale(span, 1 / spanLength)
                                                : Vec2{.x = -std::sin(angle), .y = std::cos(angle)};
        outline_result.normal = {.x = outline_result.tangent.y, .y = -outline_result.tangent.x};
        if (vec_dot(outline_result.normal,
                vec_subtract(outline_result.point, vec_add(centre, m_shape.carry))) < 0) {
            outline_result.normal = vec_scale(outline_result.normal, -1);
        }
        const Vec2 bend = vec_subtract(vec_add(after, before), vec_scale(outline_result.point, 2));
        outline_result.curvature =
            outline_result.stretch > 1e-6
                ? vec_length(bend) /
                      (outline_result.stretch * outline_result.stretch * epsilon * epsilon)
                : 0;
        return outline_result;
    }

}  // namespace hyprimate
