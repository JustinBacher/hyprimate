#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "Check.hpp"
#include "shared/Core.hpp"
#include "window/liquid/EdgeTransition.hpp"
#include "window/liquid/LiquidLifecycle.hpp"
#include "window/liquid/LiquidMesh.hpp"
#include "window/liquid/LiquidPose.hpp"
#include "window/shared/EdgeFrame.hpp"
#include "window/shared/PackageEdgeFrame.hpp"

namespace {

    using hyprimate::Transition;
    using hyprimate::TransitionParams;
    using hyprimate::Vec2;

    constexpr double STRENGTH = 0.65;

    // Task 2: edge selection.
    constexpr hyprimate::Box DEFAULT_SCREEN{.x = 0.0, .y = 0.0, .w = 1920.0, .h = 1080.0};
    hyprimate::Box with_shadow(hyprimate::Box box) {
        return {.x = box.x - 12.0, .y = box.y - 12.0, .w = box.w + 24.0, .h = box.h + 24.0};
    }
    std::optional<hyprimate::Edge> pick(hyprimate::Box body,
        hyprimate::Edge fallback,
        bool first,
        std::span<const hyprimate::Box> neighbours = {},
        hyprimate::Box screen = DEFAULT_SCREEN) {
        const auto frame = hyprimate::resolve_edge_frame(
            body, with_shadow(body), screen, neighbours, fallback, first);
        return frame ? std::optional{frame->edge} : std::nullopt;
    }

    void test_smoothstep_equal_bounds() {
        CHECK(hyprimate::smoothstep(2.0, 2.0, 1.0) == 0.0);
        CHECK(hyprimate::smoothstep(2.0, 2.0, 2.0) == 1.0);
        CHECK(hyprimate::smoothstep(2.0, 2.0, 3.0) == 1.0);
    }

    void test_package_edge_parameter_policy() {
        using namespace hyprimate;
        shader::WindowEdgeFrame rule;
        rule.bounds_parameter = 0;
        rule.fallback.reset();
        rule.side_parameter = 2;
        shader::Values values(3);
        const Box body{200, 100, 300, 200};
        EdgeInput input{
            body, with_shadow(body), {0, 0, 1000, 800}, {40, 30, 900, 700}, {}, Edge::Right, true};
        CHECK(!resolve_package_edge_frame(rule, values, input, true));
        CHECK(!resolve_package_edge_frame(rule, values, input, false));
        rule.fallback_parameter = 1;
        for (int bounds = 0; bounds != 2; ++bounds) {
            values[0].integer = bounds;
            const Box &area = bounds ? input.work_area : input.screen;
            for (int edge = 0; edge != 4; ++edge) {
                values[1].integer = edge;
                const auto frame = resolve_package_edge_frame(rule, values, input, true);
                const auto native = resolve_edge_frame(body,
                    input.capture,
                    area,
                    {},
                    package_edge(static_cast<shader::WindowEdge>(edge)),
                    true);
                CHECK(frame && native && frame->edge == native->edge &&
                      frame->edge_distance == native->edge_distance);
                const std::array<Edge, 4> expectedEdges{
                    Edge::Top, Edge::Bottom, Edge::Left, Edge::Right};
                const std::array<double, 4> expectedScreen{200, 600, 350, 650};
                const std::array<double, 4> expectedWork{170, 530, 310, 590};
                CHECK(frame && frame->edge == expectedEdges[edge] &&
                      frame->edge_distance == (bounds ? expectedWork[edge] : expectedScreen[edge]));
                for (int side = 0; side != 7; ++side) {
                    values[2].integer = side;
                    const auto close = resolve_package_edge_frame(rule, values, input, false);
                    const auto expected = resolve_close_edge_frame(body,
                        input.capture,
                        area,
                        {},
                        package_edge(static_cast<shader::WindowEdge>(edge)),
                        package_close_side(static_cast<shader::WindowCloseSide>(side)),
                        input.origin,
                        true);
                    CHECK(close && expected && close->edge == expected->edge &&
                          close->edge_distance == expected->edge_distance);
                }
            }
        }
        values[0].integer = 1;
        values[1].integer = 2;
        values[2].integer = 2;
        const auto origin = resolve_package_edge_frame(rule, values, input, false);
        CHECK(origin && origin->edge == Edge::Right && origin->edge_distance == 590.0);
        input.origin.reset();
        values[2].integer = 3;
        const auto top = resolve_package_edge_frame(rule, values, input, false);
        CHECK(top && top->edge == Edge::Top && top->edge_distance == 170.0);
        const std::array<Box, 1> neighbour{{{500, 100, 300, 200}}};
        input.neighbours = neighbour;
        input.last_window = false;
        values[0].integer = 0;
        values[1].integer = 1;
        values[2].integer = 0;
        const auto openContact = resolve_package_edge_frame(rule, values, input, true);
        const auto closeContact = resolve_package_edge_frame(rule, values, input, false);
        CHECK(
            openContact && openContact->edge == Edge::Left && openContact->edge_distance == 350.0);
        CHECK(closeContact && closeContact->edge == Edge::Left &&
              closeContact->edge_distance == 350.0);
        values[2].integer = 1;
        const auto nearest = resolve_package_edge_frame(rule, values, input, false);
        CHECK(nearest && nearest->edge == Edge::Top && nearest->edge_distance == 200.0);
    }

    void test_edge_follows_dwindle_splits() {
        using hyprimate::Edge;
        CHECK(pick({24, 24, 1872, 1032}, Edge::Bottom, true) ==
              Edge::Bottom);  // first window: configured side
        CHECK(pick({24, 24, 1872, 1032}, Edge::Left, true) == Edge::Left);
        CHECK(pick({972, 24, 924, 1032}, Edge::Bottom, false) == Edge::Right);  // right half
        CHECK(pick({972, 548, 924, 508}, Edge::Bottom, false) ==
              Edge::Bottom);  // bottom-right quarter
        CHECK(pick({1438, 548, 458, 508}, Edge::Bottom, false) == Edge::Right);  // right eighth
    }

    void test_edge_ties_and_validity() {
        using hyprimate::Edge;
        CHECK(pick({760, 340, 400, 400}, Edge::Top, false) ==
              Edge::Top);  // top/bottom tie -> fallback
        CHECK(pick({760, 340, 400, 400}, Edge::Right, false) ==
              Edge::Bottom);  // fallback not tied -> order
        CHECK(pick({500, 900, 400, 300}, Edge::Bottom, true) ==
              Edge::Left);  // fallback invalid (crosses bottom)
        CHECK(!pick({-10, -10, 1940, 1100}, Edge::Bottom, false));  // crosses every edge
        CHECK(!pick({0, 0, 0, 100}, Edge::Bottom, false));  // unusable
    }

    void test_frame_geometry() {
        const hyprimate::Box body{.x = 972, .y = 548, .w = 924, .h = 508};
        const auto frame = hyprimate::resolve_edge_frame(
            body, with_shadow(body), DEFAULT_SCREEN, {}, hyprimate::Edge::Bottom, false);
        CHECK(frame && frame->edge == hyprimate::Edge::Bottom);
        if (!frame) {
            return;
        }
        // Capture centre (1434, 802): 278 px above the bottom edge; capture half height 266.
        CHECK(std::abs(frame->edge_distance - 278.0) < 1e-9 &&
              std::abs(frame->capture_far - 544.0) < 1e-9);
        CHECK(std::abs(frame->body_near - 24.0) < 1e-9 && std::abs(frame->body_far - 532.0) < 1e-9);
        CHECK(std::abs(frame->body_t0 + 462.0) < 1e-9 && std::abs(frame->body_t1 - 462.0) < 1e-9);
        // The frame maps round-trip, and n grows into the screen.
        const hyprimate::Vec2 point = hyprimate::edge_point(*frame, 40.0, 100.0);
        CHECK(std::abs(hyprimate::edge_normal(*frame, point) - 100.0) < 1e-9 &&
              std::abs(hyprimate::edge_tangent(*frame, point) - 40.0) < 1e-9);
        CHECK(std::abs(point.y - 178.0) < 1e-9);  // 278 - 100, y down from the capture centre
    }

