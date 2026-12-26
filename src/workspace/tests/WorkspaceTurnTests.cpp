#include <array>
#include <cmath>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

#include "Check.hpp"
#include "FakeWorkspacePort.hpp"
#include "WorkspaceCapturePlanTests.hpp"
#include "workspace/WorkspaceCallbackScope.hpp"

using namespace hyprimate::workspace;
using namespace hyprimate::workspace::test;

namespace {
    const auto LINEAR = [](double time) { return time; };
    const auto SQUARE = [](double time) { return time * time; };

    struct FloatingTestPort : FakeWorkspacePort::PresentationPort, IFloatingPresentationPort {
        [[nodiscard]] std::size_t old_count() const override {
            return FakeWorkspacePort::PresentationPort::old_count();
        }
        [[nodiscard]] std::size_t live_count() const override {
            return FakeWorkspacePort::PresentationPort::live_count();
        }
        [[nodiscard]] FloatingFacts old_window(std::size_t index) const override {
            return FakeWorkspacePort::PresentationPort::old_window(index);
        }
        [[nodiscard]] FloatingFacts live_window(std::size_t index) const override {
            return FakeWorkspacePort::PresentationPort::live_window(index);
        }
        void begin(std::size_t count) override {
            FakeWorkspacePort::PresentationPort::begin(count);
        }
        void emit(const FloatingPresentation &command) override {
            FakeWorkspacePort::PresentationPort::emit(command);
        }
    };

    struct Fixture {
        FakeWorkspaceTurnPort port;
        WorkspaceTurn turn{port};
        std::shared_ptr<FakeWorkspace> one = std::make_shared<FakeWorkspace>(1);
        std::shared_ptr<FakeWorkspace> two = std::make_shared<FakeWorkspace>(2);
        std::shared_ptr<FakeWorkspace> three = std::make_shared<FakeWorkspace>(3);
        std::shared_ptr<FakeWorkspace> four = std::make_shared<FakeWorkspace>(4);
        FakeWorkspaceTurnPort::Composition a = port.composition(one);
        FakeWorkspaceTurnPort::Composition b = port.composition(two);
        FakeWorkspaceTurnPort::Composition c = port.composition(three);
        FakeWorkspaceTurnPort::Composition d = port.composition(four);

        void start() {
            CHECK(turn.stage(a));
            turn.begin(a, b, 1.0, LINEAR);
            CHECK(turn.active());
        }
        void frame(const FakeWorkspaceTurnPort::Composition &current,
            double elapsed,
            bool display = true) {
            port.advance(elapsed);
            turn.frame(current, elapsed);
            if (display && turn.presented_once() && turn.drawable()) {
                turn.presented(true);
            }
        }
        int displays = 0;
        bool draw(RecordingWorkspaceStyle &style, bool matching) {
            const auto ticket = turn.queue(true, [] { return true; });
            const auto result = turn.draw_queued(
                ticket,
                [&] { return &turn; },
                [&](const auto &sample, const auto &may_present) {
                    if (!style.draw(sample.progress, sample.direction, matching) ||
                        !may_present()) {
                        return false;
                    }
                    ++displays;
                    return true;
                });
            using Presentation = decltype(turn)::Presentation;
            return result == Presentation::FirstDisplay || result == Presentation::Displayed;
        }
        void present() {
            frame(b, 0.0);
            CHECK(turn.drawable());
            turn.presented(true);
        }
    };

    struct LandingCallbackPort : FakeWorkspaceTurnPort {
        std::function<void()> on_landed;

        void landed() override {
            FakeWorkspaceTurnPort::landed();
            if (on_landed) {
                on_landed();
            }
        }
    };

    void landing_revision_distinguishes_supersession() {
        for (const bool supersede : {false, true}) {
            LandingCallbackPort port;
            WorkspaceTurn turn{port};
            const auto one = std::make_shared<FakeWorkspace>(1);
            const auto two = std::make_shared<FakeWorkspace>(2);
            const auto from = port.composition(one);
            const auto target = port.composition(two);
            CHECK(turn.stage(from));
            turn.begin(from, target, 1.0, LINEAR);
            turn.frame(target, 0.0);
            CHECK(turn.drawable());
            turn.presented(true);
            if (supersede) {
                port.on_landed = [&] { turn.begin(target, from, 1.0, LINEAR); };
            }
            auto landing_revision = std::uint64_t{0};
            auto outcome = WorkspaceTurn::FrameOutcome::Continued;
            for (int i = 0; i < 40 && port.landings == 0; ++i) {
                port.advance(.05);
                landing_revision = turn.revision();
                outcome = turn.frame(target, .05);
                if (turn.drawable()) {
                    turn.presented(true);
                }
            }
            CHECK(port.landings == 1);
            if (supersede) {
                CHECK(outcome == WorkspaceTurn::FrameOutcome::Superseded);
                CHECK(turn.active());
                CHECK(turn.revision() > landing_revision + 1);
            } else {
                CHECK(outcome == WorkspaceTurn::FrameOutcome::Finished);
                CHECK(!turn.active());
                CHECK(turn.revision() == landing_revision + 1);
            }
        }
    }

    void frame_damage_reentrancy_is_superseded() {
        struct DamageCallbackPort : FakeWorkspaceTurnPort {
            std::function<void()> on_damage;

            void damage() override {
                FakeWorkspaceTurnPort::damage();
                if (const auto callback = std::exchange(on_damage, {})) {
                    callback();
                }
            }
        } port;
        WorkspaceTurn turn{port};
        const auto sourceWorkspace = std::make_shared<FakeWorkspace>(1);
        const auto destinationWorkspace = std::make_shared<FakeWorkspace>(2);
        const auto source = port.composition(sourceWorkspace);
        const auto destination = port.composition(destinationWorkspace);
        CHECK(turn.stage(source));
        turn.begin(source, destination, 1.0, LINEAR);
        turn.frame(destination, 0.0);
        CHECK(turn.drawable());
        turn.presented(true);
        port.on_damage = [&] { turn.cancel(); };
        const auto outcome = turn.frame(destination, .1);
        CHECK(outcome == WorkspaceTurn::FrameOutcome::Superseded);
        CHECK(!turn.active());
    }
    void identity_and_direction() {
        Fixture fixture;
        const auto special = std::make_shared<FakeWorkspace>(99);
        const auto withSpecial = fixture.port.composition(fixture.one, special);
        CHECK(fixture.port.composition(fixture.one).identity == fixture.a.identity);
        CHECK(withSpecial.identity != fixture.a.identity);
        CHECK(fixture.port.composition(fixture.two, special).identity != withSpecial.identity);
        CHECK(blocks_surface_feedback(CaptureKind::SourceIsolated));
        CHECK(!blocks_surface_feedback(CaptureKind::DestinationLive));
        CHECK(blocks_surface_feedback(CaptureKind::DestinationIsolated));
        CHECK(blocks_surface_feedback(CaptureKind::DestinationTurnIsolated));
        CHECK(!blocks_surface_feedback(CaptureKind::AuthoritativeRefreshIsolated));
        CHECK(uses_isolated_scene(CaptureKind::AuthoritativeRefreshIsolated));
        CHECK(!uses_isolated_scene(CaptureKind::DestinationLive));
        CHECK(is_workspace_switch_capture(CaptureKind::SourceIsolated));
        CHECK(is_workspace_switch_capture(CaptureKind::DestinationLive));
        CHECK(is_workspace_switch_capture(CaptureKind::DestinationTurnIsolated));
        CHECK(!is_workspace_switch_capture(CaptureKind::DestinationIsolated));
        CHECK(turn_capture_kind(CaptureKind::DestinationLive, true) ==
              CaptureKind::DestinationTurnIsolated);
        CHECK(
            turn_capture_kind(CaptureKind::DestinationLive, false) == CaptureKind::DestinationLive);
        CHECK(turn_capture_kind(CaptureKind::SourceIsolated, true) == CaptureKind::SourceIsolated);
        CHECK(turn_capture_kind(CaptureKind::DestinationIsolated, true) ==
              CaptureKind::DestinationIsolated);
        CHECK(native_workspace_switch(true, false, false, false, false));
        CHECK(native_workspace_switch(false, true, false, false, false));
        CHECK(native_workspace_switch(false, false, true, true, true));
        CHECK(!native_workspace_switch(false, false, true, false, true));
        CHECK(!native_workspace_switch(false, false, true, true, false));
        CHECK(!native_workspace_switch(false, false, false, true, true));
        CHECK(direction_between({}, 1, false, false) == Direction::Forward);
        CHECK(direction_between(2, 1, false, true) == Direction::Forward);
        CHECK(direction_between(1, 2, true, false) == Direction::Backward);
        // A shader-only admitted pair survives loss of new-transition availability.
        CHECK(preserve_latched_shader_pair({.active = true, .has_program = true, .usable = true}));
        CHECK(
            !preserve_latched_shader_pair({.active = false, .has_program = true, .usable = true}));
        CHECK(
            !preserve_latched_shader_pair({.active = true, .has_program = false, .usable = true}));
        CHECK(
            !preserve_latched_shader_pair({.active = true, .has_program = true, .usable = false}));
        // Without new admission, only a still-active pair's two endpoints may be reused.
        CHECK(transition_destination_allowed({.new_pair_admitted = true,
            .active_pair = true,
            .requested = 3,
            .source = 1,
            .destination = 2}));
        CHECK(transition_destination_allowed({.new_pair_admitted = false,
            .active_pair = true,
            .requested = 1,
            .source = 1,
            .destination = 2}));
        CHECK(transition_destination_allowed({.new_pair_admitted = false,
            .active_pair = true,
            .requested = 2,
            .source = 1,
            .destination = 2}));
        CHECK(!transition_destination_allowed({.new_pair_admitted = false,
            .active_pair = true,
            .requested = 3,
            .source = 1,
            .destination = 2}));
        CHECK(!transition_destination_allowed({.new_pair_admitted = false,
            .active_pair = false,
            .requested = 1,
            .source = 1,
            .destination = 2}));
        CHECK(staged_mutation_current(
            {.ready = true, .same_lifecycle = true, .same_turn = true, .same_revision = true}));
        CHECK(!staged_mutation_current(
            {.ready = false, .same_lifecycle = true, .same_turn = true, .same_revision = true}));
        CHECK(!staged_mutation_current(
            {.ready = true, .same_lifecycle = false, .same_turn = true, .same_revision = true}));
        CHECK(!staged_mutation_current(
            {.ready = true, .same_lifecycle = true, .same_turn = false, .same_revision = true}));
        CHECK(!staged_mutation_current(
            {.ready = true, .same_lifecycle = true, .same_turn = true, .same_revision = false}));
        CHECK(animation_direction(true, "slide right") == Direction::Forward);
        CHECK(animation_direction(false, "slide left") == Direction::Backward);
        CHECK(animation_direction(true, "slide top") == Direction::Backward);
        CHECK(animation_direction(false, "slide bottom") == Direction::Forward);
        CHECK(animation_direction(true, "slide") == Direction::Forward);
        fixture.start();
        CHECK(fixture.turn.direction() == Direction::Forward);
        fixture.turn.cancel();
        CHECK(fixture.turn.stage(fixture.b));
        fixture.turn.begin(fixture.b, fixture.a, 1.0, LINEAR);
        CHECK(fixture.turn.direction() == Direction::Backward);
        fixture.turn.cancel();
        CHECK(fixture.turn.stage(fixture.a));
        fixture.turn.begin(fixture.a, withSpecial, 1.0, LINEAR);
        CHECK(fixture.turn.direction() == Direction::Forward);
        fixture.turn.cancel();
        CHECK(fixture.turn.stage(withSpecial));
        fixture.turn.begin(withSpecial, fixture.a, 1.0, LINEAR);
        CHECK(fixture.turn.direction() == Direction::Backward);
        fixture.turn.cancel();
        CHECK(fixture.turn.stage(fixture.a));
        fixture.turn.begin(fixture.a, fixture.b, 1.0, LINEAR, Direction::Backward);
        CHECK(fixture.turn.direction() == Direction::Backward);
    }

