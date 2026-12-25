#include <functional>
#include <type_traits>

#include "Check.hpp"
#include "window/WindowMappedAdmission.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;

namespace {
    constexpr auto K_STYLE = static_cast<config::Style>(1);
    const Box K_GOAL{10, 20, 300, 200};
    struct Fixture {
        WindowAnimationCore core;
        TrackedAdmissionState admission;
        Handle handle{.style = K_STYLE, .index = 3, .generation = 7};
        bool lifecycle = true, alive = true, retire_on_handoff = false, public_only = false;
        std::uint64_t incarnation = 5;
        int selection_calls = 0, handoff_calls = 0, public_calls = 0, retain_calls = 0;
        std::function<bool(config::Style)> public_only_fn = [this](config::Style) {
            return public_only;
        };
        std::function<bool()> public_source_fn = [this] {
            ++public_calls;
            return true;
        };
        std::function<bool()> blur_fn = [] { return false; };
        std::function<std::optional<bool>(config::Style)> draws_fn =
            [](config::Style) -> std::optional<bool> { return true; };
        std::function<std::optional<bool>(config::Style)> supports_fn =
            [](config::Style) -> std::optional<bool> { return true; };
        std::function<std::optional<bool>(config::Style, MotionKind, std::function_ref<bool()>)>
            can_begin_fn = [](config::Style,
                               MotionKind,
                               std::function_ref<bool()>) -> std::optional<bool> { return true; };
        std::function<std::optional<bool>(config::Style)> exclusive_fn =
            [](config::Style) -> std::optional<bool> { return false; };
        std::function<bool()> base_fn = [] { return false; };
        std::function<bool(Box)> independent_fn = [](Box) { return false; };
        std::function<std::optional<Box>()> previous_fn = []() -> std::optional<Box> {
            return std::nullopt;
        };
        std::function<std::optional<MotionKind>(config::Style)> fallback_fn =
            [](config::Style) -> std::optional<MotionKind> { return std::nullopt; };
        std::function<bool(Handle, MotionKind)> retain_fn = [this](Handle, MotionKind) {
            ++retain_calls;
            return false;
        };
        std::function<MappedMotionSelectionProbe(config::Style, MotionKind)> selection_fn =
            [this](config::Style, MotionKind) {
                ++selection_calls;
                return MappedMotionSelectionProbe{true, true};
            };
        std::function<std::optional<bool>(Handle, MotionKind, bool)> handoff_fn =
            [this](Handle handle, MotionKind, bool) -> std::optional<bool> {
            ++handoff_calls;
            if (retire_on_handoff)
                core.retire(
                    handle, End::Interrupted, false, [](const WindowAnimationCore::Record &, End) {
                    });
            return true;
        };
        std::function<bool(Handle, MotionKind)> switches_fn = [](Handle, MotionKind) {
            return false;
        };
        std::function<TrackedAdmissionState *()> admission_fn =
            [this]() -> TrackedAdmissionState * {
            return alive && incarnation == 5 ? &admission : nullptr;
        };
        std::function<WindowAnimationCore::MappedPhase *()> phase_fn =
            [this]() -> WindowAnimationCore::MappedPhase * {
            if (!alive || incarnation != 5) return nullptr;
            auto *entry = core.mapped_record(handle);
            return entry ? &entry->mapped() : nullptr;
        };
        std::function<std::optional<Handle>()> current_fn = [this]() -> std::optional<Handle> {
            return alive && incarnation == 5 ? std::optional<Handle>{handle} : std::nullopt;
        };
        std::function<std::optional<bool>()> lifecycle_fn = [this]() -> std::optional<bool> {
            if (!alive || incarnation != 5 || !core.mapped_record(handle)) return std::nullopt;
            return lifecycle;
        };
        std::function<bool()> still_fn = [this] { return phase_fn() != nullptr; };
        Fixture() {
            WindowAnimationCore::Record entry{.ORIGIN = 42,
                .monitor = 1,
                .workspace = 1,
                .captured_scale = 1,
                .IDENTITY_HANDLE = handle,
                .phase = WindowAnimationCore::MappedPhase{},
                .window_lifecycle = lifecycle};
            core.admit(std::move(entry));
        }
        WindowAnimationCore::MappedPhase *phase() {
            return phase_fn();
        }
        MappedAdmissionHooks hooks() {
            return {public_only_fn,
                public_source_fn,
                blur_fn,
                draws_fn,
                supports_fn,
                can_begin_fn,
                exclusive_fn,
                base_fn,
                independent_fn,
                previous_fn,
                fallback_fn,
                retain_fn,
                selection_fn,
                handoff_fn,
                switches_fn,
                admission_fn,
                phase_fn,
                current_fn,
                lifecycle_fn,
                still_fn};
        }
        MappedAdmissionFacts facts(std::optional<MotionKind> active = std::nullopt) {
            return MappedAdmissionFacts{.floating = false,
                .animating_in = true,
                .no_screen_share = false,
                .driven = false,
                .goal_body = K_GOAL,
                .policy_style = K_STYLE,
                .open_style = K_STYLE,
                .move_style = K_STYLE,
                .resize_style = K_STYLE,
                .policy_opening = true,
                .policy_enabled = true,
                .policy_inert = false,
                .active_motion = active,
                .motion_style_override = std::nullopt,
                .current_handle = handle};
        }
    };
}  // namespace

