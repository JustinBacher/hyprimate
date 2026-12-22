#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>

#include "window/bubble/Bubble.hpp"
#include "window/bubble/BubbleFormation.hpp"

namespace hyprimate {
    namespace {
        constexpr double PI_VALUE = std::numbers::pi;
        constexpr double TIME_STEP = 1.0 / BUBBLE_FORMATION_STEPS;
        constexpr double CORNER_AREA = 4.0 - PI_VALUE;
        // Progress at which air starts going into the bubble over the inlet, the latest it may
        // take over as the window bubble, and when the window bubble must have filled the box.
        constexpr double FEED = .3, LATEST_EMERGENCE = .68, LAND = .88;
        // The window bubble's inflation keeps the profile tuned on its original timeline, from
        // .05 to the deadline .87 of that timeline, compressed into what remains after it forms.
        constexpr double TIMELINE_START = .05, TIMELINE_END = .87;
        struct Shape {
            double x, y, corner;
        };

        constexpr double MIN_SIZE = 1e-9;
        bool usable(Vec2 size) {
            return std::isfinite(size.x) && std::isfinite(size.y) && size.x >= MIN_SIZE &&
                   size.y >= MIN_SIZE && size.x <= 1e9 && size.y <= 1e9;
        }
        double gaussian(std::uint64_t &random) {
            const double drawU = std::max(1e-12, unit_draw(random));
            const double drawV = unit_draw(random);
            return std::sqrt(-2 * std::log(drawU)) * std::cos(2 * PI_VALUE * drawV);
        }

        // The available half extents are measured from the actual centre to
        // the nearest wall. Once contact starts, excess inflation flattens the
        // rounded ends as well as extending the free axis. Projected area is
        // conserved; there is no capsule-only wait for the remaining walls.
        Shape shape(double area, double width, double height, Vec2 position) {
            const double halfX = std::max(1e-12, (width * .5) - std::abs(position.x));
            const double halfY = std::max(1e-12, (height * .5) - std::abs(position.y));
            const double radius = std::sqrt(std::max(0.0, area) / PI_VALUE);
            const double small = std::min(halfX, halfY);
            const double large = std::max(halfX, halfY);
            if (radius <= small) {
                return {.x = radius, .y = radius, .corner = radius};
            }
            const double contactArea = PI_VALUE * small * small;
            const double contactCorner = small * contactArea / area;
            const double other =
                (area + (CORNER_AREA * contactCorner * contactCorner)) / (4 * small);
            if (other < large) {
                return halfX < halfY ? Shape{.x = small, .y = other, .corner = contactCorner}
                                     : Shape{.x = other, .y = small, .corner = contactCorner};
            }
            const double cornerValue =
                std::sqrt(std::max(0.0, ((4 * halfX * halfY) - area) / CORNER_AREA));
            return {.x = halfX, .y = halfY, .corner = std::min(small, cornerValue)};
        }
        // If both axes are exhausted, wall reaction must move the centre before
        // a rounded rectangle can contain the gas. Project only this infeasible
        // excess; ordinary first contact is handled by the area-derived shape.
        Vec2 feasible(Vec2 position, double area, double width, double height) {
            position.x = std::clamp(position.x, -width * .5, width * .5);
            position.y = std::clamp(position.y, -height * .5, height * .5);
            const auto available = [&](double fraction) {
                return (width - (2 * std::abs(position.x) * fraction)) *
                       (height - (2 * std::abs(position.y) * fraction));
            };
            if (available(1) >= area) {
                return position;
            }
            double lower = 0;
            double upper = 1;
            for (int i = 0; i < 36; ++i) {
                const double mid = (lower + upper) * .5;
                if (available(mid) >= area) {
                    lower = mid;
                } else {
                    upper = mid;
                }
            }
            return vec_scale(position, lower);
        }
    }  // namespace