    void latched_shader_pair_lands_after_effect_disable() {
        Fixture fixture;
        WorkspaceTurns turns;
        const auto resolve = [](std::string_view) -> Transition::Curve { return LINEAR; };
        turns.configure(true, 1, .6, "curve", true, resolve);
        const auto activeValue = turns.get(1, fixture.port);
        CHECK(activeValue->stage(fixture.a));
        activeValue->begin(fixture.a, fixture.b, turns.duration(), turns.curve());
        activeValue->frame(fixture.b, 0.0);
        CHECK(activeValue->drawable());
        activeValue->presented(true);

        CHECK(preserve_latched_shader_pair(
            {.active = activeValue->active(), .has_program = true, .usable = true}));
        // configure_style retains the registry duration while the latched entry exists.
        turns.configure(true, 1, turns.duration(), "curve", true, resolve);
        CHECK(turns.enabled());
        CHECK(activeValue->active());
        for (int frame = 0; frame < 16 && activeValue->active(); ++frame) {
            fixture.port.advance(.1);
            activeValue->frame(fixture.b, .1);
            if (activeValue->drawable()) {
                activeValue->presented(true);
            }
        }
        CHECK(!activeValue->active());
        CHECK(fixture.port.landings == 1);

        turns.remove(1);
        turns.configure(true, 1, 0.0, "curve", true, resolve);
        CHECK(!turns.enabled());
        CHECK(!decltype(fixture.turn)::intercept_mutation({.enabled = turns.enabled()}));
        CHECK(turns.find(1) == nullptr);
    }

    void snapshot_endpoints_are_reused_through_reversal() {
        Fixture fixture;
        fixture.port.snapshot_endpoints = true;
        fixture.start();
        fixture.present();
        CHECK(fixture.port.captures.size() == 2);
        fixture.frame(fixture.b, .16);
        CHECK(fixture.turn.stage(fixture.b));
        fixture.turn.begin(fixture.b, fixture.a, 1.0, LINEAR);
        fixture.frame(fixture.a, .10);
        CHECK(fixture.turn.active());
        CHECK(fixture.port.captures.size() == 2);
        // Returning to native presentation resumes its original refresh policy.
        fixture.port.snapshot_endpoints = false;
        fixture.frame(fixture.a, .05);
        CHECK(fixture.port.captures.size() == 3);
    }

    void staging_and_capture_failures() {
        Fixture fixture;
        CHECK(fixture.turn.stage(fixture.a));
        CHECK(fixture.turn.stage(fixture.a));
        CHECK(fixture.port.captures.size() == 1);
        fixture.turn.release_gesture();
        CHECK(fixture.turn.stage(fixture.a));
        CHECK(fixture.port.captures.size() == 2);
        fixture.turn.begin(fixture.a, fixture.b, 1.0, LINEAR);
        CHECK(!fixture.turn.drawable());
        fixture.frame(fixture.b, 0.0);
        CHECK(fixture.turn.drawable());
        CHECK(fixture.port.captures.back().kind == CaptureKind::DestinationLive);
        const auto count = fixture.port.captures.size();
        fixture.frame(fixture.b, 0.0);
        CHECK(fixture.port.captures.size() == count + 1);
        fixture.port.capture_succeeds = false;
        fixture.frame(fixture.b, 0.0);
        CHECK(!fixture.turn.active());
        CHECK(!fixture.turn.stage(fixture.a));
        CHECK(!fixture.turn.active());
        fixture.port.capture_succeeds = true;
        fixture.port.buffers_ready = false;
        CHECK(!fixture.turn.stage(fixture.a));
        fixture.port.buffers_ready = true;
        fixture.start();
        fixture.present();
        fixture.port.capture_succeeds = false;
        CHECK(!fixture.turn.stage(fixture.b));
        CHECK(!fixture.turn.active());
    }

    void gate_and_unpresented_retarget() {
        Fixture fixture;
        fixture.start();
        fixture.frame(fixture.b, 0.2);
        CHECK(fixture.turn.progress() == 0.0);
        CHECK(fixture.turn.stage(fixture.b));
        fixture.turn.begin(fixture.b, fixture.c, 1.0, LINEAR);
        CHECK(fixture.port.source.identity == fixture.a.identity);
        fixture.frame(fixture.c, 0.2);
        CHECK(fixture.turn.progress() == 0.0);
        fixture.turn.presented(true);
        fixture.frame(fixture.c, 0.1);
        CHECK(fixture.turn.progress() > 0.0);
        fixture.turn.cancel();
        fixture.start();
        fixture.turn.begin(fixture.b, fixture.a, 1.0, LINEAR);
        CHECK(!fixture.turn.active());
    }

    void reversal_ignores_a_sample_that_never_reached_the_output() {
        Fixture fixture;
        fixture.start();
        fixture.present();
        RecordingWorkspaceStyle style;
        fixture.frame(fixture.b, .25);
        CHECK(fixture.draw(style, false));
        fixture.frame(fixture.b, .25, false);
        const auto discarded = fixture.turn.queue(true, [] { return true; });
        CHECK(discarded.has_value());
        fixture.turn.begin(fixture.b, fixture.a, 1.0, LINEAR);
        CHECK(std::abs(fixture.turn.progress() - .25) < 1e-12);
        CHECK(fixture.turn.draw_queued(
                  discarded,
                  [&] { return &fixture.turn; },
                  [](const auto &, const auto &) { return true; }) ==
              decltype(fixture.turn)::Presentation::Skipped);
    }

    void reversal_rebases_the_clock_before_the_first_return_frame() {
        Fixture fixture;
        CHECK(fixture.turn.stage(fixture.a));
        fixture.turn.begin(fixture.a, fixture.d, .8, LINEAR);
        fixture.frame(fixture.d, 0.0);
        fixture.turn.presented(true);
        fixture.frame(fixture.d, .0048);
        fixture.port.advance(.05);  // No frame presented in this interval.
        fixture.turn.begin(fixture.d, fixture.a, .8, LINEAR);
        CHECK(std::abs(fixture.turn.progress() - .006) < 1e-12);
        fixture.port.advance(.0005);
        fixture.turn.frame(fixture.a, .0505);
        CHECK(fixture.turn.progress() > .006);  // The first return frame is still braking.
        CHECK(fixture.turn.progress() < .007);
        fixture.turn.presented(true);
        fixture.frame(fixture.a, .0044);
        CHECK(fixture.turn.progress() == 0);
        fixture.frame(fixture.a, 0.0);
        CHECK(!fixture.turn.active() && fixture.port.landings == 1);
    }

    void endpoint_sample_can_be_reversed_before_or_after_display() {
        for (const bool displayEndpoint : {false, true}) {
            Fixture fixture;
            fixture.start();
            fixture.present();
            for (int i = 0; i < 4; ++i) {
                fixture.frame(fixture.b, .24);
            }
            fixture.frame(fixture.b, .05, displayEndpoint);
            CHECK(fixture.turn.drawable() && fixture.turn.progress() == 1);
            fixture.turn.begin(fixture.b, fixture.a, 1.0, LINEAR);
            CHECK(std::abs(fixture.turn.progress() - (displayEndpoint ? 1. : .96)) < 1e-12);
            fixture.frame(fixture.a, .01);
            CHECK(fixture.turn.progress() < 1);
            fixture.turn.cancel();
            CHECK(!fixture.turn.drawable());
        }
        Fixture fixture;
        fixture.start();
        fixture.present();
        fixture.turn.begin(fixture.b, fixture.a, 1.0, LINEAR);
        fixture.frame(fixture.a, 0.0);
        CHECK(!fixture.turn.active() && fixture.port.landings == 1);
    }

