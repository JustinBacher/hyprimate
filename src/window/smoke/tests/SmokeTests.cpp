#include <array>
#include <bit>
#include <cinttypes>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "Check.hpp"
#include "window/smoke/Smoke.hpp"
#include "window/smoke/SmokeDetail.hpp"

namespace {
    using namespace hyprimate;
    constexpr Vec2 SIZE{.x = 800, .y = 500};

    void advance_for(Smoke &smoke, double seconds, int rate = 120, Vec2 velocity = {}) {
        const int count = static_cast<int>((seconds * rate) + 0.5);
        for (int i = 0; i < count; ++i) {
            smoke.drive({.x = velocity.x / rate, .y = velocity.y / rate});
            smoke.advance(1.0 / rate, SIZE);
        }
    }

    void endpoints_and_interruption() {
        Smoke smoke;
        smoke.seed(42);
        smoke.begin(Transition::Open, 1.1, SIZE);
        const auto initial = smoke.frame(SIZE);
        CHECK(initial.smoke == 1 && initial.presence == 0 && smoke.opening());
        advance_for(smoke, 0.45);
        // Inside opening: a head grows at a point within the window and gathers loose smoke.
        CHECK(smoke.frame(SIZE).transit > 0.9 && smoke.frame(SIZE).cohesion > 0.5);
        CHECK(smoke.frame(SIZE).head_half.x < SIZE.x / 2 && smoke.frame(SIZE).gather == 0);
        const auto before = smoke.frame(SIZE);
        smoke.begin(Transition::Close, 0.85, SIZE);
        const auto after = smoke.frame(SIZE);
        CHECK(before.smoke == after.smoke && before.presence == after.presence);
        CHECK(before.time == after.time && before.seed == after.seed);
        advance_for(smoke, 0.5);
        // The interrupting close takes over the opening head and draws the window into it.
        CHECK(smoke.frame(SIZE).attract > 0 && smoke.frame(SIZE).wind != 0);
        advance_for(smoke, 3.0);
        CHECK(smoke.closed() && !smoke.active());
        CHECK(smoke.frame(SIZE).presence == 0 && smoke.frame(SIZE).fade == 0);
        smoke.begin(Transition::Open, 1.1, SIZE);
        advance_for(smoke, 3.0);
        CHECK(!smoke.active() && !smoke.closed());
        CHECK(smoke.frame(SIZE).smoke == 0 && smoke.frame(SIZE).presence == 1);
    }

    std::uint64_t frame_checksum(const SmokeFrame &frame) {
        std::uint64_t hash = 14695981039346656037ULL;
        const auto word = [&](std::uint64_t value) { hash = (hash ^ value) * 1099511628211ULL; };
        const auto scalar = [&](double value) { word(std::bit_cast<std::uint64_t>(value)); };
        const auto vector = [&](Vec2 value) {
            scalar(value.x);
            scalar(value.y);
        };
        vector(frame.size);
        vector(frame.velocity);
        vector(frame.lag);
        vector(frame.carry);
        vector(frame.position);
        vector(frame.offset);
        scalar(frame.time);
        scalar(frame.seed);
        scalar(frame.smoke);
        scalar(frame.presence);
        scalar(frame.turbulence);
        scalar(frame.trail);
        scalar(frame.life);
        scalar(frame.trail_length);
        scalar(frame.trail_thickness);
        scalar(frame.gather);
        scalar(frame.cohesion);
        scalar(frame.dispersal);
        scalar(frame.fade);
        scalar(frame.mass);
        scalar(frame.drag_follow);
        scalar(frame.contraction);
        scalar(frame.settle);
        scalar(frame.mass_size);
        scalar(frame.mass_roundness);
        scalar(frame.transit);
        vector(frame.head);
        vector(frame.head_velocity);
        vector(frame.head_lag);
        vector(frame.head_half);
        scalar(frame.head_radius);
        vector(frame.origin_uv);
        scalar(frame.order);
        scalar(frame.attract);
        scalar(frame.wind);
        vector(frame.edge_point);
        vector(frame.edge_dir);
        word(frame.color);
        scalar(frame.density);
        scalar(frame.variation);
        word(static_cast<std::uint64_t>(frame.close_source_body.has_value()));
        if (frame.close_source_body) {
            vector(frame.close_source_body->half);
            scalar(frame.close_source_body->radius);
            vector(frame.close_source_body->offset);
            vector(frame.close_source_body->stretch);
        }
        return hash;
    }