    void BubbleFormation::reset() noexcept {
        m_params = {};
        m_foam.reset();
        m_size = {};
        m_position = {};
        m_velocity = {};
        m_inlet = {};
        for (auto &wander : m_wander) {
            wander = {};
        }
        for (auto &centre : m_eddy_centre) {
            centre = {};
        }
        for (double &spin : m_eddy_spin) {
            spin = 0;
        }
        m_gas = 0;
        m_reservoir = 0;
        m_progress = 0;
        m_birth_hazard = 0;
        m_birth_threshold = 1;
        m_feed_clock = 0;
        m_feed_target = 1.5;
        m_pump_rate = 0;
        m_inlet_rate = 0;
        m_wall_pressure = 0;
        m_corner = 0;
        m_pace = 1;
        m_tau_start = .05;
        m_plumes.fill({});
        for (double &core : m_core) {
            core = 0;
        }
        for (double &core_velocity : m_core_velocity) {
            core_velocity = 0;
        }
        for (double &wave : m_wave) {
            wave = 0;
        }
        for (double &wave_velocity : m_wave_velocity) {
            wave_velocity = 0;
        }
        m_exists = false;
        m_expired = false;
        m_emerged = 0;
        m_fed = -1;
        m_origin = {};
        m_random = 0;
        m_seed = 0;
        m_ticks = 0;
        m_landed = false;
    }

    void BubbleFormation::begin(
        Vec2 size, std::uint64_t seed, const BubbleFormationParams &params) {
        const BubbleFormationParams requested = params;
        reset();
        const auto bounded = [](double value, double fallback, double low, double high) {
            return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
        };
        m_params.count = std::clamp(requested.count, 0, static_cast<int>(BUBBLE_FOAM_CAPACITY));
        m_params.birth_rate = bounded(requested.birth_rate, 1, .25, 2);
        m_params.size_variation = bounded(requested.size_variation, .75, 0, 1);
        m_params.growth_variation = bounded(requested.growth_variation, .6, 0, 1);
        m_params.interaction = bounded(requested.interaction, 1, .25, 2);
        m_params.damping = bounded(requested.damping, 1, .5, 2);
        m_params.buoyancy = bounded(requested.buoyancy, 1, 0, 2);
        m_params.linger = bounded(requested.linger, .5, 0, 1);
        m_seed = seed;
        if (!usable(size)) {
            return;
        }
        m_size = size;
        m_random = seed;
        m_foam.reset(seed,
            {.interaction = m_params.interaction,
                .damping = m_params.damping,
                .buoyancy = m_params.buoyancy},
            static_cast<std::size_t>(m_params.count));
        const double shortSide = std::min(size.x, size.y);
        const double width = size.x / shortSide;
        const double height = size.y / shortSide;
        // The inlet wanders through the window's middle on two slow periods.
        m_wander[0] = {.x = std::min(.12, width * .16), .y = std::min(.12, height * .16)};
        m_wander[1] = {
            .x = 2 * PI_VALUE * unit_draw(m_random), .y = 2 * PI_VALUE * unit_draw(m_random)};
        for (int i = 0; i < 2; ++i) {
            m_eddy_centre[i] = {.x = (unit_draw(m_random) - .5) * .6 * width,
                .y = (unit_draw(m_random) - .5) * .6 * height};
            m_eddy_spin[i] = (i == 0 ? 1 : -1) * (.1 + (.08 * unit_draw(m_random)));
        }
        m_inlet = {.x = m_wander[0].x * std::sin(m_wander[1].x),
            .y = m_wander[0].y * std::sin(m_wander[1].y)};
        for (std::size_t i = 0; i < m_plumes.size(); ++i) {
            // The first stream is the straw itself; the others surface around it.
            const double reach = i == 0 ? 0 : .08 + (.18 * unit_draw(m_random));
            const double angle = 2 * PI_VALUE * unit_draw(m_random);
            m_plumes[i].offset = {.x = reach * std::cos(angle), .y = reach * std::sin(angle)};
            const double direction = unit_draw(m_random) < .5 ? -1 : 1;
            m_plumes[i].spin = direction * (.5 + unit_draw(m_random));
        }
        m_birth_threshold = -std::log(1 - unit_draw(m_random));
        if (m_params.count == 0) {
            // No companions: the window bubble itself is the first film.
            m_exists = true;
            m_gas = .00045;
            m_corner = std::sqrt(m_gas / PI_VALUE);
            m_position = {.x = 0, .y = .025};
            m_pace = (TIMELINE_END - TIMELINE_START) / LAND;
        }
    }