    void reversal_and_coalescing() {
        Fixture fixture;
        fixture.start();
        fixture.present();
        fixture.frame(fixture.b, 0.2);
        const double before = fixture.turn.progress();
        CHECK(fixture.turn.stage(fixture.b));
        fixture.turn.begin(fixture.b, fixture.a, 1.0, LINEAR);
        CHECK(fixture.turn.progress() == before);
        fixture.frame(fixture.a, 0.01);
        CHECK(fixture.turn.progress() > before);  // velocity survives the reversal
        fixture.turn.begin(fixture.a, fixture.c, 1.0, LINEAR);
        fixture.turn.begin(fixture.c, fixture.d, 1.0, LINEAR);
        for (int i = 0; i < 40 && fixture.port.destination.identity != fixture.d.identity; ++i) {
            fixture.frame(fixture.d, 0.05);
        }
        CHECK(fixture.turn.active());
        CHECK(fixture.port.source.identity == fixture.a.identity);
        CHECK(fixture.port.destination.identity == fixture.d.identity);
        CHECK(fixture.port.swaps == 0);  // reversal finishes at the source
    }

    struct PairRig {
        using Composition = FakeWorkspaceTurnPort::Composition;

        PairRig(int from, int to)
            : from_workspace{std::make_shared<FakeWorkspace>(from)},
              to_workspace{std::make_shared<FakeWorkspace>(to)},
              turn{port},
              src{port.composition(from_workspace)},
              dst{port.composition(to_workspace)} {
        }

        void step(const Composition &current, double elapsed) {
            port.advance(elapsed);
            turn.frame(current, elapsed);
            if (turn.drawable()) {
                turn.presented(true);
            }
        }

        void present() {
            turn.frame(dst, 0.0);
            CHECK(turn.drawable());
            turn.presented(true);
        }

        std::shared_ptr<FakeWorkspace> from_workspace;
        std::shared_ptr<FakeWorkspace> to_workspace;
        FakeWorkspaceTurnPort port;
        WorkspaceTurn turn;
        Composition src;
        Composition dst;
    };

    Direction opposite(Direction direction) {
        return direction == Direction::Forward ? Direction::Backward : Direction::Forward;
    }

    constexpr std::array<std::pair<int, int>, 5> INDEX_PAIRS{{
        {1, 2},
        {2, 1},
        {1, 10},
        {10, 1},
        {2, 5},
    }};

    constexpr std::array<Direction, 2> WHEELS{Direction::Forward, Direction::Backward};

    // Reverse at `reverse_at` after presented frames; the original pair and wheel direction hold.
    void run_reversal_matrix_case(int from, int to, Direction wheel, double reverse_at) {
        PairRig rig{from, to};
        auto &turn = rig.turn;
        CHECK(turn.stage(rig.src));
        turn.begin(rig.src, rig.dst, 1.0, LINEAR, wheel);
        CHECK(turn.direction() == wheel);
        rig.present();
        for (int i = 0; i < 200 && turn.progress() < reverse_at; ++i) {
            rig.step(rig.dst, .05);
        }
        CHECK(turn.active() && turn.drawable());
        const double before = turn.progress();
        CHECK(before >= reverse_at && before < 1.0);

        const auto pre = turn.queue(true, [] { return true; });
        CHECK(pre.has_value());
        if (!pre) {
            return;
        }
        const auto issued = turn.queued_sample(*pre);
        CHECK(issued.has_value());
        if (!issued) {
            return;
        }

        // The reverse request carries the opposite native direction; it must be ignored.
        turn.begin(rig.dst, rig.src, 1.0, LINEAR, opposite(wheel));
        CHECK(turn.direction() == wheel);
        CHECK(std::abs(turn.progress() - before) < 1e-12);  // no jump at retarget
        CHECK(turn.source().identity == rig.src.identity);
        CHECK(turn.destination().identity == rig.dst.identity);

        int draws = 0;
        const auto stale = WorkspaceTurn::draw_queued(
            pre,
            [&] { return &turn; },
            [&](const auto &, const auto &) {
                ++draws;
                return true;
            });
        CHECK(stale == WorkspaceTurn::Presentation::Skipped);
        CHECK(draws == 0);

        const auto reissued = turn.queue(true, [] { return true; });
        CHECK(reissued.has_value());
        if (!reissued) {
            return;
        }
        const auto after = turn.queued_sample(*reissued);
        CHECK(after.has_value());
        if (!after) {
            return;
        }
        CHECK(after->generation == issued->generation);  // same pair keeps its generation
        CHECK(after->direction == wheel);
        CHECK(std::abs(after->progress - before) < 1e-12);

        bool reversed = false;
        for (int i = 0; i < 200 && turn.active(); ++i) {
            rig.step(rig.src, .05);
            reversed = reversed || turn.progress() < before - 1e-9;
        }
        CHECK(reversed);  // velocity carries briefly, then braking reverses progress
        CHECK(!turn.active());
        CHECK(rig.port.landings == 1);
        CHECK(rig.port.swaps == 0);
    }

    void reversal_index_matrix() {
        for (const auto &[from, to] : INDEX_PAIRS) {
            for (const auto wheel : WHEELS) {
                for (const double reverse_at : {.1, .5, .9}) {
                    run_reversal_matrix_case(from, to, wheel, reverse_at);
                }
            }
        }
    }

    // Alternating opposite retargets while mid-transition keep the pair, wheel and timeline.
    void repeated_opposite_retarget_keeps_pair_and_wheel() {
        for (const auto &[from, to] : INDEX_PAIRS) {
            for (const auto wheel : WHEELS) {
                PairRig rig{from, to};
                auto &turn = rig.turn;
                CHECK(turn.stage(rig.src));
                turn.begin(rig.src, rig.dst, 1.0, LINEAR, wheel);
                rig.present();
                for (int i = 0; i < 200 && turn.progress() < .5; ++i) {
                    rig.step(rig.dst, .05);
                }
                for (int flip = 0; flip < 4 && turn.active(); ++flip) {
                    const bool toSource = flip % 2 == 0;
                    const auto &target = toSource ? rig.src : rig.dst;
                    const auto &origin = toSource ? rig.dst : rig.src;
                    const double before = turn.progress();
                    turn.begin(origin, target, 1.0, LINEAR, opposite(wheel));
                    CHECK(std::abs(turn.progress() - before) < 1e-12);
                    CHECK(turn.direction() == wheel);
                    CHECK(turn.source().identity == rig.src.identity);
                    CHECK(turn.destination().identity == rig.dst.identity);
                    for (int frame = 0; frame < 3 && turn.active(); ++frame) {
                        rig.step(target, .03);
                    }
                }
                for (int i = 0; i < 200 && turn.active(); ++i) {
                    rig.step(rig.dst, .05);
                }
                CHECK(!turn.active());
                CHECK(rig.port.landings == 1);
                CHECK(rig.port.swaps == 0);
            }
        }
    }

    void returning_to_destination_discards_pending() {
        Fixture fixture;
        fixture.start();
        fixture.present();
        fixture.turn.begin(fixture.b, fixture.c, 1.0, LINEAR);
        fixture.turn.begin(fixture.c, fixture.b, 1.0, LINEAR);
        for (int i = 0; i < 30 && fixture.turn.active(); ++i) {
            fixture.frame(fixture.b, 0.05);
        }
        CHECK(!fixture.turn.active());
        CHECK(fixture.port.swaps == 0);
    }

    void returning_to_current_target_preserves_timeline() {
        Fixture fixture;
        Fixture uninterrupted;
        fixture.start();
        uninterrupted.start();
        fixture.present();
        uninterrupted.present();
        fixture.frame(fixture.b, .2);
        uninterrupted.frame(uninterrupted.b, .2);
        fixture.turn.begin(fixture.b, fixture.c, 1.0, LINEAR);
        fixture.turn.begin(fixture.c, fixture.b, 1.0, LINEAR);
        for (int i = 0; i < 20 && uninterrupted.turn.active(); ++i) {
            fixture.frame(fixture.b, .05);
            uninterrupted.frame(uninterrupted.b, .05);
            CHECK(std::abs(fixture.turn.progress() - uninterrupted.turn.progress()) < 1e-9);
            CHECK(fixture.turn.active() == uninterrupted.turn.active());
        }
        CHECK(!fixture.turn.active());
        CHECK(fixture.port.swaps == 0);
    }

    void destination_swap_and_stall() {
        Fixture fixture;
        fixture.port.next_wallpaper = {.texture = 10, .generation = 1};
        fixture.port.frame_gap = 1.0;
        fixture.start();
        fixture.port.next_wallpaper = {.texture = 20, .generation = 2};
        fixture.present();
        fixture.frame(fixture.b, 0.32);  // A slow refresh inside a one-second flight.
        CHECK(fixture.turn.active());
        CHECK(std::abs(fixture.turn.progress() - 0.32) < 1e-6);
        fixture.port.next_wallpaper = {.texture = 30, .generation = 3};
        fixture.turn.begin(fixture.b, fixture.c, 1.0, LINEAR);
        for (int i = 0; i < 30 && fixture.port.swaps == 0; ++i) {
            fixture.frame(fixture.c, 0.05);
        }
        CHECK(fixture.port.swaps == 1);
        CHECK(fixture.port.source.identity == fixture.b.identity);
        CHECK(fixture.port.destination.identity == fixture.c.identity);
        CHECK(fixture.port.source.wallpaper.texture == 20);
        CHECK(fixture.port.source.wallpaper.generation == 2);
        CHECK(fixture.port.destination.wallpaper.texture == 30);
        CHECK(fixture.port.destination.wallpaper.generation == 3);
        CHECK(fixture.turn.active());
        fixture.turn.presented(true);
        fixture.turn.begin(fixture.c, fixture.d, 1.0, LINEAR);
        fixture.frame(fixture.d, hyprimate::STALL_SECONDS + 1.0);
        CHECK(!fixture.turn.active());
    }

