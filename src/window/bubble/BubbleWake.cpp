#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "shared/Core.hpp"
#include "shared/NumericDomain.hpp"
#include "window/bubble/BubbleMotion.hpp"
#include "window/bubble/BubbleWake.hpp"

namespace hyprimate {
    namespace {
        // Strands are drawn this much wider than their film so a ragged border has room.
        constexpr double FRAY = 1.15;
        // Film left on the screen keeps a little of the window's motion; the air stops it within
        // a fraction of a second.
        constexpr double FILM_BRAKE = .18;
        // Surface tension straightens a strand's kinks at this rate.
        constexpr double STRAIGHTEN = .35;
        // A node holds film until drying has removed this much more than its laid-down thickness:
        // lenses of gathered liquid stay thicker than the strand's mean.
        constexpr double DRY_MARGIN = 1.45;
        // Free ends retract at a few tens of px/s: slowly, as viscous film on the glass does.
        constexpr double RETRACT_SPEED = 40;
        // A thread's break opens at this speed to this half length.
        constexpr double BREAK_SPEED = 90, BREAK_GAP = 5;
        // The bubbles: drag toward still air (time constant ~0.25 s) and a slow sink, since a
        // soap bubble is slightly denser than air; foam rises at 0.05 x buoyancy units per second.
        constexpr double BUBBLE_DAMPING = .45, SINK_SPEED = 12;
        constexpr double STEP = 1.0 / 120;

        bool finite(Vec2 value) {
            return std::isfinite(value.x) && std::isfinite(value.y);
        }
        bool within_domain(double value) {
            constexpr double limit = 1e9;
            return std::isfinite(value) && std::abs(value) <= limit;
        }
        double distance(Vec2 left, Vec2 right) {
            return std::hypot(left.x - right.x, left.y - right.y);
        }
    }  // namespace

    BubbleWake::BubbleWake(std::uint64_t seed) noexcept : random(seed), seed(unit_draw(random)) {
        foam.reset(seed ^ 0x51ED270B27A3C1F5ULL,
            {.interaction = 1, .damping = BUBBLE_DAMPING, .buoyancy = -SINK_SPEED / .05},
            K_BUBBLE_WAKE_BUBBLES);
    }

    bool BubbleWake::dry(const Node &node) noexcept {
        return node.evaporated >= node.thickness * DRY_MARGIN;
    }

    BubbleWake::Strand *BubbleWake::strand(std::uint32_t strand_id) noexcept {
        for (auto &item : strands) {
            if (item.count > 0 && item.id == strand_id) {
                return &item;
            }
        }
        return nullptr;
    }

    bool BubbleWake::accepts_trail(const BubbleTrailPoint &point, Vec2 origin) const noexcept {
        const Vec2 positionValue{
            .x = origin.x + point.position.x, .y = origin.y + point.position.y};
        return finite(positionValue) && finite(point.velocity) && std::isfinite(point.half_width) &&
               std::isfinite(point.thickness) && point.half_width > 0 && point.thickness > 0;
    }

    bool BubbleWake::extend(const BubbleTrailPoint &point, Vec2 origin) noexcept {
        const Vec2 positionValue{
            .x = origin.x + point.position.x, .y = origin.y + point.position.y};
        if (!accepts_trail(point, origin)) {
            return true;
        }
        Strand *current = strand(point.strand);
        if (current == nullptr) {
            const auto free =
                std::ranges::find_if(strands, [](const Strand &item) { return item.count == 0; });
            if (free == strands.end()) {
                return false;
            }
            current = &*free;
            *current = {};
            current->id = point.strand;
            current->open = true;
            current->thread = point.half_width < 6;
        }
        if (!point.last && current->idle_closed) {
            // The prior run retracted its head while idle. Resume the joined strand at the new
            // point instead of carrying that stale retraction into the resumed head.
            current->head = 0;
            current->idle_closed = false;
            current->open = true;
        } else if (point.last) {
            current->open = false;
            current->idle_closed = false;
        }
        Node node;
        node.position = positionValue;
        node.velocity = point.velocity;
        node.half_width = point.half_width;
        node.provisional = point.provisional && !point.last;
        const auto active = std::span{current->nodes}.first(current->count);
        if (!active.empty() && active.back().provisional) {
            // The window has moved on: its strand's newest point moves with it.
            auto &head = active.back();
            node.thickness = head.thickness;
            node.evaporation = head.evaporation;
            head = node;
        } else {
            if (current->count == current->nodes.size()) {
                // The oldest film makes room; its free tail keeps the place it had retracted to.
                current->tail =
                    std::max(0.0, current->tail - distance(active[0].position, active[1].position));
                std::move(active.begin() + 1, active.end(), active.begin());
                --current->count;
            }
            // Every patch dries at its own pace: thicker liquid lasts longer, threads go first.
            node.thickness = point.thickness * (.85 + (.3 * unit_draw(random)));
            const double seconds = (.75 + (.75 * unit_draw(random))) * (current->thread ? .6 : 1);
            node.evaporation = node.thickness / seconds;
            current->nodes[current->count++] = node;
        }
        if (point.last) {
            current->open = false;
        }
        current->idle = 0;
        return true;
    }

