#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

#include "BurnGroundPrivate.hpp"

using namespace hyprimate;
using namespace burn_ground_detail;
namespace {
    constexpr std::size_t COVERAGE_SIDE = 4, COVERAGE_BITS = COVERAGE_SIDE * COVERAGE_SIDE;
    constexpr std::array SIDES{Edge::Left, Edge::Right, Edge::Top, Edge::Bottom};
    struct EdgeSweep {
        bool vertical, low_side;
        double from, to, low_from, low_to, high_from, high_to;

        [[nodiscard]] bool recedes() const noexcept {
            return low_side ? to > from : to < from;
        }
        [[nodiscard]] Vec2 point(double normal, double tangent) const noexcept {
            return vertical ? Vec2{normal, tangent} : Vec2{tangent, normal};
        }
        [[nodiscard]] Vec2 anchor(
            double edge, double low, double high, double fraction, double gap) const noexcept {
            return point(edge + (low_side ? -gap : gap), std::lerp(low, high, fraction));
        }
        // Fraction of the window's travel at which its moving edge reaches `normal`.
        [[nodiscard]] double crossing(double normal) const noexcept {
            const double travel = to - from;
            return travel == 0 ? 1. : std::clamp((normal - from) / travel, 0., 1.);
        }
        [[nodiscard]] Vec2 source(double start, double end, double tangent) const noexcept {
            // The projected tangent interval intersects the strip. Clip its time
            // span to the two linear edge endpoints to find a point inside it.
            const auto clip = [&](double begin, double finish) {
                if (finish > begin) end = std::min(end, -begin / (finish - begin));
                if (finish < begin) start = std::max(start, -begin / (finish - begin));
            };
            clip(low_from - tangent, low_to - tangent);
            clip(tangent - high_from, tangent - high_to);
            return point(std::lerp(from, to, (start + end) * .5), tangent);
        }
    };
    EdgeSweep edge_sweep(Box from, Box to, Edge side) noexcept {
        const bool vertical = side == Edge::Left || side == Edge::Right;
        const bool low = side == Edge::Left || side == Edge::Top;
        if (vertical) {
            return {true,
                low,
                low ? from.x : from.x + from.w,
                low ? to.x : to.x + to.w,
                from.y,
                to.y,
                from.y + from.h,
                to.y + to.h};
        }
        return {false,
            low,
            low ? from.y : from.y + from.h,
            low ? to.y : to.y + to.h,
            from.x,
            to.x,
            from.x + from.w,
            to.x + to.w};
    }
    // The covered window rectangle at fraction t of the sample's travel.
    Box window_at(Box from, Box to, double t) noexcept {
        return {std::lerp(from.x, to.x, t),
            std::lerp(from.y, to.y, t),
            std::lerp(from.w, to.w, t),
            std::lerp(from.h, to.h, t)};
    }
    double separation_squared(Vec2 a, Vec2 b) noexcept {
        const double xValue = a.x - b.x, yValue = a.y - b.y;
        return xValue * xValue + yValue * yValue;
    }
}  // namespace