    void completed_render_is_not_a_clock_stall() {
        using Outcome = WorkspaceTurn::FrameOutcome;
        Fixture fixture;
        fixture.start();
        fixture.present();
        fixture.port.advance(.2);
        CHECK(fixture.turn.frame(fixture.b, .2, .1) == Outcome::Continued);
        CHECK(std::abs(fixture.turn.progress() - .2) < 1e-6);  // Normal cadence is unchanged.
        fixture.port.advance(.6);
        CHECK(fixture.turn.frame(fixture.b, .6, .5) == Outcome::Continued);
        CHECK(std::abs(fixture.turn.progress() - .3) < 1e-6);
        fixture.port.advance(.8);
        CHECK(fixture.turn.frame(fixture.b, .8, .5) == Outcome::Finished);
        CHECK(!fixture.turn.active());
        CHECK(fixture.port.diagnostics.back() == "clock-stall");
    }

    void bundled_style_timing_slow_frame_preserves_only_the_builtin_journey() {
        for (const bool bundledStyleTiming : {false, true}) {
            Fixture fixture;
            fixture.port.frame_gap = configured_frame_gap(1.0, true, bundledStyleTiming);
            fixture.start();
            fixture.present();
            fixture.frame(fixture.b, .32);
            if (bundledStyleTiming) {
                CHECK(fixture.turn.active());
                CHECK(std::abs(fixture.turn.progress() - .32) < 1e-6);
                fixture.frame(fixture.b, 1.01);
                CHECK(!fixture.turn.active());
            } else {
                CHECK(!fixture.turn.active());
            }
        }
    }

    void adaptive_capture_and_queued_distance() {
        Fixture fixture;
        fixture.port.boundary = 0.22;
        fixture.start();
        fixture.present();  // Both slots are coherent even if the destination is too distant for
                            // live refresh.
        const auto firstValue = fixture.port.captures.size();
        fixture.frame(fixture.b, 0.12);
        CHECK(fixture.port.inactive_source == fixture.a.identity);
        fixture.frame(fixture.b, 0.2);
        fixture.frame(fixture.b, 0.2);
        CHECK(fixture.port.captures.size() ==
              firstValue + 1);  // Destination remains live during takeoff too.
        CHECK(fixture.turn.stage(fixture.b));
        CHECK(fixture.port.captures.size() ==
              firstValue + 1);  // An interruption in flight must not replace a frozen image.
        fixture.frame(fixture.b, 0.2);
        fixture.frame(fixture.b, 0.15);
        CHECK(fixture.port.captures.size() == firstValue + 2);
        fixture.turn.begin(fixture.b, fixture.c, 1.0, LINEAR);
        fixture.turn.begin(fixture.c, fixture.d, 1.0, LINEAR);
        CHECK(fixture.port.timed_pair.first == fixture.b.identity &&
              fixture.port.timed_pair.second == fixture.d.identity);
        CHECK(fixture.turn.source().identity == fixture.a.identity &&
              fixture.turn.destination().identity == fixture.b.identity);
        fixture.turn.begin(fixture.d, fixture.a, 1.0, LINEAR);
        CHECK(fixture.port.timed_pair.first == fixture.a.identity &&
              fixture.port.timed_pair.second == fixture.b.identity);
        CHECK(fixture.turn.progress() > 0.8);
    }

    void cancellation_and_monitors() {
        Fixture first;
        Fixture second;
        first.start();
        second.start();
        first.present();
        second.present();
        first.port.buffers_ready = false;
        first.frame(first.b, 0.1);
        CHECK(!first.turn.active());
        CHECK(second.turn.active());
        second.turn.cancel();  // monitor removal destroys/cancels only its own turn
        CHECK(!second.turn.drawable());
        first.port.buffers_ready = true;
        first.start();
        first.frame(first.a, 0.0);  // destination has never been captured
        CHECK(!first.turn.active());
        second.start();
        second.frame(second.b, 0.0);
        const int damageBefore = second.port.damages;
        second.turn.presented(false);
        CHECK(second.port.damages > damageBefore);
        CHECK(!second.turn.active());
    }

    void lifetime_and_curve_latching() {
        Fixture fixture;
        FakeWorkspace address{1};
        fixture.one = std::shared_ptr<FakeWorkspace>(&address, [](FakeWorkspace *) {});
        fixture.a = fixture.port.composition(fixture.one);
        fixture.start();
        fixture.present();
        fixture.frame(fixture.b, 0.1);
        auto old_id = fixture.a.identity;
        fixture.one.reset();
        const auto replacement = std::shared_ptr<FakeWorkspace>(&address, [](FakeWorkspace *) {});
        const auto fresh = fixture.port.composition(replacement);
        CHECK(fresh.identity != old_id);
        fixture.turn.begin(fixture.b, fresh, 1.0, SQUARE);
        fixture.frame(fresh, 0.1);
        CHECK(std::abs(fixture.turn.progress() - 0.2) < 0.000001);
        for (int i = 0; i < 30 && fixture.port.swaps == 0; ++i) {
            fixture.frame(fresh, 0.05);
        }
        CHECK(fixture.port.swaps == 1);  // new identity is pending, not a reversal
        fixture.turn.presented(true);
        fixture.frame(fresh, 0.2);
        CHECK(std::abs(fixture.turn.progress() - 0.04) < 0.000001);
    }

    void drawing_and_fallback() {
        Fixture fixture;
        RecordingWorkspaceStyle style;
        CHECK(!fixture.draw(style, true));
        CHECK(style.draws.empty());
        fixture.start();
        CHECK(!fixture.draw(style, true));
        fixture.frame(fixture.b, 0.0);
        style.live_value = 0.25;
        CHECK(fixture.draw(style, true));
        CHECK(style.draws.size() == 1);
        if (style.draws.empty()) {
            return;
        }
        CHECK(style.draws.back().matching_wallpaper);
        CHECK(style.draws.back().live_value == 0.25);
        fixture.frame(fixture.b, 0.1);
        style.live_value = 0.75;
        CHECK(fixture.draw(style, false));
        CHECK(style.draws.back().progress > 0.0);
        CHECK(!style.draws.back().matching_wallpaper);
        CHECK(style.draws.back().live_value == 0.75);
        CHECK(fixture.displays == 2);
        style.succeeds = false;
        CHECK(!fixture.draw(style, false));
        CHECK(fixture.displays == 2);
        CHECK(!fixture.turn.active());
    }

    void queued_presentation_obeys_current_policy() {
        Fixture fixture;
        fixture.start();
        fixture.frame(fixture.b, 0.0);
        const auto ticket = fixture.turn.queue(true, [] { return true; });
        CHECK(ticket);
        fixture.port.safety_facts.protected_content = true;
        const auto current = [&] { return &fixture.turn; };
        using Turn = decltype(fixture.turn);
        int renders = 0;
        const auto display = [&] {
            ++fixture.displays;
            return true;
        };
        const auto draw = [&](const auto &, const auto &may_present) {
            ++renders;
            return may_present() && display();
        };
        CHECK(Turn::draw_queued(ticket, current, draw) == Turn::Presentation::Cancelled);
        CHECK(renders == 0 && fixture.displays == 0);
        CHECK(!fixture.turn.presented_once());

        fixture.port.safety_facts.protected_content = false;
        fixture.start();
        fixture.frame(fixture.b, 0.0);
        const auto replacement = fixture.turn.queue(true, [] { return true; });
        CHECK(Turn::draw_queued(ticket, current, draw) == Turn::Presentation::Skipped);
        CHECK(renders == 0 && fixture.displays == 0);
        CHECK(Turn::draw_queued(replacement, current, draw) == Turn::Presentation::FirstDisplay);
        CHECK(renders == 1 && fixture.displays == 1);

        const auto next = fixture.turn.queue(true, [] { return true; });
        const auto changePolicy = [&](const auto &, const auto &may_present) {
            fixture.port.safety_facts.locked = true;
            return may_present() && display();
        };
        CHECK(Turn::draw_queued(next, current, changePolicy) == Turn::Presentation::Cancelled);
        CHECK(fixture.displays == 1);
    }

    void policy_revoked_inside_successful_draw_is_not_presented() {
        Fixture fixture;
        fixture.start();
        fixture.frame(fixture.b, 0.0);
        const auto ticket = fixture.turn.queue(true, [] { return true; });
        CHECK(ticket);
        int draws = 0;
        const auto current = [&] { return &fixture.turn; };
        const auto draw = [&](const auto &, const auto &may_present) {
            CHECK(may_present());
            ++draws;
            fixture.port.safety_facts.protected_content = true;
            return true;  // The renderer completed, but the output can no longer be published.
        };
        CHECK(WorkspaceTurn::draw_queued(ticket, current, draw) ==
              WorkspaceTurn::Presentation::Cancelled);
        CHECK(draws == 1);
        CHECK(!fixture.turn.presented_once());
        CHECK(!fixture.turn.active());
        CHECK(WorkspaceTurn::draw_queued(ticket, current, draw) ==
              WorkspaceTurn::Presentation::Skipped);
        CHECK(draws == 1);
    }

