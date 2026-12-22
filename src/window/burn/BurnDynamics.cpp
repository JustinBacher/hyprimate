#include <algorithm>
#include <cmath>
#include <numbers>

#include "shared/NumericDomain.hpp"
#include "window/burn/BurnDynamics.hpp"

namespace hyprimate {
    namespace {
        constexpr double PI = std::numbers::pi;
        BurnParams sanitized(BurnParams params) noexcept {
            if (!std::isfinite(params.duration) || params.duration <= 0) params.duration = 1.5;
            // Variation is [0, 1]; ember and fragment densities are [0, 2].
            params.variation = std::clamp(finite_or(params.variation, .7), 0., 1.);
            params.ember_density = std::clamp(finite_or(params.ember_density, .65), 0., 2.);
            params.wind_direction = std::clamp(finite_or(params.wind_direction, 0.), 0., 360.);
            params.wind_strength = std::clamp(finite_or(params.wind_strength, 100.), 0., 1000.);
            params.gravity_strength =
                std::clamp(finite_or(params.gravity_strength, 300.), 0., 1800.);
            params.curl = std::clamp(finite_or(params.curl, .8), 0., 1.);
            params.fragment_density = std::clamp(finite_or(params.fragment_density, .55), 0., 2.);
            return params;
        }
    }  // namespace
    double burn_arrival(Vec2 uv, std::uint64_t seed, double variation) noexcept {
        const double xValue = 2 * uv.x - 1, yValue = 2 * uv.y - 1;
        const double r = std::max(std::abs(xValue), std::abs(yValue));
        const double v = std::clamp(variation, 0., 1.);
        if (r <= 0 || v <= 0) return std::clamp(r, 0., 1.);
        const double s = burn_phase(seed);
        const double angle = std::atan2(yValue, xValue);
        const double b1 = s * 1.61803399;
        const double b2 = s * 2.71828183 + 1.1;
        const double a =
            angle + .24 * v * std::sin(3 * angle + s) + .12 * v * std::cos(5 * angle - 1.3 * s);
        const double grain = .5 + .18 * std::sin(3 * a + s) + .14 * std::sin(7 * a - s) +
                             .10 * std::sin(13 * a + 2 * s) + .06 * std::cos(19 * a + 1.7 * s) +
                             .02 * std::sin(37 * a - s);
        const double dir = std::clamp(
            .5 + .5 * (.78 * std::cos(angle - b1) + .22 * std::cos(2 * angle - b2)), 0., 1.);
        const double baseRadius = std::lerp(r, std::hypot(xValue, yValue) * .70710678, .72 * v);
        const double wrap = smoothstep(.10, .68, dir);
        const double power = std::lerp(1., std::lerp(1.92, .42, smoothstep(.08, .88, dir)), v);
        const double edgeCap = std::lerp(1., (.48 + .48 * wrap) * (1 - .24 * grain), v);
        const double site = .5 + .5 * std::cos(5 * a + s + .8 * std::sin(3 * a - b2));
        const double site2 = site * site, site4 = site2 * site2;
        const double step = std::pow(std::max(baseRadius, 1e-6), power);
        const double wave = std::clamp(
            step + .018 * v * std::sin(6.28318530718 * step) * std::sin(9 * a + b2), 0., 1.);
        const double core =
            std::clamp(wave * edgeCap + (1 - edgeCap) * std::pow(std::max(baseRadius, 1e-6), 3.) *
                                            .42 * smoothstep(.24, .88, dir + .28 * site),
                0.,
                1.);
        const double edgeMin = std::min(std::abs(xValue), std::abs(yValue));
        const double corner = edgeMin / r;
        const double cornerBoost = smoothstep(.70, 1., r) * (corner * corner * corner) * v;
        const double siteBoost =
            .92 * smoothstep(.72, 1., r) * site4 * smoothstep(.18, .85, dir) * v;
        const double weight = std::clamp(std::max(cornerBoost, siteBoost), 0., 1.);
        return std::lerp(core, std::max(core, r), weight);
    }
    void BurnSimulation::open(Box capture, const BurnParams &params, std::uint64_t seed) noexcept {
        reset();
        if (!is_usable(capture)) return;
        m_params = sanitized(params);
        m_front = {.capture = capture, .progress = 0, .closing = false, .seed = seed};
        m_rng = seed;
        m_initialized = true;
    }
    void BurnSimulation::close(Box capture, const BurnParams &params, std::uint64_t seed) noexcept {
        if (!is_usable(capture)) return;
        // Do not discard detached material or replace a partially revealed opening.
        if (!m_initialized) {
            m_front = {.capture = capture, .progress = 1, .closing = true, .seed = seed};
            m_rng = seed;
            m_initialized = true;
        }
        m_front.capture = capture;
        m_front.closing = true;
        m_params = sanitized(params);
    }
    void BurnSimulation::reset() noexcept {
        m_fragment_count = m_particle_count = 0;
        m_emission_credit = m_fragment_credit = 0;
        m_front = {};
        m_initialized = false;
    }
    Vec2 BurnSimulation::acceleration(bool ember) const noexcept {
        const double angle = m_params.wind_direction * PI / 180;
        const double windX = std::cos(angle) * m_params.wind_strength;
        const double windY = std::sin(angle) * m_params.wind_strength;
        switch (m_params.direction) {
            case BurnDirection::Fall:
                return {windX * .12, std::abs(m_params.gravity_strength)};
            case BurnDirection::Rise:
                return {windX * .12, -std::abs(m_params.gravity_strength)};
            case BurnDirection::Wind:
                return {windX * 2, windY * 2};
            case BurnDirection::Natural:
                return {windX * .35,
                    windY * .35 - std::abs(m_params.gravity_strength) * (ember ? .5 : .18)};
        }
        return {};
    }
    void BurnSimulation::fragment(Vec2 uv, Vec2 size, unsigned layer) noexcept {
        if (m_fragment_count == MAX_FRAGMENTS) return;
        auto &f = m_fragments[m_fragment_count++];
        const double angle = unit_draw(m_rng) * 2 * PI;
        const double speed = 15 + unit_draw(m_rng) * 65;
        const double wind = m_params.direction == BurnDirection::Wind ? 1. : .2;
        const double windAngle = m_params.wind_direction * PI / 180;
        f = {.position = {m_front.capture.x + uv.x * m_front.capture.w,
                 m_front.capture.y + uv.y * m_front.capture.h},
            .size = size,
            .uv = {uv.x - size.x / m_front.capture.w * .5,
                uv.y - size.y / m_front.capture.h * .5,
                size.x / m_front.capture.w,
                size.y / m_front.capture.h},
            .rotation = {},
            .heat = 1,
            .opacity = 1,
            .layer = layer,
            .velocity = {std::cos(angle) * speed +
                             std::cos(windAngle) * m_params.wind_strength * wind,
                std::sin(angle) * speed + std::sin(windAngle) * m_params.wind_strength * wind},
            .spin = {(unit_draw(m_rng) - .5) * 8,
                (unit_draw(m_rng) - .5) * 8,
                (unit_draw(m_rng) - .5) * 5},
            .age = 0,
            .lifetime = .65 + unit_draw(m_rng) * .65};
        // A source footprint never samples outside the retained image.
        f.uv.x = std::clamp(f.uv.x, 0., 1. - f.uv.w);
        f.uv.y = std::clamp(f.uv.y, 0., 1. - f.uv.h);
    }
    void BurnSimulation::particle(Vec2 position, bool ember) noexcept {
        if (m_particle_count == MAX_PARTICLES) return;
        const double angle = unit_draw(m_rng) * 2 * PI;
        const double speed = 10 + unit_draw(m_rng) * 50;
        m_particles[m_particle_count++] = {.position = position,
            .size = ember ? 1 + unit_draw(m_rng) * 2.5 : 2 + unit_draw(m_rng) * 4,
            .heat = ember ? 1. : .15,
            .opacity = 1,
            .ember = ember,
            .velocity = {std::cos(angle) * speed, std::sin(angle) * speed},
            .age = 0,
            .lifetime = .35 + unit_draw(m_rng) * (ember ? .9 : 1.2)};
    }
    void BurnSimulation::emit(double previous) noexcept {
        const double area = std::min(1600000., m_front.capture.w * m_front.capture.h);
        const double swept =
            std::abs(previous * previous - m_front.progress * m_front.progress) * area;
        m_emission_credit += swept * m_params.ember_density / 1100;
        if (m_front.closing)
            m_fragment_credit +=
                swept * m_params.fragment_density / (m_params.consume ? 14000 : 6000);
        // At most a bounded number of events per step even with extreme geometry.
        const auto particles = static_cast<unsigned>(std::min(32., std::floor(m_emission_credit)));
        const auto fragments = static_cast<unsigned>(std::min(8., std::floor(m_fragment_credit)));
        m_emission_credit -= particles;
        m_fragment_credit -= fragments;
        for (unsigned i = 0; i < particles + fragments; ++i) {
            const double a = unit_draw(m_rng) * 2 * PI;
            const double dx = std::cos(a), dy = std::sin(a);
            const double scale = std::max(std::abs(dx), std::abs(dy));
            const double target = previous + (m_front.progress - previous) * unit_draw(m_rng);
            if (target > burn_arrival({.5 + .5 * dx / scale, .5 + .5 * dy / scale},
                             m_front.seed,
                             m_params.variation))
                continue;
            double low = 0, high = 1;
            for (unsigned j = 0; j < 10; ++j) {
                const double r = (low + high) * .5;
                if (burn_arrival({.5 + .5 * dx / scale * r, .5 + .5 * dy / scale * r},
                        m_front.seed,
                        m_params.variation) < target)
                    low = r;
                else
                    high = r;
            }
            const double r = (low + high) * .5;
            const Vec2 uv{.5 + .5 * dx / scale * r, .5 + .5 * dy / scale * r};
            if (i < fragments) {
                const double weight = unit_draw(m_rng);
                const double size =
                    (m_params.consume ? 4 + weight * 7 : 12 + weight * weight * 55) *
                    (.6 + m_params.variation * .8);
                fragment(uv,
                    {std::min(size, m_front.capture.w * .2),
                        std::min(size * .7, m_front.capture.h * .2)});
            } else
                particle({m_front.capture.x + uv.x * m_front.capture.w,
                             m_front.capture.y + uv.y * m_front.capture.h},
                    unit_draw(m_rng) < .65);
        }
    }
    void BurnSimulation::integrate(double dt) noexcept {
        const Vec2 force = acceleration(false), emberForce = acceleration(true);
        for (std::size_t i = 0; i < m_fragment_count;) {
            auto &f = m_fragments[i];
            const double oldAge = f.age;
            f.age += dt;
            if (f.age >= f.lifetime) {
                f = m_fragments[--m_fragment_count];
                continue;
            }
            const double response = std::clamp(20. / std::sqrt(f.size.x * f.size.y), .5, 3.);
            const double verticalForce = m_params.direction == BurnDirection::Natural
                                             ? std::abs(m_params.gravity_strength) * .7
                                             : force.y;
            const double flutter =
                std::sin(f.age * 23 + f.uv.x * 41) * 50 * m_params.curl * response;
            f.velocity.x += (force.x * response + flutter - f.velocity.x * .45) * dt;
            f.velocity.y += (verticalForce * response - f.velocity.y * .3) * dt;
            f.position.x += f.velocity.x * dt;
            f.position.y += f.velocity.y * dt;
            f.rotation.x += (f.spin.x + std::sin(f.age * 17) * m_params.curl) * dt;
            f.rotation.y += f.spin.y * dt;
            f.rotation.z += f.spin.z * dt;
            f.heat = std::max(0., 1 - f.age / (f.lifetime * .65));
            f.opacity = 1 - smoothstep(.55, 1., f.age / f.lifetime);
            if (oldAge < f.lifetime * .68 && f.age >= f.lifetime * .68 &&
                m_particle_count < MAX_PARTICLES) {
                // Erode at the fragment's current position, not back at the window.
                particle(f.position, false);
                auto &ash = m_particles[m_particle_count - 1];
                ash.velocity.x += f.velocity.x * .7;
                ash.velocity.y += f.velocity.y * .7;
                ash.lifetime = std::min(ash.lifetime, .65);
            }
            if (f.layer == 0 && f.size.x > 15 && oldAge < f.lifetime * .4 &&
                f.age >= f.lifetime * .4 && m_fragment_count + 3 <= MAX_FRAGMENTS) {
                const auto parent = f;
                for (unsigned child = 0; child < 4; ++child) {
                    auto &piece = child == 0 ? f : m_fragments[m_fragment_count++];
                    piece = parent;
                    piece.layer = 1;
                    piece.size = {parent.size.x * .5, parent.size.y * .5};
                    piece.uv = {parent.uv.x + (child % 2) * parent.uv.w * .5,
                        parent.uv.y + (child / 2) * parent.uv.h * .5,
                        parent.uv.w * .5,
                        parent.uv.h * .5};
                    const double xValue = (child % 2 ? 1. : -1.), yValue = (child / 2 ? 1. : -1.);
                    piece.velocity.x += xValue * 15;
                    piece.velocity.y += yValue * 15;
                    piece.spin.x += xValue * 2;
                    piece.spin.y += yValue * 2;
                    const double localX = xValue * parent.size.x * .25,
                                 localY = yValue * parent.size.y * .25;
                    const double afterXY = localY * std::cos(parent.rotation.x);
                    const double afterXZ = localY * std::sin(parent.rotation.x);
                    const double afterYX = localX * std::cos(parent.rotation.y) +
                                           afterXZ * std::sin(parent.rotation.y);
                    piece.position.x += afterYX * std::cos(parent.rotation.z) -
                                        afterXY * std::sin(parent.rotation.z);
                    piece.position.y += afterYX * std::sin(parent.rotation.z) +
                                        afterXY * std::cos(parent.rotation.z);
                    piece.depth += -localX * std::sin(parent.rotation.y) +
                                   afterXZ * std::cos(parent.rotation.y);
                    piece.lifetime =
                        piece.age + (parent.lifetime - piece.age) * (.7 + .6 * unit_draw(m_rng));
                }
            }
            ++i;
        }
        for (std::size_t i = 0; i < m_particle_count;) {
            auto &p = m_particles[i];
            p.age += dt;
            if (p.age >= p.lifetime) {
                p = m_particles[--m_particle_count];
                continue;
            }
            const auto a = p.ember ? emberForce : force;
            const double response = std::clamp(3. / p.size, .7, 2.);
            const double eddy = std::sin(p.age * 9 + p.lifetime * 17 + p.size * 3) * 38;
            p.velocity.x += ((a.x + eddy) * response - p.velocity.x * .6) * dt;
            p.velocity.y += (a.y * response - p.velocity.y * .6) * dt;
            p.position.x += p.velocity.x * dt;
            p.position.y += p.velocity.y * dt;
            p.heat = p.ember ? std::max(0., 1 - p.age / p.lifetime) : .1;
            p.opacity = 1 - smoothstep(.2, 1., p.age / p.lifetime);
            ++i;
        }
    }
    void BurnSimulation::advance(double elapsed, Box capture) noexcept {
        if (!m_initialized || !std::isfinite(elapsed) || elapsed <= 0) return;
        if (!m_front.closing && is_usable(capture)) m_front.capture = capture;
        double remaining = std::min(elapsed, STALL_SECONDS);
        while (remaining > 1e-9) {
            const double dt = std::min(remaining, BURN_SUBSTEP_SECONDS);
            const double previous = m_front.progress;
            m_front.progress =
                std::clamp(previous + (m_front.closing ? -dt : dt) / m_params.duration, 0., 1.);
            integrate(dt);
            if (previous != m_front.progress) emit(previous);
            remaining -= dt;
        }
    }
    bool BurnSimulation::active() const noexcept {
        return m_initialized && ((m_front.closing ? m_front.progress > 0 : m_front.progress < 1) ||
                                    m_fragment_count || m_particle_count);
    }
    Box BurnSimulation::bounds() const noexcept {
        if (!m_initialized) return {};
        double left = m_front.capture.x, top = m_front.capture.y;
        double right = left + m_front.capture.w, bottom = top + m_front.capture.h;
        const auto include = [&](Vec2 p, double radius) {
            left = std::min(left, p.x - radius);
            top = std::min(top, p.y - radius);
            right = std::max(right, p.x + radius);
            bottom = std::max(bottom, p.y + radius);
        };
        for (const auto &f : fragments())
            include(f.position, std::hypot(f.size.x, f.size.y) * .5 + 2);
        for (const auto &p : particles()) include(p.position, p.size + 2);
        const double pad = 8 + m_params.curl * 24;
        return {left - pad, top - pad, right - left + pad * 2, bottom - top + pad * 2};
    }
}  // namespace hyprimate