    // close_side = origin: the origin edge wins when valid, otherwise the nearest valid edge.
    void test_origin_edge_when_valid_else_nearest() {
        using hyprimate::Edge;
        CHECK(pick({972, 548, 924, 508}, Edge::Top, true) ==
              Edge::Top);  // body nearest Bottom, origin Top valid
        CHECK(pick({760, 340, 400, 400}, Edge::Left, true) ==
              Edge::Left);  // origin Left valid, Top/Bottom tied
        CHECK(pick({500, 900, 400, 300}, Edge::Bottom, true) ==
              Edge::Left);  // origin Bottom invalid -> nearest (Left)
        CHECK(pick({972, 548, 924, 508}, Edge::Right, true) ==
              Edge::Right);  // origin Right valid though Bottom is nearer
        CHECK(pick({1438, 24, 458, 300}, Edge::Right, true) ==
              Edge::Right);  // origin Right valid (24 px gap)
        CHECK(pick({1000, 24, 300, 300}, Edge::Right, true) ==
              Edge::Right);  // origin Right valid: preferred over nearer Top
        CHECK(pick({1000, 24, 300, 300}, Edge::Left, true) ==
              Edge::Left);  // origin Left valid, preferred
        CHECK(pick({-10, -10, 1940, 1100}, Edge::Right, true) ==
              std::nullopt);  // origin invalid and no valid edge
    }

    // Contact rule: a tiled window emerges from the side away from the neighbours it sits beside.
    constexpr hyprimate::Box WIDE_SCREEN{.x = 0.0, .y = 0.0, .w = 1600.0, .h = 900.0};

    void test_dwindle_contact_keeps_dwindle_edges() {
        using hyprimate::Edge;
        const std::array<hyprimate::Box, 1> leftHalf{{{.x = 24, .y = 24, .w = 924, .h = 1032}}};
        CHECK(pick({972, 24, 924, 1032}, Edge::Bottom, false, leftHalf) ==
              Edge::Right);  // right half beside left half
        const std::array<hyprimate::Box, 1> topRight{{{.x = 972, .y = 24, .w = 924, .h = 508}}};
        CHECK(pick({972, 548, 924, 508}, Edge::Bottom, false, topRight) ==
              Edge::Bottom);  // bottom-right quarter below top-right
        const std::array<hyprimate::Box, 1> bottomRight{
            {{.x = 972, .y = 548, .w = 924, .h = 508}},
        };
        CHECK(pick({972, 24, 924, 508}, Edge::Bottom, false, bottomRight) ==
              Edge::Top);  // top-right quarter above bottom-right
        const std::array<hyprimate::Box, 1> sibling{{{.x = 972, .y = 548, .w = 458, .h = 508}}};
        CHECK(pick({1438, 548, 458, 508}, Edge::Bottom, false, sibling) ==
              Edge::Right);  // right eighth beside its sibling
    }

    void test_scrolling_columns_emerge_away_from_neighbours() {
        using hyprimate::Edge;
        // 1600x900 monitor, full-height columns: gaps_out top 15, bottom 30, sides 30; gaps_in 12.
        const std::array<hyprimate::Box, 1> left{{{.x = 30, .y = 15, .w = 700, .h = 855}}};
        CHECK(pick({742, 15, 800, 855}, Edge::Bottom, false, left, WIDE_SCREEN) ==
              Edge::Right);  // new column right of the left column
        const std::array<hyprimate::Box, 1> right{{{.x = 870, .y = 15, .w = 700, .h = 855}}};
        CHECK(pick({58, 15, 800, 855}, Edge::Bottom, false, right, WIDE_SCREEN) ==
              Edge::Left);  // new column left of the right column
        const std::array<hyprimate::Box, 2> around{
            {{.x = 30, .y = 15, .w = 400, .h = 855}, {.x = 1060, .y = 15, .w = 510, .h = 855}},
        };
        CHECK(pick({442, 15, 600, 855}, Edge::Bottom, false, around, WIDE_SCREEN) ==
              Edge::Left);  // between two columns, nearer Left
        const std::array<hyprimate::Box, 2> arounD2{
            {{.x = 30, .y = 15, .w = 600, .h = 855}, {.x = 1000, .y = 15, .w = 570, .h = 855}},
        };
        CHECK(pick({640, 15, 360, 855}, Edge::Bottom, false, arounD2, WIDE_SCREEN) ==
              Edge::Right);  // between two columns, nearer Right
        CHECK(pick({742, 15, 800, 855}, Edge::Bottom, false, {}, WIDE_SCREEN) ==
              Edge::Top);  // no neighbours: nearest edge
        CHECK(pick({742, 15, 800, 855}, Edge::Top, true, left, WIDE_SCREEN) ==
              Edge::Top);  // first window: side beats contact
    }

    void test_invalid_contact_candidate_falls_back_to_nearest() {
        using hyprimate::Edge;
        // The body crosses the right screen edge, so the Right candidate is invalid; the nearest
        // valid edge is Top.
        const std::array<hyprimate::Box, 1> left{{{.x = 600, .y = 24, .w = 380, .h = 400}}};
        CHECK(pick({1000, 24, 1000, 400}, Edge::Bottom, false, left) == Edge::Top);
        CHECK(pick({1000, 24, 1000, 400}, Edge::Bottom, false) == Edge::Top);
    }

    void test_only_touching_neighbours_count() {
        using hyprimate::Edge;
        const hyprimate::Box body{.x = 972, .y = 548, .w = 924, .h = 508};
        const std::array<hyprimate::Box, 1> gaP64{
            {{.x = 600, .y = 548, .w = 308, .h = 508}},
        };  // facing gap 64 px: counts
        CHECK(pick(body, Edge::Bottom, false, gaP64) == Edge::Right);
        const std::array<hyprimate::Box, 1> gaP100{
            {{.x = 600, .y = 548, .w = 272, .h = 508}},
        };  // facing gap 100 px: ignored
        CHECK(pick(body, Edge::Bottom, false, gaP100) == Edge::Bottom);
        const std::array<hyprimate::Box, 1> aside{
            {{.x = 600, .y = 24, .w = 360, .h = 400}},
        };  // 12 px gap, no vertical overlap: ignored
        CHECK(pick(body, Edge::Bottom, false, aside) == Edge::Bottom);
        const std::array<hyprimate::Box, 1> overlapping{
            {{.x = 1200, .y = 300, .w = 600, .h = 600}},
        };  // floating-like overlap: ignored
        CHECK(pick(body, Edge::Bottom, false, overlapping) == Edge::Bottom);
    }

    void test_fractional_contact_only_selects_opposite_edge() {
        using hyprimate::Edge;
        const hyprimate::Box body{.x = 500, .y = 300, .w = 200, .h = 200};
        const std::array<hyprimate::Box, 1> neighbours{
            {{.x = 699.5, .y = 500, .w = 100, .h = 100}},
        };
        const auto sides = hyprimate::resolve_edge_sides(body, DEFAULT_SCREEN, neighbours);
        CHECK(sides.has(Edge::Top));
        CHECK(!sides.has(Edge::Left));
        CHECK(!sides.has(Edge::Right));
        CHECK(!sides.has(Edge::Bottom));
    }