    void replacement_during_package_draw_cannot_present_the_old_frame() {
        Fixture fixture;
        WorkspaceTurns turns;
        const auto queue = [&] {
            auto &turn = *turns.get(1, fixture.port);
            CHECK(turn.stage(fixture.a));
            turn.begin(fixture.a, fixture.b, 1.0, LINEAR);
            turn.frame(fixture.b, 0.0);
            return turn.queue(true, [] { return true; });
        };
        const auto ticket = queue();
        CHECK(ticket);
        std::optional<TurnTicket> replacement;
        using Turn = decltype(fixture.turn);
        const auto current = [&] { return turns.find(1); };
        const auto draw = [&](const auto &, const auto &may_present) {
            if (!may_present()) return false;
            ++fixture.displays;
            return true;
        };
        const auto replace = [&](const auto &sample, const auto &may_present) {
            turns.remove(1);
            replacement = queue();  // Same monitor and endpoints, different turn.
            return draw(sample, may_present);
        };
        CHECK(Turn::draw_queued(ticket, current, replace) == Turn::Presentation::Skipped);
        CHECK(fixture.displays == 0);
        CHECK(Turn::draw_queued(replacement, current, draw) == Turn::Presentation::FirstDisplay);
        CHECK(fixture.displays == 1);
    }

    void callback_invalidation_does_not_resurrect_work() {
        Fixture fixture;
        fixture.start();
        fixture.present();
        CHECK(!fixture.turn.queue(true, [&] {
            fixture.turn.cancel();
            return true;
        }));
        CHECK(!fixture.turn.active());
        fixture.start();
        fixture.present();
        fixture.port.hud_enabled = true;
        int steps = 0;
        fixture.turn.replay_hud([&](HudReplay) {
            ++steps;
            fixture.turn.cancel();
        });
        CHECK(steps == 1);

        fixture.start();
        fixture.present();
        const auto ticket = fixture.turn.queue(true, [] { return true; });
        CHECK(decltype(fixture.turn)::draw_queued(
                  ticket,
                  [&] { return &fixture.turn; },
                  [&](const auto &, const auto &may_present) {
                      fixture.turn.cancel();
                      if (!may_present()) return false;
                      ++fixture.displays;
                      return true;
                  }) == decltype(fixture.turn)::Presentation::Skipped);
        CHECK(fixture.displays == 0);

        fixture.port.safety_facts = {};
        fixture.start();
        fixture.present();
        std::optional<TurnTicket> inner_ticket;
        CHECK(!fixture.turn.queue(true, [&] {
            inner_ticket = fixture.turn.queue(true, [] { return true; });
            return true;
        }));
        CHECK(inner_ticket);
        CHECK(decltype(fixture.turn)::draw_queued(
                  inner_ticket,
                  [&] { return &fixture.turn; },
                  [&](const auto &, const auto &may_present) {
                      if (!may_present()) return false;
                      ++fixture.displays;
                      return true;
                  }) == decltype(fixture.turn)::Presentation::Displayed);

        int depth = 2;
        int *marker = &depth;
        try {
            const ScopedRestore depthScope{depth};
            const ScopedRestore markerScope{marker};
            ++depth;
            marker = nullptr;
            throw 1;
        } catch (int) {
        }
        CHECK(depth == 2 && marker == &depth);
    }

    void capture_and_curve_callbacks_cannot_revive_cancelled_turns() {
        struct Port : FakeWorkspaceTurnPort {
            std::function<void()> callback;
            bool capture(CaptureKind kind, const Composition &composition) override {
                const bool result = FakeWorkspacePort::capture(kind, to_fake(composition));
                if (const auto call = std::exchange(callback, {})) {
                    call();
                }
                return result;
            }
        } port;
        WorkspaceTurn turn{port};
        const auto one = std::make_shared<FakeWorkspace>(1);
        const auto two = std::make_shared<FakeWorkspace>(2);
        const auto a = port.composition(one);
        const auto b = port.composition(two);
        port.callback = [&] { turn.release_gesture(); };
        CHECK(!turn.stage(a));
        turn.begin(a, b, 1.0, LINEAR);
        CHECK(!turn.active());
        CHECK(turn.stage(a));
        turn.begin(a, b, 1.0, LINEAR);
        port.callback = [&] { turn.cancel(); };
        turn.frame(b, 0.0);
        CHECK(!turn.active() && !turn.drawable());

        CHECK(turn.stage(a));
        bool cancel_on_curve = false;
        turn.begin(a, b, 1.0, [&](double time) {
            if (cancel_on_curve) {
                turn.cancel();
            }
            return time;
        });
        turn.frame(b, 0.0);
        turn.presented(true);
        cancel_on_curve = true;
        turn.frame(b, 0.1);
        CHECK(!turn.active() && !turn.drawable());

        CHECK(turn.stage(a));
        bool release_during_sample = true;
        bool throw_during_sample = false;
        turn.begin(a, b, 1.0, [&](double time) {
            if (std::exchange(release_during_sample, false)) {
                turn.release_gesture();
            }
            if (throw_during_sample) {
                throw 1;
            }
            return time;
        });
        turn.frame(b, 0.0);
        turn.presented(true);
        turn.frame(b, .1);
        CHECK(turn.drawable() && turn.progress() == 0.0);
        turn.frame(b, .1);
        CHECK(turn.drawable() && std::abs(turn.progress() - .1) < 1e-9);
        throw_during_sample = true;
        const auto curveOutcome = turn.frame(b, .1);
        CHECK(curveOutcome == WorkspaceTurn::FrameOutcome::Finished);
        CHECK(!turn.active());
        port.callback = [&] {
            CHECK(turn.stage(a));
            turn.begin(a, b, 1.0, LINEAR);
        };
        CHECK(!turn.stage(a));
        CHECK(turn.active() && turn.destination().identity == b.identity);

        WorkspaceTurns turns;
        const auto linear = [](std::string_view) -> Transition::Curve { return LINEAR; };
        turns.configure(
            true, 1, 1.0, "initial", true, [&](std::string_view name) -> Transition::Curve {
                CHECK(name == "initial");
                turns.configure(true, 2, 2.0, "nested", true, linear);
                CHECK(name == "initial");
                return SQUARE;
            });
        CHECK(turns.enabled() && turns.duration() == 2.0);
        CHECK(std::abs(turns.curve()(0.5) - 0.5) < 0.000001);
        auto retained = turns.get(1, port);
        CHECK(retained->stage(a));
        retained->begin(a, b, 1.0, LINEAR);
        retained->frame(b, 0.0);
        const auto queued = retained->queue(true, [] { return true; });
        turns.reload();
        int displays = 0;
        using Turn = WorkspaceTurn;
        CHECK(Turn::Presentation::Skipped == Turn::draw_queued(
                                                 queued,
                                                 [&] { return retained.get(); },
                                                 [&](const auto &, const auto &may_present) {
                                                     if (!may_present()) return false;
                                                     ++displays;
                                                     return true;
                                                 }));
        CHECK(displays == 0 && retained->active());
    }

    void registry_settings_and_reload() {
        FakeWorkspaceTurnPort first;
        FakeWorkspaceTurnPort second;
        WorkspaceTurns turns;
        int resolutions = 0;
        bool use_square = false;
        const auto resolve = [&](std::string_view) -> Transition::Curve {
            ++resolutions;
            return use_square ? Transition::Curve(SQUARE) : Transition::Curve(LINEAR);
        };
        turns.configure(true, 1, 1.0, "curve", true, resolve);
        CHECK(turns.enabled());
        CHECK(resolutions == 1);
        auto &turn = *turns.get(1, first);
        auto &other = *turns.get(2, second);
        const auto one = std::make_shared<FakeWorkspace>(1);
        const auto two = std::make_shared<FakeWorkspace>(2);
        const auto source = first.composition(one);
        const auto destination = first.composition(two);
        CHECK(turn.stage(source));
        turn.begin(source, destination, turns.duration(), turns.curve());
        turn.frame(destination, 0.0);
        turn.presented(true);
        turn.frame(destination, 0.1);
        CHECK(other.stage(source));
        other.begin(source, destination, turns.duration(), turns.curve());
        turns.configure(true, 1, 2.0, "curve", false, resolve);
        CHECK(resolutions == 2);
        use_square = true;
        turns.reload();
        turns.configure(true, 1, 2.0, "curve", false, resolve);
        CHECK(resolutions == 3);
        turn.frame(destination, 0.1);
        CHECK(std::abs(turn.progress() - 0.2) < 0.000001);
        CHECK(std::abs(turns.curve()(0.5) - 0.25) < 0.000001);
        CHECK(turns.duration() == 2.0);
        turn.cancel();
        CHECK(turn.stage(source));
        turn.begin(source, destination, turns.duration(), turns.curve());
        turn.frame(destination, 0.0);
        turn.presented(true);
        turn.frame(destination, 0.2);
        CHECK(std::abs(turn.progress() - 0.01) < 0.000001);
        turns.remove(1);
        CHECK(turns.find(1) == nullptr);
        CHECK(turns.find(2) != nullptr && turns.find(2)->active());
        turns.configure(true, 2, 2.0, "curve", false, resolve);
        CHECK(turns.find(2) == nullptr);
        turns.get(2, second);
        turns.configure(false, 2, 2.0, "curve", false, resolve);
        CHECK(!turns.enabled());
        CHECK(turns.find(2) == nullptr);
        WorkspaceTurns delayed;
        int attempts = 0;
        const auto delayedResolve = [&](std::string_view) -> Transition::Curve {
            ++attempts;
            return attempts == 1 ? Transition::Curve{} : Transition::Curve(LINEAR);
        };
        delayed.configure(true, 1, 1.0, "curve", false, delayedResolve);
        CHECK(!delayed.curve());
        CHECK(!delayed.enabled());
        delayed.configure(true, 1, 1.0, "curve", false, delayedResolve);
        CHECK(attempts == 2);
        CHECK(static_cast<bool>(delayed.curve()));
        CHECK(delayed.enabled());
    }