    void BubbleFormation::advance(double progress, Vec2 size) {
        if (!usable(size) || !std::isfinite(progress)) {
            return;
        }
        if (!usable(m_size)) {
            begin(size, m_seed, m_params);
        }
        if (size.x != m_size.x || size.y != m_size.y) {
            // Preserve fractional fill and normalized positions on resize.
            const double oldShort = std::min(m_size.x, m_size.y);
            const double newShort = std::min(size.x, size.y);
            const double scaleX = (size.x / newShort) / (m_size.x / oldShort);
            const double scaleY = (size.y / newShort) / (m_size.y / oldShort);
            m_gas *= scaleX * scaleY;
            m_reservoir *= scaleX * scaleY;
            m_position = {.x = m_position.x * scaleX, .y = m_position.y * scaleY};
            m_velocity = {.x = m_velocity.x * scaleX, .y = m_velocity.y * scaleY};
            m_inlet = {.x = m_inlet.x * scaleX, .y = m_inlet.y * scaleY};
            m_foam.scale({.x = scaleX, .y = scaleY});
            m_size = size;
        }
        const int target = static_cast<int>(
            std::floor(std::clamp(progress, 0.0, 1.0) * BUBBLE_FORMATION_STEPS + 1e-9));
        while (m_ticks < target) {
            ++m_ticks;
            m_progress = m_ticks * TIME_STEP;
            step();
        }
    }