    // Both materials call this close policy, including an in-place cloth opening's logical origin.
    void test_shared_close_direction_policy() {
        using hyprimate::Box;
        using hyprimate::CloseSide;
        using hyprimate::Edge;
        const Box body{.x = 972, .y = 548, .w = 924, .h = 508};
        const std::array<Box, 1> left{{{.x = 600, .y = 548, .w = 308, .h = 508}}};
        const auto close = [&](CloseSide side, std::optional<Edge> origin = std::nullopt) {
            const auto frame = hyprimate::resolve_close_edge_frame(
                body, with_shadow(body), DEFAULT_SCREEN, left, Edge::Bottom, side, origin);
            return frame ? std::optional{frame->edge} : std::nullopt;
        };
        CHECK(close(CloseSide::Auto) == Edge::Right);
        CHECK(close(CloseSide::Nearest) == Edge::Bottom);  // ignores tiled contact
        CHECK(close(CloseSide::Origin, Edge::Top) == Edge::Top);
        CHECK(close(CloseSide::Origin) == close(CloseSide::Auto));
        const auto last = hyprimate::resolve_close_edge_frame(body,
            with_shadow(body),
            DEFAULT_SCREEN,
            {},
            Edge::Top,
            CloseSide::Auto,
            std::nullopt,
            true);
        CHECK(last && last->edge == Edge::Top);
        const auto nearest = hyprimate::resolve_close_edge_frame(body,
            with_shadow(body),
            DEFAULT_SCREEN,
            {},
            Edge::Top,
            CloseSide::Nearest,
            std::nullopt,
            true);
        CHECK(nearest && nearest->edge == Edge::Bottom);
        for (const auto &[sideValue, edgeValue] : std::array<std::pair<CloseSide, Edge>, 4>{
                 {
                     {CloseSide::Left, Edge::Left},
                     {CloseSide::Right, Edge::Right},
                     {CloseSide::Top, Edge::Top},
                     {CloseSide::Bottom, Edge::Bottom},
                 },
             }) {
            CHECK(close(sideValue) == edgeValue);
            CHECK(close(sideValue, Edge::Top) ==
                  edgeValue);  // an opening origin does not override a fixed direction
        }

        const Box crossingBottom{.x = 500, .y = 900, .w = 400, .h = 300};
        const auto fallback = hyprimate::resolve_close_edge_frame(crossingBottom,
            with_shadow(crossingBottom),
            DEFAULT_SCREEN,
            {},
            Edge::Bottom,
            CloseSide::Bottom);
        CHECK(fallback &&
              fallback->edge == Edge::Left);  // fixed preference invalid: normal resolver fallback
        const auto originFallback = hyprimate::resolve_close_edge_frame(crossingBottom,
            with_shadow(crossingBottom),
            DEFAULT_SCREEN,
            {},
            Edge::Bottom,
            CloseSide::Origin,
            Edge::Bottom);
        CHECK(originFallback && originFallback->edge == Edge::Left);
    }

    void test_close_monitor_and_work_area_bounds() {
        using hyprimate::Box;
        using hyprimate::CloseSide;
        using hyprimate::Edge;
        const Box body{.x = 760, .y = 340, .w = 400, .h = 400};
        const auto screen = hyprimate::resolve_close_edge_frame(
            body, with_shadow(body), DEFAULT_SCREEN, {}, Edge::Bottom, CloseSide::Nearest);
        const auto work = hyprimate::resolve_close_edge_frame(body,
            with_shadow(body),
            {.x = 0, .y = 100, .w = 1920, .h = 980},
            {},
            Edge::Bottom,
            CloseSide::Nearest);
        CHECK(screen && screen->edge == Edge::Bottom);
        CHECK(work && work->edge == Edge::Top);

        // Translating the monitor, window, capture and neighbours must preserve every direction and
        // boundary distance.
        const Box shiftedBody{.x = body.x - 1920, .y = body.y - 200, .w = body.w, .h = body.h};
        for (CloseSide side : {
                 CloseSide::Auto,
                 CloseSide::Nearest,
                 CloseSide::Origin,
                 CloseSide::Top,
                 CloseSide::Bottom,
                 CloseSide::Left,
                 CloseSide::Right,
             }) {
            const auto baseFrame = hyprimate::resolve_close_edge_frame(
                body, with_shadow(body), DEFAULT_SCREEN, {}, Edge::Bottom, side, Edge::Right);
            const auto shiftedFrame = hyprimate::resolve_close_edge_frame(shiftedBody,
                with_shadow(shiftedBody),
                {.x = -1920, .y = -200, .w = 1920, .h = 1080},
                {},
                Edge::Bottom,
                side,
                Edge::Right);
            CHECK(baseFrame && shiftedFrame && baseFrame->edge == shiftedFrame->edge);
            CHECK(baseFrame && shiftedFrame &&
                  std::abs(baseFrame->edge_distance - shiftedFrame->edge_distance) < 1e-9);
        }
        CHECK(!hyprimate::resolve_close_edge_frame(
            body, with_shadow(body), {}, {}, Edge::Bottom, CloseSide::Auto));
        CHECK(!hyprimate::resolve_close_edge_frame({-10, -10, 1940, 1100},
            DEFAULT_SCREEN,
            DEFAULT_SCREEN,
            {},
            Edge::Bottom,
            CloseSide::Right));
    }

    // Bead transitions.
    using hyprimate::EdgeFrame;
    using hyprimate::EdgeTransition;
    using hyprimate::LiquidMesh;
    constexpr double STEP = 1.0 / 240.0;

    EdgeFrame frame_for(hyprimate::Box body,
        hyprimate::Edge fallback = hyprimate::Edge::Bottom,
        bool first = false) noexcept {
        const auto frame = hyprimate::resolve_edge_frame(
            body, with_shadow(body), DEFAULT_SCREEN, {}, fallback, first);
        if (!frame) {
            std::fputs(
                "edge-transition-tests: frame_for could not resolve a valid edge frame\n", stderr);
            std::abort();
        }
        return *frame;
    }
    const EdgeFrame QUARTER = frame_for({.x = 972, .y = 548, .w = 924, .h = 508});  // Bottom edge
    // Capture (decorated + shadow) size of QUARTER: 948 x 532, half extents 474 x 266.
    constexpr Vec2 CAPTURE{.x = 948.0, .y = 532.0};

    // Displayed centre displacement (logical px) from the rest capture centre.
    Vec2 centre_of(const EdgeTransition &transition) {
        return transition.map({.x = 0.0, .y = 0.0}, CAPTURE);
    }

    // Movement-field gain for `mesh` and `edge_transition` at the rest capture size (no grid).
    double fit_gain(const LiquidMesh &mesh,
        const EdgeTransition &edge_transition,
        Vec2 comp = {.x = 1.0, .y = 1.0}) {
        return hyprimate::fit_liquid_pose_gain(
            hyprimate::LiquidPose{
                .mesh = mesh,
                .transition = edge_transition,
                .compensation = comp,
            },
            CAPTURE,
            nullptr);
    }

    // Centre displacement into the screen along the edge normal (0 at rest, negative toward and
    // behind the edge).
    double centre_inward(const EdgeTransition &transition) {
        const Vec2 centre = centre_of(transition);
        const Vec2 inward = hyprimate::inward_normal(transition.frame().edge);
        return (centre.x * inward.x) + (centre.y * inward.y);
    }

    // Displayed n (into the screen) of the body near side at the body's tangential centre.
    double near_side(const EdgeTransition &transition) {
        const EdgeFrame &edge_frame = transition.frame();
        const Vec2 point = hyprimate::edge_point(
            edge_frame, 0.5 * (edge_frame.body_t0 + edge_frame.body_t1), edge_frame.body_near);
        return hyprimate::edge_normal(edge_frame, transition.map(point, CAPTURE));
    }
    double centre_t(const EdgeFrame &frame) {
        return 0.5 * (frame.body_t0 + frame.body_t1);
    }