    bool BubbleWake::accepts_release(const BubbleRelease &bubble, Vec2 origin) const noexcept {
        constexpr double limit = 1e9;
        const auto &micro = bubble.micro;
        const Vec2 centreValue{.x = origin.x + micro.centre.x, .y = origin.y + micro.centre.y};
        const Vec2 anchorValue{.x = origin.x + micro.anchor.x, .y = origin.y + micro.anchor.y};
        return finite(centreValue) && finite(anchorValue) && finite(bubble.velocity) &&
               within_domain(centreValue.x) && within_domain(centreValue.y) &&
               within_domain(anchorValue.x) && within_domain(anchorValue.y) &&
               within_domain(bubble.velocity.x) && within_domain(bubble.velocity.y) &&
               std::isfinite(micro.radius) && micro.radius > 0 && micro.radius <= limit &&
               within_domain(micro.thickness) && micro.thickness > 0 && within_domain(micro.flow) &&
               std::isfinite(micro.seed) && within_domain(micro.squash.x) &&
               within_domain(micro.squash.y) && std::isfinite(micro.attach) &&
               std::isfinite(bubble.life) && std::abs(bubble.life) <= limit;
    }

    bool BubbleWake::release(const BubbleRelease &bubble, Vec2 origin) noexcept {
        constexpr double limit = 1e9;
        const auto &micro = bubble.micro;
        const Vec2 centreValue{.x = origin.x + micro.centre.x, .y = origin.y + micro.centre.y};
        const Vec2 anchorValue{.x = origin.x + micro.anchor.x, .y = origin.y + micro.anchor.y};
        if (!accepts_release(bubble, origin)) {
            return true;
        }
        const int slot = foam.spawn(centreValue,
            bubble.velocity,
            micro.radius,
            micro.thickness,
            1,
            std::max(.05, bubble.life));
        if (slot < 0) {
            return false;
        }
        // The same bubble as was drawn on the window: its film pattern, its outline still ringing.
        auto &film = foam.wake_film(static_cast<std::size_t>(slot));
        film.seed = std::clamp(micro.seed, 0.0, 1.0);
        film.phase = 0;
        film.flow = micro.flow;
        film.squash = {
            .x = std::clamp(micro.squash.x, -1.0, 1.0), .y = std::clamp(micro.squash.y, -1.0, 1.0)};
        film.squash_rate = {.x = std::clamp(finite_or(bubble.squash_rate.x, 0.0), -limit, limit),
            .y = std::clamp(finite_or(bubble.squash_rate.y, 0.0), -limit, limit)};
        necks[static_cast<std::size_t>(slot)] = {
            .anchor = anchorValue, .attach = std::clamp(micro.attach, 0.0, 1.0)};
        return true;
    }

    void BubbleWake::hurry() noexcept {
        pace = 4;
    }

    std::size_t BubbleWake::remaining_after(const Strand &item, double delta_time) noexcept {
        if (item.count == 0) {
            return 0;
        }
        // advance() closes an idle open strand and clears its newest point's provisional
        // flag before the film dries; both effects decide which leading nodes are gone.
        const bool idleClosed = item.open && item.idle + delta_time > .1;
        const bool open = item.open && !idleClosed;
        std::size_t gone = 0;
        while (gone < item.count) {
            const auto &node = item.nodes[gone];
            const bool provisional = node.provisional && !(idleClosed && gone + 1 == item.count);
            if (provisional) {
                break;
            }
            if (node.evaporated + (node.evaporation * delta_time) < node.thickness * DRY_MARGIN) {
                break;
            }
            ++gone;
        }
        const std::size_t remaining = item.count - gone;
        return remaining == 1 && !open ? 0 : remaining;
    }

