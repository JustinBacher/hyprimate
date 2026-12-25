#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include "Check.hpp"
#include "window/WindowCloseAdmission.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;

namespace {
    constexpr auto K_STYLE_VALUE = static_cast<config::Style>(1);
    constexpr WindowId K_WINDOW = 42;

    Observation observation() {
        Observation value;
        value.window = K_WINDOW;
        value.monitor = 1;
        value.workspace = 2;
        value.body = {0, 0, 100, 80};
        value.capture = {0, 0, 100, 80};
        value.goal_body = value.body;
        value.screen = {0, 0, 800, 600};
        value.scale = 1;
        value.mapped = true;
        return value;
    }

    struct Fixture {
        WindowAnimationCore core;
        CallbackLifetime lifetimes;
        Handle handle{.style = K_STYLE_VALUE, .index = 3, .generation = 7};
        Handle fresh{.style = K_STYLE_VALUE, .index = 4, .generation = 1};
        bool alive = true;
        bool tracked_has_handle = true;
        std::vector<std::string> order;
        int end_calls = 0;
        End last_end = End::Completed;
        bool public_allowed = true;
        bool blur_required = false;
        bool workspace_switch = false;
        bool session_unlocked = true;
        bool identity = true;
        bool can_retain = true;
        bool prepared = true;
        std::uint64_t serial = 7;
        std::optional<Observation> observed;
        std::optional<Observation> previous_value;
        std::optional<ScreenFacts> output;
        bool invalidate_on_identity = false;
        bool invalidate_on_session = false;
        bool retire_on_public = false;
        bool *publish_current = nullptr;

        bool still_orig() {
            return alive && lifetimes.ticket().valid() && core.mapped_record(handle);
        }

        // std::function members keep the function_ref targets alive for the
        // fixture's lifetime; returning hooks by value only borrows these.
        std::function<bool()> still_current_fn = [this] { return still_orig(); };
        std::function<bool(Handle)> still_mapped_fn = [this](Handle candidate) {
            order.push_back("still_mapped");
            return alive && tracked_has_handle && (candidate == handle || candidate == fresh) &&
                   core.mapped_record(candidate);
        };
        std::function<std::optional<Observation>()> observe_fn = [this] {
            order.push_back("observe");
            return observed.value_or(observation());
        };
        std::function<std::optional<Observation>()> previous_fn = [this] {
            return previous_value.value_or(observation());
        };
        std::function<bool(const Observation &)> public_fn = [this](const Observation &) {
            order.push_back("public");
            if (retire_on_public) {
                alive = false;
                core.retire(
                    handle, End::Interrupted, false, [](const WindowAnimationCore::Record &, End) {
                    });
            }
            return public_allowed;
        };
        std::function<bool()> blur_fn = [this] {
            order.push_back("blur");
            return blur_required;
        };
        std::function<bool(MonitorId)> workspace_fn = [this](MonitorId) {
            order.push_back("workspace_switch");
            return workspace_switch;
        };
        std::function<bool()> session_fn = [this] {
            order.push_back("session");
            if (invalidate_on_session) lifetimes.invalidate();
            return session_unlocked;
        };
        std::function<bool()> identity_fn = [this] {
            order.push_back("identity");
            if (invalidate_on_identity) {
                alive = false;
                lifetimes.invalidate();
            }
            return identity;
        };
        std::function<std::optional<ScreenFacts>(MonitorId)> monitor_fn = [this](
                                                                              MonitorId monitor) {
            order.push_back("monitor_facts");
            if (output) return output;
            ScreenFacts facts;
            facts.monitor = monitor;
            facts.screen = {0, 0, 800, 600};
            facts.scale = 1;
            return std::optional<ScreenFacts>(facts);
        };
        std::function<std::uint64_t()> select_fn = [this] {
            order.push_back("select_serial");
            return serial;
        };
        std::function<bool(std::uint64_t)> prepare_fn = [this](std::uint64_t value_serial) {
            order.push_back("prepare_drawn:" + std::to_string(value_serial));
            return prepared;
        };
        std::function<void()> prepare_mapped_fn = [this] { order.push_back("prepare_mapped"); };
        std::function<void()> revoke_fn = [this] { order.push_back("revoke"); };
        std::function<void()> release_fn = [this] { order.push_back("release_drive"); };
        std::function<bool()> retain_fn = [this] {
            order.push_back("can_retain");
            return can_retain;
        };
        std::function<std::optional<Handle>(const Observation &)> acquire_fn =
            [this](const Observation &) {
                order.push_back("acquire");
                admit(fresh, WindowAnimationCore::MappedPhase{});
                tracked_has_handle = true;
                return std::optional<Handle>(fresh);
            };
        std::function<Neighbourhood()> neighbourhood_fn = [this] {
            order.push_back("neighbourhood");
            return Neighbourhood{};
        };
        std::function<std::uint64_t()> seed_fn = [this] {
            order.push_back("seed");
            return std::uint64_t{11};
        };
        std::function<void()> abandon_fn = [this] {
            order.push_back("abandon");
            tracked_has_handle = false;
        };
        std::function<bool()> tracked_without_fn = [this] {
            order.push_back("tracked_without");
            return alive && !tracked_has_handle;
        };
        std::function<void(const CloseRejectionFacts &)> rejected_fn =
            [this](const CloseRejectionFacts &) { order.push_back("rejected"); };
        std::function<void(Handle)> detach_fn = [this](Handle) { order.push_back("detach"); };
        std::function<void(Handle, End)> end_fn = [this](Handle, End why) {
            order.push_back("end");
            ++end_calls;
            last_end = why;
            tracked_has_handle = false;
        };
        std::function<bool(Handle)> publish_still_fn = [this](Handle) {
            return publish_current ? *publish_current : still_orig();
        };