    void test_open_starts_hidden_and_settles_exactly() {
        EdgeTransition transition;
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        CHECK(transition.active());
        // Hidden start: every capture corner is on the far side of the edge (n <= 0).
        for (const double signX : {-1.0, 1.0}) {
            for (const double signY : {-1.0, 1.0}) {
                CHECK(hyprimate::edge_normal(QUARTER,
                          transition.map({signX * 474.0, signY * 266.0}, CAPTURE)) <= 1e-6);
            }
        }
        const Vec2 first = transition.take_travel();
        CHECK(first.x == 0.0 && first.y == 0.0);  // begin is not travel
        double max_inward = -1e9;
        for (int i = 0; i < 960 && transition.active(); ++i) {
            transition.advance(STEP);
            max_inward = std::max(max_inward, centre_inward(transition));
        }
        CHECK(!transition.active());
        // Exact identity once settled.
        const Vec2 centre = centre_of(transition);
        CHECK(centre.x == 0.0 && centre.y == 0.0);
        CHECK(transition.map({123.0, -45.0}, CAPTURE).x == 123.0 &&
              transition.map({123.0, -45.0}, CAPTURE).y == -45.0);
        CHECK(max_inward > 5.0);  // visible pop overshoot
    }

    // The frame's capture is taken when the open begins, before the shadow reports its extents; the
    // live capture is larger. Once the spring is nearly settled, the window must fill the live
    // capture along the normal, not the frame's.
    void test_open_fills_live_capture_along_normal() {
        EdgeTransition transition;
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        constexpr Vec2 kLive{
            .x = CAPTURE.x,
            .y = CAPTURE.y + 24.0,
        };  // Bottom edge: the normal is vertical
        double worst = 0.0;
        int checked = 0;
        for (int i = 0; i < 960 && transition.active(); ++i) {
            transition.advance(STEP);
            if (i < 240 || !transition.active()) {
                continue;  // from 1 s of 240 Hz steps the spring is within a fraction of a pixel
            }
            const double far = hyprimate::edge_normal(
                QUARTER, transition.map({.x = 0.0, .y = -0.5 * kLive.y}, kLive));
            const double near = hyprimate::edge_normal(
                QUARTER, transition.map({.x = 0.0, .y = 0.5 * kLive.y}, kLive));
            worst = std::max(worst, std::abs((far - near) - kLive.y));
            ++checked;
        }
        CHECK(checked > 0);
        CHECK(worst < 1.0);
    }

    // The map never folds the image: every cell of a 33x33 grid keeps its positive orientation
    // during the open.
    void test_bead_map_does_not_fold() {
        EdgeTransition transition;
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        constexpr int kSide = 33;
        static_assert(kSide > 0 && kSide <= std::numeric_limits<int>::max() / kSide);
        for (int frame = 0; frame < 240 && transition.active(); ++frame) {
            transition.advance(STEP);
            if (!transition.active()) {
                break;
            }
            std::array<std::array<Vec2, kSide>, kSide> mapped{};
            int row_index = 0;
            for (auto &row : mapped) {
                int column_index = 0;
                for (Vec2 &point : row) {
                    const double texU = static_cast<double>(column_index) / (kSide - 1);
                    const double texV = static_cast<double>(row_index) / (kSide - 1);
                    point = transition.map(
                        {.x = (texU - 0.5) * CAPTURE.x, .y = (texV - 0.5) * CAPTURE.y}, CAPTURE);
                    ++column_index;
                }
                ++row_index;
            }
            const auto *bottom = mapped.cbegin();
            ++bottom;
            for (const auto &top : std::span(mapped).first<kSide - 1>()) {
                const auto *top_right = top.cbegin();
                ++top_right;
                const auto *bottom_left = bottom->cbegin();
                for (const Vec2 &top_left : std::span(top).first<kSide - 1>()) {
                    const Vec2 topLeft = top_left;
                    const Vec2 topRight = *top_right;
                    const Vec2 bottomLeft = *bottom_left;
                    const double area = ((topRight.x - topLeft.x) * (bottomLeft.y - topLeft.y)) -
                                        ((topRight.y - topLeft.y) * (bottomLeft.x - topLeft.x));
                    CHECK(area > 0.0);
                    ++top_right;
                    ++bottom_left;
                }
                ++bottom;
            }
        }
    }

    void test_open_edges_point_the_right_way() {
        using hyprimate::Edge;
        const std::array<std::pair<Edge, Vec2>, 4> cases{
            {
                {Edge::Bottom, {.x = 0, .y = 1}},
                {Edge::Top, {.x = 0, .y = -1}},
                {Edge::Left, {.x = -1, .y = 0}},
                {Edge::Right, {.x = 1, .y = 0}},
            },
        };
        for (const auto &[edge, sign] : cases) {
            EdgeTransition transition;
            transition.begin(Transition::Open,
                frame_for({.x = 24, .y = 24, .w = 1872, .h = 1032}, edge, true),
                TransitionParams{},
                STRENGTH);
            const Vec2 centre = centre_of(transition);
            CHECK((centre.x * sign.x) + (centre.y * sign.y) >
                  200.0);  // starts hidden beyond that edge
        }
    }

    // Meniscus during open: the neck attaches, snaps once, and recoils.
    void test_open_neck_attaches_snaps_once_and_recoils() {
        EdgeTransition transition;
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        int snaps = 0;
        bool tucked = false;
        bool saw_zero_after_snap = false;
        bool second_lobe = false;
        double prev_peak = transition.meniscus_peak();
        double prev_near = near_side(transition);
        for (int i = 0; i < 480 && transition.active(); ++i) {
            transition.advance(STEP);
            const double peak = transition.meniscus_peak();
            const double nearSide = near_side(transition);
            CHECK(peak >= 0.0);
            // Tolerance 8 px: the recoil spring legitimately moves ~5 px per substep. Snaps to or
            // from zero (>= Fs+Lp ~ 44 px) still fail.
            CHECK(
                std::abs(peak - prev_peak) <= std::abs(nearSide - prev_near) + 8.0);  // continuous
            if (nearSide >= 0.0 && peak > nearSide + 1.0) {
                tucked = true;  // tip under the window
            }
            if ((tucked && peak < nearSide - 1.0 && snaps == 0) ||
                (snaps == 1 && peak > nearSide + 1.0)) {
                ++snaps;  // Count the initial gap or any forbidden re-attachment.
            }
            if (snaps == 1 && peak == 0.0) {
                saw_zero_after_snap = true;
            }
            if (saw_zero_after_snap && peak > 0.5) {
                second_lobe = true;  // the bar's small rebound bump
            }
            prev_peak = peak;
            prev_near = nearSide;
        }
        CHECK(tucked);
        CHECK(snaps == 1);
        CHECK(second_lobe);
        CHECK(transition.meniscus_peak() == 0.0);
    }

    void test_meniscus_shape_bounds() {
        EdgeTransition transition;
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        for (int i = 0; i < 240 && transition.active(); ++i) {
            transition.advance(STEP);
            const double low = transition.meniscus_low();
            const double high = transition.meniscus_high();
            CHECK(low <= high);
            CHECK(transition.meniscus(low - 1.0) == 0.0 && transition.meniscus(high + 1.0) == 0.0);
            for (int sample = 0; sample <= 64; ++sample) {
                CHECK(transition.meniscus(low + ((high - low) * sample / 64.0)) <=
                      transition.meniscus_peak() + 1e-9);
            }
            CHECK(transition.meniscus(centre_t(QUARTER)) ==
                  transition.meniscus_peak());  // peak at the window centre column
        }
    }