    void BubbleFormation::nucleate(double step, double progress, double width, double height) {
        // Air arrives in puffs through a few streams around the inlet; each surfaces as a tight
        // clump of bubbles, so the raft forms in groups rather than as an even scatter.
        double total = 0;
        for (auto &plume : m_plumes) {
            plume.clock -= step;
            if (plume.clock <= 0) {
                plume.target = unit_draw(m_random) < .35 ? 0 : .5 + unit_draw(m_random);
                plume.clock = .04 + (.1 * unit_draw(m_random));
            }
            plume.strength += (plume.target - plume.strength) * (1 - std::exp(-step / .02));
            // The streams wander with the liquid; a stream never moves far from the inlet.
            const double turn = plume.spin * step;
            plume.offset = {
                .x = (plume.offset.x * std::cos(turn)) - (plume.offset.y * std::sin(turn)),
                .y = (plume.offset.x * std::sin(turn)) + (plume.offset.y * std::cos(turn))};
            total += plume.strength;
        }
        const double rate = 1100 * m_params.birth_rate * smoothstep(0, .03, progress) *
                            (1 - smoothstep(.5, .8, progress)) * (m_exists ? .55 : 1) * total /
                            static_cast<double>(m_plumes.size());
        m_birth_hazard += rate * step;
        const double shortReach = std::sqrt(m_gas / PI_VALUE);
        // Keep one slot for the inlet film until it has been selected or created.
        std::size_t free_slots =
            !m_exists && m_fed < 0 && m_birth_hazard >= m_birth_threshold && total > 0
                ? m_foam.capacity() - m_foam.live_count()
                : 0;
        while (m_birth_hazard >= m_birth_threshold && total > 0) {
            m_birth_hazard -= m_birth_threshold;
            m_birth_threshold = -std::log(1 - unit_draw(m_random));
            const double radiusValue = std::clamp(
                .011 * std::exp((.15 + (.6 * m_params.size_variation)) * gaussian(m_random)),
                .004,
                .06);
            double pick = unit_draw(m_random) * total;
            std::size_t chosen = 0;
            while (chosen + 1 < m_plumes.size() && pick > m_plumes[chosen].strength) {
                pick -= m_plumes[chosen++].strength;
            }
            const Vec2 source = vec_add(m_inlet,
                Vec2{.x = m_plumes[chosen].offset.x * std::sqrt(width),
                    .y = m_plumes[chosen].offset.y * std::sqrt(height)});
            const double clump = .02 + (.03 * smoothstep(0, .45, progress));
            Vec2 point = vec_add(
                source, Vec2{.x = gaussian(m_random) * clump, .y = gaussian(m_random) * clump});
            // Air rising under the clump surfaces against a bubble already there.
            const int neighbourValue = unit_draw(m_random) < .7 ? m_foam.nearest(point, .04) : -1;
            if (neighbourValue >= 0) {
                const auto &neighbour = m_foam.formation_film(neighbourValue);
                const double angle = 2 * PI_VALUE * unit_draw(m_random);
                point = vec_add(neighbour.position,
                    vec_scale(Vec2{.x = std::cos(angle), .y = std::sin(angle)},
                        neighbour.radius + (radiusValue * .9)));
            }
            point.x = std::clamp(point.x, (-width * .5) + radiusValue, (width * .5) - radiusValue);
            point.y =
                std::clamp(point.y, (-height * .5) + radiusValue, (height * .5) - radiusValue);
            if (m_exists) {
                // Never inside the window bubble: air reaching it joins it.
                const Vec2 offsetValue = vec_subtract(point, m_position);
                const double distance = std::hypot(offsetValue.x, offsetValue.y);
                if (distance < shortReach + radiusValue) {
                    continue;
                }
            }
            // Wall thickness is the film's own (formation, drainage), not its size.
            const double thickness = 500 + (380 * unit_draw(m_random));
            const double life = (.22 + (.45 * unit_draw(m_random))) * (.7 + (.6 * m_params.linger));
            if (!m_exists && m_fed < 0 && free_slots <= 1) {
                continue;
            }
            const int slot = m_foam.spawn(point, {}, radiusValue, thickness, 0, life);
            if (slot < 0) {
                continue;
            }
            if (!m_exists && m_fed < 0) {
                --free_slots;
            }
            m_foam.formation_film(slot).surface_rate *=
                std::exp(1.4 * m_params.growth_variation * (unit_draw(m_random) - .5));
        }
    }

    void BubbleFormation::feed(double step, double progress) {
        if (progress < FEED) {
            return;
        }
        const auto valid = [&](int slot) {
            if (slot < 0) {
                return false;
            }
            const auto &film = m_foam.formation_film(slot);
            return film.live && film.burst == 0 && film.into == -1;
        };
        if (!valid(m_fed)) {
            if (m_fed >= 0 && m_foam.formation_film(m_fed).live) {
                m_foam.set_fed(m_fed, false);
            }
            m_fed = m_foam.nearest(m_inlet, .015);
            if (m_fed < 0) {
                m_fed = m_foam.spawn(m_inlet, {}, .03, 500 + (380 * unit_draw(m_random)), .3, 1);
            }
            if (m_fed < 0) {
                return;
            }
            m_foam.set_fed(m_fed, true);
        }
        // The air stream follows the bubble it fills; the stream's own wander still steers it.
        auto &film = m_foam.formation_film(m_fed);
        const double ramp = smoothstep(FEED, FEED + .1, progress);
        // A gentle stream: the bubble over the inlet grows mostly by swallowing the bubbles that
        // press on it, so its growth is seen to come from the mass around it.
        m_foam.inflate(m_fed, .004 * ramp * m_pump_rate / 1.625 * step);
        const Vec2 toInlet = vec_subtract(m_inlet, film.position);
        film.velocity = vec_add(film.velocity, vec_scale(toInlet, 4 * step));
    }

