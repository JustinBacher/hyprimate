#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

#include "Check.hpp"
#include "SyncClothOracle.hpp"
#include "shared/Core.hpp"
#include "window/shared/SheetFrame.hpp"

namespace {
    using namespace hyprimate;
    constexpr Box WINDOW{.x = 100, .y = 50, .w = 1000, .h = 700};
    constexpr Box SCREEN{.x = -300, .y = -200, .w = 1920, .h = 1200};
    constexpr int GRID = SHEET_CELLS + 1;
    // Full worker recordings may take longer under instrumentation. This only bounds stalls.
    constexpr double RECORDING_DEADLINE_SECONDS = 120.0;
    ClothParams params() {
        return {.duration = 0.8, .flutter = 0.5, .shading = 0.7, .variation = 0.5};
    }
    struct Pose {
        SheetGrid p{}, v{};
    };
    Pose pose(const SyncClothOracle &cloth) {
        Pose result;
        cloth.sample_vertices(result.p, result.v);
        const auto finite = [](const Vec3 &vertex) {
            return std::isfinite(vertex.x) && std::isfinite(vertex.y) && std::isfinite(vertex.z);
        };
        CHECK(std::ranges::all_of(result.p, finite));
        CHECK(std::ranges::all_of(result.v, finite));
        return result;
    }
    double delta(const SheetGrid &first, const SheetGrid &second) {
        double max_delta = 0;
        const auto *other = second.begin();
        for (const auto &vertex : first) {
            const auto &other_vertex = *other++;
            max_delta = std::max({
                max_delta,
                std::abs(vertex.x - other_vertex.x),
                std::abs(vertex.y - other_vertex.y),
                std::abs(vertex.z - other_vertex.z),
            });
        }
        return max_delta;
    }
    void advance(SyncClothOracle &cloth, double seconds, double step = 1.0 / 144) {
        while (seconds > 1e-12 && cloth.active()) {
            const double stepSeconds = std::min(step, seconds);
            cloth.advance(stepSeconds);
            seconds -= stepSeconds;
        }
    }
    SyncClothOracle open(ClothParams options = params(), std::uint64_t seed = 7) {
        SyncClothOracle cloth;
        cloth.begin(Transition::Open, options, seed, WINDOW, {});
        CHECK(cloth.wait_for_recording(RECORDING_DEADLINE_SECONDS));
        return cloth;
    }
    SyncClothOracle close(Edge edge, ClothParams options = params()) {
        SyncClothOracle cloth;
        cloth.begin(Transition::Close,
            options,
            3,
            WINDOW,
            {},
            ClothCloseGeometry{.edge = edge, .screen = SCREEN});
        CHECK(cloth.wait_for_recording(RECORDING_DEADLINE_SECONDS));
        return cloth;
    }
    void opening_settles_flat() {
        auto material = params();
        material.flutter = 0;
        auto cloth = open(material);
        CHECK(cloth.opacity() == 1);
        advance(cloth, .85);
        CHECK(!cloth.active() && !cloth.closed() && cloth.opacity() == 1);
        hyprimate::SheetFrame frame;
        cloth.frame({.x = WINDOW.w, .y = WINDOW.h}, frame);
        std::size_t vertex = 0;
        for (const auto &position : frame.position) {
            const auto texCoord = hyprimate::sheet_uv(vertex++);
            CHECK(position.x == texCoord.x - 0.5 && position.y == texCoord.y - 0.5);
        }
        for (const auto &shade : frame.shade) {
            for (const float shadeValue : shade) {
                CHECK(shadeValue == 0.0F);
            }
        }
    }
    // Pixel position of a sampled vertex in the global WINDOW/SCREEN coordinate space.
    double pixel_x(const Vec3 &vertex) {
        return WINDOW.x + (WINDOW.w / 2.0) + (vertex.x * WINDOW.w);
    }
    double pixel_y(const Vec3 &vertex) {
        return WINDOW.y - (vertex.y * WINDOW.h);
    }
    bool beyond_edge(const Vec3 &vertex, Edge edge) {
        switch (edge) {
            case Edge::Top:
                return pixel_y(vertex) < SCREEN.y;
            case Edge::Bottom:
                return pixel_y(vertex) > SCREEN.y + SCREEN.h;
            case Edge::Left:
                return pixel_x(vertex) < SCREEN.x;
            case Edge::Right:
                return pixel_x(vertex) > SCREEN.x + SCREEN.w;
        }
        return false;
    }
    SyncClothOracle open_edge(Edge edge, ClothParams options = params(), std::uint64_t seed = 7) {
        SyncClothOracle cloth;
        cloth.begin(Transition::Open,
            options,
            seed,
            WINDOW,
            {},
            ClothCloseGeometry{.edge = edge, .screen = SCREEN});
        CHECK(cloth.wait_for_recording(RECORDING_DEADLINE_SECONDS));
        return cloth;
    }
    // An Open starts entirely off screen on its edge (opacity 1 throughout) and settles
    // exactly onto the rest grid.
    void open_enters_off_screen_and_settles_rest(Edge edge) {
        auto material = params();
        material.flutter = material.variation = 0;
        auto cloth = open_edge(edge, material, 42);
        CHECK(cloth.opacity() == 1);
        const auto first = pose(cloth);
        for (const auto &vertex : first.p) {
            CHECK(beyond_edge(vertex, edge));
        }
        advance(cloth, 1.2);
        CHECK(!cloth.active() && !cloth.closed() && cloth.opacity() == 1);
        CHECK(delta(pose(cloth).p, cloth_detail::rest_grid()) < 1e-6);
    }
    // A Close starts with the top row hooked at the rest pose and ends fully beyond its
    // edge with opacity 0.
    void close_exits_fully_from_hooked_top_row(Edge edge) {
        auto material = params();
        material.flutter = material.variation = 0;
        auto cloth = close(edge, material);
        const auto start = pose(cloth);
        for (const auto &vertex : std::span(start.p).first(GRID)) {
            CHECK(std::abs(vertex.y) < 1e-9 && std::abs(vertex.z) < 1e-9);
        }
        advance(cloth, 0.75);
        const auto final = pose(cloth);
        const std::size_t gripIndex = edge == Edge::Top     ? cloth_detail::index(28, 0)
                                      : edge == Edge::Right ? cloth_detail::index(SHEET_CELLS, 0)
                                      : edge == Edge::Left  ? cloth_detail::index(0, 0)
                                                            : cloth_detail::index(28, SHEET_CELLS);
        const Vec3 grip = final.p[gripIndex];
        CHECK(beyond_edge(grip, edge));
        if (edge == Edge::Top) {
            CHECK(grip.y > 0);
        } else if (edge == Edge::Right) {
            CHECK(grip.x > 0.5);
        } else if (edge == Edge::Left) {
            CHECK(grip.x < -0.5);
        } else {
            CHECK(grip.y < -1);
        }
        advance(cloth, 1.0);
        CHECK(cloth.closed() && cloth.opacity() == 0);
    }
    // Left is the x-mirror of Right for a flat (flutter 0) sheet: mirrored columns have
    // negated x and identical y/z on the first frame.
    void open_left_mirrors_right() {
        auto material = params();
        material.flutter = material.variation = 0;
        const Box centred{.x = SCREEN.x + ((SCREEN.w - WINDOW.w) / 2.0),
            .y = WINDOW.y,
            .w = WINDOW.w,
            .h = WINDOW.h};
        SyncClothOracle left_cloth;
        left_cloth.begin(Transition::Open,
            material,
            11,
            centred,
            {},
            ClothCloseGeometry{.edge = Edge::Left, .screen = SCREEN});
        CHECK(left_cloth.wait_for_recording(RECORDING_DEADLINE_SECONDS));
        SyncClothOracle right_cloth;
        right_cloth.begin(Transition::Open,
            material,
            11,
            centred,
            {},
            ClothCloseGeometry{.edge = Edge::Right, .screen = SCREEN});
        CHECK(right_cloth.wait_for_recording(RECORDING_DEADLINE_SECONDS));
        const auto left = pose(left_cloth);
        const auto right = pose(right_cloth);
        {
            double max_x = 0, max_y = 0, max_z = 0;
            for (int j = 0; j < GRID; ++j) {
                for (int i = 0; i < GRID; ++i) {
                    const Vec3 &l = left.p[cloth_detail::index(i, j)];
                    const Vec3 &r = right.p[cloth_detail::index(SHEET_CELLS - i, j)];
                    max_x = std::max(max_x, std::abs(l.x + r.x));
                    max_y = std::max(max_y, std::abs(l.y - r.y));
                    max_z = std::max(max_z, std::abs(l.z - r.z));
                }
            }
        }
        for (int j = 0; j < GRID; ++j) {
            for (int i = 0; i < GRID; ++i) {
                const Vec3 &l = left.p[cloth_detail::index(i, j)];
                const Vec3 &r = right.p[cloth_detail::index(SHEET_CELLS - i, j)];
                CHECK(std::abs(l.x + r.x) < 1e-9);
                CHECK(std::abs(l.y - r.y) < 1e-9);
                CHECK(std::abs(l.z - r.z) < 1e-9);
            }
        }
    }
    // In a Bottom close the grip (middle of the bottom row) leads the exit downward.
    void close_bottom_grip_leads() {
        auto material = params();
        material.flutter = material.variation = 0;
        auto cloth = close(Edge::Bottom, material);
        advance(cloth, 0.65);
        const auto mid = pose(cloth);
        const Vec3 grip = mid.p[cloth_detail::index(28, SHEET_CELLS)];
        CHECK(grip.y < -1.0);
        int column = 0;
        for (const auto &vertex : std::span(mid.p).last(GRID)) {
            if (column++ != 28) CHECK(grip.y < vertex.y);
        }
    }

