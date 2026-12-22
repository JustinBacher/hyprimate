#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <span>

#include "shared/Core.hpp"
#include "window/shared/EdgeFrame.hpp"

namespace hyprimate {
    namespace {

        constexpr double EDGE_TOLERANCE = 0.5;  // px a body may overhang an edge and still use it
        constexpr double TIE_TOLERANCE = 1.0;  // px
        constexpr double CONTACT_SLACK =
            2.0;  // px a neighbour may overlap a body side and still touch it
        constexpr double CONTACT_REACH = 64.0;  // px a facing gap may be and still count as contact

        // Overlap of two 1-D spans; 0 when disjoint.
        double overlap_length(
            double first_start, double first_end, double second_start, double second_end) {
            return std::max(
                0.0, std::min(first_end, second_end) - std::max(first_start, second_start));
        }

        Edge opposite(Edge edge) {
            switch (edge) {
                case Edge::Left:
                    return Edge::Right;
                case Edge::Right:
                    return Edge::Left;
                case Edge::Top:
                    return Edge::Bottom;
                case Edge::Bottom:
                    return Edge::Top;
            }
            return edge;
        }

        // Length a body side shares with neighbour n when n sits just beyond that side; 0 when it
        // does not touch.
        double contact_length(const Box &body, Edge side, const Box &neighbor) {
            double gap = 0.0;
            switch (side) {
                case Edge::Left:
                    gap = body.x - (neighbor.x + neighbor.w);
                    break;
                case Edge::Right:
                    gap = neighbor.x - (body.x + body.w);
                    break;
                case Edge::Top:
                    gap = body.y - (neighbor.y + neighbor.h);
                    break;
                case Edge::Bottom:
                    gap = neighbor.y - (body.y + body.h);
                    break;
            }
            if (gap < -CONTACT_SLACK || gap > CONTACT_REACH) {
                return 0.0;
            }
            return runs_horizontally(side)
                       ? overlap_length(
                             body.x, body.x + body.w, neighbor.x, neighbor.x + neighbor.w)
                       : overlap_length(
                             body.y, body.y + body.h, neighbor.y, neighbor.y + neighbor.h);
        }
    }  // namespace

    std::optional<EdgeFrame> resolve_close_edge_frame(const Box &body,
        const Box &capture,
        const Box &bounds,
        std::span<const Box> neighbours,
        Edge fallback,
        CloseSide side,
        std::optional<Edge> origin,
        bool last_window) noexcept {
        bool prefer = true;
        switch (side) {
            case CloseSide::Origin:
                prefer = origin.has_value();
                if (origin) {
                    fallback = *origin;
                }
                break;
            case CloseSide::Top:
                fallback = Edge::Top;
                break;
            case CloseSide::Bottom:
                fallback = Edge::Bottom;
                break;
            case CloseSide::Left:
                fallback = Edge::Left;
                break;
            case CloseSide::Right:
                fallback = Edge::Right;
                break;
            case CloseSide::Auto:
                prefer = last_window;
                break;
            case CloseSide::Nearest:
                prefer = false;
                break;
        }
        return resolve_edge_frame(body,
            capture,
            bounds,
            side == CloseSide::Nearest ? std::span<const Box>{} : neighbours,
            fallback,
            prefer);
    }