    // Refresh-rate agreement.
    void test_open_agrees_across_refresh_rates() {
        EdgeTransition at240_hz;
        EdgeTransition at144_hz;
        at240_hz.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        at144_hz.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        for (int k = 1; k <= 24; ++k) {  // compare every 1/48 s for 0.5 s
            for (int i = 0; i < 5; ++i) {
                at240_hz.advance(1.0 / 240.0);  // 240 Hz-equivalent chunks (60 Hz = 4 of these)
            }
            for (int i = 0; i < 3; ++i) {
                at144_hz.advance(1.0 / 144.0);
            }
            CHECK(std::abs(centre_of(at240_hz).y - centre_of(at144_hz).y) < 0.5);
            CHECK(std::abs(at240_hz.meniscus_peak() - at144_hz.meniscus_peak()) < 0.5);
        }
    }

    // Movement-field feed: summed travel over the open equals the centre's total inward
    // displacement.
    void test_open_travel_sums_to_centre_displacement() {
        EdgeTransition transition;
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        const Vec2 inward = hyprimate::inward_normal(QUARTER.edge);
        const double start = centre_inward(transition);
        double sum = 0.0;
        for (int i = 0; i < 960 && transition.active(); ++i) {
            transition.advance(STEP);
            const Vec2 travel = transition.take_travel();
            sum += (travel.x * inward.x) + (travel.y * inward.y);
        }
        CHECK(std::abs(sum - (0.0 - start)) < 0.5);  // from the start displacement back to rest
    }

    // Close.
    // Substep of the drain from rest at defaults (0.46 s): no liquid before it.
    constexpr int DRAIN_SUBSTEP = 111;

    void test_close_from_rest_drains_into_the_edge() {
        EdgeTransition transition;
        transition.begin(Transition::Close, QUARTER, TransitionParams{}, STRENGTH);
        CHECK(transition.active() && std::abs(centre_of(transition).x) < 1e-9 &&
              std::abs(centre_of(transition).y) < 1e-9);
        double prev = centre_inward(transition);
        for (int i = 0; i < 480 && transition.active(); ++i) {
            transition.advance(STEP);
            if (!transition.active()) {
                break;
            }
            CHECK(centre_inward(transition) <= prev + 1e-9);
            prev = centre_inward(transition);  // always toward the edge
        }
        CHECK(transition.closed());
        CHECK(transition.meniscus_peak() == 0.0);
    }

    // Shrinking into a bead must not brake to a hover before the dive.
    void test_close_keeps_moving_through_the_shrink() {
        for (const double momentumValue : {0.0, 0.5, 1.0}) {
            EdgeTransition transition;
            transition.begin(Transition::Close,
                QUARTER,
                TransitionParams{.momentum = momentumValue},
                STRENGTH,
                false);
            double previous_travel = 0.0;
            bool continuous = true;
            for (int i = 0; i < 100; ++i) {
                transition.advance(STEP);
                const Vec2 travel = transition.take_travel();
                const Vec2 inward = hyprimate::inward_normal(QUARTER.edge);
                const double outward = -((travel.x * inward.x) + (travel.y * inward.y));
                if (i >= 24) {
                    continuous = continuous && outward > 0.0 && outward >= 0.95 * previous_travel;
                }
                previous_travel = outward;
            }
            CHECK(continuous);
        }
    }

    void test_close_continues_an_interrupted_open() {
        EdgeTransition transition;
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        for (int i = 0; i < 30; ++i) {
            transition.advance(STEP);
        }
        const Vec2 before = centre_of(transition);
        const double peakBefore = transition.meniscus_peak();
        const auto other = frame_for({.x = 24, .y = 24, .w = 900, .h = 500},
            hyprimate::Edge::Left,
            true);  // different edge: ignored
        transition.begin(Transition::Close, other, TransitionParams{}, STRENGTH);
        CHECK(transition.frame().edge == hyprimate::Edge::Bottom);
        CHECK(std::abs(centre_of(transition).x - before.x) < 1e-9 &&
              std::abs(centre_of(transition).y - before.y) < 1e-9);
        CHECK(std::abs(transition.meniscus_peak() - peakBefore) <
              1e-9);  // Open->Close begin is continuous
        for (int i = 0; i < 480 && transition.active(); ++i) {
            transition.advance(STEP);
        }
        CHECK(transition.closed());
    }