    void reset_replays_seeded_transition() {
        Smoke smoke;
        smoke.seed(42);
        const double seedValue = smoke.frame(SIZE).seed;
        const auto open = [&] {
            smoke.begin(Transition::Open, 1.1, SIZE);
            advance_for(smoke, 0.25);
            return frame_checksum(smoke.frame(SIZE));
        };
        const auto firstOpen = open();
        smoke.begin(Transition::Close, 0.85, SIZE);
        advance_for(smoke, 0.2);
        smoke.reset();
        CHECK(!smoke.active() && !smoke.closed());
        CHECK(smoke.frame(SIZE).seed == seedValue);
        CHECK(open() == firstOpen);
    }

    void first_stepped_frame_after_interruption() {
        // Captured on the pre-move implementation to pin the first stepped frame.
        constexpr std::array<std::uint64_t, 4> expected{0x544c02da33bd23aeULL,
            0xaeb4c989ca4ab933ULL,
            0x49090b55cec0aa95ULL,
            0x5bfebf119d23a3f5ULL};
        const SmokeRoute edgeValue{.edge = true, .direction = {.x = 0.6, .y = -0.8}, .reach = 900};
        std::size_t index = 0;
        for (const auto direction : {Transition::Open, Transition::Close}) {
            for (const auto route : {SmokeRoute{}, edgeValue}) {
                Smoke smoke;
                smoke.seed(42);
                const auto previous =
                    direction == Transition::Open ? Transition::Close : Transition::Open;
                smoke.begin(previous, 1.4, SIZE, edgeValue);
                for (int i = 0; i < 48; ++i) {
                    smoke.advance(smoke_detail::STEP, SIZE);
                }
                const auto before = smoke.frame(SIZE);
                CHECK(before.transit > 0.01);
                smoke.begin(direction, 1.1, SIZE, route);
                smoke.advance(smoke_detail::STEP, SIZE);
                const auto frame = smoke.frame(SIZE);
                CHECK(frame.time > before.time);
                const auto checksum = frame_checksum(frame);
                (void)std::printf("first stepped interruption %s/%s: 0x%016" PRIx64 "\n",
                    direction == Transition::Open ? "open" : "close",
                    route.edge ? "edge" : "inside",
                    checksum);
                CHECK(checksum == expected[index++]);
            }
        }
    }

    // Wake smoke must outlive the reform briefly, then fade out gradually rather than vanish.
    void residual_wake_fades_out() {
        Smoke smoke;
        smoke.seed(17);
        advance_for(smoke, 0.7, 120, {.x = 500, .y = 0});
        CHECK(smoke.frame(SIZE).smoke > 0.3 && smoke.frame(SIZE).fade == 1);
        smoke.stop_motion();
        double previous = 1;
        double largest_step = 0;
        bool faded_while_active = false;
        for (int i = 0; i < 120 * 8 && smoke.active(); ++i) {
            smoke.advance(1.0 / 120, SIZE);
            const double fadeValue = smoke.frame(SIZE).fade;
            largest_step = std::max(largest_step, previous - fadeValue);
            faded_while_active = faded_while_active || (fadeValue > 0 && fadeValue < 1);
            previous = fadeValue;
        }
        CHECK(!smoke.active() && previous == 0);
        CHECK(faded_while_active && largest_step < 0.05);
    }

    void substeps_are_rate_independent() {
        Smoke a, b, c;
        a.seed(99);
        b.seed(99);
        c.seed(99);
        advance_for(a, 1.0, 60, {.x = 360, .y = 75});
        advance_for(b, 1.0, 110, {.x = 360, .y = 75});
        advance_for(c, 1.0, 144, {.x = 360, .y = 75});
        const auto first = a.frame(SIZE), second = b.frame(SIZE), third = c.frame(SIZE);
        CHECK(std::abs(first.smoke - second.smoke) < 1e-9);
        CHECK(std::abs(first.smoke - third.smoke) < 1e-9);
        CHECK(std::abs(first.velocity.x - second.velocity.x) < 1e-7);
        CHECK(std::abs(first.position.x - third.position.x) < 1e-6);
        CHECK(std::abs(first.offset.x - second.offset.x) < 1e-7);
    }