        Fixture() {
            admit(handle, WindowAnimationCore::MappedPhase{});
        }

        void admit(Handle value, WindowAnimationCore::MappedPhase phase) {
            WindowAnimationCore::Record entry{.ORIGIN = K_WINDOW,
                .monitor = 9,
                .workspace = 8,
                .captured_scale = 2,
                .IDENTITY_HANDLE = value,
                .phase = std::move(phase)};
            core.admit(std::move(entry));
        }

        WindowAnimationCore::Record *record(Handle value) {
            return core.record(value);
        }

        CloseAdmissionFacts facts() {
            CloseAdmissionFacts value;
            value.policy.enabled = true;
            value.policy.closing = true;
            value.policy.close_available = true;
            value.policy.style = K_STYLE_VALUE;
            value.window = K_WINDOW;
            value.handle = handle;
            value.observation = observation();
            value.previous = previous_value.value_or(observation());
            value.original_style_matches_kind = true;
            return value;
        }

        CloseAdmissionHooks hooks() {
            return {.still_current = still_current_fn,
                .still_mapped_handle = still_mapped_fn,
                .observe = observe_fn,
                .previous = previous_fn,
                .public_source_allowed = public_fn,
                .mapped_blur_required = blur_fn,
                .workspace_switch = workspace_fn,
                .session_unlocked = session_fn,
                .identity_matches = identity_fn,
                .monitor_facts = monitor_fn,
                .select_worker_serial = select_fn,
                .prepare_drawn_close = prepare_fn,
                .prepare_mapped_close_or_revoke = prepare_mapped_fn,
                .revoke_worker = revoke_fn,
                .release_drive = release_fn,
                .can_retain = retain_fn,
                .acquire = acquire_fn,
                .neighbourhood = neighbourhood_fn,
                .next_seed = seed_fn,
                .abandon_ending = abandon_fn,
                .tracked_without_handle = tracked_without_fn,
                .report_rejected = rejected_fn,
                .detach_transformer = detach_fn,
                .end = end_fn};
        }

        ClosePublicationHooks publish_hooks() {
            return {
                .still_current = publish_still_fn, .detach_transformer = detach_fn, .end = end_fn};
        }