    void test_interrupted_open_preserves_bead_with_different_strength() {
        EdgeTransition transition;
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, 0.65);
        const Vec2 beforeHalf = transition.bead_half(CAPTURE);
        const Vec2 beforePoint = transition.map({.x = CAPTURE.x / 2, .y = 0}, CAPTURE);
        transition.begin(Transition::Close, QUARTER, TransitionParams{}, 0.2);
        const Vec2 afterHalf = transition.bead_half(CAPTURE);
        const Vec2 afterPoint = transition.map({.x = CAPTURE.x / 2, .y = 0}, CAPTURE);
        CHECK(std::abs(beforeHalf.x - afterHalf.x) < 1e-9);
        CHECK(std::abs(beforeHalf.y - afterHalf.y) < 1e-9);
        CHECK(std::abs(beforePoint.x - afterPoint.x) < 1e-9);
        CHECK(std::abs(beforePoint.y - afterPoint.y) < 1e-9);
    }

    void test_asymmetric_capture_travel_tracks_both_centre_axes() {
        EdgeFrame frame = QUARTER;
        frame.body_t0 += 40.0;
        frame.body_t1 += 40.0;
        EdgeTransition transition;
        transition.begin(Transition::Open, frame, TransitionParams{}, STRENGTH);
        Vec2 previous = transition.bead_centre();
        bool moved_tangentially = false;
        bool travel_matches = true;
        for (int i = 0; i < 240 && transition.active(); ++i) {
            transition.advance(STEP);
            if (!transition.active()) {
                break;
            }
            const Vec2 centre = transition.bead_centre();
            const Vec2 travel = transition.take_travel();
            moved_tangentially |= std::abs(centre.x - previous.x) > 1e-8;
            travel_matches &= std::abs(travel.x - (centre.x - previous.x)) < 1e-9 &&
                              std::abs(travel.y - (centre.y - previous.y)) < 1e-9;
            previous = centre;
        }
        CHECK(moved_tangentially);
        CHECK(travel_matches);
    }

    // A close from rest shows no liquid until the drain (0.46 s at default elasticity = substep
    // 111).
    void test_close_from_rest_has_no_liquid_before_drain() {
        constexpr int kDrainStep = 111;
        EdgeTransition transition;
        transition.begin(Transition::Close, QUARTER, TransitionParams{}, STRENGTH);
        for (int i = 1; i < kDrainStep && transition.active(); ++i) {
            transition.advance(STEP);
            CHECK(transition.meniscus_peak() == 0.0);
        }
    }

    // Close momentum changes the dive even when no opening was interrupted.
    void test_close_momentum_changes_dive() {
        EdgeTransition low;
        EdgeTransition high;
        low.begin(Transition::Close, QUARTER, TransitionParams{.momentum = 0.0}, STRENGTH, false);
        high.begin(Transition::Close, QUARTER, TransitionParams{.momentum = 1.0}, STRENGTH, false);
        for (int i = 0; i < 90; ++i) {
            low.advance(STEP);
            high.advance(STEP);
        }
        const double lowNormal =
            hyprimate::edge_normal(QUARTER, low.map({.x = 0, .y = 0}, CAPTURE));
        const double highNormal =
            hyprimate::edge_normal(QUARTER, high.map({.x = 0, .y = 0}, CAPTURE));
        CHECK(highNormal < lowNormal);
    }

    // A window whose real box follows the pop-out must sit exactly where the outline map puts the
    // capture's extremes, on every step, and be the rest box once the open has settled.
    void test_bead_box_matches_map() {
        EdgeTransition transition;
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        double worst = 0.0;
        for (int i = 0; i < 960 && transition.active(); ++i) {
            transition.advance(STEP);
            if (!transition.active()) {
                break;
            }
            const Vec2 beadCentre = transition.bead_centre();
            const Vec2 beadHalf = transition.bead_half(CAPTURE);
            const Vec2 top = transition.map({.x = 0.0, .y = -0.5 * CAPTURE.y}, CAPTURE);
            const Vec2 bottom = transition.map({.x = 0.0, .y = 0.5 * CAPTURE.y}, CAPTURE);
            const Vec2 left = transition.map({.x = -0.5 * CAPTURE.x, .y = 0.0}, CAPTURE);
            const Vec2 right = transition.map({.x = 0.5 * CAPTURE.x, .y = 0.0}, CAPTURE);
            worst = std::max({
                worst,
                std::abs(top.y - (beadCentre.y - beadHalf.y)),
                std::abs(bottom.y - (beadCentre.y + beadHalf.y)),
                std::abs(left.x - (beadCentre.x - beadHalf.x)),
                std::abs(right.x - (beadCentre.x + beadHalf.x)),
            });
        }
        CHECK(worst < 1e-6);
        const Vec2 centre = transition.bead_centre();
        const Vec2 halfSize = transition.bead_half(CAPTURE);
        CHECK(centre.x == 0.0 && centre.y == 0.0);
        CHECK(halfSize.x == 0.5 * CAPTURE.x && halfSize.y == 0.5 * CAPTURE.y);
    }

    // Movement-field guard: idle and settled meshes give 1; a moving mesh gives a power-of-two gain
    // in [0, 1].
    void test_displacement_gain_guard() {
        EdgeTransition idle;
        LiquidMesh fresh;
        CHECK(fresh.settled());
        CHECK(fit_gain(fresh, idle) == 1.0);

        EdgeTransition transition;
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        CHECK(fit_gain(fresh, transition) == 1.0);  // settled mesh: no gain reduction

        LiquidMesh moving;
        moving.record_translation({.x = 40.0, .y = 0.0}, CAPTURE, STRENGTH);
        for (int i = 0; i < 24; ++i) {
            moving.advance(STEP, CAPTURE);
        }
        const double gain = fit_gain(moving, transition);
        CHECK(gain >= 0.0 && gain <= 1.0);
        if (gain > 0.0) {
            CHECK(std::abs(std::log2(gain) - std::round(std::log2(gain))) < 1e-9);  // halvings of 1
        }
    }

    // Render mesh the renderer draws at displacement gain g, filled through the same LiquidPose
    // path. Output is in logical px (unit output device), so triangle-area ratios equal those in
    // device px.
    struct RenderCompensation {
        Vec2 value;
    };

    std::vector<hyprimate::LiquidVertex> render_mesh(const EdgeTransition &edge_transition,
        const LiquidMesh &mesh,
        double gain,
        Vec2 size,
        RenderCompensation compensation) {
        hyprimate::LiquidPose pose{
            .mesh = mesh,
            .transition = edge_transition,
            .compensation = compensation.value,
        };
        pose.displacement_gain = gain;
        hyprimate::LiquidPoseGrid grid;
        std::vector<hyprimate::LiquidVertex> out;
        const hyprimate::Box logical{.x = 0.0, .y = 0.0, .w = size.x, .h = size.y};
        hyprimate::fill_liquid_render_mesh(pose,
            logical,
            1.0,
            hyprimate::Box{.x = 0.0, .y = 0.0, .w = 1.0, .h = 1.0},
            Vec2{.x = 0.0, .y = 0.0},
            size,
            grid,
            out);
        return out;
    }

    // Smallest triangle-area ratio (moved / gain-0) over the emitted render mesh. A ratio under 0.2
    // is a fold that pinches the window.
    double min_render_ratio(const EdgeTransition &transition,
        const LiquidMesh &mesh,
        double gain,
        Vec2 size,
        Vec2 centre) {
        const auto baseValue = render_mesh(transition, mesh, 0.0, size, RenderCompensation{centre});
        const auto moved = render_mesh(transition, mesh, gain, size, RenderCompensation{centre});
        const auto area = [](const hyprimate::LiquidVertex &first,
                              const hyprimate::LiquidVertex &box,
                              const hyprimate::LiquidVertex &third) {
            return ((static_cast<double>(box.x) - first.x) *
                       (static_cast<double>(third.y) - first.y)) -
                   ((static_cast<double>(box.y) - first.y) *
                       (static_cast<double>(third.x) - first.x));
        };
        double worst = 1.0;
        auto base = baseValue.cbegin();
        for (std::size_t triangle = 0; triangle + 2 < baseValue.size();
            triangle += 3) {  // six vertices per cell: two triangles of three
            const auto &base_first = *base++;
            const auto &base_second = *base++;
            const auto &base_third = *base++;
            const double ref = area(base_first, base_second, base_third);
            if (std::abs(ref) < 1e-9) {
                continue;  // degenerate at rest: nothing to fold
            }
            worst = std::min(
                worst, area(moved[triangle], moved[triangle + 1], moved[triangle + 2]) / ref);
        }
        return worst;
    }

    // Regression for the renderer-order fold: the gain must keep every triangle >= 20% of its
    // gain-0 area at any open scale.
    void test_displacement_gain_keeps_triangles_when_compensated() {
        hyprimate::LiquidLifecycle lifecycle({}, 0);
        auto &mesh = lifecycle.mesh;
        auto &transition = lifecycle.transition;
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        for (int i = 0; i < 60 && transition.active(); ++i) {
            transition.advance(STEP);  // mid-grow
        }
        for (int i = 0; i < 12; ++i) {
            mesh.record_translation({.x = -60.0, .y = 0.0}, CAPTURE, STRENGTH);
            mesh.advance(STEP, CAPTURE);
        }
        for (const double compensationValue : {1.0, 1.5, 2.0}) {
            const Vec2 comp{.x = compensationValue, .y = compensationValue};
            lifecycle.compensation = comp;
            const auto fitted = lifecycle.fit_pose(CAPTURE);
            const double gain = fitted.displacement_gain;
            CHECK(gain < 1.0);
            CHECK(min_render_ratio(transition, mesh, gain, CAPTURE, comp) >= 0.2 - 1e-9);
            CHECK(!lifecycle.grid.stale);
            hyprimate::LiquidPoseGrid fresh;
            hyprimate::refresh_liquid_pose_grid(fitted, CAPTURE, fresh);
            CHECK(std::equal(lifecycle.grid.offsets.begin(),
                lifecycle.grid.offsets.end(),
                fresh.offsets.begin(),
                [](Vec2 a, Vec2 b) { return a.x == b.x && a.y == b.y; }));
        }
    }

    // Closing from rest returns the dive's final travel when it reaches Closed; nothing is returned
    // afterwards.
    void test_close_returns_final_travel() {
        EdgeTransition transition;
        transition.begin(Transition::Close, QUARTER, TransitionParams{}, STRENGTH, false);
        const Vec2 inward = hyprimate::inward_normal(QUARTER.edge);
        bool saw_closed = false;
        double closing_travel = 0.0;
        for (int i = 0; i < 480 && transition.active(); ++i) {
            transition.advance(STEP);
            const bool reached = transition.closed();
            const Vec2 travel = transition.take_travel();
            if (reached && !saw_closed) {
                saw_closed = true;
                closing_travel = (travel.x * inward.x) + (travel.y * inward.y);
            }
        }
        CHECK(saw_closed);
        CHECK(std::abs(closing_travel) > 1e-3);
        const Vec2 after = transition.take_travel();
        CHECK(after.x == 0.0 && after.y == 0.0);
    }

    // Close begun on the same substep as an open: the open's neck is still hidden, so there is no
    // liquid until the drain.
    void test_close_after_open_begin_has_no_liquid() {
        EdgeTransition transition;
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        transition.begin(Transition::Close, QUARTER, TransitionParams{}, STRENGTH);
        CHECK(transition.meniscus_peak() == 0.0);
        for (int i = 1; i < DRAIN_SUBSTEP && transition.active(); ++i) {
            transition.advance(STEP);
            CHECK(transition.meniscus_peak() == 0.0);
        }
    }

    constexpr double BEAD_RADIUS = 0.14 * 508.0;  // QUARTER bead radius (px)

    struct MeniscusPeak {
        double value;
    };

    // Local maxima of the meniscus above 5% of `peak`, sampled every 0.02 r across +-2 r of the
    // window centre `centre`.
    std::vector<double> lobe_centres(
        const EdgeTransition &transition, double centre, MeniscusPeak peak) {
        constexpr int kHalf = 100;
        std::vector<double> heights((2 * kHalf) + 1);
        int sample = -kHalf;
        for (double &height : heights) {
            height = transition.meniscus(centre + (sample * 0.02 * BEAD_RADIUS));
            ++sample;
        }
        std::vector<double> centres;
        auto previous = heights.cbegin();
        auto next = heights.cbegin();
        ++next;
        ++next;
        int sample_index = 1;
        for (const double heightValue : std::span(heights).subspan(1, heights.size() - 2)) {
            if (heightValue > 0.05 * peak.value && heightValue > *previous &&
                heightValue >= *next) {
                centres.push_back(centre + ((sample_index - kHalf) * 0.02 * BEAD_RADIUS));
            }
            ++previous;
            ++next;
            ++sample_index;
        }
        return centres;
    }

    // After the drain the splash rises as a single bump centred where the window went under (no
    // side ripples), then returns to exactly zero and the transition is closed.
    void test_close_splash_after_drain() {
        EdgeTransition transition;
        transition.begin(Transition::Close, QUARTER, TransitionParams{}, STRENGTH);
        const double centre = centre_t(QUARTER);
        double splash_peak = 0.0;
        double prev_peak = 0.0;
        double prev_near = near_side(transition);
        int first_splash = -1;
        int last_splash = -1;
        bool one_centred_lobe = false;
        for (int i = 1; i <= 600 && transition.active(); ++i) {
            transition.advance(STEP);
            const double peak = transition.meniscus_peak();
            const double nearSide = near_side(transition);
            CHECK(std::abs(peak - prev_peak) <= std::abs(nearSide - prev_near) + 8.0);
            prev_peak = peak;
            prev_near = nearSide;
            if (peak > 0.0) {
                if (first_splash < 0) {
                    first_splash = i;
                }
                last_splash = i;
            }
            if (peak > splash_peak) {
                splash_peak = peak;
                const auto lobes = lobe_centres(transition, centre, MeniscusPeak{peak});
                one_centred_lobe =
                    lobes.size() == 1 && std::abs(lobes.front() - centre) < 0.1 * BEAD_RADIUS;
            }
        }
        CHECK(splash_peak > 0.3 * BEAD_RADIUS);
        CHECK(one_centred_lobe);
        CHECK(first_splash >= DRAIN_SUBSTEP);
        CHECK(last_splash - first_splash >= 95 &&
              last_splash - first_splash <= 110);  // 0.42 s = ~101 substeps
        CHECK(transition.meniscus_peak() == 0.0);
        CHECK(transition.closed());
    }

    // closeSplash = false: no liquid at any time, and the transition is closed by the drain.
    void test_close_splash_off_leaves_no_liquid() {
        EdgeTransition transition;
        transition.begin(Transition::Close, QUARTER, TransitionParams{}, STRENGTH, false);
        int closed_at = -1;
        for (int i = 1; i <= 480 && transition.active(); ++i) {
            transition.advance(STEP);
            CHECK(transition.meniscus_peak() == 0.0);
            if (transition.closed() && closed_at < 0) {
                closed_at = i;
            }
        }
        CHECK(closed_at == DRAIN_SUBSTEP);
    }

    // A close interrupting an opening with a visible neck: the liquid snaps into the recoil within
    // the continuity tolerance, decays away, and only then does the splash rise.
    void test_close_interrupting_open_neck_decays_then_splashes() {
        EdgeTransition transition;
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        for (int i = 0; i < 240 && transition.active() && transition.meniscus_peak() < 5.0; ++i) {
            transition.advance(STEP);
        }
        CHECK(transition.meniscus_peak() >= 5.0);
        transition.begin(Transition::Close, QUARTER, TransitionParams{}, STRENGTH);
        double prev_peak = transition.meniscus_peak();
        double prev_near = near_side(transition);
        bool saw_quiet = false;
        bool splash_after_quiet = false;
        for (int i = 0; i < 960 && transition.active(); ++i) {
            transition.advance(STEP);
            const double peak = transition.meniscus_peak();
            const double nearSide = near_side(transition);
            CHECK(std::abs(peak - prev_peak) <= std::abs(nearSide - prev_near) + 8.0);
            prev_peak = peak;
            prev_near = nearSide;
            if (peak <= 0.5) {
                saw_quiet = true;
            } else if (saw_quiet && peak > 0.3 * BEAD_RADIUS) {
                splash_after_quiet = true;
            }
        }
        CHECK(saw_quiet && splash_after_quiet);
        CHECK(transition.closed());
    }

    // The splash agrees between 60 Hz and 144 Hz frame clocks within 0.5 px, sampled every 1/12 s.
    void test_close_splash_agrees_across_refresh_rates() {
        EdgeTransition at60_hz;
        EdgeTransition at144_hz;
        at60_hz.begin(Transition::Close, QUARTER, TransitionParams{}, STRENGTH);
        at144_hz.begin(Transition::Close, QUARTER, TransitionParams{}, STRENGTH);
        for (int k = 1; k <= 12; ++k) {
            for (int i = 0; i < 5; ++i) {
                at60_hz.advance(1.0 / 60.0);
            }
            for (int i = 0; i < 12; ++i) {
                at144_hz.advance(1.0 / 144.0);
            }
            CHECK(std::abs(at60_hz.meniscus_peak() - at144_hz.meniscus_peak()) < 0.5);
        }
    }

    void test_duration_retimes_the_visible_transition() {
        for (const Transition kind : {Transition::Open, Transition::Close}) {
            EdgeTransition quick;
            EdgeTransition slow;
            quick.begin(kind, QUARTER, TransitionParams{.duration_ms = 125.5}, STRENGTH);
            slow.begin(kind, QUARTER, TransitionParams{.duration_ms = 2008.0}, STRENGTH);
            const auto start = quick.bead_centre();
            quick.advance(0.06275);
            for (int i = 0; i < 8; ++i) {
                slow.advance(0.1255);
            }
            CHECK(quick.active() && slow.active());
            CHECK(quick.bead_centre().y != start.y);
            CHECK(std::abs(quick.bead_centre().y - slow.bead_centre().y) < 1e-8);
            CHECK(std::abs(quick.meniscus_peak() - slow.meniscus_peak()) < 1e-8);
            CHECK(!quick.advance(0.06275));
            CHECK(quick.closed() == (kind == Transition::Close));
            for (int i = 0; i < 8; ++i) {
                slow.advance(0.1255);
            }
            CHECK(!slow.active() && slow.closed() == quick.closed());
        }
    }

    // With a requested duration, begin() probes the whole settling trajectory before playing it.
    // That probe must be bounded: a huge finite frame whose centre arithmetic leaves the finite
    // domain refuses (idle/reset, like invalid input) instead of counting without bound, while
    // the slowest legitimate damping on a normal frame still settles and plays to its terminal.
    void test_requested_duration_probe_is_bounded() {
        EdgeFrame huge = QUARTER;
        huge.edge_distance = 1.7e308;
        huge.capture_far = 1.75e308;
        huge.body_near = 1.68e308;
        huge.body_far = 1.72e308;

        // Loose momentum overshoots the normal spread to ~1.16, so edge_distance * spread passes
        // the double range during the probe.
        EdgeTransition opening;
        opening.begin(Transition::Open,
            huge,
            TransitionParams{.momentum = 1.0, .duration_ms = 500.0},
            STRENGTH);
        CHECK(!opening.active());
        CHECK(!opening.closed());
        CHECK(
            opening.map({0.0, 0.0}, CAPTURE).x == 0.0 && opening.map({0.0, 0.0}, CAPTURE).y == 0.0);
        CHECK(std::isfinite(opening.bead_centre().x) && std::isfinite(opening.bead_centre().y));
        CHECK(opening.meniscus_peak() == 0.0);

        // The same frame closing interpolates towards the edge inside the finite range and
        // finishes closed on the requested clock.
        EdgeTransition closing;
        closing.begin(Transition::Close,
            huge,
            TransitionParams{.momentum = 1.0, .duration_ms = 500.0},
            STRENGTH);
        CHECK(closing.active());
        for (int i = 0; i < 4; ++i) {
            closing.advance(0.125);
        }
        CHECK(!closing.active());
        CHECK(closing.closed());

        // Slowest legitimate settling (elasticity 0, momentum 1) on a normal frame is far below
        // the probe ceiling: both kinds settle and reach their terminal states.
        for (const Transition kind : {Transition::Open, Transition::Close}) {
            EdgeTransition slow;
            slow.begin(kind,
                QUARTER,
                TransitionParams{.elasticity = 0.0, .momentum = 1.0, .duration_ms = 750.0},
                STRENGTH);
            CHECK(slow.active());
            for (int i = 0; i < 6; ++i) {
                slow.advance(0.125);
            }
            CHECK(!slow.active());
            CHECK(slow.closed() == (kind == Transition::Close));
        }
    }

    void test_tangential_midpoint_numeric_domain() {
        const double nanValue = std::numeric_limits<double>::quiet_NaN();
        const double inf = std::numeric_limits<double>::infinity();
        for (const double endpoint : {nanValue, inf, -inf}) {
            EdgeFrame frame = QUARTER;
            frame.body_t0 = endpoint;
            EdgeTransition transition;
            transition.begin(Transition::Open, frame, TransitionParams{}, STRENGTH);
            CHECK(!transition.active());
        }

        // Both positive and negative endpoints can overflow their sum even though their
        // midpoint and difference are representable. The close starts at full spread, where
        // an infinite midpoint multiplied by zero would still contaminate the map.
        for (const auto &[t0, t1, centre] : std::array<std::array<double, 3>, 3>{{
                 {1e308, 1.1e308, 1.05e308},
                 {-1.1e308, -1e308, -1.05e308},
                 {0.0, std::numeric_limits<double>::denorm_min(), 0.0},
             }}) {
            EdgeFrame frame = QUARTER;
            frame.body_t0 = t0;
            frame.body_t1 = t1;
            for (const Transition kind : {Transition::Open, Transition::Close}) {
                EdgeTransition transition;
                transition.begin(kind, frame, TransitionParams{}, STRENGTH);
                CHECK(transition.active());
                const Vec2 bead = transition.bead_centre();
                const Vec2 mapped = transition.map({0.0, 0.0}, CAPTURE);
                CHECK(std::isfinite(bead.x) && std::isfinite(bead.y));
                CHECK(std::isfinite(mapped.x) && std::isfinite(mapped.y));
                CHECK(bead.x == (kind == Transition::Open ? centre : 0.0));
                CHECK(mapped.x == (kind == Transition::Open ? centre : 0.0));
                CHECK(std::isfinite(transition.meniscus_low()));
                CHECK(std::isfinite(transition.meniscus_high()));
            }
        }
    }

    // Invalid input.
    void test_invalid_inputs() {
        constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
        EdgeTransition transition;
        transition.begin(Transition::Open, EdgeFrame{}, TransitionParams{}, STRENGTH);
        CHECK(!transition.active());
        transition.begin(Transition::Open, QUARTER, TransitionParams{.elasticity = kNaN}, STRENGTH);
        CHECK(!transition.active());
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, 0.0);
        CHECK(!transition.active());
        transition.begin(Transition::Open, QUARTER, TransitionParams{}, STRENGTH);
        transition.advance(kNaN);
        CHECK(!transition.active() && !transition.closed());
        CHECK(transition.map({0.0, 0.0}, CAPTURE).x == 0.0 &&
              transition.map({0.0, 0.0}, CAPTURE).y == 0.0);
        transition.begin(Transition::Close, QUARTER, TransitionParams{}, STRENGTH);
        transition.advance(0.3);
        CHECK(transition.closed());
        transition.begin(Transition::Close, EdgeFrame{}, TransitionParams{}, STRENGTH);
        CHECK(!transition.active() && !transition.closed());
    }

}  // namespace