    void BubbleFormation::emerge(double progress) {
        const auto film = m_foam.take(m_fed);
        m_fed = -1;
        m_exists = true;
        m_emerged = progress;
        m_origin = film;
        m_gas = PI_VALUE * film.radius * film.radius;
        m_corner = film.radius;
        m_position = film.position;
        m_velocity = film.velocity;
        // Resume the inflation profile where a bubble of this size would be on its timeline, and
        // compress what remains of it into the time left. Its pump swells from the stream that
        // filled it, so neither the size nor the growth rate jumps.
        const double shortSide = std::min(m_size.x, m_size.y);
        const double capacity = m_size.x / shortSide * (m_size.y / shortSide);
        m_tau_start = std::clamp(TIMELINE_START + (m_gas / (capacity * 1.625)), TIMELINE_START, .4);
        m_pace = (TIMELINE_END - m_tau_start) / std::max(.1, LAND - progress);
        m_inlet_rate = .2 * m_pump_rate;
    }

    double BubbleFormation::inflate(
        double step, double progress, double width, double height, BubbleFoamBody *body) {
        const double capacity = width * height;
        // Air supply follows its tuned profile on the bubble's own timeline (tau), however late
        // the bubble formed. Contact dynamics and settling keep the transition's pace.
        const double air = step * m_pace;
        const double tau = m_tau_start + ((progress - m_emerged) * m_pace);
        // The new window bubble keeps the pace it grew at for a while, still among the
        // companions, before the full stream takes over.
        const double swell =
            m_origin.live ? .15 + (.85 * smoothstep(m_emerged, m_emerged + .16, progress)) : 1;
        const double pump = m_pump_rate * swell;
        // Confinement redirects the incoming air into the remaining free axis.
        // Ramp the supply and inlet together so the reservoir cannot starve
        // the faster morph. Free growth and the settling oscillator keep their pace.
        const double contactRadius = std::max(1e-12,
            std::min(
                (width * .5) - std::abs(m_position.x), (height * .5) - std::abs(m_position.y)));
        const double contactArea = PI_VALUE * contactRadius * contactRadius;
        const double contactSpeed = 1 + smoothstep(contactArea, contactArea * 1.2, m_gas);
        // The reserve pump only engages as a late deficit develops; it ensures
        // even extreme settings have enough air without prescribing the shape.
        const double recovery = 1.5 * smoothstep(.74, .85, tau);
        const double reserveRate = std::max(recovery,
            smoothstep(.48, .70, tau) * 1.8 * (capacity - m_gas) /
                (capacity * std::max(.06, .90 - tau)));
        m_reservoir += capacity * std::max(pump * contactSpeed, reserveRate) * air;
        const Shape before = shape(std::min(m_gas, capacity), width, height, m_position);
        // Reservoir pressure, compression and the companions' push all influence the inlet. The
        // late pressure regulator supplies a deficit, not a geometry interpolation, and allows
        // the native area to be reached before the deadline.
        const double pressure = m_reservoir / capacity;
        const double deficitRate =
            swell * (capacity - m_gas) / (capacity * std::max(.04, TIMELINE_END - tau));
        const double target = std::max({deficitRate,
            recovery,
            ((pump * contactSpeed) + (2 * pressure)) / (1 + (std::abs(m_core[0]) * 2))});
        m_inlet_rate += (target - m_inlet_rate) * (1 - std::exp(-air / .035));
        const double inlet = std::min(m_reservoir, capacity * air * std::max(0.0, m_inlet_rate));
        // Finite membrane relaxation prevents the square-root area relation
        // from snapping the last rounded corner flat in one integration step.
        // Air waits in the reservoir while surface tension resists that change.
        // Surface tension flattens the last rounded corner at the transition's own pace, however
        // compressed the air supply's timeline is.
        const double relaxedCorner =
            std::max(0.0, m_corner - (step * contactSpeed * (2 + (2 * pressure))));
        const double availableGas =
            std::max(m_gas, capacity - (CORNER_AREA * relaxedCorner * relaxedCorner));
        const double accepted = std::min(inlet, std::max(0.0, availableGas - m_gas));
        m_gas += accepted;
        m_reservoir -= accepted;
        m_core_velocity[0] += 80 * accepted / capacity;
        const Shape after = shape(m_gas,
            width,
            height,
            feasible(
                m_position, m_gas + (CORNER_AREA * relaxedCorner * relaxedCorner), width, height));
        body->centre = m_position;
        body->velocity = m_velocity;
        body->previous_half = {.x = before.x, .y = before.y};
        body->previous_corner = before.corner;
        body->half = {.x = after.x, .y = after.y};
        body->corner = after.corner;
        body->mass = std::max(.035, m_gas);
        body->room = std::max(0.0, availableGas - m_gas);
        return relaxedCorner;
    }