    EdgeSet resolve_edge_sides(
        const Box &body, const Box &screen, std::span<const Box> neighbours) noexcept {
        EdgeSet sides;
        if (!is_usable(body) || !is_usable(screen)) {
            return sides;
        }

        // Indexed by the Edge value.
        constexpr std::array<Edge, 4> kEdges{Edge::Left, Edge::Right, Edge::Top, Edge::Bottom};
        const auto slot = [](Edge edge) { return static_cast<std::size_t>(edge); };
        std::array<double, 4> contact{};
        for (const Box &adjacent : neighbours) {
            if (!is_usable(adjacent)) {
                continue;
            }
            auto *amount = contact.data();
            for (const Edge sideValue : kEdges) {
                *amount += contact_length(body, sideValue, adjacent);
                ++amount;
            }
        }
        const double most = *std::ranges::max_element(contact);
        const auto free = [&](Edge edge) { return !(contact[slot(edge)] > 0.0); };
        const double bodyCentreX = body.x + (0.5 * body.w);
        const double bodyCentreY = body.y + (0.5 * body.h);
        const std::array<double, 4> reachValue{
            bodyCentreX - screen.x,
            screen.x + screen.w - bodyCentreX,
            bodyCentreY - screen.y,
            screen.y + screen.h - bodyCentreY,
        };

        if (most > 0.0) {
            const auto *amount = contact.data();
            for (const Edge sideValue : kEdges) {
                // Untouched sides must not pass the tie threshold, as in resolve_edge_frame.
                if (*amount > 0.0 && *amount >= most - TIE_TOLERANCE && free(opposite(sideValue))) {
                    sides.add(opposite(sideValue));
                }
                ++amount;
            }
            if (!sides.empty()) {
                return sides;
            }
        }

        // Nearest edges among the free ones; among all four when every side is touched.
        const bool anyFree = std::ranges::any_of(kEdges, free);
        const auto allowed = [&](Edge edge) { return !anyFree || free(edge); };
        double best = std::numeric_limits<double>::infinity();
        const auto *reach = reachValue.data();
        for (const Edge edgeOption : kEdges) {
            if (allowed(edgeOption)) {
                best = std::min(best, *reach);
            }
            ++reach;
        }
        reach = reachValue.data();
        for (const Edge edgeValue : kEdges) {
            if (allowed(edgeValue) && *reach <= best + TIE_TOLERANCE) {
                sides.add(edgeValue);
            }
            ++reach;
        }
        return sides;
    }

    Vec2 inward_normal(Edge edge) noexcept {
        switch (edge) {
            case Edge::Left:
                return {.x = 1.0, .y = 0.0};
            case Edge::Right:
                return {.x = -1.0, .y = 0.0};
            case Edge::Top:
                return {.x = 0.0, .y = 1.0};
            case Edge::Bottom:
                return {.x = 0.0, .y = -1.0};
        }
        return {.x = 0.0, .y = -1.0};
    }

    Vec2 edge_point(const EdgeFrame &frame, double tangent, double n) noexcept {
        const double edgeDistance = frame.edge_distance;
        switch (frame.edge) {
            case Edge::Left:
                return {.x = n - edgeDistance, .y = tangent};
            case Edge::Right:
                return {.x = edgeDistance - n, .y = tangent};
            case Edge::Top:
                return {.x = tangent, .y = n - edgeDistance};
            case Edge::Bottom:
                return {.x = tangent, .y = edgeDistance - n};
        }
        return {.x = tangent, .y = edgeDistance - n};
    }

    double edge_normal(const EdgeFrame &frame, Vec2 point) noexcept {
        const double edgeDistance = frame.edge_distance;
        switch (frame.edge) {
            case Edge::Left:
                return edgeDistance + point.x;
            case Edge::Right:
                return edgeDistance - point.x;
            case Edge::Top:
                return edgeDistance + point.y;
            case Edge::Bottom:
                return edgeDistance - point.y;
        }
        return edgeDistance - point.y;
    }