    // Folds must spread and settle without a one-frame jolt at the free edge or weighted hem.
    void soft_landing() {
        const double lengthScale = std::sqrt(WINDOW.w * WINDOW.h);
        for (const double flutterValue : {0.0, 0.5}) {
            auto material = params();
            material.flutter = flutterValue;
            auto cloth = open(material);
            std::vector<SheetGrid> frames;
            while (cloth.active()) {
                cloth.advance(1.0 / 120);
                frames.push_back(pose(cloth).p);
            }
            double worst = 0;
            for (std::size_t frame_index = 2; frame_index < frames.size(); ++frame_index) {
                const auto currentFrame = std::next(frames.begin(),
                    static_cast<std::vector<SheetGrid>::difference_type>(frame_index));
                const auto &earlier = *std::prev(currentFrame, 2);
                const auto &previous = *std::prev(currentFrame);
                const auto *earlier_vertex = earlier.begin();
                const auto *previous_vertex = previous.begin();
                for (const Vec3 &current_vertex : *currentFrame) {
                    const Vec3 earlierValue = *earlier_vertex++;
                    const Vec3 previousValue = *previous_vertex++;
                    worst = std::max(worst,
                        std::hypot(
                            (current_vertex.x - (2 * previousValue.x) + earlierValue.x) * WINDOW.w,
                            (current_vertex.y - (2 * previousValue.y) + earlierValue.y) * WINDOW.h,
                            (current_vertex.z - (2 * previousValue.z) + earlierValue.z) *
                                lengthScale));
                }
            }
            // Per-frame velocity change in pixels at 120 Hz; the undamped swing peaked near 60
            // here.
            CHECK(worst < 30);
        }
    }
    void exits() {
        auto material = params();
        material.flutter = 0;
        // Bottom: the grip (middle of the bottom row) is pulled down; the sheet ends
        // fully below the screen with opacity 0.
        auto falling = close(Edge::Bottom, material);
        advance(falling, 0.5);
        const auto drop = pose(falling);
        const Vec3 grip = drop.p[cloth_detail::index(28, SHEET_CELLS)];
        CHECK(grip.y < -1.0);
        advance(falling, 0.25);
        CHECK(beyond_edge(pose(falling).p[cloth_detail::index(28, SHEET_CELLS)], Edge::Bottom));
        advance(falling, 1);
        CHECK(falling.closed() && falling.opacity() == 0);
        for (const auto edge : {Edge::Top, Edge::Left, Edge::Right}) {
            auto pulling = close(edge, material);
            advance(pulling, 0.5);
            const auto mid = pose(pulling);
            const std::size_t gripIndex = edge == Edge::Top ? cloth_detail::index(28, 0)
                                          : edge == Edge::Left
                                              ? cloth_detail::index(0, 0)
                                              : cloth_detail::index(SHEET_CELLS, 0);
            if (edge == Edge::Top) {
                CHECK(mid.p[gripIndex].y > 0.5);
            } else if (edge == Edge::Left) {
                CHECK(mid.p[gripIndex].x < -0.5);
            } else {
                CHECK(mid.p[gripIndex].x > 0.5);
            }
            advance(pulling, 0.25);
            CHECK(beyond_edge(pose(pulling).p[gripIndex], edge));
            advance(pulling, 1);
            CHECK(pulling.closed() && pulling.opacity() == 0);
        }
    }
    void exit_corridor() {
        const Box window{.x = 100, .y = 50, .w = 1000, .h = 400};
        const Box screenValue{.x = 0, .y = 0, .w = 1920, .h = 1080};
        const Box below{.x = 100, .y = 460, .w = 1000, .h = 500};
        const Box right{.x = 1110, .y = 50, .w = 600, .h = 400};
        auto material = params();
        material.flutter = material.variation = 0;
        material.duration = .9;
        for (const auto edgeValue : {Edge::Bottom, Edge::Right}) {
            const Box obstacle = edgeValue == Edge::Bottom ? below : right;
            SyncClothOracle clear;
            SyncClothOracle blocked;
            clear.begin(Transition::Close,
                material,
                1,
                window,
                {},
                ClothCloseGeometry{.edge = edgeValue, .screen = screenValue});
            CHECK(clear.wait_for_recording(RECORDING_DEADLINE_SECONDS));
            // A finished recording stops consuming its worker slot, so the blocked close starts
            // even when the admission cap leaves no second live worker.
            blocked.begin(Transition::Close,
                material,
                1,
                window,
                std::span<const Box>(&obstacle, 1),
                ClothCloseGeometry{.edge = edgeValue, .screen = screenValue});
            CHECK(blocked.wait_for_recording(RECORDING_DEADLINE_SECONDS));
            advance(clear, .7);
            advance(blocked, .7);
            CHECK(delta(pose(clear).p, pose(blocked).p) == 0);
            advance(blocked, 0.05);
            const auto grip = edgeValue == Edge::Bottom
                                  ? pose(blocked).p[cloth_detail::index(28, SHEET_CELLS)]
                                  : pose(blocked).p[cloth_detail::index(SHEET_CELLS, 0)];
            if (edgeValue == Edge::Bottom) {
                CHECK(window.y - (grip.y * window.h) > screenValue.y + screenValue.h);
            } else {
                CHECK(window.x + (window.w / 2) + (grip.x * window.w) >
                      screenValue.x + screenValue.w);
            }
            advance(blocked, 1.0);
            CHECK(blocked.closed() && blocked.opacity() == 0);
        }
    }
    void handoff() {
        for (const double when : {0.015, 0.25, 0.73}) {
            auto cloth = open();
            advance(cloth, when);
            const auto before = pose(cloth);
            const double alpha = cloth.opacity();
            auto material = params();
            material.duration = 1.6;
            cloth.begin(Transition::Close,
                material,
                12,
                WINDOW,
                {},
                ClothCloseGeometry{.edge = Edge::Left, .screen = SCREEN});
            const auto after = pose(cloth);
            CHECK(delta(before.p, after.p) < 1e-12);
            CHECK(delta(before.v, after.v) < 1e-12);
            CHECK(cloth.opacity() == alpha);
            CHECK(cloth.wait_for_recording(RECORDING_DEADLINE_SECONDS));
            const auto ready = pose(cloth);
            // Worker publication must not change the t=0 pose.
            CHECK(delta(before.p, ready.p) < 1e-12);
            CHECK(delta(before.v, ready.v) < 1e-12);
        }
    }
    void extreme_duration_handoff() {
        auto material = params();
        material.duration = .1;
        material.flutter = 1;
        material.variation = 0;
        auto cloth = open(material);
        advance(cloth, .03, .001);
        const auto before = pose(cloth);
        const double alpha = cloth.opacity();
        material.duration = 3.430429;
        cloth.begin(Transition::Close,
            material,
            2,
            WINDOW,
            {},
            ClothCloseGeometry{.edge = Edge::Left, .screen = SCREEN});
        CHECK(cloth.wait_for_recording(RECORDING_DEADLINE_SECONDS));
        const auto after = pose(cloth);
        CHECK(delta(before.p, after.p) < 2e-6);
        CHECK(delta(before.v, after.v) < 2e-4);
        CHECK(cloth.opacity() == alpha);
    }
    void cadence() {
        const auto source = open();
        auto reference = source;
        advance(reference, 0.63, 0.001);
        const auto expected = pose(reference);
        for (const double refreshHz : {60., 120., 144., 240.}) {
            auto cloth = source;
            advance(cloth, 0.63, 1 / refreshHz);
            CHECK(delta(expected.p, pose(cloth).p) < 1e-10);
        }
        auto irregular = source;
        double time = 0;
        const std::array<double, 6> steps{.003, .027, .011, .007, .045, .016};
        const auto *step = steps.begin();
        while (time < .63 - 1e-12) {
            const double stepSeconds = std::min(*step, .63 - time);
            if (++step == steps.end()) {
                step = steps.begin();
            }
            irregular.advance(stepSeconds);
            time += stepSeconds;
        }
        CHECK(delta(expected.p, pose(irregular).p) < 1e-10);
    }
    void deterministic() {
        auto material = params();
        material.variation = 0;
        auto first = open(material, 5);
        auto second = open(material, 900);
        advance(first, .43);
        advance(second, .43);
        CHECK(delta(pose(first).p, pose(second).p) == 0);
    }
    void invalid() {
        auto material = params();
        material.duration = std::numeric_limits<double>::quiet_NaN();
        SyncClothOracle cloth;
        cloth.begin(Transition::Open, material, 1, WINDOW, {});
        CHECK(!cloth.active());
        cloth.begin(Transition::Open, params(), 1, Box{.x = 0, .y = 0, .w = 0, .h = 500}, {});
        CHECK(!cloth.active());
        cloth.begin(Transition::Open,
            params(),
            1,
            Box{.x = 0, .y = 0, .w = std::numeric_limits<double>::max(), .h = 500},
            {});
        CHECK(!cloth.active());
        cloth.begin(static_cast<Transition>(99), params(), 1, WINDOW, {});
        CHECK(!cloth.active());
        cloth.begin(Transition::Close,
            params(),
            1,
            WINDOW,
            {},
            ClothCloseGeometry{
                .edge = Edge::Left,
                .screen = Box{.x = 0, .y = 0, .w = -1, .h = 500},
            });
        CHECK(!cloth.active());
        cloth = open();
        cloth.advance(-1);
        CHECK(!cloth.active() && !cloth.closed());
        cloth = close(Edge::Top);
        cloth.advance(std::numeric_limits<double>::infinity());
        CHECK(cloth.closed());
    }
    void be12_duration_admission() {
        const std::array invalidDurations{std::numeric_limits<double>::quiet_NaN(),
            std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity(),
            0.0,
            -1.0,
            std::numeric_limits<double>::denorm_min(),
            1e-310};
        for (const auto kind : {Transition::Open, Transition::Close}) {
            for (const double durationValue : invalidDurations) {
                auto material = params();
                material.duration = durationValue;
                CHECK(!SyncClothOracle::can_begin(kind, material, WINDOW));
                SyncClothOracle cloth;
                cloth.begin(kind, material, 1, WINDOW, {});
                CHECK(!cloth.active());
                CHECK(!cloth.closed());
            }
            for (const double durationValue :
                {std::numeric_limits<double>::min(), std::numeric_limits<double>::max()}) {
                auto material = params();
                material.duration = durationValue;
                CHECK(SyncClothOracle::can_begin(kind, material, WINDOW));
            }
        }
    }
    void cloth_shine() {
        SyncClothOracle cloth;
        auto material = params();
        material.shine = std::numeric_limits<double>::quiet_NaN();
        cloth.begin(Transition::Open, material, 1, WINDOW, {});
        CHECK(!cloth.active());
        ClothMovementParams movement;
        movement.shine = std::numeric_limits<double>::infinity();
        cloth.begin_movement(movement, 1, WINDOW);
        CHECK(!cloth.active());

        auto source = open();
        advance(source, .25);
        auto dark = source;
        auto bright = source;
        movement.shine = 0;
        dark.begin_movement(movement, 1, WINDOW);
        SheetFrame first;
        dark.frame({.x = WINDOW.w, .y = WINDOW.h}, first);
        // One live worker per admission cap: capture the dark pose and release its run before
        // the bright pose starts from the same displayed sheet.
        dark.reset();
        movement.shine = 1;
        bright.begin_movement(movement, 1, WINDOW);
        SheetFrame second;
        bright.frame({.x = WINDOW.w, .y = WINDOW.h}, second);
        bool highlight = false;
        const auto *bright_triangle = second.shade.begin();
        for (const auto &triangle : first.shade) {
            const auto *bright_corner = bright_triangle++->begin();
            for (const float shadeValue : triangle) {
                CHECK(shadeValue <= 0);
                if (*bright_corner++ > 0) {
                    highlight = true;
                }
            }
        }
        CHECK(highlight);
    }