    void zero_duration_releases_turn_to_native() {
        Fixture fixture;
        WorkspaceTurns turns;
        int resolutions = 0;
        const auto resolve = [&](std::string_view) -> Transition::Curve {
            ++resolutions;
            return LINEAR;
        };
        turns.configure(true, 1, .6, "curve", true, resolve);
        const auto activeValue = turns.get(1, fixture.port);
        CHECK(activeValue->stage(fixture.a));
        activeValue->begin(fixture.a, fixture.b, turns.duration(), turns.curve());
        CHECK(activeValue->active());

        turns.configure(true, 1, 0.0, "curve", true, resolve);
        CHECK(!turns.enabled());
        CHECK(!decltype(fixture.turn)::intercept_mutation({.enabled = turns.enabled()}));
        CHECK(!activeValue->active());
        CHECK(turns.find(1) == nullptr);
        CHECK(resolutions == 1);

        turns.configure(true, 1, .6, "curve", true, resolve);
        CHECK(turns.enabled());
        CHECK(resolutions == 2);
    }

    void wallpaper_identity_matching() {
        using Identity = WallpaperIdentity<int>;
        const std::array<Identity, 2> source{
            {{.texture = 7, .generation = 1}, {.texture = 8, .generation = 2}}};
        auto destination = source;
        CHECK(wallpaper_matches<int>(source, destination));
        destination[1].generation = 3;
        CHECK(!wallpaper_matches<int>(source, destination));
        destination = source;
        destination[0].texture = 9;
        CHECK(!wallpaper_matches<int>(source, destination));
        CHECK(!wallpaper_matches<int>(source, std::span<const Identity>(destination.data(), 1)));
    }

    void blend_handoff_and_failures() {
        Fixture fixture;
        fixture.port.boundary = .22;
        fixture.start();
        fixture.present();
        fixture.frame(fixture.b, .2);
        fixture.frame(fixture.b, .2);
        fixture.frame(fixture.b, .2);
        CHECK(fixture.port.clones.empty());
        fixture.frame(fixture.b, .2);
        CHECK(fixture.port.clones.size() == 1);
        CHECK(fixture.port.clones.front() == CaptureKind::DestinationLive);
        CHECK(fixture.turn.blend_mix(CaptureKind::DestinationLive) == 0.0);
        fixture.port.advance(.02);
        const double firstMix = fixture.turn.blend_mix(CaptureKind::DestinationLive);
        CHECK(firstMix > .24 && firstMix < .26);
        CHECK(fixture.turn.blend_mix(CaptureKind::DestinationLive) >= firstMix);
        fixture.port.advance(.08);
        CHECK(fixture.turn.blend_mix(CaptureKind::DestinationLive) == 1.0);
        CHECK(fixture.port.releases.size() == 1);

        Fixture failure;
        failure.port.boundary = .22;
        failure.start();
        failure.present();
        failure.frame(failure.b, .2);
        failure.frame(failure.b, .2);
        failure.frame(failure.b, .2);
        failure.port.clone_succeeds = false;
        failure.frame(failure.b, .2);
        CHECK(!failure.turn.active());
    }

    void inactive_source_guards() {
        Fixture fixture;
        fixture.start();
        fixture.present();
        fixture.port.inactive_facts.popup = true;
        fixture.frame(fixture.b, .01);
        CHECK(fixture.port.inactive_source == 0);
        fixture.port.hud_enabled = true;
        fixture.frame(fixture.b, .01);
        CHECK(fixture.port.inactive_source == fixture.a.identity);
        fixture.port.inactive_source = 0;
        fixture.port.inactive_facts.shell_matches = false;
        fixture.frame(fixture.b, .01);
        CHECK(fixture.port.inactive_source == 0);
        fixture.port.inactive_facts.shell_matches = true;
        fixture.port.inactive_capture_succeeds = false;
        fixture.frame(fixture.b, .01);
        CHECK(!fixture.turn.active());
    }

    void queue_and_hud_order() {
        Fixture fixture;
        fixture.start();
        fixture.present();
        bool prepared = false;
        Fixture missing;
        missing.start();
        missing.present();
        CHECK(!missing.turn.queue(false, [&] {
            prepared = true;
            return true;
        }));
        CHECK(!prepared);
        CHECK(!missing.turn.active());
        CHECK(missing.port.diagnostics.back() == "queue-resources");
        CHECK(fixture.turn.queue(true, [&] {
            prepared = true;
            return true;
        }));
        CHECK(prepared);
        std::vector<HudReplay> replay;
        fixture.turn.replay_hud([&](HudReplay step) { replay.push_back(step); });
        CHECK(replay.empty());
        fixture.port.hud_enabled = true;
        fixture.turn.replay_hud([&](HudReplay step) { replay.push_back(step); });
        const std::vector<HudReplay> expected{HudReplay::Bottom,
            HudReplay::Blur,
            HudReplay::Top,
            HudReplay::Overlay,
            HudReplay::Popups,
            HudReplay::RestoreBlur};
        CHECK(replay == expected);
        CHECK(!fixture.turn.queue(true, [] { return false; }));
        CHECK(!fixture.turn.active());
    }

    void context_and_safety_gates() {
        using Turn = WorkspaceTurn;
        CHECK(Turn::prime_native({.enabled = true, .output_configured = true}));
        CHECK(!Turn::prime_native({.output_configured = true}));
        CHECK(!Turn::prime_native({.enabled = true}));
        CHECK(!Turn::prime_native({.enabled = true, .output_configured = true, .presented = true}));
        CHECK(Turn::intercept_mutation({.enabled = true}));
        CHECK(!Turn::intercept_mutation({.enabled = true, .capture_depth = 1}));
        CHECK(!Turn::intercept_mutation({.enabled = true, .mutation_depth = 1}));
        CHECK(!Turn::intercept_mutation({}));
        CHECK(Turn::queue_context({.monitor = true}));
        CHECK(!Turn::queue_context({.monitor = true, .capture_depth = 1}));
        CHECK(!Turn::queue_context({.monitor = true, .capture = true}));
        CHECK(!Turn::queue_context({.monitor = true, .snapshot = true}));
        CHECK(!Turn::queue_context({.monitor = true, .read_only = true}));
        CHECK(!Turn::queue_context({}));
        CHECK(Turn::prime_native({.enabled = true, .output_configured = true}));
        CHECK(!Turn::prime_native({.enabled = true, .output_configured = true, .presented = true}));
        CHECK(!Turn::prime_native({.enabled = false, .output_configured = true}));
        CHECK(!Turn::prime_native({.enabled = true, .output_configured = false}));
        Fixture fixture;
        fixture.start();
        fixture.present();
        fixture.port.retiring_shell = true;
        fixture.frame(fixture.b, .01);
        CHECK(fixture.turn.active());  // Non-HUD styles retain native shell ordering.
        fixture.port.hud_enabled = true;
        bool prepared = false;
        CHECK(!fixture.turn.queue(true, [&] {
            prepared = true;
            return true;
        }));
        CHECK(!prepared);
        CHECK(!fixture.turn.active());
    }

    void blend_state_does_not_escape_its_leg() {
        Fixture fixture;
        fixture.port.boundary = .22;
        fixture.start();
        fixture.present();
        for (int i = 0; i < 4; ++i) {
            fixture.frame(fixture.b, .2);
        }
        CHECK(fixture.turn.blend_mix(CaptureKind::DestinationLive) == 0.0);
        fixture.turn.begin(fixture.b, fixture.c, 1.0, LINEAR);
        fixture.frame(fixture.c, .21);
        fixture.frame(fixture.c, 0.0);  // Hand off only after the previous endpoint was displayed.
        CHECK(fixture.turn.active());
        CHECK(fixture.port.swaps == 1);
        CHECK(fixture.port.source.identity == fixture.b.identity);
        CHECK(fixture.port.destination.identity == fixture.c.identity);
        CHECK(fixture.turn.blend_mix(CaptureKind::SourceIsolated) == 1.0);
        CHECK(fixture.turn.blend_mix(CaptureKind::DestinationLive) == 1.0);
        fixture.turn.presented(true);
        fixture.frame(fixture.c, .1);
        fixture.turn.cancel();
        const auto clonesValue = fixture.port.clones.size();
        fixture.start();
        fixture.present();
        fixture.frame(fixture.b, .1);
        CHECK(fixture.port.clones.size() == clonesValue);
        CHECK(fixture.turn.blend_mix(CaptureKind::SourceIsolated) == 1.0);
        CHECK(fixture.turn.blend_mix(CaptureKind::DestinationLive) == 1.0);
    }

    void failure_diagnostics_and_recovery() {
        Fixture fixture;
        fixture.port.buffers_ready = false;
        CHECK(!fixture.turn.stage(fixture.a));
        CHECK(fixture.port.diagnostics.back() == "stage-buffers");
        fixture.port.buffers_ready = true;
        fixture.port.capture_succeeds = false;
        CHECK(!fixture.turn.stage(fixture.a));
        CHECK(fixture.port.diagnostics.back() == "capture-source");
        fixture.port.capture_succeeds = true;
        fixture.start();
        fixture.port.capture_succeeds = false;
        fixture.frame(fixture.b, .01);
        CHECK(!fixture.turn.active());
        CHECK(
            fixture.port.diagnostics[fixture.port.diagnostics.size() - 2] == "capture-destination");
        CHECK(fixture.port.diagnostics.back() == "frame-capture");
        fixture.port.capture_succeeds = true;
        fixture.start();
        fixture.present();
        fixture.port.safety_facts.locked = true;
        fixture.frame(fixture.b, .01);
        CHECK(!fixture.turn.active());
        CHECK(fixture.port.diagnostics.back() == "scene-unsafe");
        fixture.port.safety_facts.locked = false;
        fixture.start();
        fixture.present();
        CHECK(fixture.turn.active());
    }