    // The fluid is anchored where the window is drawn. Translation the fixed substeps have not
    // consumed yet still moves the frame; otherwise all smoke shakes along the drag whenever
    // display frames fall between substeps.
    void frame_includes_unstepped_translation() {
        Smoke smoke;
        advance_for(smoke, 0.3, 144, {.x = 1800, .y = 0});
        const Vec2 before = smoke.frame(SIZE).position;
        smoke.drive({.x = 7, .y = -3});
        smoke.advance(0.4 * smoke_detail::STEP, SIZE);
        const Vec2 after = smoke.frame(SIZE).position;
        CHECK(std::abs(after.x - before.x - 7) < 1e-9 && std::abs(after.y - before.y + 3) < 1e-9);
    }

    // The canvas must cover the whole fluid, which slides behind moving windows for the wake.
    void bounds_cover_window_and_wake() {
        Smoke smoke;
        advance_for(smoke, 0.8, 120, {.x = 900, .y = 0});
        const Box wake = smoke.bounds(SIZE);
        CHECK(is_usable(wake));
        CHECK(wake.x <= 0 && wake.y <= 0 && wake.x + wake.w >= SIZE.x && wake.y + wake.h >= SIZE.y);
        CHECK(-wake.x > (wake.x + wake.w - SIZE.x) + 100);
        for (const Vec2 size : {Vec2{.x = 20, .y = 2000}, Vec2{.x = 2000, .y = 20}}) {
            const Box box = Smoke{}.bounds(size);
            CHECK(is_usable(box));
            CHECK(box.x < 0 && box.y < 0 && box.x + box.w > size.x && box.y + box.h > size.y);
        }
    }

    void disabled_movement_and_stop_transition() {
        Smoke smoke;
        SmokeParams params;
        params.strength = 0;
        for (int i = 0; i < 240; ++i) {
            smoke.drive({.x = 2, .y = 0});
            smoke.advance(1.0 / 240, SIZE, params);
        }
        CHECK(smoke.frame(SIZE).smoke == 0);
        smoke.stop_motion();
        smoke.begin(Transition::Close, 0.85, SIZE);
        smoke.stop_motion();
        CHECK(smoke.closing());
        advance_for(smoke, 3.0);
        CHECK(smoke.closed());
    }

    void first_layout_move_retains_visible_carry() {
        Smoke smoke;
        smoke.drive({.x = 120, .y = 0}, true);
        CHECK(smoke.active());
        smoke.advance(1.0 / 120, SIZE);
        CHECK(smoke.frame(SIZE).carry.x < -100);
        advance_for(smoke, 5.0);
        CHECK(!smoke.active());
    }

    void grabbed_body_tracks_turns_without_carry() {
        Smoke smoke;
        smoke.drive({120, 0}, true);
        const SmokeParams params{.drag_follow = 1};
        smoke.advance(1.0 / 120, SIZE);
        for (int i = 0; i < 60; ++i) {
            const Vec2 delta = i < 30 ? Vec2{12, 0} : Vec2{0, -12};
            smoke.drive(delta, true);
            smoke.advance(1.0 / 120, SIZE, params, true);
            const auto frame = smoke.frame(SIZE);
            const auto body = smoke_body(frame);
            CHECK(frame.carry.x == 0 && frame.carry.y == 0);
            CHECK(body.offset.x == 0 && body.offset.y == 0);
        }
        const auto grabbed = smoke.frame(SIZE);
        CHECK(grabbed.mass > 0.5 && grabbed.offset.y > 0);
        smoke.advance(1.0 / 120, SIZE, params);
        const auto released = smoke_body(smoke.frame(SIZE));
        CHECK(std::hypot(released.offset.x, released.offset.y) < 8);
    }