    void movement_step(SyncClothOracle &cloth, const Box &box, double seconds, double &time) {
        cloth.update_movement(box, seconds);
        cloth.advance(seconds);
        time += seconds;
        if (cloth.moving()) {
            CHECK(cloth.wait_for_snapshots(2 + int(std::floor((time * 120) + 1e-7))));
            cloth.advance(0);
        }
    }
    void be12_close_inherited_extreme_duration() {
        SyncClothOracle cloth;
        cloth.begin_movement({}, 1, WINDOW);
        const bool movementReady = cloth.wait_for_snapshots(2);
        CHECK(movementReady);
        if (!movementReady) return;

        Box moved = WINDOW;
        moved.x += 20;
        double time = 0;
        movement_step(cloth, moved, 1.0 / 120, time);
        CHECK(cloth.moving());
        if (!cloth.moving()) return;
        const auto before = pose(cloth);
        CHECK(std::ranges::any_of(
            before.v, [](const Vec3 &velocity) { return std::abs(velocity.x) > 1; }));

        auto material = params();
        material.duration = std::numeric_limits<double>::max();
        CHECK(SyncClothOracle::can_begin(Transition::Close, material, moved));
        cloth.begin(Transition::Close, material, 2, moved, {});
        CHECK(cloth.active());
        const bool closeReady = cloth.wait_for_recording(RECORDING_DEADLINE_SECONDS);
        CHECK(closeReady);
        if (!closeReady) return;
        const auto after = pose(cloth);
        CHECK(delta(before.p, after.p) < 2e-6);
    }