    void composite_style_request_lifecycle() {
        Fixture fixture;
        fixture.port.layered_capture = false;  // Rotation uses only the two composite slots.
        fixture.start();
        CHECK(fixture.turn.stage(fixture.b));
        fixture.turn.begin(fixture.b, fixture.b, 1.0, LINEAR);  // Native early repeat.
        CHECK(fixture.turn.active());
        CHECK(fixture.turn.stage(fixture.b));
        fixture.turn.begin(fixture.b, fixture.c, 1.0, LINEAR);  // Coalesce before first draw.
        CHECK(fixture.turn.source().identity == fixture.a.identity);
        CHECK(fixture.turn.destination().identity == fixture.c.identity);
        fixture.frame(fixture.c, .2);
        CHECK(fixture.turn.progress() == 0.0);
        RecordingWorkspaceStyle style;
        CHECK(fixture.draw(style, true));
        fixture.frame(fixture.c, .1);
        const auto progressValue = fixture.turn.progress();
        fixture.turn.begin(fixture.c, fixture.c, 1.0, LINEAR);
        CHECK(fixture.turn.progress() == progressValue);
        CHECK(fixture.turn.stage(fixture.c));
        fixture.turn.begin(fixture.c, fixture.d, 1.0, LINEAR);  // Queue after presentation.
        CHECK(fixture.turn.destination().identity == fixture.c.identity);
        CHECK(fixture.turn.stage(fixture.d));
        fixture.turn.begin(fixture.d, fixture.a, 1.0, LINEAR);  // Reverse and discard queue.
        CHECK(fixture.turn.progress() == progressValue);
        for (int i = 0; i < 40 && fixture.turn.active(); ++i) {
            fixture.frame(fixture.a, .05);
            if (fixture.turn.drawable()) {
                CHECK(fixture.draw(style, true));
            }
        }
        CHECK(!fixture.turn.active());
        CHECK(fixture.port.swaps == 0);
        CHECK(fixture.port.clones.empty());
        CHECK(fixture.port.diagnostics.empty());
    }

    void logical_rank_survives_mutation() {
        Fixture fixture;
        fixture.a.logical_order = 3;
        fixture.b.logical_order = 3;
        fixture.start();
        CHECK(fixture.turn.source().logical_order == 3);
        CHECK(fixture.turn.destination().logical_order == 4);
    }

    void floating_presentation_commands() {
        Fixture fixture;
        FloatingTestPort presentation;
        presentation.old = {{.identity = 10, .rect = {0., 1., 2., 3.}, .order = 3.},
            {.identity = 20, .opacity = .8F, .order = 0.}};
        presentation.live = {
            {.identity = 10, .rect = {4., 5., 6., 7.}, .opacity = .9F, .order = 1.},
            {.identity = 30, .opacity = .5F, .order = 2.}};
        CHECK(fixture.turn.present_floating(CaptureKind::SourceIsolated, presentation, .25));
        CHECK(presentation.emitted.size() == 3);
        const auto &retired = presentation.emitted[0];
        CHECK(retired.stale && retired.index == 1);
        CHECK(std::abs(retired.facts.opacity - .6F) < .000001F);
        const auto &added = presentation.emitted[1];
        CHECK(!added.stale && added.index == 1);
        CHECK(!added.previous.has_value());
        CHECK(added.facts.opacity == .125F);
        const auto &matched = presentation.emitted[2];
        CHECK(!matched.stale && matched.index == 0 && matched.previous == 0);
        CHECK(matched.live_mix == .25F);
        CHECK(matched.facts.opacity == .9F);
        CHECK(matched.facts.order == 2.5);
        const std::array<double, 4> expectedRect{1., 2., 3., 4.};
        CHECK(matched.facts.rect == expectedRect);
        CHECK(presentation.old[0].rect[0] == 0.);
        CHECK(presentation.live[0].rect[0] == 4.);
        CHECK(fixture.turn.present_floating(CaptureKind::SourceIsolated, presentation, .75));
        CHECK(presentation.emitted[1].facts.identity == 10);  // Re-sort crossing stack positions.
        CHECK(presentation.emitted[2].facts.identity == 30);
        presentation.allocation_succeeds = false;
        CHECK(!fixture.turn.present_floating(CaptureKind::SourceIsolated, presentation, .75));

        FloatingTestPort empty;
        CHECK(fixture.turn.present_floating(CaptureKind::DestinationLive, empty, .5));
        CHECK(empty.emitted.empty());
    }
    void repeated_endpoint_keeps_the_visual_timeline() {
        Fixture repeated;
        Fixture uninterrupted;
        repeated.start();
        uninterrupted.start();
        repeated.present();
        uninterrupted.present();
        repeated.frame(repeated.b, .2);
        uninterrupted.frame(uninterrupted.b, .2);
        repeated.turn.begin(repeated.b, repeated.c, 1.0, LINEAR);
        repeated.turn.begin(repeated.c, repeated.b, 1.0, LINEAR);
        for (int i = 0; i < 20 && uninterrupted.turn.active(); ++i) {
            repeated.frame(repeated.b, .05);
            uninterrupted.frame(uninterrupted.b, .05);
            CHECK(repeated.turn.active() == uninterrupted.turn.active());
            CHECK(std::abs(repeated.turn.progress() - uninterrupted.turn.progress()) < 1e-9);
        }
        CHECK(!repeated.turn.active());
        CHECK(repeated.port.swaps == 0);
        CHECK(repeated.port.landings == 1);
        CHECK(repeated.port.diagnostics.empty());
    }

    void queued_ticket_is_claimed_before_callbacks() {
        Fixture fixture;
        using Turn = decltype(fixture.turn);
        using Presentation = Turn::Presentation;
        const auto current = [&] { return &fixture.turn; };
        const auto draw = [&](const auto &, const auto &may_present) {
            if (!may_present()) return false;
            ++fixture.displays;
            return true;
        };
        fixture.start();
        fixture.present();
        auto ticket = fixture.turn.queue(true, [] { return true; });
        CHECK(ticket && ticket->ticket != 0 && ticket->revision == fixture.turn.revision());
        int nested_submissions = 0;
        const auto nested = [&] {
            return Turn::draw_queued(ticket, current, [&](const auto &, const auto &may_present) {
                if (!may_present()) return false;
                ++nested_submissions;
                return true;
            });
        };
        CHECK(Turn::draw_queued(ticket, current, [&](const auto &, const auto &may_present) {
            CHECK(nested() == Presentation::Skipped);
            if (!may_present()) return false;
            CHECK(nested() == Presentation::Skipped);
            ++fixture.displays;
            return true;
        }) == Presentation::Displayed);
        CHECK(fixture.displays == 1 && nested_submissions == 0);
        CHECK(nested() == Presentation::Skipped);

        ticket = fixture.turn.queue(true, [] { return true; });
        CHECK(Turn::draw_queued(ticket, current, [&](const auto &, const auto &) {
            CHECK(nested() == Presentation::Skipped);
            return false;
        }) == Presentation::Cancelled);
        CHECK(fixture.displays == 1 && nested_submissions == 0);
        fixture.start();
        fixture.present();

        ticket = fixture.turn.queue(true, [] { return true; });
        CHECK(Turn::draw_queued(ticket, current, [](const auto &, const auto &) -> bool {
            throw 1;
        }) == Presentation::Cancelled);
        CHECK(!fixture.turn.active() && fixture.displays == 1);
        fixture.start();
        fixture.present();
        ticket = fixture.turn.queue(true, [] { return true; });
        std::optional<TurnTicket> replacement;
        CHECK(Turn::draw_queued(ticket, current, [&](const auto &, const auto &) -> bool {
            replacement = fixture.turn.queue(true, [] { return true; });
            throw 1;
        }) == Presentation::Skipped);
        CHECK(replacement && fixture.turn.active());
        CHECK(Turn::draw_queued(replacement, current, draw) == Presentation::Displayed);
        CHECK(fixture.displays == 2);

        ticket = fixture.turn.queue(true, [] { return true; });
        CHECK(Turn::draw_queued(
                  ticket, current, [&](const auto &sample, const auto &may_present) -> bool {
                      if (!draw(sample, may_present)) return false;
                      throw 1;
                  }) == Presentation::Cancelled);
        CHECK(!fixture.turn.active());
        CHECK(nested() == Presentation::Skipped && fixture.displays == 3);
    }

