#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include "window/bubble/BubbleScreen.hpp"

namespace hyprimate::bubble_screen {
    namespace {
        bool finite(float value) {
            return std::isfinite(value) && std::abs(value) <= 1e6F;
        }
        bool finite(const std::array<float, 2> &v) {
            return finite(v[0]) && finite(v[1]);
        }
        bool valid(const Record &r) {
            if (r.version != 1 || r.kind < 1 || r.kind > 3 || (r.flags & ~3U) ||
                !finite(r.origin) || !finite(r.position) || !finite(r.velocity) ||
                !finite(r.anchor) || !finite(r.squash) || !finite(r.squash_rate) ||
                !finite(r.radius) || !finite(r.width) || !finite(r.thickness) || !finite(r.seed) ||
                !finite(r.flow) || !finite(r.attach) || !finite(r.life) || !finite(r.delay) ||
                !finite(r.duration) || r.duration <= 0)
                return false;
            if (r.kind == static_cast<unsigned>(Kind::Trail)) return r.width > 0 && r.thickness > 0;
            if (r.flags || r.strand) return false;
            if (r.kind == static_cast<unsigned>(Kind::Release))
                return r.radius > 0 && r.thickness > 0;
            return r.radius > 0;
        }
        float f(double value) {
            return static_cast<float>(value);
        }
        Lane lane(double a, double b, double c, double d) {
            return {f(a), f(b), f(c), f(d)};
        }
        void include(Box &box, Vec2 p, double radius) {
            if (!(box.w > 0 && box.h > 0)) {
                box = {p.x - radius, p.y - radius, 2 * radius, 2 * radius};
                return;
            }
            const double x = std::min(box.x, p.x - radius), y = std::min(box.y, p.y - radius);
            box.w = std::max(box.x + box.w, p.x + radius) - x;
            box.h = std::max(box.y + box.h, p.y + radius) - y;
            box.x = x;
            box.y = y;
        }
        BubbleTrailPoint trail_point(const Record &record) {
            return {.position = {record.position[0], record.position[1]},
                .velocity = {record.velocity[0], record.velocity[1]},
                .half_width = record.width,
                .thickness = record.thickness,
                .strand = record.strand,
                .provisional = bool(record.flags & Provisional),
                .last = bool(record.flags & Last)};
        }
        BubbleRelease release_bubble(const Record &record) {
            BubbleRelease release{};
            release.micro.centre = {record.position[0], record.position[1]};
            release.micro.anchor = {record.anchor[0], record.anchor[1]};
            release.micro.radius = record.radius;
            release.micro.growth = 1;
            release.micro.thickness = record.thickness;
            release.micro.seed = record.seed;
            release.micro.flow = record.flow;
            release.micro.attach = record.attach;
            release.micro.visibility = 1;
            release.micro.squash = {record.squash[0], record.squash[1]};
            release.velocity = {record.velocity[0], record.velocity[1]};
            release.squash_rate = {record.squash_rate[0], record.squash_rate[1]};
            release.life = record.life;
            return release;
        }
        double bead_lifetime(float radius) {
            return std::clamp(.35 + .07 * double(radius), .35, .7);
        }
        struct StagedTrail {
            BubbleTrailPoint point;
            Vec2 origin;
        };
        struct StagedRelease {
            BubbleRelease release;
            Vec2 origin;
        };
        // Rare exact path, taken only when the cheap foam bound cannot prove the staged
        // releases fit but advance() might free a slot (burst or coalescence): copy only
        // the wake, advance the copy exactly once and apply the staged ingress to it, and
        // move it back only if every release fits. On failure the caller's wake, seeds and
        // revision are untouched. noinline keeps this scratch out of Store::advance's frame.
        [[gnu::noinline]] bool apply_wake_exact(BubbleWake &wake,
            double delta,
            std::span<const StagedTrail> trails,
            std::span<const StagedRelease> releases) noexcept {
            BubbleWake candidate = wake;
            candidate.advance(delta);
            if (candidate.free_bubbles_after(0) < releases.size()) return false;
            for (const auto &trail : trails) {
                if (!candidate.extend(trail.point, trail.origin)) return false;
            }
            for (const auto &release : releases) {
                if (!candidate.release(release.release, release.origin)) return false;
            }
            wake = std::move(candidate);
            return true;
        }
    }  // namespace
    Store::Store(std::uint64_t serial) noexcept : wake(serial * 0x9E3779B97F4A7C15ULL) {
    }
    bool Store::advance(Frame frame, std::span<const Record> records) noexcept {
        if (frame.revision <= last_revision || !std::isfinite(frame.delta) || frame.delta < 0 ||
            !std::isfinite(frame.producer_progress) || frame.producer_progress < last_progress ||
            (frame.ended && frame.cancelled) || (frame.cancelled && !records.empty()) ||
            records.size() > MAX_RECORDS)
            return false;
        unsigned trails = 0, releases = 0, impacts = 0;
        for (const auto &r : records) {
            if (!valid(r)) return false;
            trails += r.kind == static_cast<unsigned>(Kind::Trail);
            releases += r.kind == static_cast<unsigned>(Kind::Release);
            impacts += r.kind == static_cast<unsigned>(Kind::Impact);
        }
        if (trails > 16 || releases > 16 || impacts > 8) return false;
        const double delta = std::min(frame.delta, STALL_SECONDS);
        // Stage only the new content, and preflight its capacity against the state
        // advance(delta) will leave, before any mutation: a rejected frame leaves the
        // wake, the beads, the revision and every random seed untouched, with no full
        // Store copy. Dropped records (ones the wake itself would ignore, an impact
        // already past its lifetime) consume no slot and draw no seed. Trails, releases
        // and impacts draw on independent capacities and random streams, so applying
        // the staged groups in record order within each kind matches applying the
        // records interleaved, and slot allocation stays in record order.
        std::array<StagedTrail, 16> staged_trails{};
        std::array<StagedRelease, 16> staged_releases{};
        std::array<Bead, 8> staged_beads{};
        std::array<std::uint32_t, 16> new_strands{};
        std::size_t trail_count = 0, release_count = 0, staged_bead_count = 0, new_strand_count = 0;
        for (const auto &record : records) {
            const Vec2 origin{record.origin[0], record.origin[1]};
            if (record.kind == static_cast<unsigned>(Kind::Trail)) {
                const auto point = trail_point(record);
                if (!wake.accepts_trail(point, origin)) continue;
                staged_trails[trail_count++] = {point, origin};
                const auto known = std::find(new_strands.begin(),
                    new_strands.begin() + static_cast<std::ptrdiff_t>(new_strand_count),
                    point.strand);
                if (!wake.strand_live_after(point.strand, delta) &&
                    known == new_strands.begin() + static_cast<std::ptrdiff_t>(new_strand_count))
                    new_strands[new_strand_count++] = point.strand;
            } else if (record.kind == static_cast<unsigned>(Kind::Release)) {
                const auto release = release_bubble(record);
                if (!wake.accepts_release(release, origin)) continue;
                staged_releases[release_count++] = {release, origin};
            } else {
                const double lifetime = bead_lifetime(record.radius);
                if (record.delay <= -lifetime) continue;
                staged_beads[staged_bead_count++] = {
                    .position = {origin.x + record.position[0], origin.y + record.position[1]},
                    .drift = {record.velocity[0], record.velocity[1]},
                    .radius = record.radius,
                    .age = -record.delay,
                    .lifetime = lifetime,
                    .land = frame.producer_progress + record.delay,
                    .pending = record.delay > 0};
            }
        }
        // Beads surviving this frame's ageing, computed exactly as the commit below
        // computes them, free their slots for staged impacts in the same frame.
        const auto aged = [&](const Bead &input) -> std::optional<Bead> {
            auto bead = input;
            if (bead.pending && frame.cancelled) return std::nullopt;
            if (bead.pending) {
                bead.age = frame.producer_progress - bead.land;
                if (bead.age >= 0 || frame.ended) bead.pending = false;
            } else
                bead.age += delta;
            if (bead.age < bead.lifetime) return bead;
            return std::nullopt;
        };
        std::size_t kept = 0;
        for (std::size_t i = 0; i < bead_count; ++i) {
            kept += aged(beads[i]).has_value();
        }
        if (new_strand_count > wake.free_strands_after(delta) ||
            kept + staged_bead_count > MAX_BEADS)
            return false;
        // Fast path when no release needs a slot or the cheap bound already proves the
        // releases fit after advance(). Only the inconclusive remainder takes the exact
        // wake-copy path, which commits the wake atomically on success.
        if (release_count == 0 || release_count <= wake.free_bubbles_after(delta)) {
            wake.advance(delta);
            for (std::size_t i = 0; i < trail_count; ++i)
                wake.extend(staged_trails[i].point, staged_trails[i].origin);
            for (std::size_t i = 0; i < release_count; ++i)
                wake.release(staged_releases[i].release, staged_releases[i].origin);
        } else if (!apply_wake_exact(wake,
                       delta,
                       std::span<const StagedTrail>{staged_trails}.first(trail_count),
                       std::span<const StagedRelease>{staged_releases}.first(release_count))) {
            return false;
        }
        std::size_t kept_count = 0;
        for (std::size_t i = 0; i < bead_count; ++i) {
            if (auto bead = aged(beads[i])) beads[kept_count++] = *bead;
        }
        bead_count = kept_count;
        for (std::size_t i = 0; i < staged_bead_count; ++i) beads[bead_count++] = staged_beads[i];
        last_revision = frame.revision;
        last_progress = frame.producer_progress;
        return true;
    }
    void Store::view(View &out) const noexcept {
        out = {};
        // Stream the wake straight into the wire lanes: no BubbleWakeView is
        // materialized on the stack. Counts and lane order match the old conversion.
        std::size_t node_count = 0, segment_count = 0, bubble_count = 0;
        const auto facts = wake.for_each_view(
            [&](const BubbleWakeView::Node &node) {
                if (node_count >= K_BUBBLE_WAKE_NODES) return;
                out.nodes[2 * node_count] =
                    lane(node.position.x, node.position.y, node.direction.x, node.direction.y);
                out.nodes[2 * node_count + 1] =
                    lane(node.half_width, node.arc, node.thickness, node.evaporated);
                ++node_count;
            },
            [&](const BubbleWakeView::Segment &segment) {
                if (segment_count < out.segments.size())
                    out.segments[segment_count++] =
                        lane(segment.first, segment.count, segment.from, segment.to);
            },
            [&](const BubbleMicro &bubble) {
                if (bubble_count < out.bubbles.size())
                    out.bubbles[bubble_count++] = {
                        lane(bubble.centre.x, bubble.centre.y, bubble.radius, bubble.growth),
                        lane(bubble.anchor.x, bubble.anchor.y, bubble.attach, bubble.collapse),
                        lane(bubble.thickness, bubble.seed, bubble.flow, bubble.visibility),
                        lane(bubble.squash.x, bubble.squash.y, 0, 0)};
            });
        Box bounds = facts.bounds;
        out.wake_bounds = lane(bounds.x, bounds.y, bounds.w, bounds.h);
        out.material = lane(facts.seed, 0, 0, 0);
        out.counts = lane(node_count, segment_count, bubble_count, 0);
        std::size_t count = 0;
        for (std::size_t i = 0; i < bead_count; ++i) {
            const auto &b = beads[i];
            if (b.age < 0) continue;
            const Vec2 p{b.position.x + b.drift.x * b.age, b.position.y + b.drift.y * b.age};
            const double radius = b.radius * (1 + .3 * std::min(b.age / .03, 1.0)) *
                                  std::sqrt(std::max(0.0, 1 - b.age / b.lifetime));
            out.beads[count++] = {lane(p.x, p.y, p.x, p.y), lane(radius, 0, 0, 0)};
            include(bounds, p, radius + 4);
        }
        out.counts[3] = f(count);
        out.bounds = lane(bounds.x, bounds.y, bounds.w, bounds.h);
    }
}  // namespace hyprimate::bubble_screen