    // Removing sleeve springiness must switch the pinned rod back to the direct rest target.
    void movement_springiness_returns_to_zero() {
        SyncClothOracle cloth;
        ClothMovementParams material{.variation = 0, .springiness = 1};
        cloth.begin_movement(material, 7, WINDOW);
        CHECK(cloth.wait_for_snapshots(2));
        Box box = WINDOW;
        double time = 0;
        for (int i = 0; i < 12; ++i) {
            box.x += 5;
            movement_step(cloth, box, 1.0 / 120, time);
        }
        material.springiness = 0;
        cloth.set_movement_params(material);
        for (int i = 0; i < 12; ++i) {
            box.x += 5;
            movement_step(cloth, box, 1.0 / 120, time);
        }
        const auto moved = pose(cloth);
        int column = 0;
        for (const auto &vertex : std::span(moved.p).first(GRID)) {
            CHECK(std::abs(vertex.x - (static_cast<double>(column++) / SHEET_CELLS - .5)) < 1e-5);
        }
    }

    // A vertical exit has no authored x travel, so only inherited drag velocity can move this rod.
    void vertical_close_inherits_horizontal_drag() {
        SyncClothOracle cloth;
        cloth.begin_movement({.variation = 0}, 7, WINDOW);
        CHECK(cloth.wait_for_snapshots(2));
        Box box = WINDOW;
        double time = 0;
        for (int i = 0; i < 12; ++i) {
            box.x += 5;
            movement_step(cloth, box, 1.0 / 120, time);
        }
        const auto before = pose(cloth);
        CHECK(before.v.front().x > .1);
        cloth.begin(Transition::Close,
            params(),
            7,
            box,
            {},
            ClothCloseGeometry{.edge = Edge::Bottom, .screen = SCREEN});
        CHECK(cloth.wait_for_recording(RECORDING_DEADLINE_SECONDS));
        advance(cloth, .02);
        const auto after = pose(cloth);
        CHECK(after.p.front().x > before.p.front().x + .001);
    }

    // A curtain's rod is its entire top edge, irrespective of where it travels or where a drag
    // began.
    void pocket_header_stays_horizontal() {
        auto cloth = open();
        advance(cloth, 1.2);
        const auto horizontal = [](const SyncClothOracle &sheet) {
            SheetFrame frame;
            sheet.frame({.x = WINDOW.w, .y = WINDOW.h}, frame);
            double low = frame.position.front().y;
            double high = low;
            for (const auto &vertex : std::span(frame.position).first(GRID).subspan(1)) {
                low = std::min(low, vertex.y);
                high = std::max(high, vertex.y);
            }
            return high - low < 1e-6;
        };
        CHECK(horizontal(cloth));
        cloth.begin_movement({}, 7, WINDOW);
        CHECK(horizontal(cloth));
        CHECK(cloth.wait_for_snapshots(2));
        Box box = WINDOW;
        double time = 0;
        for (int k = 0; k < 24; ++k) {
            box.x += 4;
            movement_step(cloth, box, 1.0 / 120, time);
            CHECK(horizontal(cloth));
        }
    }