    std::size_t BubbleWake::free_strands_after(double elapsed) const noexcept {
        std::size_t free_count = 0;
        if (!std::isfinite(elapsed) || elapsed <= 0) {
            for (const auto &item : strands) {
                free_count += item.count == 0;
            }
            return free_count;
        }
        const double deltaTime = std::min(elapsed, STALL_SECONDS) * pace;
        for (const auto &item : strands) {
            free_count += remaining_after(item, deltaTime) == 0;
        }
        return free_count;
    }

    bool BubbleWake::strand_live_after(std::uint32_t strand_id, double elapsed) const noexcept {
        for (const auto &item : strands) {
            if (item.count == 0 || item.id != strand_id) {
                continue;
            }
            if (!std::isfinite(elapsed) || elapsed <= 0) {
                return true;
            }
            return remaining_after(item, std::min(elapsed, STALL_SECONDS) * pace) > 0;
        }
        return false;
    }

    std::size_t BubbleWake::free_bubbles_after(double elapsed) const noexcept {
        const std::size_t budget = foam.capacity();
        const std::size_t live = foam.live_count();
        const std::size_t freeBefore = live < budget ? budget - live : 0;
        if (!std::isfinite(elapsed) || elapsed <= 0) {
            return freeBefore;
        }
        const double deltaTime = std::min(elapsed, STALL_SECONDS) * pace;
        // Cheap sound lower bound: advance() spawns at most one bubble per eligible
        // thread strand (and only while a slot is free), and its retirements -- burst or
        // coalescence -- only free further slots, so none of them are credited here.
        // Callers that need exactness when this bound is inconclusive check a copy.
        std::size_t spawns = 0;
        for (const auto &item : strands) {
            spawns += item.thread && item.count > 3 && item.age + deltaTime > .12;
        }
        return freeBefore - std::min(spawns, freeBefore);
    }

    void BubbleWake::advance(double elapsed) noexcept {
        if (!std::isfinite(elapsed) || elapsed <= 0) {
            return;
        }
        const double deltaTime = std::min(elapsed, STALL_SECONDS) * pace;
        const double brake = std::exp(-deltaTime / FILM_BRAKE);
        const double straightening = .5 * (1 - std::exp(-deltaTime / STRAIGHTEN));
        for (auto &item : strands) {
            if (item.count == 0) {
                continue;
            }
            item.age += deltaTime;
            // A strand the window stopped drawing without pinching it off (movement switched off,
            // the window gone) is free from here.
            item.idle += deltaTime;
            auto active = std::span{item.nodes}.first(item.count);
            if (item.open && item.idle > .1) {
                item.open = false;
                item.idle_closed = true;
                active.back().provisional = false;
            }
            for (auto &node : active) {
                if (node.provisional) {
                    continue;
                }
                node.position = {
                    .x = node.position.x + (node.velocity.x * (1 - brake) * FILM_BRAKE),
                    .y = node.position.y + (node.velocity.y * (1 - brake) * FILM_BRAKE)};
                node.velocity = {.x = node.velocity.x * brake, .y = node.velocity.y * brake};
                node.evaporated += node.evaporation * deltaTime;
                if (node.cut > 0) {
                    node.cut = std::min(
                        BREAK_GAP + (.2 * node.half_width), node.cut + (BREAK_SPEED * deltaTime));
                }
            }
            for (std::size_t i = 1; i + 1 < item.count; ++i) {
                auto &node = active[i];
                if (node.provisional) {
                    continue;
                }
                const Vec2 before = active[i - 1].position;
                const Vec2 after = active[i + 1].position;
                node.position = {
                    .x = node.position.x +
                         ((((before.x + after.x) * .5) - node.position.x) * straightening),
                    .y = node.position.y +
                         ((((before.y + after.y) * .5) - node.position.y) * straightening)};
            }
            // Free ends draw back into the film.
            item.tail += RETRACT_SPEED * deltaTime * std::min(1.0, item.age / .15);
            if (!item.open) {
                item.head += RETRACT_SPEED * deltaTime;
            }
            // A thread is unstable along its length (Rayleigh–Plateau): it breaks into pieces,
            // and now and then a break closes round a tiny bubble.
            if (item.thread && item.count > 3 && item.age > .12 &&
                unit_draw(random) < 3 * deltaTime) {
                const auto index = 1 + static_cast<std::size_t>(
                                           unit_draw(random) * static_cast<double>(item.count - 2));
                auto &node = active[index];
                if (node.cut == 0 && !node.provisional && !dry(node)) {
                    node.cut = .01;
                    if (unit_draw(random) < .35) {
                        // Function argument evaluation order differs across native and WASI.
                        const double radius = 1.5 + (2.5 * unit_draw(random));
                        const double life = .25 + (.5 * unit_draw(random));
                        foam.spawn(node.position, node.velocity, radius, node.thickness, .4, life);
                    }
                }
            }
            // Dried film at the old end is gone.
            std::size_t gone = 0;
            while (gone < item.count && dry(active[gone]) && !active[gone].provisional) {
                ++gone;
            }
            if (gone > 0) {
                for (std::size_t i = 0; i < gone && i + 1 < item.count; ++i) {
                    item.tail = std::max(
                        0.0, item.tail - distance(active[i].position, active[i + 1].position));
                }
                std::move(active.begin() + static_cast<std::ptrdiff_t>(gone),
                    active.end(),
                    active.begin());
                item.count -= gone;
            }
            if (item.count == 1 && !item.open) {
                item.count = 0;
            }
        }

        substep += deltaTime;
        const BubbleFoamFlow still{};
        while (substep >= STEP) {
            foam.step(STEP, still, nullptr);
            substep -= STEP;
        }
        // A neck left on a pinched-off bubble snaps back into it.
        const double snap = std::exp(-deltaTime / .05);
        for (std::size_t i = 0; i < necks.size(); ++i) {
            auto &neck = necks[i];
            const auto &film = foam.wake_film(i);
            if (!film.live) {
                neck = {};
                continue;
            }
            neck.attach *= std::exp(-deltaTime / .06);
            if (neck.attach < .01) {
                neck.attach = 0;
            }
            neck.anchor = {.x = film.position.x + ((neck.anchor.x - film.position.x) * snap),
                .y = film.position.y + ((neck.anchor.y - film.position.y) * snap)};
        }
    }

