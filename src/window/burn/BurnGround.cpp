#include <algorithm>
#include <chrono>
#include <cmath>
#include <numbers>

#include "BurnGroundPrivate.hpp"

using namespace hyprimate;
using namespace burn_ground_detail;
namespace {
    bool overlaps(Box left, Box right) noexcept {
        return left.x < right.x + right.w && left.x + left.w > right.x &&
               left.y < right.y + right.h && left.y + left.h > right.y;
    }
    Box sweep_bounds(const animation::Motion &motion) noexcept {
        const auto &from = motion.from_capture;
        const auto &to = motion.capture;
        const double xValue = std::min(from.x, to.x), yValue = std::min(from.y, to.y);
        return {xValue,
            yValue,
            std::max(from.x + from.w, to.x + to.w) - xValue,
            std::max(from.y + from.h, to.y + to.h) - yValue};
    }
    bool same(Box left, Box right) noexcept {
        return left.x == right.x && left.y == right.y && left.w == right.w && left.h == right.h;
    }
}  // namespace

float CBurnGround::Cell::damage() const noexcept {
    return scorch_damage(severity, age, lifetime, healing);
}
float CBurnGround::Cell::heat() const noexcept {
    return severity > 0 ? severity * static_cast<float>(std::exp(-age * 5.5)) : 0;
}
Vec2 CBurnGround::Area::position(std::size_t x, std::size_t y) const noexcept {
    return {screen.x + (static_cast<double>(x) + .5) * screen.w / WIDTH,
        screen.y + (static_cast<double>(y) + .5) * screen.h / HEIGHT};
}
bool CBurnGround::Area::active() const noexcept {
    // Both builds maintain the same dirty bounds at every scorch/movement
    // write, so the bounds rectangle is authoritative for cell activity.
    if (erase_pending || particle_count != 0 || opening_count != 0) return true;
    for (std::size_t y = cell_top; y < cell_bottom; ++y)
        for (std::size_t x = cell_left; x < cell_right; ++x)
            if (cells[y * WIDTH + x].active()) return true;
    return false;
}
CBurnGround::Area *CBurnGround::area_for(const animation::Step &step) {
    const auto workspaceValue = step.pinned ? 0 : step.workspace;
    for (auto &area : m_areas) {
        if (area && area->monitor == step.monitor && area->workspace == workspaceValue) {
            return &*area;
        }
    }
    auto slot =
        std::find_if(m_areas.begin(), m_areas.end(), [](const auto &area) { return !area; });
    if (slot == m_areas.end()) {
        // Never evict live damage: its old monitor must receive the final erase frame.
        slot = std::find_if(
            m_areas.begin(), m_areas.end(), [](const auto &area) { return !area->active(); });
    }
    if (slot == m_areas.end()) {
        return nullptr;
    }
    if (!*slot) {
#if defined(__wasm32__)
        slot->emplace();
#else
        *slot = std::make_unique<Area>();
#endif
    }
    // Reusable slots are already inactive: no cells, particles or openings remain.
    (*slot)->clear_cell_bounds();
    (*slot)->clock_started = false;
    (*slot)->monitor = step.monitor;
    (*slot)->workspace = workspaceValue;
    (*slot)->screen = step.screen;
    for (const auto &screen : m_screens) {
        if (screen.monitor == step.monitor) {
            (*slot)->last = screen.now;
            (*slot)->clock_started = true;
            break;
        }
    }
    return &**slot;
}
CBurnGround::Owner &CBurnGround::closing_owner(std::uint64_t seed) noexcept {
    const auto found = std::find_if(
        m_owners.begin(), m_owners.end(), [seed](const Owner &item) { return item.seed == seed; });
    if (found != m_owners.end() && seed) return *found;
    auto &fresh = m_owners[m_next_owner++ % m_owners.size()];
    fresh = {seed, 1};
    return fresh;
}
void CBurnGround::stamp_routed(
    const BurnFront &front, const BurnParams &params, const animation::Step &step, bool opening) {
    auto *owner = front.closing ? &closing_owner(front.seed) : nullptr;
    stamp_area(front, params, step, opening, owner ? owner->progress : 0);
    if (owner) owner->progress = std::clamp(front.progress, 0.0, 1.0);
}
void CBurnGround::release_routed(std::uint64_t seed, animation::WindowId window) noexcept {
    cancel_owner(seed, window);
}
bool CBurnGround::initialize_stream(std::uint64_t seed) noexcept {
    if (!seed || std::ranges::any_of(m_areas, [](const auto &area) { return bool(area); }))
        return false;
    m_rng = seed;
    return true;
}
void CBurnGround::stamp(
    const BurnFront &front, const BurnParams &params, const animation::Step &step, bool opening) {
    if (step.monitor == 0 || !is_usable(step.screen) || !is_usable(front.capture) ||
        !std::isfinite(front.progress) || !std::isfinite(step.elapsed)) {
        return;
    }
    if (!step.workspace_visible || step.workspace_moving || step.stalled) {
        cancel_owner(front.seed, step.window);
        return;
    }
    const auto source = std::find_if(m_screens.begin(),
        m_screens.end(),
        [&](const ScreenFacts &item) { return item.monitor == step.monitor; });
    if (!step.pinned && source != m_screens.end() && source->workspace != step.workspace &&
        source->special_workspace != step.workspace) {
        cancel_owner(front.seed, step.window);
        return;
    }
    // Only the closing front consumes progress intervals. Movement-only
    // acquisitions must not recycle the closing owners' history slots.
    auto *owner = front.closing ? &closing_owner(front.seed) : nullptr;
    const double previous = owner ? owner->progress : 0;
    stamp_area(front, params, step, opening, previous);
    for (const auto &screen : m_screens) {
        if (!screen.enabled || screen.monitor == 0 || screen.monitor == step.monitor) {
            continue;
        }
        const bool special = source != m_screens.end() && source->special_workspace != 0 &&
                             source->special_workspace == step.workspace;
        if (special && screen.special_workspace != step.workspace) {
            continue;
        }
        auto target = step;
        target.monitor = screen.monitor;
        target.screen = screen.screen;
        target.workspace = special ? screen.special_workspace : screen.workspace;
        stamp_area(front, params, target, opening, previous);
    }
    if (owner) owner->progress = std::clamp(front.progress, 0.0, 1.0);
}
void CBurnGround::stamp_area(const BurnFront &front,
    const BurnParams &params,
    const animation::Step &step,
    bool opening,
    double previous) {
    const bool moved =
        !step.dying && step.movement_enabled && step.motion && !step.motion->workspace_shifted &&
        (step.motion->translated || step.motion->resized) && is_usable(step.motion->from_capture) &&
        is_usable(step.motion->capture) && overlaps(sweep_bounds(*step.motion), step.screen);
    const bool frontHere = (opening || front.closing) && overlaps(front.capture, step.screen);
    if (!is_usable(step.screen) || (!frontHere && !moved)) return;
    auto *target = area_for(step);
    if (!target) return;
    auto &area = *target;
    if (!same(area.screen, step.screen)) {
        area.cells.fill({});
        area.clear_cell_bounds();
        area.particle_count = 0;
        area.erase_pending = true;
        area.screen = step.screen;
    }
    const double progressValue = std::clamp(front.progress, 0.0, 1.0);
    const double previousValue = previous;
    const auto openingsEnd =
        area.openings.begin() + static_cast<std::ptrdiff_t>(area.opening_count);
    auto opening_it = std::find_if(area.openings.begin(), openingsEnd, [&](const Opening &item) {
        return item.front.seed == front.seed;
    });
    if (frontHere && opening && !front.closing && progressValue > 0 && progressValue < 1) {
        if (opening_it == openingsEnd && area.opening_count < area.openings.size()) {
            opening_it = area.openings.begin() + static_cast<std::ptrdiff_t>(area.opening_count++);
        }
        if (opening_it != area.openings.end()) {
            *opening_it = {.front = front,
                .width = params.front_width,
                .variation = params.variation,
                .untouched = 0};
        }
    } else if (opening_it != openingsEnd) {
        *opening_it = area.openings[--area.opening_count];
    }
    if (frontHere && front.closing && progressValue < previousValue) {
        const GridAxis xValue{area.screen.x, area.screen.w / WIDTH, WIDTH};
        const GridAxis yValue{area.screen.y, area.screen.h / HEIGHT, HEIGHT};
        const auto [LEFT, RIGHT] =
            xValue.crossed(front.capture.x, front.capture.x + front.capture.w);
        const auto [TOP, BOTTOM] =
            yValue.crossed(front.capture.y, front.capture.y + front.capture.h);
        const double frontWidth = std::clamp(params.front_width, .001, .2);
        for (std::size_t row = TOP; row < BOTTOM; ++row) {
            for (std::size_t column = LEFT; column < RIGHT; ++column) {
                const auto point = area.position(column, row);
                if (!inside(point, front.capture)) continue;
                const double arrival =
                    burn_arrival({(point.x - front.capture.x) / front.capture.w,
                                     (point.y - front.capture.y) / front.capture.h},
                        front.seed,
                        params.variation);
                if (!(arrival >= progressValue - frontWidth &&
                        arrival <= previousValue + frontWidth))
                    continue;
                const auto index = row * WIDTH + column;
                auto &cell = area.cells[index];
                std::uint64_t hash = front.seed ^ index * 0x9E3779B97F4A7C15ULL;
                const float severityValue = static_cast<float>(.89 * (.84 + .16 * unit_draw(hash)));
                cell.severity = std::max(cell.damage(), severityValue);
                cell.age = 0;
                cell.lifetime = duration_as_float(params.scorch_lifetime, 0.F, 0.F);
                cell.healing = duration_as_float(params.healing_duration, .001F, .001F);
                area.include_cell(column, row);
            }
        }
    }
    if (moved) stamp_movement(area, front.seed, step.window, params, *step.motion);
}
void CBurnGround::tick(const ScreenFacts &screen) {
    auto known = std::find_if(m_screens.begin(), m_screens.end(), [&](const ScreenFacts &item) {
        return item.monitor == screen.monitor;
    });
    if (known == m_screens.end()) {
        known = std::find_if(m_screens.begin(), m_screens.end(), [](const ScreenFacts &item) {
            return item.monitor == 0;
        });
    }
    if (known != m_screens.end()) {
        *known = screen;
    }
    for (auto &area : m_areas) {
        if (!area || area->monitor != screen.monitor) {
            continue;
        }
        if (!screen.enabled || !same(area->screen, screen.screen)) {
            area->cells.fill({});
            area->clear_cell_bounds();
            area->particle_count = 0;
            area->opening_count = 0;
            area->erase_pending = false;
            area->clock_started = false;
            continue;
        }
        area->erase_pending = false;
        const double elapsed =
            area->clock_started
                ? std::max(0.0, std::chrono::duration<double>(screen.now - area->last).count())
                : 0;
        area->last = screen.now;
        area->clock_started = true;
        for (std::size_t index = area->opening_count; index > 0; --index) {
            auto &opening = area->openings[index - 1];
            opening.untouched += elapsed;
            if (opening.untouched > STALL_SECONDS) {
                opening = area->openings[--area->opening_count];
            }
        }
        const float delta = duration_as_float(elapsed, 0.F, 0.F);
        for (std::size_t row = area->cell_top; row < area->cell_bottom; ++row) {
            for (std::size_t column = area->cell_left; column < area->cell_right; ++column) {
                auto &cell = area->cells[row * WIDTH + column];
                if (cell.severity > 0) {
                    cell.age += delta;
                    if (cell.age >= cell.lifetime + cell.healing) {
                        cell.age = cell.lifetime = cell.healing = 0;
                        cell.severity = 0;
                    }
                }
                if (cell.m_coverage != 0) {
                    auto &movement = cell.m_movement;
                    movement.age += delta;
                    movement.contact =
                        std::max(0.F, movement.contact - delta / Cell::CONTACT_SECONDS);
                    if (movement.age >= movement.lifetime + movement.healing) {
                        cell.m_coverage = cell.m_regrown = 0;
                        movement = {};
                    }
                }
            }
        }
        // Healing may have retired an edge row/column (or a whole disconnected
        // region): shrink the dirty rectangle to what remains active.
        area->rebuild_cell_bounds();
        for (std::size_t index = area->particle_count; index > 0; --index) {
            auto &particle = area->particles[index - 1];
            const double oldAge = particle.age;
            particle.age += elapsed;
            if (particle.age >= particle.lifetime) {
                particle = area->particles[--area->particle_count];
                continue;
            }
            const double freeStart = std::max(oldAge, particle.held_until);
            const double airtime = particle.age - freeStart;
            if (airtime <= 0) continue;
            const double phase = particle.shape * 2 * std::numbers::pi;
            const double frequency = 4 + 2.0 / particle.lifetime;
            const double start = freeStart * frequency + phase;
            const double endValue = particle.age * frequency + phase;
            const double sway = particle.flutter / frequency;
            // Exact linear drag toward the wind/settling velocity. Integrate
            // only free flight, including ticks that straddle detachment.
            const double relaxation = -std::expm1(-particle.drag * airtime);
            const double distanceFactor = relaxation / particle.drag;
            const double vx = particle.velocity.x - particle.terminal.x;
            const double vy = particle.velocity.y - particle.terminal.y;
            particle.position.x += particle.terminal.x * airtime + vx * distanceFactor +
                                   sway * (std::sin(endValue) - std::sin(start));
            particle.position.y += particle.terminal.y * airtime + vy * distanceFactor +
                                   .28 * sway * (std::cos(endValue) - std::cos(start));
            particle.velocity.x -= vx * relaxation;
            particle.velocity.y -= vy * relaxation;
            particle.angle += particle.spin * airtime;
            if (particle.kind == Particle::Kind::Paper) {
                const double flight = particle.age - particle.held_until;
                particle.fold = std::sin(
                    1.24 + flight * (7 + 8 * particle.shape) + .24 * std::sin(flight * 12));
            }
        }
    }
}
void CBurnGround::cancel(std::uint64_t owner) noexcept {
    cancel_owner(owner, 0);
}
void CBurnGround::cancel_owner(std::uint64_t seed, animation::WindowId window) noexcept {
    const auto ownerValue = window ? window : seed;
    for (auto &area : m_areas) {
        if (!area) {
            continue;
        }
        for (std::size_t index = area->opening_count; index > 0; --index) {
            if (area->openings[index - 1].front.seed == seed) {
                area->openings[index - 1] = area->openings[--area->opening_count];
                area->erase_pending = true;
            }
        }
        for (std::size_t index = 0; index < area->particle_count; ++index) {
            auto &particle = area->particles[index];
            if (particle.owner == ownerValue && particle.window_owned == (window != 0) &&
                particle.age < particle.held_until)
                particle.held_until = particle.age;
        }
    }
}
void CBurnGround::clear(std::optional<MonitorId> monitor) noexcept {
    for (auto &screen : m_screens) {
        if (!monitor || screen.monitor == *monitor) {
            screen = {};
        }
    }
    for (auto &area : m_areas) {
        if (!area || (monitor && area->monitor != *monitor)) {
            continue;
        }
        area.reset();
    }
    if (!monitor) {
        m_owners.fill({});
    }
}
bool CBurnGround::active(MonitorId monitor) const noexcept {
    return std::ranges::any_of(m_areas,
        [monitor](const auto &area) { return area && area->monitor == monitor && area->active(); });
}