    // The displayed sleeve must stay in the real window bounds, including reversal, resize and
    // worker recovery.
    void pocket_stays_within_window_bounds() {
        constexpr double stepSeconds = 1.0 / 120;
        for (const double springinessValue : {0., .5, 1.}) {
            for (const double direction : {-1., 1.}) {
                auto material = params();
                material.flutter = material.variation = 0;
                auto cloth = open(material);
                advance(cloth, 1.2);
                cloth.begin_movement({.springiness = springinessValue}, 7, WINDOW);
                CHECK(cloth.wait_for_snapshots(2));
                Box box = WINDOW;
                double time = 0;
                double overhang = 0;
                bool ordered = true;
                bool level = true;
                const auto verify = [&] {
                    const auto sampledValue = pose(cloth);
                    SheetFrame frame;
                    cloth.frame({.x = box.w, .y = box.h}, frame);
                    const auto *sampled = sampledValue.p.begin();
                    double previous_x = sampled->x;
                    const auto *rendered = frame.position.begin();
                    for (int i = 0; i < GRID; ++i, ++sampled, ++rendered) {
                        overhang = std::max(overhang, (std::abs(rendered->x) - .5) * box.w);
                        ordered &= i == 0 || sampled->x >= previous_x;
                        level &= std::abs(sampled->y) < 1e-6 && std::abs(sampled->z) < 1e-6;
                        previous_x = sampled->x;
                    }
                };
                verify();
                for (int k = 0; k < 64; ++k) {
                    box.x += (k < 32 ? direction : -direction) * 12;
                    if (k == 32) {
                        box.w *= .7;
                        box.h *= 1.1;
                    }
                    movement_step(cloth, box, stepSeconds, time);
                    verify();
                }
                CHECK(overhang <= 1e-3);
                CHECK(ordered);
                CHECK(level);
            }
        }
    }

    // A gently travelling gathered sleeve spreads faster at the end opposite its travel direction.
    void pocket_spring_is_stiffer_behind_travel() {
        for (const double direction : {-1., 1.}) {
            auto material = params();
            material.flutter = material.variation = 0;
            auto cloth = open(material);
            advance(cloth, 1.2);
            cloth.begin_movement({.springiness = 1}, 7, WINDOW);
            CHECK(cloth.wait_for_snapshots(2));
            const auto start = pose(cloth);
            Box box = WINDOW;
            double time = 0;
            for (int k = 0; k < 24; ++k) {
                box.x += direction * 5;
                movement_step(cloth, box, 1.0 / 120, time);
            }
            const auto spread = pose(cloth);
            const Vec3 &trailing =
                direction > 0 ? spread.p.front() : std::get<SHEET_CELLS>(spread.p);
            const Vec3 &trailing_start =
                direction > 0 ? start.p.front() : std::get<SHEET_CELLS>(start.p);
            const Vec3 &leading =
                direction > 0 ? std::get<SHEET_CELLS>(spread.p) : spread.p.front();
            const Vec3 &leading_start =
                direction > 0 ? std::get<SHEET_CELLS>(start.p) : start.p.front();
            const double leadingLag = -direction * (leading.x - leading_start.x);
            CHECK(leadingLag > .005);
            CHECK(std::abs(trailing.x - trailing_start.x) < leadingLag);
        }
    }

    void pocket_springiness_control() {
        std::array<double, 3> peaks{};
        auto *peak = peaks.begin();
        for (const double springinessValue : {0., .25, 1.}) {
            ClothMovementParams material;
            if (springinessValue > 0) {
                material.springiness = springinessValue;
            }
            SyncClothOracle cloth;
            cloth.begin_movement(material, 7, WINDOW);
            CHECK(cloth.wait_for_snapshots(2));
            Box box = WINDOW;
            double time = 0;
            double lower_drift = 0;
            for (int k = 0; k < 48; ++k) {
                box.x += k < 24 ? 5 : -5;
                movement_step(cloth, box, 1.0 / 120, time);
                const auto moved = pose(cloth);
                const auto *upper = moved.p.begin();
                auto lower = std::span(moved.p).last(GRID).begin();
                for (int i = 0; i < GRID; ++i, ++upper, ++lower) {
                    const double rest = (static_cast<double>(i) / SHEET_CELLS) - .5;
                    *peak = std::max(*peak, std::abs(upper->x - rest) * box.w);
                    lower_drift = std::max(lower_drift, std::abs(lower->x - rest) * box.w);
                }
            }
            CHECK(lower_drift > 1);
            ++peak;
        }
        CHECK(std::get<0>(peaks) < .001);
        CHECK(std::get<1>(peaks) > .25);
        CHECK(std::get<2>(peaks) > std::get<1>(peaks) * 1.5);
        SyncClothOracle invalid;
        invalid.begin_movement(
            {.springiness = std::numeric_limits<double>::quiet_NaN()}, 7, WINDOW);
        CHECK(!invalid.active());
    }

    void pocket_slides_inward() {
        for (const double direction : {-1., 1.}) {
            ClothMovementParams material;
            material.variation = 0;
            material.springiness = 1;
            SyncClothOracle cloth;
            cloth.begin_movement(material, 7, WINDOW);
            CHECK(cloth.wait_for_snapshots(2));
            Box box = WINDOW;
            double time = 0;
            for (int k = 0; k < 30; ++k) {
                box.x += direction * 5;
                movement_step(cloth, box, 1.0 / 120, time);
            }
            const auto moved = pose(cloth);
            bool on_rod = true;
            double previous_x = moved.p.front().x;
            int vertex_index = 0;
            for (const Vec3 &point : std::span(moved.p).first(GRID)) {
                on_rod &= point.x >= -.50001 && point.x <= .50001 &&
                          (vertex_index == 0 || point.x >= previous_x);
                previous_x = point.x;
                ++vertex_index;
            }
            CHECK(on_rod);
            CHECK(direction > 0 ? std::get<SHEET_CELLS>(moved.p).x < .495
                                : std::get<0>(moved.p).x > -.495);
        }
    }

    // The lengthwise spring must restore the pocket even while the window keeps travelling.
    void pocket_spring_restores_during_travel() {
        for (const double direction : {-1., 1.}) {
            SyncClothOracle cloth;
            ClothMovementParams material;
            material.variation = 0;
            material.springiness = 1;
            cloth.begin_movement(material, 7, WINDOW);
            CHECK(cloth.wait_for_snapshots(2));
            Box box = WINDOW;
            double time = 0;
            double peak = 0;
            double offset = 0;
            for (int frame = 0; frame < 120; ++frame) {
                box.x += direction * 5;
                movement_step(cloth, box, 1.0 / 120, time);
                const auto moved = pose(cloth);
                offset = 0;
                int vertex_index = 0;
                for (const auto &vertex : std::span(moved.p).first(GRID)) {
                    offset += vertex.x - ((static_cast<double>(vertex_index++) / SHEET_CELLS) - .5);
                }
                offset /= GRID;
                peak = std::max(peak, std::abs(offset));
            }
            CHECK(cloth.moving());
            CHECK(peak > .005);
            CHECK(std::abs(offset) < peak * .5);
        }
    }