    void drag_follow_interpolates_body_offset_and_layout_carry() {
        Smoke original, halfway;
        const SmokeParams partialValue{.drag_follow = 0.5};
        for (int i = 0; i < 60; ++i) {
            const Vec2 delta = i < 40 ? Vec2{12, 0} : Vec2{0, -12};
            original.drive(delta, true);
            halfway.drive(delta, true);
            original.advance(1.0 / 120, SIZE, {}, true);
            halfway.advance(1.0 / 120, SIZE, partialValue, true);
        }
        const auto legacy = original.frame(SIZE);
        const auto partial = halfway.frame(SIZE);
        const auto legacyOffset = smoke_body(legacy).offset;
        const auto partialOffset = smoke_body(partial).offset;
        // The original body coasts across the old heading and lags the new one.
        CHECK(legacyOffset.x > 10 && legacyOffset.y > 10);
        CHECK(std::abs(partialOffset.x - 0.5 * legacyOffset.x) < 1e-9);
        CHECK(std::abs(partialOffset.y - 0.5 * legacyOffset.y) < 1e-9);
        CHECK(legacy.carry.y > 50 && std::abs(partial.carry.y - 0.5 * legacy.carry.y) < 1e-9);
    }

    void drag_body_contracts_at_the_cursor_then_reforms() {
        Smoke smoke, ungrabbed;
        const Vec2 grab{210, -165};
        smoke.advance(0, SIZE, {}, true, grab);
        const auto flat = smoke_body(smoke.frame(SIZE));
        CHECK(flat.offset.x == 0 && flat.offset.y == 0);
        CHECK(flat.half.x == SIZE.x / 2 && flat.half.y == SIZE.y / 2);

        for (int i = 0; i < 180; ++i) {
            const Vec2 delta = i < 120 ? Vec2{10, 0} : Vec2{0, -10};
            smoke.drive(delta, true);
            ungrabbed.drive(delta, true);
            smoke.advance(1.0 / 120, SIZE, {}, true, grab);
            ungrabbed.advance(1.0 / 120, SIZE);
        }
        const auto held = smoke.frame(SIZE);
        const auto control = ungrabbed.frame(SIZE);
        const auto body = smoke_body(held);
        CHECK(held.mass > 0.99);
        CHECK(std::hypot(body.offset.x + held.carry.x - grab.x,
                  body.offset.y + held.carry.y - grab.y) < 1);
        CHECK(held.position.x == control.position.x && held.position.y == control.position.y);
        CHECK(held.offset.x == control.offset.x && held.offset.y == control.offset.y);

        // The first release frame must not use the new pointer or jump to the window centre.
        smoke.advance(1.0 / 120, SIZE, {}, false, Vec2{-200, 100});
        const auto released = smoke.frame(SIZE);
        const auto releasingBody = smoke_body(released);
        CHECK(released.drag_anchor.x == grab.x && released.drag_anchor.y == grab.y);
        CHECK(released.drag_anchor_weight > 0 && released.drag_anchor_weight < 1);
        CHECK(std::hypot(releasingBody.offset.x + released.carry.x - grab.x,
                  releasingBody.offset.y + released.carry.y - grab.y) < 30);

        advance_for(smoke, 5.0);
        const auto rest = smoke.frame(SIZE);
        const auto reformed = smoke_body(rest);
        CHECK(!smoke.active() && rest.drag_anchor_weight == 0);
        CHECK(reformed.offset.x == 0 && reformed.offset.y == 0);
        CHECK(reformed.half.x == flat.half.x && reformed.half.y == flat.half.y);
    }

    void automatic_trail_lifetime_matches_original_amount_curve() {
        Smoke smoke;
        for (const auto &sample : {Vec2{0.0, 0.55}, Vec2{0.65, 0.94}, Vec2{1.0, 1.15}}) {
            smoke.advance(1.0 / 120, SIZE, {.trail = sample.x});
            CHECK(std::abs(smoke.frame(SIZE).life - sample.y) < 1e-9);
        }
        smoke.advance(1.0 / 120, SIZE, {.trail = 1.0, .trail_lifetime = 0.2});
        CHECK(std::abs(smoke.frame(SIZE).life - 0.2) < 1e-9);
    }

    void explicit_trail_reach_expands_the_damage_bounds() {
        Smoke smoke;
        const auto automatic = smoke.bounds(SIZE);
        smoke.advance(1.0 / 120, SIZE, {.trail_length = 1800});
        const auto extended = smoke.bounds(SIZE);
        CHECK(extended.x <= -1800 && extended.x + extended.w >= SIZE.x + 1800);
        CHECK(extended.w > automatic.w && extended.h > automatic.h);
    }