    double edge_tangent(const EdgeFrame &frame, Vec2 point) noexcept {
        return runs_horizontally(frame.edge) ? point.x : point.y;
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): Edge selection preserves tie
    // priority and FP/NaN evaluation order.
    std::optional<EdgeFrame> resolve_edge_frame(const Box &body,
        const Box &capture,
        const Box &screen,
        std::span<const Box> neighbours,
        Edge fallback,
        bool prefer_fallback) noexcept {
        if (!is_usable(body) || !is_usable(capture) || !is_usable(screen)) {
            return std::nullopt;
        }

        constexpr std::array<Edge, 4> kOrder{Edge::Bottom, Edge::Right, Edge::Left, Edge::Top};
        const auto slot = [](auto &values, Edge edge) -> auto & {
            switch (edge) {
                case Edge::Left:
                    return std::get<0>(values);
                case Edge::Right:
                    return std::get<1>(values);
                case Edge::Top:
                    return std::get<2>(values);
                case Edge::Bottom:
                    return std::get<3>(values);
            }
            return std::get<0>(values);
        };
        const double right = screen.x + screen.w;
        const double bottom = screen.y + screen.h;
        const double centreX = body.x + (0.5 * body.w);
        const double centreY = body.y + (0.5 * body.h);
        const auto gap = [&](Edge edge) {
            switch (edge) {
                case Edge::Left:
                    return body.x - screen.x;
                case Edge::Right:
                    return right - (body.x + body.w);
                case Edge::Top:
                    return body.y - screen.y;
                case Edge::Bottom:
                    return bottom - (body.y + body.h);
            }
            return -1.0;
        };
        const auto reach = [&](Edge edge) {
            switch (edge) {
                case Edge::Left:
                    return centreX - screen.x;
                case Edge::Right:
                    return right - centreX;
                case Edge::Top:
                    return centreY - screen.y;
                case Edge::Bottom:
                    return bottom - centreY;
            }
            return std::numeric_limits<double>::infinity();
        };
        const auto valid = [&](Edge edge) { return gap(edge) >= -EDGE_TOLERANCE; };

        // Nearest valid edge among `allowed`; ties within TIE_TOLERANCE go to fallback, then
        // kOrder.
        const auto nearestAmong = [&](const std::array<bool, 4> &allowed) -> std::optional<Edge> {
            const auto isAllowed = [&](Edge edge) { return slot(allowed, edge) && valid(edge); };
            double best = std::numeric_limits<double>::infinity();
            for (const Edge candidate : kOrder) {
                if (isAllowed(candidate)) {
                    best = std::min(best, reach(candidate));
                }
            }
            if (isAllowed(fallback) && reach(fallback) <= best + TIE_TOLERANCE) {
                return fallback;
            }
            for (Edge edge_option : kOrder) {
                if (isAllowed(edge_option) && reach(edge_option) <= best + TIE_TOLERANCE) {
                    return edge_option;
                }
            }
            return std::nullopt;
        };

        // Contact: the body sides touching neighbours point the window at the opposite screen
        // edges.
        std::array<double, 4> contact{};
        for (const Box &neighbour : neighbours) {
            if (!is_usable(neighbour)) {
                continue;
            }
            for (const Edge sideValue : kOrder) {
                slot(contact, sideValue) += contact_length(body, sideValue, neighbour);
            }
        }
        const double most = *std::ranges::max_element(contact);
        const bool anyContact = most > 0.0;
        std::array<bool, 4> candidate{};
        if (anyContact) {
            for (const Edge sideValue : kOrder) {
                if (slot(contact, sideValue) > 0.0 &&
                    slot(contact, sideValue) >= most - TIE_TOLERANCE) {
                    slot(candidate, opposite(sideValue)) = true;
                }
            }
        }

        std::optional<Edge> chosen;
        if (prefer_fallback && valid(fallback)) {
            chosen = fallback;
        } else {
            if (anyContact) {
                chosen = nearestAmong(candidate);
            }
            if (!chosen) {
                chosen = nearestAmong({true, true, true, true});
            }
        }
        if (!chosen) {
            return std::nullopt;
        }

        const Edge edgeValue = *chosen;
        const bool horizontal = runs_horizontally(edgeValue);
        const double ccx = capture.x + (0.5 * capture.w);
        const double ccy = capture.y + (0.5 * capture.h);
        EdgeFrame frame;
        frame.edge = edgeValue;
        switch (edgeValue) {
            case Edge::Left:
                frame.edge_distance = ccx - screen.x;
                break;
            case Edge::Right:
                frame.edge_distance = right - ccx;
                break;
            case Edge::Top:
                frame.edge_distance = ccy - screen.y;
                break;
            case Edge::Bottom:
                frame.edge_distance = bottom - ccy;
                break;
        }
        frame.capture_far = frame.edge_distance + (0.5 * (horizontal ? capture.h : capture.w));
        frame.body_near = std::max(0.0, gap(edgeValue));
        frame.body_far = frame.body_near + (horizontal ? body.h : body.w);
        frame.body_t0 = horizontal ? body.x - ccx : body.y - ccy;
        frame.body_t1 = frame.body_t0 + (horizontal ? body.w : body.h);
        return frame;
    }
}  // namespace hyprimate