    // Direction changes and capture resizing must preserve the bounded horizontal sleeve.
    void pocket_spring_reversal_and_resize() {
        for (const double direction : {-1., 1.}) {
            ClothMovementParams material;
            material.variation = 0;
            material.springiness = 1;
            SyncClothOracle cloth;
            cloth.begin_movement(material, 7, WINDOW);
            CHECK(cloth.wait_for_snapshots(2));
            Box box = WINDOW;
            double time = 0;
            const auto step = [&](double displacement) {
                box.x += displacement;
                movement_step(cloth, box, 1.0 / 120, time);
            };
            const auto center = [&] {
                const auto poseValue = pose(cloth);
                double sum = 0;
                for (const auto &vertex : std::span(poseValue.p).first(GRID)) {
                    sum += vertex.x;
                }
                return sum / GRID;
            };
            const double start = center();
            for (int i = 0; i < 8; ++i) {
                step(direction * 5);
            }
            const double early = center();
            for (int i = 0; i < 40; ++i) {
                step(direction * 5);
            }
            const double later = center();
            CHECK(direction * (early - start) < -1e-4);

            for (int i = 0; i < 30; ++i) {
                step(-direction * 5);
            }
            const auto reversed = pose(cloth);
            double reversed_center = 0;
            bool on_rod = true;
            double previous_x = reversed.p.front().x;
            int vertex_index = 0;
            for (const Vec3 &vertex : std::span(reversed.p).first(GRID)) {
                reversed_center += vertex.x;
                on_rod &= vertex.x >= -.50001 && vertex.x <= .50001 &&
                          (vertex_index == 0 || vertex.x >= previous_x);
                previous_x = vertex.x;
                ++vertex_index;
            }
            reversed_center /= GRID;
            CHECK(on_rod);
            CHECK(direction * (reversed_center - later) > 1e-4);

            box.w *= .9;
            box.h *= 1.1;
            movement_step(cloth, box, 1.0 / 120, time);
            const auto resized = pose(cloth);
            int resized_vertex_index = 0;
            const auto *previous = resized.p.begin();
            for (const auto *current = resized.p.begin(); resized_vertex_index < GRID;
                ++resized_vertex_index, ++current) {
                CHECK(current->x >= -.50001 && current->x <= .50001);
                CHECK(resized_vertex_index == 0 || current->x >= previous->x);
                CHECK(std::abs(current->y) < 1e-5 && std::abs(current->z) < 1e-5);
                previous = current;
            }
        }
    }

    void curtain_rod_movement() {
        for (const Vec2 direction : {
                 Vec2{.x = 1, .y = 0},
                 Vec2{.x = -1, .y = 0},
                 Vec2{.x = 0, .y = 1},
                 Vec2{.x = 0, .y = -1},
             }) {
            SyncClothOracle cloth;
            ClothMovementParams material;
            material.variation = 0;
            cloth.begin_movement(material, 7, WINDOW);
            CHECK(cloth.wait_for_snapshots(2));
            Box box = WINDOW;
            double time = 0;
            for (int frame = 0; frame < 24; ++frame) {
                box.x += 4 * direction.x;
                box.y += 4 * direction.y;
                movement_step(cloth, box, 1.0 / 120, time);
            }
            const auto moved = pose(cloth);
            bool top_attached = true;
            double previous_x = moved.p.front().x;
            int vertex_index = 0;
            for (const auto &vertex_pos : std::span(moved.p).first(GRID)) {
                top_attached &= vertex_pos.x >= -.50001 && vertex_pos.x <= .50001 &&
                                (vertex_index == 0 || vertex_pos.x >= previous_x) &&
                                std::abs(vertex_pos.y) < 1e-5 && std::abs(vertex_pos.z) < 1e-5;
                previous_x = vertex_pos.x;
                ++vertex_index;
            }
            CHECK(top_attached);
            if (direction.x != 0) {
                const auto motionAt = [&](int row) {
                    double sum = 0;
                    int vertex_index = 0;
                    const auto rowPoints =
                        std::span(moved.p).subspan(static_cast<std::size_t>(row) * GRID, GRID);
                    for (const auto &vertex : rowPoints) {
                        sum +=
                            std::pow((vertex.x - (static_cast<double>(vertex_index) / SHEET_CELLS) +
                                         .5) *
                                         box.w,
                                2) +
                            std::pow(
                                (vertex.y + (static_cast<double>(row) / SHEET_CELLS)) * box.h, 2) +
                            (vertex.z * vertex.z * box.w * box.h);
                        ++vertex_index;
                    }
                    return std::sqrt(sum / GRID);
                };
                CHECK(motionAt(SHEET_CELLS) > motionAt(SHEET_CELLS / 4) + 1);
            }
        }
    }

    void curtain_rod_close() {
        for (const Edge edge : {Edge::Top, Edge::Bottom, Edge::Left, Edge::Right}) {
            const auto cloth = close(edge);
            const auto start = pose(cloth);
            int column = 0;
            for (const auto &vertex : std::span(start.p).first(GRID)) {
                CHECK(
                    std::abs(vertex.x - ((static_cast<double>(column) / SHEET_CELLS) - .5)) < 1e-6);
                CHECK(std::abs(vertex.y) < 1e-6);
                CHECK(std::abs(vertex.z) < 1e-6);
                ++column;
            }
        }
    }

    void movement() {
        ClothMovementParams params;
        params.flutter = 0;
        params.variation = 0;
        params.springiness = 1;
        SyncClothOracle cloth;
        cloth.begin_movement(params, 1, WINDOW);
        CHECK(cloth.moving() && cloth.wait_for_snapshots(2));
        Box box = WINDOW;
        double time = 0;
        for (int i = 0; i < 24; ++i) {
            box.x += 4;
            movement_step(cloth, box, 1.0 / 120, time);
        }
        auto moved = pose(cloth);
        CHECK(std::ranges::any_of(moved.p, [](const Vec3 &point) { return point.z > .001; }));
        for (int i = 0; i < 12; ++i) {
            box.x -= 4;
            movement_step(cloth, box, 1.0 / 120, time);
        }
        moved = pose(cloth);
        // A retained copy freezes the displayed pose; closing consumes it without sharing mutable
        // playback state.
        SyncClothOracle closing = cloth;
        const double alpha = cloth.opacity();
        const Box closeWindow = box;
        // The producer runs to expiry first: its fallback releases the worker slot, so the
        // retained copy's close starts at any admission cap.
        box.w *= .9;
        box.h *= 1.1;
        movement_step(cloth, box, 1.0 / 120, time);
        for (int i = 0; i < 55 && cloth.moving(); ++i) {
            movement_step(cloth, box, 1.0 / 120, time);
        }
        advance(cloth, .25);
        CHECK(!cloth.active() && cloth.opacity() == 1);
        hyprimate::SheetFrame frame;
        cloth.frame({.x = box.w, .y = box.h}, frame);
        std::size_t vertex = 0;
        for (const auto &position : frame.position) {
            const auto texCoord = hyprimate::sheet_uv(vertex++);
            CHECK(position.x == texCoord.x - .5 && position.y == texCoord.y - .5);
        }
        closing.begin(Transition::Close,
            ::params(),
            4,
            closeWindow,
            {},
            ClothCloseGeometry{.edge = Edge::Right, .screen = SCREEN});
        CHECK(closing.wait_for_snapshots(2));
        CHECK(delta(pose(closing).p, moved.p) < 1e-6);
        CHECK(delta(pose(closing).v, moved.v) < 1e-5);
        CHECK(std::abs(closing.opacity() - alpha) < 1e-8);
    }