float CBurnGround::Cell::movement_damage() const noexcept {
    const auto &movement = m_movement;
    return scorch_damage(movement.severity, movement.age, movement.lifetime, movement.healing);
}
float CBurnGround::Cell::movement_heat() const noexcept {
    const auto &movement = m_movement;
    return movement.severity > 0
               ? movement.severity * static_cast<float>(std::exp(-movement.age * 6.5))
               : 0;
}
float CBurnGround::Cell::kindle(
    std::uint16_t bit, std::size_t index, float stay, float recover) noexcept {
    const bool previouslyBurned = (m_coverage & bit) != 0;
    auto &movement = m_movement;
    if (movement.age > 0) {
        if (previouslyBurned && movement.age <= movement.lifetime) return 0;
        const float visible = movement_damage();
        const float recovered = movement.severity > 0 ? 1 - visible / movement.severity : 0;
        // Keep the still-visible char and the available regrown fraction
        // separate. Each touched tile can consume its share only once.
        constexpr float minRegrowth = .04F;
        if (previouslyBurned && recovered < minRegrowth) return 0;
        m_regrown = recovered >= minRegrowth ? m_coverage : 0;
        movement.regrowth = recovered;
        movement.severity = visible;
    } else if (previouslyBurned && (m_regrown & bit) == 0) {
        return 0;
    }

    const auto covered = std::popcount(m_coverage);
    std::uint64_t hash = (index + 1) * 0x9E3779B97F4A7C15ULL;
    const double tone = .86 + .12 * unit_draw(hash);
    const auto capacity = [tone](int count) {
        const double fill = static_cast<double>(count) / COVERAGE_BITS;
        return tone * fill * (1.35 - .35 * fill);
    };
    const double previousCapacity = capacity(covered);
    const float material = previouslyBurned ? movement.regrowth : 1.F;
    const double limit = previouslyBurned ? previousCapacity : capacity(covered + 1);
    const double gain = previouslyBurned ? limit * material / covered : limit - previousCapacity;
    if (previouslyBurned) {
        m_regrown &= static_cast<std::uint16_t>(~bit);
    } else {
        m_coverage |= bit;
    }
    const double visible = movement.severity;
    movement.severity = static_cast<float>(std::min(limit, visible + gain));
    movement.age = 0;
    movement.lifetime = stay;
    movement.healing = recover;
    return material;
}
void CBurnGround::stamp_movement(Area &area,
    std::uint64_t seed,
    animation::WindowId window,
    const BurnParams &params,
    const animation::Motion &motion) {
    const auto &from = motion.from_capture;
    const auto &to = motion.capture;
    // Keep the tether across fast samples while the client still overlaps
    // its previous placement. A disjoint jump must not transport old flakes.
    const bool contiguous = from.x < to.x + to.w && to.x < from.x + from.w &&
                            from.y < to.y + to.h && to.y < from.y + from.h;
    const auto ownerValue = window ? window : seed;
    const bool windowOwned = window != 0;
    for (std::size_t index = 0; index < area.particle_count; ++index) {
        auto &particle = area.particles[index];
        if (particle.owner != ownerValue || particle.window_owned != windowOwned ||
            particle.age >= particle.held_until)
            continue;
        const auto edge = edge_sweep(from, to, particle.edge);
        const auto anchor = edge.anchor(
            edge.to, edge.low_to, edge.high_to, particle.edge_fraction, particle.edge_gap);
        const auto previousAnchor = edge.anchor(
            edge.from, edge.low_from, edge.high_from, particle.edge_fraction, particle.edge_gap);
        if (!contiguous || !edge.recedes() ||
            separation_squared(previousAnchor, particle.position) > 1 ||
            !inside(anchor, area.screen)) {
            particle.held_until = particle.age;
        } else {
            particle.position = anchor;
            if (!inside(anchor, particle.clip)) particle.clip = from;
        }
    }

    using Kind = Particle::Kind;
    struct Emission {
        Kind kind;
        double rate;
        unsigned budget;
    };
    std::array emission{
        Emission{Kind::Paper, .11 * std::clamp(params.fragment_density, 0., 2.), 24},
        Emission{Kind::Smoke, .055 * std::clamp(params.smoke_density, 0., 2.), 4},
        Emission{Kind::Ember, .063 * std::clamp(params.ember_density, 0., 2.), 6},
    };
    const double heading = params.wind_direction * std::numbers::pi / 180.;
    const double strength = std::max(0., params.wind_strength);
    const Vec2 wind{std::cos(heading) * strength, std::sin(heading) * strength};
    const double gravity = std::max(0., params.gravity_strength);
    const float lifetimeValue = duration_as_float(params.scorch_lifetime, 0.F, 0.F);
    const float healing = duration_as_float(params.healing_duration, .001F, .001F);
    const GridAxis xValue{
        area.screen.x, area.screen.w / (WIDTH * COVERAGE_SIDE), WIDTH * COVERAGE_SIDE};
    const GridAxis yValue{
        area.screen.y, area.screen.h / (HEIGHT * COVERAGE_SIDE), HEIGHT * COVERAGE_SIDE};
    const auto draw = [&] { return unit_draw(m_rng); };

    // Advancing edges heat the client rim only. Receding edges expose wallpaper.
    for (const auto side : SIDES) {
        const auto edge = edge_sweep(from, to, side);
        if (!edge.recedes()) continue;
        // A receding edge sweeps just the wallpaper it reveals. At a given
        // normal coordinate, its tangent interval is the actual interpolated edge,
        // not the future client box or the entire sweep's bounding rectangle.
        const auto &normal = edge.vertical ? xValue : yValue;
        const auto &tangent = edge.vertical ? yValue : xValue;
        const double start = std::min(edge.from, edge.to), end = std::max(edge.from, edge.to);
        const double travel = edge.to - edge.from;
        const auto [first, last] = normal.crossed(start, end);
        const Vec2 outward = edge.point(edge.low_side ? -1 : 1, 0);
        Vec2 carried;
        if (motion.sample_seconds > 0 && std::isfinite(motion.sample_seconds)) {
            const Vec2 dragged = edge.point(
                travel, ((edge.low_to - edge.low_from) + (edge.high_to - edge.high_from)) * .5);
            // Inherit signed edge speed, smoothly capped independently of
            // wind and the fragment's outward peel impulse.
            const double scale =
                22. / (std::hypot(dragged.x, dragged.y) + 180. * motion.sample_seconds);
            carried = {dragged.x * scale, dragged.y * scale};
        }
        // A short-lived contact glow travels with the receding edge even
        // across spent paper. It never restarts healing or emits debris.
        const double sample = std::max(0., motion.sample_seconds);
        const float contactValue =
            float(std::min(1., std::abs(travel) / std::max(1., 650. * sample)));
        // Near-edge sources get first use of the bounded particle budget.
        for (std::size_t layer = first; layer < last; ++layer) {
            const auto n = edge.low_side ? last - 1 - (layer - first) : layer;
            const double clippedLow = std::max(start, normal.boundary(n));
            const double clippedHigh = std::min(end, normal.boundary(n + 1));
            if (!(clippedLow < clippedHigh)) continue;
            const double t0 = ((edge.low_side ? clippedLow : clippedHigh) - edge.from) / travel;
            const double t1 = ((edge.low_side ? clippedHigh : clippedLow) - edge.from) / travel;
            // Age from the interpolated crossing time, not a fixed pixel
            // radius per frame: fast swipes must not leave isolated stripes.
            const float glow =
                std::max(0.F, contactValue - float((1. - t1) * sample / Cell::CONTACT_SECONDS));
            // Between overlapping samples only the previous body can be
            // uncovered. Do not light the triangle outside both placements
            // at a diagonal corner. Disjoint swipes need the full sweep.
            double low = std::min(std::lerp(edge.low_from, edge.low_to, t0),
                std::lerp(edge.low_from, edge.low_to, t1));
            double high = std::max(std::lerp(edge.high_from, edge.high_to, t0),
                std::lerp(edge.high_from, edge.high_to, t1));
            if (contiguous) {
                low = std::max(low, edge.low_from);
                high = std::min(high, edge.high_from);
            }
            const auto [begin, endTangent] = tangent.crossed(low, high);
            for (std::size_t t = begin; t < endTangent; ++t) {
                const double tanLow = std::max(low, tangent.boundary(t));
                const double tanHigh = std::min(high, tangent.boundary(t + 1));
                if (!(tanLow < tanHigh)) continue;
                const auto column = edge.vertical ? n : t;
                const auto row = edge.vertical ? t : n;
                const auto indexValue = (row / COVERAGE_SIDE) * WIDTH + column / COVERAGE_SIDE;
                const auto bit = static_cast<std::uint16_t>(
                    1U << ((row % COVERAGE_SIDE) * COVERAGE_SIDE + column % COVERAGE_SIDE));
                auto &cell = area.cells[indexValue];
                const float material = cell.kindle(bit, indexValue, lifetimeValue, healing);
                cell.m_movement.contact = std::max(cell.m_movement.contact, glow);
                if (material > 0 && (column / COVERAGE_SIDE < area.cell_left ||
                                        column / COVERAGE_SIDE >= area.cell_right ||
                                        row / COVERAGE_SIDE < area.cell_top ||
                                        row / COVERAGE_SIDE >= area.cell_bottom))
                    area.include_cell(column / COVERAGE_SIDE, row / COVERAGE_SIDE);

                // A zero step.elapsed acquisition still deposits and sheds
                // debris; only fresh or regenerated material may emit.
                if (!(material > 0) || area.particle_count == MAX_PARTICLES) continue;
                for (auto &candidate : emission) {
                    if (candidate.budget == 0 || !(candidate.rate > 0) ||
                        draw() >= candidate.rate * material / COVERAGE_BITS)
                        continue;
                    --candidate.budget;
                    const Vec2 sourceValue =
                        edge.source(t0, t1, std::lerp(tanLow, tanHigh, draw()));
                    const double sourceNormal = edge.vertical ? sourceValue.x : sourceValue.y;
                    const bool paper = candidate.kind == Kind::Paper;
                    const bool smoke = candidate.kind == Kind::Smoke;
                    const double sizeSample = draw();
                    const double sizeValue = paper   ? 6 + 22 * sizeSample * sizeSample
                                             : smoke ? 7 + 12 * sizeSample
                                                     : .8 + 1.8 * sizeSample;
                    const double peel =
                        paper ? 58 + draw() * 74 : (smoke ? 5 + draw() * 14 : 14 + draw() * 38);
                    const double lift =
                        paper ? 108 + draw() * 120 : (smoke ? 20 + draw() * 23 : 26 + draw() * 41);
                    const double windFactor = paper ? .18 : smoke ? .42 : .32;
                    const double dragValue = paper   ? .75 + (28 - sizeValue) * .037
                                             : smoke ? 2.6 - (sizeValue - 7) * .08
                                                     : 1.4 + (2.6 - sizeValue) * .24;
                    auto &p = area.particles[area.particle_count++];
                    p = {.owner = ownerValue,
                        .kind = candidate.kind,
                        .window_owned = windowOwned,
                        .position = sourceValue,
                        .source = sourceValue,
                        .lifetime = paper   ? .70 + draw() * .47
                                    : smoke ? .55 + draw() * .65
                                            : .35 + draw() * .65,
                        .size = sizeValue,
                        .angle = draw() * 2 * std::numbers::pi,
                        .fold = paper ? std::sin(1.24) : 1,
                        .char_depth =
                            paper ? .30 + draw() * .48 + .16 * cell.m_movement.severity : 0,
                        .shape = draw(),
                        .velocity = {carried.x + outward.x * peel + wind.x * windFactor +
                                         (draw() - .5) * 18,
                            carried.y + outward.y * peel + wind.y * windFactor - lift},
                        .terminal = {wind.x * windFactor,
                            wind.y * windFactor +
                                (paper      ? gravity * (.24 + .21 * draw()) / dragValue
                                    : smoke ? -16 - gravity * .025 / dragValue
                                            : -12 - gravity * .055 / dragValue)},
                        .flutter = (4 + strength * .045) * (.5 + draw()),
                        .drag = dragValue,
                        .spin =
                            [&] {
                                const double direction = draw() < .5 ? -1 : 1;
                                return direction * (1.5 + draw() * 5);
                            }(),
                        .edge = side,
                        .clip =
                            contiguous ? from : window_at(from, to, edge.crossing(sourceNormal))};
                    const double sourceTangent = edge.vertical ? sourceValue.y : sourceValue.x;
                    if (paper && std::abs(sourceNormal - edge.to) < 14 &&
                        sourceTangent >= edge.low_to && sourceTangent <= edge.high_to &&
                        draw() < .52) {
                        p.edge_fraction =
                            (sourceTangent - edge.low_to) / (edge.high_to - edge.low_to);
                        p.edge_gap = std::min(sizeValue * .42, std::abs(sourceNormal - edge.to));
                        const Vec2 anchor = edge.anchor(
                            edge.to, edge.low_to, edge.high_to, p.edge_fraction, p.edge_gap);
                        if (inside(anchor, area.screen)) {
                            p.position = anchor;
                            p.held_until = .045 + draw() * .085;
                        }
                    }
                    if (area.particle_count == MAX_PARTICLES) break;
                }
            }
        }
    }
}