int main() {
    static_assert(std::is_copy_constructible_v<TrackedAdmissionState>);
    static_assert(std::is_move_constructible_v<TrackedAdmissionState>);
    static_assert(std::is_copy_assignable_v<TrackedAdmissionState>);
    {
        Fixture f;
        f.admission.opening_edge = Edge::Top;
        const auto plan = WindowMappedAdmission::prepare(f.facts(MotionKind::Move), f.hooks());
        CHECK(!plan.aborted && plan.opening && plan.open_override);
        CHECK(f.admission.opening_seen && !f.admission.opening_edge);
        CHECK(f.admission.native_open_goal &&
              detail::same_box(*f.admission.native_open_goal, K_GOAL));
        CHECK(f.selection_calls == 1);
    }
    {
        Fixture f;
        f.blur_fn = [] { return true; };
        f.draws_fn = [](config::Style) -> std::optional<bool> { return false; };
        f.supports_fn = [](config::Style) -> std::optional<bool> { return true; };
        auto facts = f.facts();
        facts.floating = true;
        facts.animating_in = false;
        const auto plan = WindowMappedAdmission::prepare(facts, f.hooks());
        CHECK(!plan.aborted && plan.opening && plan.open_override);
        CHECK(f.admission.native_open_goal &&
              detail::same_box(*f.admission.native_open_goal, K_GOAL));
        CHECK(f.admission.opening_seen);
        const auto second = WindowMappedAdmission::prepare(facts, f.hooks());
        CHECK(!second.aborted && !second.opening && !second.open_override);
        CHECK(f.admission.opening_seen && f.admission.native_open_goal &&
              detail::same_box(*f.admission.native_open_goal, K_GOAL));
        Fixture tiled;
        auto tiled_facts = tiled.facts();
        tiled_facts.animating_in = false;
        tiled.admission.native_open_goal = K_GOAL;
        (void)WindowMappedAdmission::prepare(tiled_facts, tiled.hooks());
        CHECK(!tiled.admission.native_open_goal && !tiled.admission.opening_seen);
    }
    {
        TrackedAdmissionState state;
        state.rejected_motion = MotionKind::Move;
        state.reset_for_reload(std::nullopt);
        CHECK(!state.opening_seen && !state.native_open_goal && !state.rejected_motion);
        Observation previous;
        previous.animating_in = true;
        previous.goal_body = K_GOAL;
        state.reset_for_reload(previous);
        CHECK(state.opening_seen && state.native_open_goal &&
              detail::same_box(*state.native_open_goal, K_GOAL));
    }
    {
        Fixture f;
        const auto facts = f.facts();
        CHECK(WindowMappedAdmission::policy_motion_style(facts, MotionKind::Resize) == K_STYLE);
        CHECK(WindowMappedAdmission::policy_motion_style(facts, MotionKind::ConfiguredMove) ==
              K_STYLE);
        CHECK(WindowMappedAdmission::policy_motion_style(facts, MotionKind::Move) == K_STYLE);
        CHECK(!WindowMappedAdmission::independent_motion(
            true, false, false, false, K_GOAL, K_GOAL, true, false, false));
        CHECK(WindowMappedAdmission::independent_motion(
            true, true, false, false, K_GOAL, K_GOAL, true, false, false));
        CHECK(WindowMappedAdmission::independent_motion(
            true, false, false, false, K_GOAL, Box{0, 0, 1, 1}, true, false, false));
        CHECK(!WindowMappedAdmission::independent_motion(
            false, true, false, false, K_GOAL, K_GOAL, true, false, false));
        CHECK(WindowMappedAdmission::open_interpolation(
            K_GOAL, std::nullopt, false, false, K_GOAL, true, false, false, false));
        CHECK(WindowMappedAdmission::open_interpolation(
            std::nullopt, K_GOAL, true, false, K_GOAL, false, true, true, false));
        CHECK(!WindowMappedAdmission::open_interpolation(
            std::nullopt, K_GOAL, false, false, K_GOAL, true, false, false, false));
        CHECK(!WindowMappedAdmission::open_interpolation(
            std::nullopt, K_GOAL, true, false, K_GOAL, true, false, false, true));
    }
    {
        Fixture f;
        auto *phase = f.phase();
        phase->pending_lifecycle_motion = MotionKind::Resize;
        const auto plan = WindowMappedAdmission::prepare(f.facts(), f.hooks());
        CHECK(!plan.aborted && plan.active_motion == MotionKind::Resize &&
              plan.motion_style == K_STYLE);
        CHECK(phase->pending_lifecycle_motion == MotionKind::Resize && plan.pending_handoff);
    }
    {
        Fixture f;
        f.phase()->pending_lifecycle_motion = MotionKind::Move;
        f.handoff_fn = [&](Handle, MotionKind kind, bool require_sample) -> std::optional<bool> {
            ++f.handoff_calls;
            CHECK(kind == MotionKind::Move && !require_sample);
            return true;
        };
        const auto plan = WindowMappedAdmission::prepare(f.facts(MotionKind::Move), f.hooks());
        CHECK(plan.pending_handoff && plan.compatible_handoff);
        CHECK(f.selection_calls == 0 && f.handoff_calls == 1);
    }
    {
        Fixture f;
        f.phase()->mapped_motion = MotionKind::Resize;
        f.retain_fn = [&](Handle, MotionKind kind) {
            ++f.retain_calls;
            CHECK(kind == MotionKind::Move);
            return true;
        };
        const auto plan = WindowMappedAdmission::prepare(f.facts(MotionKind::Move), f.hooks());
        CHECK(
            !plan.aborted && plan.active_motion == MotionKind::Resize && !plan.retain_open_motion);
        CHECK(f.retain_calls == 1);
    }
    {
        Fixture f;
        f.phase()->mapped_motion = MotionKind::ConfiguredMove;
        const auto plan = WindowMappedAdmission::prepare(f.facts(MotionKind::Move), f.hooks());
        CHECK(!plan.retain_open_motion && f.retain_calls == 0 &&
              plan.active_motion == MotionKind::Move);
    }
    {
        Fixture f;
        f.retire_on_handoff = true;
        f.admission.rejected_motion = MotionKind::Resize;
        const auto plan = WindowMappedAdmission::prepare(f.facts(MotionKind::Move), f.hooks());
        CHECK(plan.aborted && f.handoff_calls == 1);
        CHECK(f.admission.rejected_motion == MotionKind::Resize &&
              f.core.mapped_record(f.handle) == nullptr);
    }
    {
        Fixture f;
        f.incarnation = 6;
        const auto plan = WindowMappedAdmission::prepare(f.facts(MotionKind::Move), f.hooks());
        CHECK(plan.aborted && f.selection_calls == 0);
    }
    {
        Fixture f;
        f.handoff_fn = [&](Handle, MotionKind, bool) -> std::optional<bool> {
            ++f.handoff_calls;
            return true;
        };
        auto facts = f.facts(MotionKind::Move);
        facts.driven = true;
        auto plan = WindowMappedAdmission::prepare(facts, f.hooks());
        CHECK(!plan.aborted && plan.compatible_handoff);
        CHECK(WindowMappedAdmission::resolve_current(plan, facts, f.hooks()));
        CHECK(plan.keep_open && !plan.handoff && plan.current_allowed);
        CHECK(f.phase()->pending_lifecycle_motion == MotionKind::Move);
    }
    for (const bool driven : {false, true}) {
        // Another effect never waits for, or continues, the running one.
        Fixture f;
        f.lifecycle = driven;
        f.switches_fn = [](Handle, MotionKind kind) { return kind == MotionKind::Move; };
        auto facts = f.facts(MotionKind::Move);
        facts.driven = driven;
        auto plan = WindowMappedAdmission::prepare(facts, f.hooks());
        CHECK(!plan.aborted && plan.cross_effect && !plan.compatible_handoff);
        CHECK(f.handoff_calls == 0);
        CHECK(WindowMappedAdmission::resolve_current(plan, facts, f.hooks()));
        CHECK(plan.interrupt_current && !plan.keep_open && !plan.handoff);
        CHECK(!f.phase()->pending_lifecycle_motion);
    }
    {
        Fixture f;
        f.public_only = true;
        f.public_source_fn = [&] {
            ++f.public_calls;
            return false;
        };
        const auto facts = f.facts();
        auto plan = WindowMappedAdmission::prepare(facts, f.hooks());
        CHECK(WindowMappedAdmission::resolve_current(plan, facts, f.hooks()));
        CHECK(!plan.current_allowed && plan.interrupt_current && f.public_calls == 2);
    }
    {
        Fixture f;
        int calls = 0;
        f.can_begin_fn =
            [&](config::Style, MotionKind, std::function_ref<bool()> blur) -> std::optional<bool> {
            ++calls;
            (void)blur();
            return false;
        };
        CHECK(WindowMappedAdmission::mapped_allowed(
            K_STYLE, true, true, MotionKind::Move, false, f.hooks()));
        CHECK(calls == 0);
        CHECK(!WindowMappedAdmission::mapped_allowed(
            K_STYLE, false, false, MotionKind::Move, false, f.hooks()));
        CHECK(calls == 1);
    }
    return g_failures == 0 ? 0 : 1;
}