    void movement_from_mid_open_is_continuous() {
        auto cloth = open();
        advance(cloth, 0.3);
        const auto before = pose(cloth);
        cloth.begin_movement({}, 7, WINDOW);
        CHECK(delta(pose(cloth).p, before.p) < 1e-6);
        CHECK(delta(pose(cloth).v, before.v) < 1e-6);
        CHECK(cloth.wait_for_snapshots(2));
    }

    void movement_handoff() {
        auto cloth = open();
        advance(cloth, .3);
        const auto before = pose(cloth);
        const double alpha = cloth.opacity();
        cloth.begin_movement({}, 2, WINDOW);
        CHECK(delta(pose(cloth).p, before.p) < 1e-6);
        CHECK(delta(pose(cloth).v, before.v) < 1e-6);
        CHECK(std::abs(cloth.opacity() - alpha) < 1e-8);
        CHECK(cloth.wait_for_snapshots(2));
        Box box = WINDOW;
        box.x += 10;
        double time = 0;
        movement_step(cloth, box, 1.0 / 120, time);
        CHECK(cloth.moving());
        cloth.reset();
    }

    struct TrajectoryInput {
        double cadence = 0;
        std::uint64_t seed = 0;
        bool irregular = false;
    };
    Pose movement_trajectory(TrajectoryInput input) {
        ClothMovementParams params;
        params.variation = 0;
        SyncClothOracle cloth;
        cloth.begin_movement(params, input.seed, WINDOW);
        CHECK(cloth.wait_for_snapshots(2));
        double time = 0;
        int frame = 0;
        while (time < .2 - 1e-9) {
            double factor = 1;
            if (input.irregular) {
                factor = ((frame++ % 2) != 0) ? 1.6 : .4;
            }
            const double stepSeconds = std::min(input.cadence * factor, .2 - time);
            Box box = WINDOW;
            box.x += 300 * (time + stepSeconds);
            movement_step(cloth, box, stepSeconds, time);
        }
        return pose(cloth);
    }