    void package_presentation_preserves_reversal_and_rejects_stale_tickets() {
        Fixture fixture;
        using Turn = decltype(fixture.turn);
        using Presentation = Turn::Presentation;
        fixture.start();
        const auto current = [&] { return &fixture.turn; };
        const auto prepare = [] { return true; };
        Turn::PresentationSample sample{};
        int draws = 0;
        const auto draw = [&](const auto &frame, const auto &may_present) {
            ++draws;
            sample = frame;
            return may_present();
        };
        fixture.frame(fixture.b, .2, false);
        CHECK(Turn::draw_queued(fixture.turn.queue(true, prepare), current, draw) ==
              Presentation::FirstDisplay);
        const auto generation = sample.generation;
        CHECK(generation != 0 && sample.tick == 1 && sample.elapsed == 0 && sample.delta == 0);
        CHECK(
            sample.progress == 0 && sample.duration == 1 && sample.direction == Direction::Forward);
        fixture.frame(fixture.b, .25, false);
        CHECK(Turn::draw_queued(fixture.turn.queue(true, prepare), current, draw) ==
              Presentation::Displayed);
        CHECK(sample.progress == .25);
        fixture.turn.begin(fixture.b, fixture.a, 1.0, LINEAR);
        fixture.frame(fixture.a, .20, false);
        CHECK(Turn::draw_queued(fixture.turn.queue(true, prepare), current, draw) ==
              Presentation::Displayed);
        CHECK(sample.generation == generation && sample.tick == 3);
        CHECK(sample.direction == Direction::Forward && sample.progress < .25);
        CHECK(std::abs(sample.elapsed - .45) < 1e-12 && std::abs(sample.delta - .20) < 1e-12);

        const auto ticket = fixture.turn.queue(true, prepare);
        CHECK(Turn::draw_queued(ticket, current, [&](const auto &frame, const auto &may_present) {
            fixture.turn.invalidate_callbacks();
            if (!may_present()) return false;
            return draw(frame, may_present);
        }) == Presentation::Skipped);

        const auto unsafe = fixture.turn.queue(true, prepare);
        fixture.port.safety_facts.locked = true;
        CHECK(Turn::draw_queued(unsafe, current, draw) == Presentation::Cancelled);
        CHECK(draws == 3);
    }

    void package_presentation_restarts_for_a_queued_pair() {
        Fixture fixture;
        using Turn = decltype(fixture.turn);
        using Presentation = Turn::Presentation;
        const auto current = [&] { return &fixture.turn; };
        Turn::PresentationSample sample{};
        const auto draw = [&] {
            return Turn::draw_queued(fixture.turn.queue(true, [] { return true; }),
                current,
                [&](const auto &frame, const auto &may_present) {
                    sample = frame;
                    return may_present();
                });
        };
        fixture.start();
        fixture.frame(fixture.b, 0, false);
        CHECK(draw() == Presentation::FirstDisplay);
        const auto generation = sample.generation;
        fixture.turn.begin(fixture.b, fixture.c, .75, LINEAR);
        fixture.port.next_pair_timing = std::pair<double, Transition::Curve>{.5, SQUARE};
        for (int i = 0; i < 5; ++i) {
            fixture.frame(fixture.c, .20, false);
            CHECK(draw() == Presentation::Displayed);
            CHECK(sample.generation == generation && sample.duration == 1.0);
        }
        CHECK(sample.progress == 1.0);
        fixture.frame(fixture.c, .05, false);
        CHECK(draw() == Presentation::FirstDisplay);
        CHECK(fixture.turn.source().identity == fixture.b.identity);
        CHECK(fixture.turn.destination().identity == fixture.c.identity);
        CHECK(sample.generation != generation && sample.tick == 1 && sample.progress == 0);
        CHECK(sample.elapsed == 0 && sample.delta == 0 && sample.duration == .5);
        fixture.frame(fixture.c, .125, false);
        CHECK(draw() == Presentation::Displayed && sample.progress == .0625);
    }

    // L-05: queued_sample() must expose the exact sample draw_queued() commits
    // without consuming the ticket or advancing the presentation tick; a
    // superseded or otherwise stale ticket must not stage a sample.
    void queued_sample_is_exact_and_nonconsuming() {
        Fixture fixture;
        using Turn = decltype(fixture.turn);
        using Presentation = Turn::Presentation;
        const auto current = [&] { return &fixture.turn; };
        const auto prepare = [] { return true; };

        fixture.start();
        fixture.frame(fixture.b, .2, false);
        const auto ticket = fixture.turn.queue(true, prepare);
        CHECK(ticket && ticket->ticket != 0 && ticket->revision == fixture.turn.revision());
        if (!ticket) {
            return;
        }
        const auto staged = fixture.turn.queued_sample(*ticket);
        const auto restaged = fixture.turn.queued_sample(*ticket);
        CHECK(staged && restaged && *staged == *restaged);
        if (!staged) {
            return;
        }
        CHECK(staged->tick == 1 && staged->generation != 0);
        CHECK(!fixture.turn.queued_sample({}));
        CHECK(!fixture.turn.queued_sample(
            {.ticket = ticket->ticket, .revision = ticket->revision + 1}));
        CHECK(!fixture.turn.queued_sample(
            {.ticket = ticket->ticket + 1, .revision = ticket->revision}));

        Turn::PresentationSample drawn{};
        int draws = 0;
        const auto draw = [&](const auto &sample, const auto &may_present) {
            ++draws;
            drawn = sample;
            return may_present();
        };
        CHECK(Turn::draw_queued(ticket, current, draw) == Presentation::FirstDisplay);
        CHECK(draws == 1 && drawn == *staged);
        CHECK(fixture.turn.presented_once());
        CHECK(!fixture.turn.queued_sample(*ticket));
        CHECK(Turn::draw_queued(ticket, current, draw) == Presentation::Skipped);
        CHECK(draws == 1);

        const auto nextTicket = fixture.turn.queue(true, prepare);
        CHECK(nextTicket);
        if (!nextTicket) {
            return;
        }
        const auto nextStaged = fixture.turn.queued_sample(*nextTicket);
        const auto nextRestaged = fixture.turn.queued_sample(*nextTicket);
        CHECK(nextStaged && nextRestaged && *nextStaged == *nextRestaged);
        if (!nextStaged) {
            return;
        }
        // Two stagings and one successful commit advance the tick exactly once.
        CHECK(nextStaged->tick == staged->tick + 1);
        CHECK(nextStaged->generation == staged->generation &&
              nextStaged->progress == staged->progress && nextStaged->elapsed == staged->elapsed &&
              nextStaged->delta == staged->delta && nextStaged->duration == staged->duration &&
              nextStaged->direction == staged->direction);

        const auto replacement = fixture.turn.queue(true, prepare);
        CHECK(replacement && replacement->ticket != nextTicket->ticket);
        CHECK(!fixture.turn.queued_sample(*nextTicket));
        if (replacement) {
            const auto replacementStaged = fixture.turn.queued_sample(*replacement);
            CHECK(replacementStaged && replacementStaged->tick == staged->tick + 1);
        }

        // A draw that reports failure is cancelled, never presented.
        Fixture failed;
        failed.start();
        failed.frame(failed.b, .2, false);
        const auto failedTicket = failed.turn.queue(true, prepare);
        CHECK(failedTicket);
        const auto failedStaged =
            failedTicket ? failed.turn.queued_sample(*failedTicket) : std::nullopt;
        CHECK(failedStaged && failedStaged->tick == 1);
        int failed_draws = 0;
        const auto failedResult = Turn::draw_queued(
            failedTicket,
            [&] { return &failed.turn; },
            [&](const auto &sample, const auto &may_present) {
                ++failed_draws;
                CHECK(failedStaged && sample == *failedStaged);
                CHECK(may_present());
                return false;
            });
        CHECK(failedResult == Presentation::Cancelled);
        CHECK(
            failedResult != Presentation::FirstDisplay && failedResult != Presentation::Displayed);
        CHECK(failed_draws == 1 && !failed.turn.presented_once() && !failed.turn.active());
        if (failedTicket) {
            CHECK(!failed.turn.queued_sample(*failedTicket));
        }
    }

}  // namespace

int main() {
    try {
        identity_and_direction();
        landing_revision_distinguishes_supersession();
        frame_damage_reentrancy_is_superseded();
        latched_shader_pair_lands_after_effect_disable();
        capture_plan_tests::run();
        returning_to_destination_discards_pending();
        repeated_endpoint_keeps_the_visual_timeline();
        staging_and_capture_failures();
        snapshot_endpoints_are_reused_through_reversal();
        gate_and_unpresented_retarget();
        reversal_and_coalescing();
        reversal_ignores_a_sample_that_never_reached_the_output();
        reversal_rebases_the_clock_before_the_first_return_frame();
        reversal_index_matrix();
        repeated_opposite_retarget_keeps_pair_and_wheel();
        endpoint_sample_can_be_reversed_before_or_after_display();
        destination_swap_and_stall();
        completed_render_is_not_a_clock_stall();
        bundled_style_timing_slow_frame_preserves_only_the_builtin_journey();
        adaptive_capture_and_queued_distance();
        cancellation_and_monitors();
        lifetime_and_curve_latching();
        registry_settings_and_reload();
        zero_duration_releases_turn_to_native();
        wallpaper_identity_matching();
        drawing_and_fallback();
        queued_presentation_obeys_current_policy();
        policy_revoked_inside_successful_draw_is_not_presented();
        replacement_during_package_draw_cannot_present_the_old_frame();
        callback_invalidation_does_not_resurrect_work();
        capture_and_curve_callbacks_cannot_revive_cancelled_turns();
        queued_ticket_is_claimed_before_callbacks();
        package_presentation_preserves_reversal_and_rejects_stale_tickets();
        package_presentation_restarts_for_a_queued_pair();
        queued_sample_is_exact_and_nonconsuming();
        blend_handoff_and_failures();
        inactive_source_guards();
        queue_and_hud_order();
        context_and_safety_gates();
        blend_state_does_not_escape_its_leg();
        failure_diagnostics_and_recovery();
        composite_style_request_lifecycle();
        returning_to_current_target_preserves_timeline();
        logical_rank_survives_mutation();
        floating_presentation_commands();
        return g_failures == 0 ? 0 : 1;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "non-std exception escaped main\n");
        return 1;
    }
}