    void BubbleFormation::step() {
        const double shortSide = std::min(m_size.x, m_size.y);
        const double width = m_size.x / shortSide;
        const double height = m_size.y / shortSide;
        const double capacity = width * height;
        const double progress = m_progress;
        // Feed events change the pressure target, not positions. Both the pump
        // and inlet have inertia, so their changing flux remains continuous.
        m_feed_clock -= TIME_STEP * (m_exists ? m_pace : 1);
        if (m_feed_clock <= 0) {
            m_feed_target =
                1.625 + (.95 * m_params.growth_variation * ((2 * unit_draw(m_random)) - 1));
            m_feed_clock += .045 + (.09 * unit_draw(m_random));
        }
        m_pump_rate += (m_feed_target - m_pump_rate) *
                       (1 - std::exp(-TIME_STEP * (m_exists ? m_pace : 1) / .045));

        const Vec2 wander{
            .x = m_wander[0].x * std::sin((2 * PI_VALUE * .6 * progress) + m_wander[1].x),
            .y = m_wander[0].y * std::sin((2 * PI_VALUE * .45 * progress) + m_wander[1].y)};
        if (m_exists) {
            m_inlet = m_position;
        } else if (m_fed >= 0 && m_foam.formation_film(m_fed).live) {
            m_inlet = m_foam.formation_film(m_fed).position;
        } else {
            m_inlet = vec_add(
                m_inlet, vec_scale(vec_subtract(wander, m_inlet), 1 - std::exp(-6 * TIME_STEP)));
        }
        if (!m_exists && m_fed >= 0) {
            // The stream keeps wandering under the bubble it fills.
            auto &film = m_foam.formation_film(m_fed);
            film.velocity = vec_add(
                film.velocity, vec_scale(vec_subtract(wander, film.position), 3 * TIME_STEP));
        }

        // The liquid: outflow from where air enters, two slowly turning eddies, calming late.
        BubbleFoamFlow flow;
        flow.source = m_inlet;
        flow.outflow = .012 * std::sqrt(m_params.birth_rate) * (1 - smoothstep(.55, .9, progress));
        flow.confine = {.x = width * .5, .y = height * .5};
        const double calm = 1 - smoothstep(.7, 1, progress);
        for (int i = 0; i < 2; ++i) {
            const double turn = 2 * PI_VALUE * .25 * progress * (i == 0 ? 1 : -1);
            const Vec2 eddyCentre = m_eddy_centre[i];
            flow.eddies[static_cast<std::size_t>(i)] = {
                .centre = {.x = (eddyCentre.x * std::cos(turn)) - (eddyCentre.y * std::sin(turn)),
                    .y = (eddyCentre.x * std::sin(turn)) + (eddyCentre.y * std::cos(turn))},
                .circulation = m_eddy_spin[i] * calm,
                .core = .18};
        }

        if (m_params.count > 0) {
            nucleate(TIME_STEP, progress, width, height);
        }
        if (!m_exists && m_params.count > 0) {
            feed(TIME_STEP, progress);
            if (m_fed >= 0) {
                const double radiusValue = m_foam.formation_film(m_fed).radius;
                if ((radiusValue >= .1 && progress >= .55) || progress >= LATEST_EMERGENCE) {
                    emerge(progress);
                }
            } else if (progress >= LATEST_EMERGENCE) {
                // Nothing to grow from (a tiny budget): air surfaces as a new bubble.
                m_fed = m_foam.spawn(m_inlet, {}, .03, 450, .5, 1);
                if (m_fed >= 0) {
                    emerge(progress);
                }
            }
        }
        if (!m_expired && progress >= .72 + (.12 * m_params.linger)) {
            // Drainage catches up with every remaining companion before the transition ends.
            m_foam.expire(.975 - progress);
            m_expired = true;
        }

        if (!m_exists) {
            m_foam.step(TIME_STEP, flow, nullptr);
            return;
        }
        BubbleFoamBody body;
        const double relaxedCorner = inflate(TIME_STEP, progress, width, height, &body);
        m_foam.step(TIME_STEP, flow, &body);
        // The companions' push and merged air feed back into the window bubble.
        m_velocity = body.velocity;
        const double merged = std::min(body.absorbed, body.room);
        m_gas += merged;
        m_core_velocity[0] += body.stir;
        m_core_velocity[1] += merged / capacity * 12;
        m_wave_velocity[0] += body.quadrupole.x;
        m_wave_velocity[1] += body.quadrupole.y;
        // Wall pressure is a restoring force as soon as the unconstrained
        // circle reaches a wall. Only geometrically impossible excess needs
        // projection; before that the capsule deforms at its actual centre.
        const double freeRadius = std::sqrt(m_gas / PI_VALUE);
        const double wallX = std::max(0.0, freeRadius + std::abs(m_position.x) - (width * .5));
        const double wallY = std::max(0.0, freeRadius + std::abs(m_position.y) - (height * .5));
        // Opposing walls cancel as the centre reaches equilibrium. A sign-only
        // restoring force would chatter across zero once both sides are pressed.
        m_velocity.x += 22 * TIME_STEP *
                        (std::max(0.0, freeRadius - m_position.x - (width * .5)) -
                            std::max(0.0, freeRadius + m_position.x - (width * .5)));
        m_velocity.y += 22 * TIME_STEP *
                        (std::max(0.0, freeRadius - m_position.y - (height * .5)) -
                            std::max(0.0, freeRadius + m_position.y - (height * .5)));
        const double wallPressure = wallX + wallY;
        m_core_velocity[0] += (wallPressure - m_wall_pressure) * 3;
        m_wall_pressure = wallPressure;
        m_position = vec_add(m_position, vec_scale(m_velocity, TIME_STEP));
        m_velocity = vec_scale(m_velocity, std::exp(-2.2 * m_params.damping * TIME_STEP));
        const Vec2 before = m_position;
        m_position = feasible(
            m_position, m_gas + (CORNER_AREA * relaxedCorner * relaxedCorner), width, height);
        m_corner = shape(m_gas, width, height, m_position).corner;
        const Vec2 correction = vec_subtract(m_position, before);
        if (correction.x != 0) {
            m_velocity.x = correction.x / TIME_STEP * .15;
        }
        if (correction.y != 0) {
            m_velocity.y = correction.y / TIME_STEP * .15;
        }
        const double impact = std::hypot(correction.x, correction.y);
        m_core_velocity[0] += impact * 20;
        m_core_velocity[1] += impact * 12;
        m_wave_velocity[0] += (correction.x - correction.y) * 6;
        for (int i = 0; i < 2; ++i) {
            const double frequency = i == 0 ? 26 : 44;
            m_core_velocity[i] +=
                ((-frequency * frequency * m_core[i]) - (11.2 * m_core_velocity[i])) * TIME_STEP;
            m_core[i] += m_core_velocity[i] * TIME_STEP;
            m_wave_velocity[i] +=
                ((-26 * 26 * m_wave[i]) - (11.2 * m_wave_velocity[i])) * TIME_STEP;
            m_wave[i] += m_wave_velocity[i] * TIME_STEP;
        }
        m_landed = m_gas >= capacity;
    }

