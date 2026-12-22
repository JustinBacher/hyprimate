#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "window/bubble/BubbleFoam.hpp"
#include "window/bubble/BubbleMotion.hpp"

namespace hyprimate {

    inline constexpr std::size_t K_BUBBLE_WAKE_STRANDS = 6;
    inline constexpr std::size_t K_BUBBLE_WAKE_STRAND_NODES = 40;
    inline constexpr std::size_t K_BUBBLE_WAKE_NODES =
        K_BUBBLE_WAKE_STRANDS * K_BUBBLE_WAKE_STRAND_NODES;
    inline constexpr std::size_t K_BUBBLE_WAKE_SEGMENTS = 24;
    inline constexpr std::size_t K_BUBBLE_WAKE_BUBBLES = 24;

    // A wake as a renderer draws it: positions in logical px from the centre of its bounds.
    struct BubbleWakeView {
        struct Node {
            Vec2 position{};
            Vec2 direction{};  // unit tangent of the strand
            double half_width = 0;  // logical px
            double arc = 0;  // logical px along its strand from the strand's first point
            double thickness = 0;  // nm of liquid laid down along the strand's middle
            double evaporated = 0;  // nm lost to drying since
        };
        // A run of film between breaks, drawn as one strip over nodes [first, first + count):
        // only the arc range [from, to] holds film, so ends retract smoothly between nodes.
        struct Segment {
            std::size_t first = 0, count = 0;
            double from = 0, to = 0;
        };
        Vec2 size{};
        std::array<Node, K_BUBBLE_WAKE_NODES> nodes{};
        std::size_t node_count = 0;
        std::array<Segment, K_BUBBLE_WAKE_SEGMENTS> segments{};
        std::size_t segment_count = 0;
        std::array<BubbleMicro, K_BUBBLE_WAKE_BUBBLES> bubbles{};
        std::size_t bubble_count = 0;
        double seed = 0;
    };

    // Soap film a moving bubble left behind, in screen space (monitor-local logical px): the
    // strands drawn out of its trailing side, and the microbubbles that pinched off into it.
    // Strands keep a little of the window's motion, straighten, and dry as real film does: thinnest
    // at their borders, so they dry from the edges inward while the interference colours march in
    // with the shrinking thickness, until the last of it turns black and breaks into holes. Threads
    // break up into pieces and the odd droplet-sized bubble. The bubbles are a foam: they drift to
    // a stop, touch, coalesce and pop as their films drain. Independent of the window once laid
    // down.
    class BubbleWake {
      public:
        explicit BubbleWake(std::uint64_t seed = 0) noexcept;
        // Lays a strand point; false when a new strand finds no room in this wake.
        bool extend(const BubbleTrailPoint &point, Vec2 origin) noexcept;
        // Takes a released microbubble; false when the wake carries as many as it can.
        bool release(const BubbleRelease &bubble, Vec2 origin) noexcept;
        void advance(double elapsed) noexcept;
        // Dries the film faster, for a wake that has to make room.
        void hurry() noexcept;
        [[nodiscard]] bool done() const noexcept;
        // Every pixel the wake may draw, monitor-local logical px; empty when done.
        [[nodiscard]] Box bounds() const noexcept;
        void view(BubbleWakeView &out) const noexcept;

        // True when extend() would lay the point (false: the point is dropped without
        // consuming a strand slot or a random draw). Mirrors extend()'s own check.
        [[nodiscard]] bool accepts_trail(const BubbleTrailPoint &point, Vec2 origin) const noexcept;
        // True when release() would take the bubble (false: dropped without consuming a
        // foam slot or a random draw). Mirrors release()'s own check.
        [[nodiscard]] bool accepts_release(const BubbleRelease &bubble, Vec2 origin) const noexcept;
        // Capacity left once advance(elapsed) has run, predicted before it runs. Strand
        // slots freed by that advance count exactly. The foam figure is a cheap sound
        // lower bound: slots free now minus the thread-break spawns advance() could make;
        // retirements during advance() (burst or coalescence) are not credited.
        [[nodiscard]] std::size_t free_strands_after(double elapsed) const noexcept;
        [[nodiscard]] bool strand_live_after(
            std::uint32_t strand_id, double elapsed) const noexcept;
        [[nodiscard]] std::size_t free_bubbles_after(double elapsed) const noexcept;