    // Moving contracts the window into its body; stopping expands it back to the exact window.
    void movement_contracts_and_reforms_the_body() {
        Smoke smoke;
        SmokeParams params;
        params.mass = 0.4;
        params.roundness = 0.6;
        const auto resting = smoke_body(smoke.frame(SIZE));
        CHECK(resting.half.x == SIZE.x / 2 && resting.half.y == SIZE.y / 2 && resting.radius == 0);
        for (int i = 0; i < 120; ++i) {
            smoke.drive({.x = 900.0 / 120, .y = 0});
            smoke.advance(1.0 / 120, SIZE, params);
        }
        const auto moving = smoke_body(smoke.frame(SIZE));
        CHECK(moving.half.x < SIZE.x * 0.3 && moving.half.y < SIZE.y * 0.5);
        CHECK(moving.radius > 0 && moving.stretch.x > 0 && std::abs(moving.stretch.y) < 1e-9);
        // Interrupting the reform mid-way continues from the partly expanded body.
        smoke.stop_motion();
        for (int i = 0; i < 24; ++i) {
            smoke.advance(1.0 / 120, SIZE, params);
        }
        const auto partial = smoke_body(smoke.frame(SIZE));
        CHECK(partial.half.x > moving.half.x && partial.half.x < SIZE.x / 2);
        smoke.drive({.x = 900.0 / 120, .y = 0});
        smoke.advance(1.0 / 120, SIZE, params);
        CHECK(std::abs(smoke_body(smoke.frame(SIZE)).half.x - partial.half.x) < 15);
        smoke.stop_motion();
        advance_for(smoke, 6.0);
        const auto reformed = smoke_body(smoke.frame(SIZE));
        CHECK(!smoke.active());
        CHECK(reformed.half.x == SIZE.x / 2 && reformed.half.y == SIZE.y / 2);
        CHECK(reformed.radius == 0 && reformed.offset.x == 0 && reformed.stretch.x == 0);
    }

    void settle_speed_changes_reform_without_changing_entry_or_transitions() {
        Smoke slow, fast;
        SmokeParams slow_params, fast_params;
        slow_params.settle_speed = 0.25;
        fast_params.settle_speed = 2;
        for (int i = 0; i < 120; ++i) {
            slow.drive({.x = 6, .y = 0});
            fast.drive({.x = 6, .y = 0});
            slow.advance(1.0 / 120, SIZE, slow_params);
            fast.advance(1.0 / 120, SIZE, fast_params);
        }
        CHECK(std::abs(slow.frame(SIZE).smoke - fast.frame(SIZE).smoke) < 1e-9);
        CHECK(std::abs(slow.frame(SIZE).mass - fast.frame(SIZE).mass) < 1e-9);
        slow.stop_motion();
        fast.stop_motion();
        for (int i = 0; i < 60; ++i) {
            slow.advance(1.0 / 120, SIZE, slow_params);
            fast.advance(1.0 / 120, SIZE, fast_params);
        }
        CHECK(fast.frame(SIZE).smoke < slow.frame(SIZE).smoke * 0.2);
        CHECK(fast.frame(SIZE).mass < slow.frame(SIZE).mass * 0.2);
        CHECK(smoke_body(fast.frame(SIZE)).half.x > smoke_body(slow.frame(SIZE)).half.x);
        for (int i = 0; i < 120 * 30; ++i) {
            slow.advance(1.0 / 120, SIZE, slow_params);
            fast.advance(1.0 / 120, SIZE, fast_params);
        }
        CHECK(!slow.active() && !fast.active());
        for (const auto direction : {Transition::Open, Transition::Close}) {
            slow.begin(direction, 1.4, SIZE);
            fast.begin(direction, 1.4, SIZE);
            for (int i = 0; i < 120 * 4; ++i) {
                slow.advance(1.0 / 120, SIZE, slow_params);
                fast.advance(1.0 / 120, SIZE, fast_params);
                CHECK(slow.opening() == fast.opening() && slow.closed() == fast.closed());
                CHECK(std::abs(slow.frame(SIZE).smoke - fast.frame(SIZE).smoke) < 1e-9);
                CHECK(std::abs(slow.frame(SIZE).transit - fast.frame(SIZE).transit) < 1e-9);
            }
        }
    }