    void movement_cadence_and_invalid() {
        const auto reference = movement_trajectory({.cadence = 1.0 / 120, .seed = 7});
        for (const double refreshHz : {60., 144., 240.}) {
            const auto sampled = movement_trajectory({.cadence = 1 / refreshHz, .seed = 100});
            CHECK(delta(reference.p, sampled.p) < .015);
        }
        const auto same = movement_trajectory({.cadence = 1.0 / 120, .seed = 900});
        CHECK(delta(reference.p, same.p) == 0);
        CHECK(delta(reference.p, movement_trajectory({1.0 / 120, 100, true}).p) < .015);
        SyncClothOracle cloth;
        auto params = ClothMovementParams{};
        params.strength = 0;
        cloth.begin_movement(params, 1, WINDOW);
        CHECK(!cloth.active());
        params.strength = std::numeric_limits<double>::quiet_NaN();
        cloth.begin_movement(params, 1, WINDOW);
        CHECK(!cloth.active());
        cloth.begin_movement({}, 1, WINDOW);
        cloth.update_movement(Box{.x = 0, .y = 0, .w = -1, .h = 200}, .01);
        CHECK(!cloth.active());
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 20; ++i) {
            cloth.begin_movement({}, i, WINDOW);
            cloth.reset();
        }
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
    }

    void movement_gravity_control() {
        const auto hemAfterDrag = [](double gravity) {
            SyncClothOracle animation;
            animation.begin_movement({.variation = 0, .gravity = gravity}, 7, WINDOW);
            CHECK(animation.wait_for_snapshots(2));
            Box box = WINDOW;
            double time = 0;
            for (int frame = 0; frame < 36; ++frame) {
                box.y += 2800.0 / 120;
                movement_step(animation, box, 1.0 / 120, time);
            }
            const auto moved = pose(animation);
            double hem = 0;
            for (const auto &vertex : std::span(moved.p).last(GRID)) {
                hem += vertex.y;
            }
            return hem / GRID;
        };
        const double zero = hemAfterDrag(0);
        const double normal = hemAfterDrag(1);
        const double heavy = hemAfterDrag(3);
        CHECK(zero > normal + .01);
        CHECK(normal > heavy + .01);
        CHECK(hemAfterDrag(-1) == zero);
        CHECK(hemAfterDrag(4) == heavy);
        for (const double invalid :
            {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
            SyncClothOracle cloth;
            cloth.begin_movement({.gravity = invalid}, 7, WINDOW);
            CHECK(!cloth.active());
        }
    }

    // A quick downward pull leaves the free hem behind instead of dragging a rigid panel.
    void downward_drag_lifts_hem() {
        for (const double refreshHz : {60., 120., 240.}) {
            SyncClothOracle cloth;
            cloth.begin_movement({}, 7, WINDOW);
            CHECK(cloth.wait_for_snapshots(2));
            Box box = WINDOW;
            double time = 0;
            while (time < .3 - 1e-9) {
                box.y = WINDOW.y + (2800 * (time + (1 / refreshHz)));
                movement_step(cloth, box, 1 / refreshHz, time);
            }
            const auto lifted = pose(cloth);
            double hem = 0;
            for (const auto &vertex : std::span(lifted.p).last(GRID)) {
                hem += vertex.y + 1;
            }
            CHECK(hem / GRID > .3);
            for (const auto &vertex : std::span(lifted.p).first(GRID)) {
                CHECK(std::abs(vertex.y) < 1e-5);
            }
        }
    }

    void movement_bounds_and_restart() {
        SyncClothOracle cloth;
        cloth.begin_movement({}, 1, WINDOW);
        CHECK(cloth.wait_for_snapshots(2));
        double time = 0;
        Box box = WINDOW;
        box.x += 300;
        movement_step(cloth, box, 1.0 / 120, time);
        movement_step(cloth, box, 1.0 / 120, time);
        const auto moved = pose(cloth);
        constexpr auto anchor = static_cast<std::size_t>(SHEET_CELLS);
        CHECK(std::get<anchor>(moved.p).x >= -.50001 && std::get<anchor>(moved.p).x <= .50001 &&
              std::abs(std::get<anchor>(moved.p).y) < 1e-5);
        for (int i = 0; i < 48; ++i) {
            movement_step(cloth, box, 1.0 / 120, time);
        }
        cloth.advance(.12);  // begin the bounded final flattening transition
        const auto settling = pose(cloth);
        box.y += 10;
        cloth.update_movement(box, .01);
        CHECK(cloth.moving());
        CHECK(delta(pose(cloth).p, settling.p) < 1e-6);
        CHECK(delta(pose(cloth).v, settling.v) < 1e-6);
    }

    void movement_restart_replays_seed() {
        // A settling-fallback restart must replay the acquisition seed. Replay the identical
        // prefix on a reference cloth, restart it with an explicit fresh begin_movement(seed),
        // and require the update_movement restart (which can only reuse the retained seed) to
        // match. Under the old fixed-base-seed restart the phases, hence pleated poses, diverge.
        const auto prefix = [](SyncClothOracle &cloth) {
            Box box = WINDOW;
            box.x += 300;
            cloth.begin_movement({}, 4242, WINDOW);
            CHECK(cloth.wait_for_snapshots(2));
            double time = 0;
            movement_step(cloth, box, 1.0 / 120, time);
            for (int i = 0; i != 49; ++i) {
                movement_step(cloth, box, 1.0 / 120, time);
            }
            cloth.advance(.12);  // settling fallback, as in movement_bounds_and_restart
            return box;
        };
        SyncClothOracle restarted;
        Box box = prefix(restarted);
        CHECK(restarted.moving());
        CHECK(!restarted.wait_for_snapshots(2, 0));  // fallback released the run lease
        const auto settling = pose(restarted);
        box.y += 10;
        restarted.update_movement(box, .01);
        CHECK(restarted.moving());
        CHECK(!(delta(pose(restarted).p, settling.p) > 1e-6));
        double time = 0;
        for (int i = 0; i != 24; ++i) {
            box.x += 10;
            movement_step(restarted, box, 1.0 / 120, time);
        }
        const auto restartedValue = pose(restarted);
        restarted.reset();  // free the worker slot before the reference replay

        SyncClothOracle reference;
        Box reference_box = prefix(reference);
        CHECK(reference.moving());
        reference.begin_movement({}, 4242, reference_box);
        CHECK(reference.moving());
        reference_box.y += 10;
        double reference_time = 0;
        for (int i = 0; i != 24; ++i) {
            reference_box.x += 10;
            movement_step(reference, reference_box, 1.0 / 120, reference_time);
        }
        const auto referenceValue = pose(reference);
        CHECK(!(delta(restartedValue.p, referenceValue.p) > 1e-3));
        CHECK(!(delta(restartedValue.v, referenceValue.v) > 1e-3));
    }

    void movement_retuning() {
        SyncClothOracle control;
        SyncClothOracle retuned;
        ClothMovementParams params{.gravity = 0};
        // One live worker per admission cap: the untouched control runs its whole timeline and
        // releases its slot before the retuned cloth replays the same seed and targets.
        control.begin_movement(params, 7, WINDOW);
        CHECK(control.wait_for_snapshots(2));
        Box box = WINDOW;
        double first_time = 0;
        for (int i = 0; i < 36; ++i) {
            box.x += 5;
            movement_step(control, box, 1.0 / 120, first_time);
        }
        const auto controlEnd = pose(control);
        control.reset();
        retuned.begin_movement(params, 7, WINDOW);
        CHECK(retuned.wait_for_snapshots(2));
        double second_time = 0;
        box = WINDOW;
        for (int i = 0; i < 12; ++i) {
            box.x += 5;
            movement_step(retuned, box, 1.0 / 120, second_time);
        }
        const auto before = pose(retuned);
        params.gravity = 3;
        params.flutter = 1;
        retuned.set_movement_params(params);
        CHECK(retuned.moving());
        CHECK(delta(before.p, pose(retuned).p) == 0);
        CHECK(delta(before.v, pose(retuned).v) == 0);
        for (int i = 0; i < 24; ++i) {
            box.x += 5;
            movement_step(retuned, box, 1.0 / 120, second_time);
        }
        CHECK(retuned.moving());
        CHECK(delta(controlEnd.p, pose(retuned).p) > .001);
    }

}  // namespace
int main(int argc, char *const *argv) {
    if (argc == 2 && std::string_view{argv[1]} == "--be12-close-inherited") {
        be12_close_inherited_extreme_duration();
        if (g_failures != 0) {
            (void)std::fprintf(stderr, "%d BE12 inherited close checks failed\n", g_failures);
            return 1;
        }
        std::puts("BE12 inherited close checks passed");
        return 0;
    }
    if (argc == 2 && std::string_view{argv[1]} == "--be12-duration") {
        be12_duration_admission();
        if (g_failures != 0) {
            (void)std::fprintf(stderr, "%d BE12 cloth duration checks failed\n", g_failures);
            return 1;
        }
        std::puts("BE12 cloth duration checks passed");
        return 0;
    }
    opening_settles_flat();
    for (const auto edge : {Edge::Top, Edge::Right, Edge::Bottom, Edge::Left}) {
        open_enters_off_screen_and_settles_rest(edge);
        close_exits_fully_from_hooked_top_row(edge);
    }
    open_left_mirrors_right();
    close_bottom_grip_leads();
    soft_landing();
    exits();
    exit_corridor();
    handoff();
    extreme_duration_handoff();
    cadence();
    deterministic();
    invalid();
    be12_duration_admission();
    be12_close_inherited_extreme_duration();
    cloth_shine();
    pocket_header_stays_horizontal();
    pocket_slides_inward();
    pocket_stays_within_window_bounds();
    pocket_spring_is_stiffer_behind_travel();
    pocket_springiness_control();
    pocket_spring_reversal_and_resize();
    pocket_spring_restores_during_travel();
    curtain_rod_movement();
    curtain_rod_close();
    movement();
    movement_handoff();
    movement_from_mid_open_is_continuous();
    movement_cadence_and_invalid();
    movement_bounds_and_restart();
    movement_restart_replays_seed();
    downward_drag_lifts_hem();
    movement_gravity_control();
    movement_retuning();
    movement_springiness_returns_to_zero();
    vertical_close_inherits_horizontal_drag();
    if (g_failures != 0) {
        (void)std::fprintf(stderr, "%d cloth checks failed\n", g_failures);
        return 1;
    }
    std::puts("cloth step tests passed");
}