    bool BubbleWake::done() const noexcept {
        return foam.live_count() == 0 &&
               std::ranges::all_of(strands, [](const Strand &item) { return item.count == 0; });
    }

    Box BubbleWake::bounds() const noexcept {
        double min_x = std::numeric_limits<double>::infinity();
        double min_y = min_x;
        double max_x = -min_x;
        double max_y = -min_x;
        const auto include = [&](Vec2 centre_point, double extent_radius) {
            min_x = std::min(min_x, centre_point.x - extent_radius);
            min_y = std::min(min_y, centre_point.y - extent_radius);
            max_x = std::max(max_x, centre_point.x + extent_radius);
            max_y = std::max(max_y, centre_point.y + extent_radius);
        };
        for (const auto &item : strands) {
            for (const auto &node : std::span{item.nodes}.first(item.count)) {
                include(node.position, std::max(node.half_width * FRAY, 1.5) + 2);
            }
        }
        for (std::size_t i = 0; i < foam.capacity(); ++i) {
            const auto &film = foam.wake_film(i);
            if (!film.live) {
                continue;
            }
            include(film.position, (film.radius * 1.5) + 3);
            if (necks[i].attach > 0) {
                include(necks[i].anchor, 2);
            }
        }
        if (!(max_x > min_x) || !(max_y > min_y)) {
            return {};
        }
        return {.x = min_x, .y = min_y, .w = max_x - min_x, .h = max_y - min_y};
    }

    void BubbleWake::view(BubbleWakeView &out) const noexcept {
        out.node_count = out.segment_count = out.bubble_count = 0;
        // Materialize the streamed view, dropping only items past the fixed arrays.
        const auto facts = for_each_view(
            [&](const BubbleWakeView::Node &node) {
                if (out.node_count < out.nodes.size()) {
                    out.nodes[out.node_count++] = node;
                }
            },
            [&](const BubbleWakeView::Segment &segment) {
                if (out.segment_count < out.segments.size()) {
                    out.segments[out.segment_count++] = segment;
                }
            },
            [&](const BubbleMicro &micro) {
                if (out.bubble_count < out.bubbles.size()) {
                    out.bubbles[out.bubble_count++] = micro;
                }
            });
        out.size = facts.size;
        out.seed = facts.seed;
    }

}  // namespace hyprimate