    // Every edge, growth and shrinkage, including a fixed-centre resize with no translation.
    void resizing_unravels_without_inventing_translation() {
        for (const Vec2 change : {Vec2{.x = 5, .y = 0},
                 Vec2{.x = -5, .y = 0},
                 Vec2{.x = 0, .y = 5},
                 Vec2{.x = 0, .y = -5}}) {
            for (const double anchor : {-0.5, 0.0, 0.5}) {
                Smoke smoke;
                Vec2 size = SIZE;
                const Vec2 translation{.x = change.x * anchor, .y = change.y * anchor};
                for (int i = 0; i < 60; ++i) {
                    size.x += change.x;
                    size.y += change.y;
                    smoke.drive(translation, false, change);
                    CHECK(smoke.active());
                    smoke.advance(1.0 / 120, size);
                }
                const auto frameValue = smoke.frame(size);
                CHECK(frameValue.smoke > 0.3 && frameValue.mass > 0.3);
                CHECK(std::abs(frameValue.position.x - translation.x * 60) < 1e-8);
                CHECK(std::abs(frameValue.position.y - translation.y * 60) < 1e-8);
                if (anchor == 0) {
                    CHECK(frameValue.velocity.x == 0 && frameValue.velocity.y == 0);
                    CHECK(frameValue.carry.x == 0 && frameValue.carry.y == 0);
                }
                for (int i = 0; i < 120 * 8; ++i) {
                    smoke.advance(1.0 / 120, size);
                }
                CHECK(!smoke.active());
                CHECK(smoke_body(smoke.frame(size)).half.x == size.x / 2);
                CHECK(smoke_body(smoke.frame(size)).half.y == size.y / 2);
            }
        }
        Smoke cancelled;
        cancelled.drive({}, false, {.x = 10, .y = 0});
        cancelled.stop_motion();
        cancelled.advance(1.0 / 120, SIZE);
        CHECK(!cancelled.active() && cancelled.frame(SIZE).smoke == 0);
        Smoke disabled;
        for (int i = 0; i < 120; ++i) {
            disabled.drive({}, false, {.x = 5, .y = 0});
            disabled.advance(1.0 / 120, SIZE, {.strength = 0});
        }
        CHECK(disabled.frame(SIZE).smoke == 0 && disabled.frame(SIZE).mass == 0);
    }

    // Size scales the body without changing its shape; roundness reshapes it at constant area.
    void size_and_roundness_are_independent() {
        SmokeFrame frame;
        frame.size = {.x = 900, .y = 300};
        frame.mass = 1;
        const auto body = [&](double size, double roundness) {
            frame.mass_size = size;
            frame.mass_roundness = roundness;
            return smoke_body(frame);
        };
        const auto square = body(1.0, 0.0), small = body(0.5, 0.0), round = body(1.0, 1.0);
        CHECK(std::abs(square.half.x - 450) < 1e-9 && std::abs(square.half.y - 150) < 1e-9);
        CHECK(std::abs(small.half.x / small.half.y - 3.0) < 1e-9);
        CHECK(std::abs(small.half.x - 225) < 1e-9);
        CHECK(std::abs(round.half.x - round.half.y) < 1e-9);
        CHECK(std::abs(round.half.x * round.half.y - 450.0 * 150.0) < 1e-6);
        CHECK(std::abs(round.radius - round.half.x) < 1e-9 && square.radius < 0.2 * square.half.y);
    }

    // Head centres sampled through one opening or closing at 120 Hz.
    std::vector<Vec2> head_path(
        Transition direction, SmokeRoute route, double variation, std::uint64_t seed) {
        Smoke smoke;
        SmokeParams params;
        params.variation = variation;
        smoke.advance(1.0 / 120, SIZE, params);
        smoke.seed(seed);
        smoke.begin(direction, 1.6, SIZE, route);
        std::vector<Vec2> path;
        for (int i = 0; i < 192; ++i) {
            smoke.advance(1.0 / 120, SIZE, params);
            path.push_back(smoke.frame(SIZE).head);
        }
        return path;
    }

