#include "Check.hpp"
#include "window/WindowAnimationGeometry.hpp"
#include "window/WindowMappedDrawAdmission.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;

namespace {
    constexpr Handle HANDLE{};
    constexpr WindowId WINDOW = 17;
    constexpr MonitorId MONITOR = 2;
    constexpr std::uint64_t INCARNATION = 8;
    using DrawAdmission = WindowMappedDrawAdmission;

    struct Fixture {
        WindowAnimationCore core;
        CallbackLifetime lifetime;
        Observation observation{.window = WINDOW,
            .monitor = MONITOR,
            .workspace = 3,
            .body = {20, 40, 100, 80},
            .capture = {16, 36, 108, 88},
            .goal_body = {20, 40, 100, 80},
            .screen = {0, 0, 800, 600},
            .work_area = {0, 0, 800, 600},
            .scale = 1,
            .mapped = true};
        Observation previous = observation;
        DrawAdmission::Facts facts{.source = detail::source_device(observation),
            .monitor = MONITOR,
            .window = WINDOW,
            .scale = observation.scale,
            .output_transform = observation.output_transform,
            .real_pass = true,
            .queued_source = std::nullopt};
        PassKind pass = PassKind::Live;
        bool captures = false;
        bool retire_on_observe = false;
        bool retire_on_pass = false;
        bool advance_on_output = false;
        int source_calls = 0;
        int output_calls = 0;

        Fixture() {
            core.admit(WindowAnimationCore::Record{.ORIGIN = WINDOW,
                .monitor = MONITOR,
                .workspace = observation.workspace,
                .last_frame = 23,
                .captured_scale = observation.scale,
                .current = {.running = true},
                .IDENTITY_HANDLE = HANDLE,
                .phase = WindowAnimationCore::MappedPhase{},
                .window_lifecycle = true});
        }
        ~Fixture() {
            retire();
        }
        void retire() {
            core.retire(HANDLE, End::Interrupted, false, [](const auto &, End) {});
        }
        DrawAdmission::Result query() {
            const auto ticket = lifetime.ticket();
            DrawAdmission owner(core, HANDLE, ticket, core.record(HANDLE)->phase.index());
            return owner.admit(facts,
                {
                    .borrow = []() -> std::optional<MappedWorkerSourceBorrow> {
                        return MappedWorkerSourceBorrow{WINDOW, INCARNATION};
                    },
                    .observe = [&](const MappedWorkerSourceBorrow &) -> std::optional<Observation> {
                        if (retire_on_observe) retire();
                        return observation;
                    },
                    .still_current =
                        [&](const MappedWorkerSourceBorrow &borrow) {
                            return borrow.origin == WINDOW && borrow.incarnation == INCARNATION;
                        },
                    .source_allowed =
                        [&](const MappedWorkerSourceBorrow &, const Observation &) {
                            ++source_calls;
                            return true;
                        },
                    .blur_required = [](const MappedWorkerSourceBorrow &) { return false; },
                    .previous = [&](const MappedWorkerSourceBorrow &)
                        -> std::optional<Observation> { return previous; },
                    .canvas_pass =
                        [&] {
                            if (retire_on_pass) retire();
                            return pass;
                        },
                    .canvas_captures_pixels = [&] { return captures; },
                    .monitor_facts = [&](MonitorId monitor) -> std::optional<ScreenFacts> {
                        ++output_calls;
                        if (advance_on_output) ++core.record(HANDLE)->last_frame;
                        if (monitor == MONITOR && observation.monitor != previous.monitor) {
                            return ScreenFacts{.monitor = monitor,
                                .now = {},
                                .screen = previous.screen,
                                .work_area = observation.work_area,
                                .scale = previous.scale};
                        }
                        return ScreenFacts{.monitor = monitor,
                            .now = {},
                            .screen = observation.screen,
                            .work_area = observation.work_area,
                            .scale = observation.scale};
                    },
                });
        }
    };
}  // namespace