    bool BubbleFormation::landed() const {
        return m_landed;
    }

    void BubbleFormation::write_frame(BubbleFrame &frame) const {
        if (!usable(frame.size) || !usable(m_size)) {
            return;
        }
        const double scale = std::min(frame.size.x, frame.size.y);
        const double width = frame.size.x / scale;
        const double height = frame.size.y / scale;
        const double capacity = width * height;
        const double oldShort = std::min(m_size.x, m_size.y);
        const double scaleX = width / (m_size.x / oldShort);
        const double scaleY = height / (m_size.y / oldShort);
        frame.formation_count = m_foam.write(std::span(frame.formation).first(BUBBLE_FOAM_CAPACITY),
            scale,
            {.x = scaleX, .y = scaleY},
            m_progress * 2);
        auto &window = frame.window;
        window = {};
        if (!m_exists) {
            window.content = 0;
            window.motion.carry = {
                .x = m_inlet.x * scaleX * scale, .y = m_inlet.y * scaleY * scale};
            return;
        }
        const double projectedGas = m_gas * scaleX * scaleY;
        const Vec2 centreValue = feasible({.x = m_position.x * scaleX, .y = m_position.y * scaleY},
            std::min(projectedGas, capacity),
            width,
            height);
        const Shape primary = shape(std::min(projectedGas, capacity), width, height, centreValue);
        const double fill = std::clamp(projectedGas / capacity, 0.0, 1.0);
        const double residual = 1 - smoothstep(.92, 1, m_progress);
        window.half_size = {.x = primary.x * scale, .y = primary.y * scale};
        window.corner = primary.corner * scale;
        window.motion.carry = vec_scale(centreValue, scale);
        window.depth = scale * std::min(primary.x, primary.y) * (1 - fill);
        window.core = {.x = m_core[0] * scale * residual, .y = m_core[1] * scale * residual};
        window.motion.wave_cos[0] = m_wave[0] * scale * residual;
        window.motion.wave_sin[0] = m_wave[1] * scale * residual;
        window.content = smoothstep(.02, .95, fill);
        window.film = 1 - smoothstep(.8, 1, m_progress);
        // The membrane takes over from the film it grew from; both show the same bubble.
        const double takeover = m_params.count > 0
                                    ? smoothstep(m_emerged, m_emerged + .1, m_progress)
                                    : smoothstep(0, .09, m_progress);
        window.visibility = takeover;
        const double settled = 720 - (270 * fill);
        window.thickness =
            m_origin.live
                ? m_origin.thickness + ((settled - m_origin.thickness) * smoothstep(0, .35, fill))
                : settled;
        window.flow = m_progress * 2;
        window.time = m_progress;
        if (m_origin.live && takeover < 1) {
            for (std::size_t i = frame.formation_count; i < BUBBLE_FOAM_CAPACITY; ++i) {
                frame.formation[i].visibility = 0;
            }
            auto &companion = frame.formation[BUBBLE_FOAM_CAPACITY];
            companion = {};
            companion.centre = companion.anchor = window.motion.carry;
            companion.radius = std::sqrt(std::min(projectedGas, capacity) / PI_VALUE) * scale;
            companion.growth = 1;
            companion.thickness = m_origin.thickness;
            companion.seed = m_origin.seed;
            companion.flow = (m_progress * 2) + m_origin.phase + m_origin.flow;
            companion.visibility = 1 - takeover;
            frame.formation_count = BUBBLE_FORMATION_CAPACITY;
        }
    }
}  // namespace hyprimate