int main() try {
    test_smoothstep_equal_bounds();
    test_package_edge_parameter_policy();
    test_edge_follows_dwindle_splits();
    test_edge_ties_and_validity();
    test_frame_geometry();
    test_origin_edge_when_valid_else_nearest();
    test_dwindle_contact_keeps_dwindle_edges();
    test_scrolling_columns_emerge_away_from_neighbours();
    test_invalid_contact_candidate_falls_back_to_nearest();
    test_only_touching_neighbours_count();
    test_fractional_contact_only_selects_opposite_edge();
    test_shared_close_direction_policy();
    test_close_monitor_and_work_area_bounds();
    test_open_starts_hidden_and_settles_exactly();
    test_open_fills_live_capture_along_normal();
    test_bead_map_does_not_fold();
    test_open_edges_point_the_right_way();
    test_open_neck_attaches_snaps_once_and_recoils();
    test_bead_box_matches_map();
    test_meniscus_shape_bounds();
    test_open_agrees_across_refresh_rates();
    test_open_travel_sums_to_centre_displacement();
    test_close_from_rest_drains_into_the_edge();
    test_close_keeps_moving_through_the_shrink();
    test_close_continues_an_interrupted_open();
    test_interrupted_open_preserves_bead_with_different_strength();
    test_asymmetric_capture_travel_tracks_both_centre_axes();
    test_close_from_rest_has_no_liquid_before_drain();
    test_close_momentum_changes_dive();
    test_displacement_gain_guard();
    test_displacement_gain_keeps_triangles_when_compensated();
    test_close_returns_final_travel();
    test_close_after_open_begin_has_no_liquid();
    test_close_splash_after_drain();
    test_close_splash_off_leaves_no_liquid();
    test_close_interrupting_open_neck_decays_then_splashes();
    test_close_splash_agrees_across_refresh_rates();
    test_duration_retimes_the_visible_transition();
    test_requested_duration_probe_is_bounded();
    test_tangential_midpoint_numeric_domain();
    test_invalid_inputs();
    return g_failures == 0 ? 0 : 1;
} catch (...) {
    std::fputs("edge-transition-tests: unexpected exception\n", stderr);
    std::abort();
}