int main() {
    {
        Fixture scene;
        scene.facts.queued_source = scene.previous;
        scene.observation.capture.x += 2;
        CHECK(scene.query().allowed);
        ++scene.facts.queued_source->output_transform;
        const auto mismatch = scene.query();
        CHECK(!mismatch.allowed && mismatch.denial == DrawAdmission::Denial::OwnerSourceMismatch);
        CHECK(!mismatch.capture_observation);
    }
    {
        Fixture scene;
        scene.pass = PassKind::WorkspaceSource;
        scene.captures = true;
        scene.facts.real_pass = false;
        const auto admitted = scene.query();
        CHECK(admitted.allowed && admitted.capture_observation.has_value());
        CHECK(scene.output_calls == 1);
        ++scene.facts.output_transform;
        const auto mismatch = scene.query();
        CHECK(mismatch.allowed && !mismatch.capture_observation);
        CHECK(scene.output_calls == 1);
    }
    {
        Fixture scene;
        scene.retire_on_observe = true;
        const auto retired = scene.query();
        CHECK(!retired.allowed && retired.denial == DrawAdmission::Denial::StaleOwner);
        CHECK(scene.source_calls == 0 && !retired.capture_observation);
    }
    {
        Fixture scene;
        scene.retire_on_pass = true;
        const auto retired = scene.query();
        CHECK(!retired.allowed && retired.denial == DrawAdmission::Denial::StaleOwner);
        CHECK(!retired.capture_observation);
    }
    {
        Fixture scene;
        scene.pass = PassKind::WorkspaceSource;
        scene.captures = true;
        scene.facts.real_pass = false;
        scene.advance_on_output = true;
        const auto superseded = scene.query();
        CHECK(!superseded.allowed && superseded.denial == DrawAdmission::Denial::StaleOwner);
        CHECK(scene.output_calls == 1 && !superseded.capture_observation);
    }
    {
        const auto set_up_handoff = [](Fixture &scene) {
            auto &record = *scene.core.record(HANDLE);
            record.mapped().mapped_motion = MotionKind::Move;
            record.current.publish_projected_work = true;
            scene.observation.monitor = 3;
            scene.observation.workspace = 4;
            scene.observation.screen = {800, 0, 800, 600};
            scene.facts.queued_source = scene.observation;
            scene.facts.mapped_blur_pair = true;
        };
        Fixture scene;
        set_up_handoff(scene);
        auto &motion = scene.core.record(HANDLE)->mapped().mapped_motion;
        scene.facts.mapped_blur_pair = false;
        const auto opaque = scene.query();
        CHECK(opaque.allowed && opaque.handoff_replay);
        // An Open still running while dragged has no motion of its own.
        motion.reset();
        CHECK(scene.query().handoff_replay);
        motion = MotionKind::Resize;
        CHECK(!scene.query().handoff_replay);
        motion = MotionKind::Move;
        scene.facts.mapped_blur_pair = true;
        const auto admitted = scene.query();
        CHECK(admitted.allowed && admitted.handoff_replay && !admitted.capture_observation);

        struct DenialCase {
            const char *expectation;
            void (*change)(Fixture &);
        };
        constexpr DenialCase cases[] = {
            {"handoff rejects a changed queued capture",
                [](Fixture &f) { ++f.facts.queued_source->capture.x; }},
            {"handoff rejects a changed source", [](Fixture &f) { ++f.facts.source.x; }},
            {"handoff rejects desktop pixels",
                [](Fixture &f) { f.facts.includes_desktop_pixels = true; }},
            {"handoff rejects a changed output transform",
                [](Fixture &f) { ++f.facts.output_transform; }},
            {"handoff requires a queued source", [](Fixture &f) { f.facts.queued_source.reset(); }},
            {"handoff rejects a capture pass", [](Fixture &f) { f.captures = true; }},
            {"handoff rejects a workspace source pass",
                [](Fixture &f) { f.pass = PassKind::WorkspaceSource; }},
        };
        for (const auto &test : cases) {
            Fixture candidate;
            set_up_handoff(candidate);
            test.change(candidate);
            report(!candidate.query().allowed, test.expectation, __FILE__, __LINE__);
        }

        scene.advance_on_output = true;
        const auto stale = scene.query();
        CHECK(!stale.allowed && stale.denial == DrawAdmission::Denial::StaleOwner);
    }
    {
        // A cloth envelope around a wide window exceeds the surface limits.
        const Vec2 size{1399, 1048};
        const Box wanted{-1900, -1550, 5199, 4148};
        const Box kept = detail::fit_canvas({-100, -80, 1599, 1208}, size, 1, 8192, 16'777'216);
        CHECK(detail::same_box(kept, {-100, -80, 1599, 1208}));
        const Box fitted = detail::fit_canvas(wanted, size, 1, 8192, 16'777'216);
        CHECK((fitted.w + 8) * (fitted.h + 8) <= 16'777'216);
        CHECK(fitted.w * fitted.h > 0.95 * 16'777'216);
        CHECK(fitted.x < 0 && fitted.x + fitted.w > size.x);
        CHECK(fitted.y < 0 && fitted.y + fitted.h > size.y);
        const Box narrow = detail::fit_canvas(wanted, size, 2, 8192, 16'777'216);
        CHECK(2 * narrow.w + 8 <= 8192 && (2 * narrow.w + 8) * (2 * narrow.h + 8) <= 16'777'216);
    }

    return g_failures == 0 ? 0 : 1;
}