        struct ViewFacts {
            Box bounds{};
            Vec2 size{};
            double seed = 0;
        };
        // Streams the same nodes, segments and bubbles view() materializes, in the same
        // order, without a BubbleWakeView on the caller's stack: the caller converts or
        // collects each item as it is emitted. Bubbles pass through one bounded scratch
        // span of BubbleMicro (K_BUBBLE_WAKE_BUBBLES). Node positions are relative to the
        // centre of `bounds`, as in BubbleWakeView.
        template <typename EmitNode, typename EmitSegment, typename EmitBubble>
        [[nodiscard]] ViewFacts for_each_view(EmitNode &&emit_node,
            EmitSegment &&emit_segment,
            EmitBubble &&emit_bubble) const noexcept {
            const Box box = bounds();
            ViewFacts facts{.bounds = box, .size = {.x = box.w, .y = box.h}, .seed = seed};
            const Vec2 centreValue{.x = box.x + (box.w * .5), .y = box.y + (box.h * .5)};
            std::size_t base = 0;
            for (const auto &item : strands) {
                if (item.count < 2) {
                    continue;
                }
                const auto active = std::span{item.nodes}.first(item.count);
                std::array<double, K_BUBBLE_WAKE_STRAND_NODES> arcs{};
                double arc = 0;
                for (std::size_t i = 0; i < item.count; ++i) {
                    const auto &node = active[i];
                    if (i > 0) {
                        arc += std::hypot(node.position.x - active[i - 1].position.x,
                            node.position.y - active[i - 1].position.y);
                    }
                    arcs[i] = arc;
                    const auto &before = active[i > 0 ? i - 1 : i].position;
                    const auto &after = active[std::min(i + 1, item.count - 1)].position;
                    const Vec2 spanValue{.x = after.x - before.x, .y = after.y - before.y};
                    const double length = std::hypot(spanValue.x, spanValue.y);
                    emit_node(
                        BubbleWakeView::Node{.position = {.x = node.position.x - centreValue.x,
                                                 .y = node.position.y - centreValue.y},
                            .direction = length > 1e-6 ? Vec2{.x = spanValue.x / length,
                                                             .y = spanValue.y / length}
                                                       : Vec2{.x = 1, .y = 0},
                            .half_width = node.half_width,
                            .arc = arc,
                            .thickness = node.thickness,
                            .evaporated = node.evaporated});
                }
                // Runs of film between breaks and fully dried patches.
                const auto close = [&](std::size_t first,
                                       std::size_t last,
                                       double from,
                                       double end) {
                    if (last <= first || end - from < 2) {
                        return;
                    }
                    emit_segment(BubbleWakeView::Segment{
                        .first = base + first, .count = last - first + 1, .from = from, .to = end});
                };
                std::size_t first = 0;
                double from = arcs.front() + item.tail;
                for (std::size_t i = 1; i < item.count; ++i) {
                    const auto &node = active[i];
                    const double arcValue = arcs[i];
                    if (dry(node) && !node.provisional) {
                        close(first, i, from, arcValue);
                        first = i;
                        from = arcValue;
                    } else if (node.cut > 0 && i + 1 < item.count) {
                        close(first, i, from, arcValue - node.cut);
                        first = i;
                        from = arcValue + node.cut;
                    }
                }
                close(first, item.count - 1, from, arcs[item.count - 1] - item.head);
                base += item.count;
            }
            std::array<BubbleMicro, K_BUBBLE_WAKE_BUBBLES> bubbles{};
            const std::size_t count =
                foam.write(std::span<BubbleMicro>{bubbles}, 1, {.x = 1, .y = 1}, 0);
            for (std::size_t i = 0; i < count; ++i) {
                auto &micro = bubbles[i];
                if (micro.visibility > 0) {
                    micro.centre = {
                        .x = micro.centre.x - centreValue.x, .y = micro.centre.y - centreValue.y};
                    micro.anchor = necks[i].attach > 0
                                       ? Vec2{.x = necks[i].anchor.x - centreValue.x,
                                             .y = necks[i].anchor.y - centreValue.y}
                                       : micro.centre;
                    micro.attach = necks[i].attach;
                }
                emit_bubble(micro);
            }
            return facts;
        }

      private:
        struct Node {
            Vec2 position{}, velocity{};
            double half_width = 0;
            double thickness = 0;  // nm
            double evaporation = 0;  // nm/s
            double evaporated = 0;  // nm
            double cut = 0;  // half length, px, of a gap a thread has broken open here
            bool provisional = false;
        };
        struct Strand {
            std::uint32_t id = 0;
            std::array<Node, K_BUBBLE_WAKE_STRAND_NODES> nodes{};
            std::size_t count = 0;
            double age = 0;
            double tail = 0, head = 0;  // px its free ends have retracted
            bool open = false;  // still drawn out of the window: its head is not free
            double idle = 0;  // s since the window last sent it a point
            bool idle_closed = false;  // closed only because the producer stopped sending points
            bool thread = false;
        };
        struct Neck {
            Vec2 anchor{};
            double attach = 0;
        };
        Strand *strand(std::uint32_t strand_id) noexcept;
        static bool dry(const Node &node) noexcept;
        static std::size_t remaining_after(const Strand &item, double delta_time) noexcept;

        std::array<Strand, K_BUBBLE_WAKE_STRANDS> strands{};
        WakeBubbleFoam foam{};
        std::array<Neck, K_BUBBLE_WAKE_BUBBLES>
            necks{};  // per foam slot: the neck it pinched off on
        std::uint64_t random;
        double seed = 0;
        double pace = 1;
        double substep = 0;
    };

}  // namespace hyprimate