    // Closing right: the head gathers on the left edge, somewhere along it, rears back away
    // from the exit before turning toward it, and always leaves through the right screen edge.
    void directional_close_rears_and_exits() {
        const SmokeRoute right{.edge = true, .direction = {.x = 1, .y = 0}, .reach = 900};
        double lowest = SIZE.y, highest = -SIZE.y;
        for (std::uint64_t seed = 1; seed <= 12; ++seed) {
            const auto path = head_path(Transition::Close, right, 1.0, seed);
            const Vec2 start = path[2];
            CHECK(start.x < -0.3 * SIZE.x && start.x > -SIZE.x / 2);
            CHECK(std::abs(start.y) <= 0.75 * SIZE.y / 2 + 1e-6);
            lowest = std::min(lowest, start.y);
            highest = std::max(highest, start.y);
            double back = start.x;
            for (std::size_t i = 0; i < path.size() / 2; ++i) {
                back = std::min(back, path[i].x);
            }
            CHECK(back < start.x - 20);
            CHECK(path.back().x > right.reach);
        }
        CHECK(highest - lowest > 0.2 * SIZE.y);
        // Without variation every window gathers at the middle of the edge and moves alike.
        const auto first = head_path(Transition::Close, right, 0.0, 3);
        const auto second = head_path(Transition::Close, right, 0.0, 11);
        CHECK(std::abs(first[2].y) < 1e-6);
        for (std::size_t i = 0; i < first.size(); ++i) {
            CHECK(std::abs(first[i].x - second[i].x) < 1e-9 &&
                  std::abs(first[i].y - second[i].y) < 1e-9);
        }
    }

    // Opening from the top streams in from the screen edge; inside opening grows from a point
    // within the window and ends as the window.
    void opening_routes() {
        const SmokeRoute top{.edge = true, .direction = {.x = 0, .y = -1}, .reach = 600};
        const auto entering = head_path(Transition::Open, top, 0.5, 5);
        CHECK(entering[2].y < -590);
        CHECK(std::abs(entering.back().x) < 1 && std::abs(entering.back().y) < 1);
        for (std::uint64_t seed = 1; seed <= 12; ++seed) {
            const auto growing = head_path(Transition::Open, {}, 1.0, seed);
            CHECK(std::abs(growing[2].x) < SIZE.x / 2 && std::abs(growing[2].y) < SIZE.y / 2);
        }
        Smoke smoke;
        smoke.begin(Transition::Open, 1.4, SIZE);
        smoke.advance(1.0 / 120, SIZE);
        CHECK(smoke.frame(SIZE).head_half.x < 0.05 * SIZE.x);
        advance_for(smoke, 3.0);
        CHECK(smoke.frame(SIZE).transit == 0 && smoke_body(smoke.frame(SIZE)).half.x == SIZE.x / 2);
    }

    // Non-divisor frame intervals leave a fractional substep remainder in the accumulator;
    // pending translation and resize must not get stuck at a subnormal fixed point and keep
    // Smoke active forever.
    void pending_motion_settles_with_fractional_substep_remainder() {
        for (const double initialOffset : {0.05, 0.5, 0.95}) {
            Smoke smoke;
            smoke.seed(7);
            smoke.drive({.x = 125.0, .y = 42.5}, false, {.x = 250.0, .y = 85.0});
            smoke.advance((1.0 / 60.0) + (initialOffset * smoke_detail::STEP), SIZE);
            for (int i = 0; i < 60 * 8 && smoke.active(); ++i) {
                smoke.advance(1.0 / 60.0, SIZE);
            }
            CHECK(!smoke.active());
        }
    }
}  // namespace

int main() {
    endpoints_and_interruption();
    reset_replays_seeded_transition();
    first_stepped_frame_after_interruption();
    residual_wake_fades_out();
    substeps_are_rate_independent();
    frame_includes_unstepped_translation();
    bounds_cover_window_and_wake();
    disabled_movement_and_stop_transition();
    first_layout_move_retains_visible_carry();
    grabbed_body_tracks_turns_without_carry();
    drag_follow_interpolates_body_offset_and_layout_carry();
    drag_body_contracts_at_the_cursor_then_reforms();
    automatic_trail_lifetime_matches_original_amount_curve();
    explicit_trail_reach_expands_the_damage_bounds();
    movement_contracts_and_reforms_the_body();
    settle_speed_changes_reform_without_changing_entry_or_transitions();
    resizing_unravels_without_inventing_translation();
    size_and_roundness_are_independent();
    directional_close_rears_and_exits();
    opening_routes();
    pending_motion_settles_with_fractional_substep_remainder();
    return g_failures == 0 ? 0 : 1;
}