        bool saw(const std::string &entry) const {
            return std::find(order.begin(), order.end(), entry) != order.end();
        }
        bool saw_before(const std::string &first, const std::string &second) const {
            const auto a = std::find(order.begin(), order.end(), first);
            const auto b = std::find(order.begin(), order.end(), second);
            return a != order.end() && b != order.end() && a < b;
        }
    };
}  // namespace

int main() {
    const auto now = Clock::now();

    {
        Fixture fixture;
        fixture.record(fixture.handle)->stall_count = 4;
        const auto admitted = WindowCloseAdmission::admit_pre_style(
            fixture.core, fixture.lifetimes.ticket(), fixture.facts(), fixture.hooks(), now);
        CHECK(admitted.outcome == CloseAdmissionOutcome::StandardReady);
        CHECK(admitted.ready && admitted.ready->handle == fixture.handle);
        CHECK(admitted.ready && admitted.ready->place.seed == 11);
        CHECK(fixture.record(fixture.handle) && fixture.record(fixture.handle)->is_mapped());
        if (!admitted.ready) return 1;

        CloseStyleCapabilities capabilities;
        capabilities.public_only = true;
        capabilities.allows_blur = true;
        capabilities.allows_pre_blur = false;
        capabilities.requires_posed_blur = true;
        capabilities.native_close_blur = true;
        capabilities.window_lifecycle = true;
        capabilities.recenter = true;
        capabilities.retained_recenter_available = false;
        Place place = admitted.ready->place;
        place.near.alone = true;
        const auto outcome = WindowCloseAdmission::publish_standard(fixture.core,
            fixture.lifetimes.ticket(),
            fixture.handle,
            admitted.ready->observation,
            place,
            capabilities,
            CloseStart::Owned,
            false,
            now,
            fixture.publish_hooks());
        CHECK(outcome == CloseAdmissionOutcome::StandardCapture);
        const auto *entry = fixture.record(fixture.handle);
        CHECK(entry && entry->is_pending());
        CHECK(entry && entry->pending().close.public_close_only);
        CHECK(entry && entry->pending().close.allows_close_blur);
        CHECK(entry && !entry->pending().close.allows_close_pre_blur);
        CHECK(entry && entry->pending().close.requires_posed_close_blur);
        CHECK(entry && entry->pending().close.native_close_blur);
        CHECK(entry && entry->pending().close.recenter_close);
        CHECK(entry && entry->pending().target == WindowAnimationCore::CaptureTarget::Owned);
        CHECK(entry && !entry->pending().centered_close_supported);
        CHECK(entry && entry->pending().since == now);
        CHECK(entry && !entry->pending().close.place.near.alone);
        CHECK(entry && entry->monitor == 1 && entry->workspace == 2);
        CHECK(entry && entry->last_step == now && entry->stepped);
        CHECK(entry && entry->continuation_event_seed == 11);
        CHECK(entry && entry->window_lifecycle);
        CHECK(entry && entry->captured_scale == 1);
        CHECK(entry && entry->stall_count == 0);
        CHECK(fixture.saw("detach"));
    }

    {
        Fixture fixture;
        const auto admitted = WindowCloseAdmission::admit_pre_style(
            fixture.core, fixture.lifetimes.ticket(), fixture.facts(), fixture.hooks(), now);
        CHECK(admitted.outcome == CloseAdmissionOutcome::StandardReady);
        if (!admitted.ready) return 1;
        const auto outcome = WindowCloseAdmission::publish_standard(fixture.core,
            fixture.lifetimes.ticket(),
            fixture.handle,
            admitted.ready->observation,
            admitted.ready->place,
            {},
            CloseStart::Declined,
            false,
            now,
            fixture.publish_hooks());
        CHECK(outcome == CloseAdmissionOutcome::Declined);
        CHECK(fixture.end_calls == 1 && fixture.last_end == End::Interrupted);
        CHECK(fixture.record(fixture.handle) && fixture.record(fixture.handle)->is_mapped());
    }

    {
        Fixture fixture;
        const auto admitted = WindowCloseAdmission::admit_pre_style(
            fixture.core, fixture.lifetimes.ticket(), fixture.facts(), fixture.hooks(), now);
        CHECK(admitted.outcome == CloseAdmissionOutcome::StandardReady);
        if (!admitted.ready) return 1;
        bool current = false;
        fixture.publish_current = &current;
        const auto outcome = WindowCloseAdmission::publish_standard(fixture.core,
            fixture.lifetimes.ticket(),
            fixture.handle,
            admitted.ready->observation,
            admitted.ready->place,
            {},
            CloseStart::Owned,
            false,
            now,
            fixture.publish_hooks());
        CHECK(outcome == CloseAdmissionOutcome::NoOp);
        CHECK(fixture.end_calls == 0);
        const auto *entry = fixture.record(fixture.handle);
        CHECK(entry && entry->is_mapped() && entry->monitor == 9 && entry->workspace == 8);
    }

    {
        Fixture fixture;
        WindowAnimationCore::MappedPhase phase;
        phase.open_presentation = WindowAnimationCore::OpenPresentation::Pending;
        fixture.admit(Handle{.style = K_STYLE_VALUE, .index = 9, .generation = 1}, phase);
        fixture.handle = Handle{.style = K_STYLE_VALUE, .index = 9, .generation = 1};
        fixture.record(fixture.handle)->current.running = true;
        auto facts = fixture.facts();
        facts.handle = fixture.handle;
        facts.drawn_open = true;
        facts.original_style_matches_kind = true;
        auto admitted = WindowCloseAdmission::admit_pre_style(
            fixture.core, fixture.lifetimes.ticket(), facts, fixture.hooks(), now);
        CHECK(admitted.outcome == CloseAdmissionOutcome::BlankOpenCapture);
        CHECK(fixture.saw_before("revoke", "release_drive"));
        CHECK(fixture.saw_before("release_drive", "observe"));
        const auto *entry = fixture.record(fixture.handle);
        CHECK(entry && entry->is_pending());
        CHECK(entry && entry->pending().blank_open());
        CHECK(entry && entry->pending().close.public_close_only);
        CHECK(entry && entry->pending().drawn_worker_close);
        CHECK(entry && !entry->window_lifecycle);
        CHECK(entry && !entry->current.running);
        CHECK(entry && entry->continuation_event_seed == 11);

        Fixture rejected;
        WindowAnimationCore::MappedPhase rejected_phase;
        rejected_phase.open_presentation = WindowAnimationCore::OpenPresentation::Pending;
        rejected.admit(Handle{.style = K_STYLE_VALUE, .index = 9, .generation = 1}, rejected_phase);
        rejected.handle = Handle{.style = K_STYLE_VALUE, .index = 9, .generation = 1};
        auto rejected_facts = rejected.facts();
        rejected_facts.handle = rejected.handle;
        rejected_facts.drawn_open = true;
        auto bad = observation();
        bad.fullscreen = true;
        rejected.observed = bad;
        admitted = WindowCloseAdmission::admit_pre_style(
            rejected.core, rejected.lifetimes.ticket(), rejected_facts, rejected.hooks(), now);
        CHECK(admitted.outcome == CloseAdmissionOutcome::EndInterrupted);
        CHECK(rejected.saw_before("revoke", "observe"));
        CHECK(rejected.end_calls == 1);
        CHECK(rejected.record(rejected.handle) && rejected.record(rejected.handle)->is_mapped());
        CHECK(!rejected.saw("prepare_drawn:7"));
    }

    {
        Fixture fixture;
        const auto saved = observation();
        WindowAnimationCore::MappedPhase phase;
        phase.drawn_worker_place = saved;
        fixture.admit(Handle{.style = K_STYLE_VALUE, .index = 9, .generation = 1}, phase);
        fixture.handle = Handle{.style = K_STYLE_VALUE, .index = 9, .generation = 1};
        fixture.record(fixture.handle)->current.running = true;
        fixture.previous_value = saved;
        auto facts = fixture.facts();
        facts.handle = fixture.handle;
        facts.drawn_open = true;
        facts.drawn_handoff = true;
        facts.previous = saved;
        const auto admitted = WindowCloseAdmission::admit_pre_style(
            fixture.core, fixture.lifetimes.ticket(), facts, fixture.hooks(), now);
        CHECK(admitted.outcome == CloseAdmissionOutcome::StandardReady);
        CHECK(admitted.ready && admitted.ready->drawn_worker_close);
        CHECK(fixture.saw_before("monitor_facts", "select_serial"));
        CHECK(fixture.saw_before("select_serial", "identity"));
        const auto identityPos = std::find(fixture.order.begin(), fixture.order.end(), "identity");
        CHECK(identityPos != fixture.order.end());
        CHECK(identityPos != fixture.order.end() &&
              std::find(identityPos, fixture.order.end(), "public") != fixture.order.end());
        CHECK(fixture.saw_before("public", "prepare_drawn:7"));
        CHECK(fixture.saw_before("blur", "prepare_drawn:7"));

        Fixture mismatched;
        WindowAnimationCore::MappedPhase mismatch_phase;
        auto other = saved;
        other.body.w = 101;
        mismatch_phase.drawn_worker_place = other;
        mismatched.admit(
            Handle{.style = K_STYLE_VALUE, .index = 9, .generation = 1}, mismatch_phase);
        mismatched.handle = Handle{.style = K_STYLE_VALUE, .index = 9, .generation = 1};
        mismatched.record(mismatched.handle)->current.running = true;
        mismatched.previous_value = other;
        auto mismatch_facts = mismatched.facts();
        mismatch_facts.handle = mismatched.handle;
        mismatch_facts.drawn_open = true;
        mismatch_facts.drawn_handoff = true;
        mismatch_facts.previous = other;
        const auto rejected = WindowCloseAdmission::admit_pre_style(mismatched.core,
            mismatched.lifetimes.ticket(),
            mismatch_facts,
            mismatched.hooks(),
            now);
        CHECK(rejected.outcome == CloseAdmissionOutcome::EndInterrupted);
        CHECK(!mismatched.saw("prepare_drawn:7"));
        CHECK(!mismatched.saw("identity"));
    }

    {
        Fixture fixture;
        WindowAnimationCore::MappedPhase phase;
        phase.drawn_worker_place = observation();
        fixture.admit(Handle{.style = K_STYLE_VALUE, .index = 9, .generation = 1}, phase);
        fixture.handle = Handle{.style = K_STYLE_VALUE, .index = 9, .generation = 1};
        fixture.record(fixture.handle)->current.running = true;
        fixture.invalidate_on_identity = true;
        auto facts = fixture.facts();
        facts.handle = fixture.handle;
        facts.drawn_open = true;
        facts.drawn_handoff = true;
        const auto admitted = WindowCloseAdmission::admit_pre_style(
            fixture.core, fixture.lifetimes.ticket(), facts, fixture.hooks(), now);
        CHECK(admitted.outcome == CloseAdmissionOutcome::NoOp);
        CHECK(!fixture.saw("prepare_drawn:7"));
        CHECK(fixture.end_calls == 0);

        Fixture blank;
        WindowAnimationCore::MappedPhase blank_phase;
        blank_phase.open_presentation = WindowAnimationCore::OpenPresentation::Pending;
        blank.admit(Handle{.style = K_STYLE_VALUE, .index = 9, .generation = 1}, blank_phase);
        blank.handle = Handle{.style = K_STYLE_VALUE, .index = 9, .generation = 1};
        blank.invalidate_on_session = true;
        auto blank_facts = blank.facts();
        blank_facts.handle = blank.handle;
        blank_facts.drawn_open = true;
        const auto stale = WindowCloseAdmission::admit_pre_style(
            blank.core, blank.lifetimes.ticket(), blank_facts, blank.hooks(), now);
        CHECK(stale.outcome == CloseAdmissionOutcome::NoOp);
        CHECK(!blank.saw("revoke"));
        CHECK(blank.end_calls == 0);
        CHECK(blank.record(blank.handle) && blank.record(blank.handle)->is_mapped());
    }

    {
        // A port probe that retires the owner (without invalidating the
        // ticket) must stop the invalid-drawn gate before blur/switch.
        Fixture fixture;
        fixture.retire_on_public = true;
        auto facts = fixture.facts();
        facts.drawn_handoff = true;
        const auto admitted = WindowCloseAdmission::admit_pre_style(
            fixture.core, fixture.lifetimes.ticket(), facts, fixture.hooks(), now);
        CHECK(admitted.outcome == CloseAdmissionOutcome::NoOp);
        CHECK(fixture.saw("public"));
        CHECK(!fixture.saw("blur"));
        CHECK(!fixture.saw("workspace_switch"));
        CHECK(fixture.end_calls == 0);
        CHECK(fixture.core.mapped_record(fixture.handle) == nullptr);
    }

    {
        Fixture fixture;
        auto facts = fixture.facts();
        facts.policy.enabled = false;
        const auto admitted = WindowCloseAdmission::admit_pre_style(
            fixture.core, fixture.lifetimes.ticket(), facts, fixture.hooks(), now);
        CHECK(admitted.outcome == CloseAdmissionOutcome::EndInterrupted);
        CHECK(fixture.saw("rejected"));
        CHECK(fixture.end_calls == 1);
        CHECK(!fixture.saw("can_retain"));
        CHECK(!fixture.saw("acquire"));
        CHECK(!fixture.saw("neighbourhood"));
    }

    {
        Fixture fixture;
        fixture.can_retain = false;
        const auto admitted = WindowCloseAdmission::admit_pre_style(
            fixture.core, fixture.lifetimes.ticket(), fixture.facts(), fixture.hooks(), now);
        CHECK(admitted.outcome == CloseAdmissionOutcome::StandardReady);
        CHECK(admitted.ready && admitted.ready->handle == fixture.fresh);
        CHECK(fixture.saw_before("end", "abandon"));
        CHECK(fixture.saw_before("abandon", "observe"));
        CHECK(fixture.saw_before("observe", "acquire"));
    }

    for (const bool blank : {false, true}) {
        // Another effect's Close starts afresh even while a drawn Open is pending.
        Fixture fixture;
        WindowAnimationCore::MappedPhase phase;
        if (blank) phase.open_presentation = WindowAnimationCore::OpenPresentation::Pending;
        const Handle opening{.style = K_STYLE_VALUE, .index = 9, .generation = 1};
        fixture.admit(opening, phase);
        fixture.handle = opening;
        fixture.record(opening)->window_lifecycle = true;
        auto facts = fixture.facts();
        facts.drawn_open = true;
        facts.cross_effect = true;
        const auto admitted = WindowCloseAdmission::admit_pre_style(
            fixture.core, fixture.lifetimes.ticket(), facts, fixture.hooks(), now);
        CHECK(admitted.outcome == CloseAdmissionOutcome::StandardReady);
        CHECK(admitted.ready && admitted.ready->handle == fixture.fresh);
        CHECK(admitted.ready && !admitted.ready->drawn_worker_close);
        CHECK(fixture.end_calls == 1);
        CHECK(!fixture.saw("prepare_mapped") && !fixture.saw("can_retain"));
        CHECK(fixture.saw_before("end", "observe"));
        CHECK(fixture.saw_before("observe", "acquire"));
    }

    {
        const auto base = observation();
        auto moved = base;
        moved.workspace_offset.x = 1;
        CHECK(WindowCloseAdmission::same_place(base, base));
        CHECK(!WindowCloseAdmission::same_place(base, moved));
        auto transformed = base;
        transformed.output_transform = 2;
        CHECK(!WindowCloseAdmission::same_place(base, transformed));
    }

    return g_failures == 0 ? 0 : 1;
}
