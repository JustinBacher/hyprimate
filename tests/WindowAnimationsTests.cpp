#include <algorithm>
#include <array>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "Check.hpp"
#include "FakeWindowPort.hpp"
#include "config_settings_generated.hpp"
#include "window/CloseBatch.hpp"
#include "window/PublicationReceipt.hpp"
#include "window/WindowAnimationBinding.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;
using namespace hyprimate::animation::test;

// Borrowed draw records remain ordinary assignable values, not reference-bound objects.
static_assert(std::assignable_from<Draw<FakeCanvas> &, const Draw<FakeCanvas> &>);
static_assert(std::assignable_from<ScreenDraw<FakeCanvas> &, const ScreenDraw<FakeCanvas> &>);
static_assert(std::assignable_from<MeshTarget<MeshVertex> &, const MeshTarget<MeshVertex> &>);

namespace {
    struct Settings {
        double speed = 1;
        bool operator==(const Settings &) const = default;
    };

    struct State {
        std::uint64_t seed = 0;
        double progress = 0;
        std::shared_ptr<int> lifetime = std::make_shared<int>(1);
        bool allow_source_bind = true;
        double pinned_speed = 1;
        bool blur_safe = false;
        bool lifecycle_open_entry = false;
        WorkspaceId worker_workspace = 0;
        bool worker_lease = false;
        bool recenter = false;
        bool lifecycle_close = true;
        RetainedCloseRecenter retained_recenter{};
        bool partial_close_source = false;
        Box retained_source{};
        bool native_close_blur = false;
        bool requires_posed_blur = false;
        int bridge_releases = 0, mapped_presentations = 0;
        std::uint64_t drawn_open_serial = 0, prepared_drawn_close_serial = 0;
        std::uint64_t confirmed_open_serial = 0;
        MonitorId output_monitor = 0;
        double output_scale = 1;
        int output_rebinds = 0;
        bool allow_output_rebind = true;
    };
    struct Log {
        int opens = 0, closes = 0, ends = 0, prepares = 0;
        End last_end = End::Completed;
        const State *closed_state = nullptr;
        double close_progress = 0;
        std::uint64_t close_seed = 0;
        std::vector<Step> steps;
        std::vector<int> events;
        int real_draws = 0, real_screen_draws = 0;
        MonitorId draw_monitor = 0;
        WindowId draw_window = 0;
        FrameId draw_frame = 0;
        int draw_backdrop = 0;
        bool screen_active = false, stop_screen_on_tick = false;
        bool screen_enabled = false;
        std::optional<Box> drive;
        std::optional<Edge> reported_opening_edge;
        std::optional<Edge> closed_opening_edge;
        bool accept_open = true;
        bool draw_succeeds = true;
        bool release = false, snap = false, alpha = false, running = true, tail = false,
             backdrop = false;
        bool native_presentation = false;
        CloseStart close_result = CloseStart::Owned;
        Frame initial_close{.running = true, .bounds = {2, 3, 20, 18}};
        std::optional<Step> initial_close_step;
        int close_initializations = 0;
        std::function<void()> during_start, during_draw, during_end;
        std::function<void(WindowId)> during_advance;
        double drawn_speed = 0;
        bool bind_succeeds = true;
        bool accept_motion = true, blur_safe = false;
        std::vector<MotionKind> motions_started;
    };
    template <config::Style Kind>
    struct TestStyle {
        using State = ::State;
        using Settings = ::Settings;
        using Prepared = ::Settings;
        struct Resources : ResourcesBase<State, Settings, Prepared> {
            Log log;
            ResourcesBase<State, Settings, Prepared>::AnimationPool animations;
        };
        static constexpr auto KIND = Kind;
        static constexpr bool FIXED_CLOSE_PLACEMENT =
            Kind == config::Style::Paper || Kind == config::Style::Shader;
        static constexpr bool PUBLIC_CLOSE_ONLY =
            Kind == config::Style::Paper || Kind == config::Style::Shader;
        static constexpr bool PUBLIC_MAPPED_ONLY = Kind == config::Style::Shader;
        static constexpr bool PRESERVE_ON_RELOAD = Kind == config::Style::Shader;
        static constexpr bool EXCLUSIVE_OPEN = Kind == config::Style::Shader;
        static constexpr bool DRAWS_MAPPED_UNDER_BLUR = !EXCLUSIVE_OPEN;
        static constexpr bool DRAWS_UNDER_BLUR = false;
        static Prepared prepare_settings(const Settings &settings) {
            return settings;
        }
        static State start(const Resources &resources, std::uint64_t seed) {
            State state{.seed = seed,
                .pinned_speed = resources.prepared.speed,
                .blur_safe = resources.log.blur_safe};
            if (resources.log.during_start) resources.log.during_start();
            return state;
        }
        static bool can_begin_motion(const Resources &resources, MotionKind, bool blurred)
            requires(PUBLIC_MAPPED_ONLY)
        {
            return resources.log.accept_motion && (!blurred || resources.log.blur_safe);
        }
        static bool begin_motion(State &, const Place &, Resources &resources, MotionKind kind)
            requires(PUBLIC_MAPPED_ONLY)
        {
            resources.log.motions_started.push_back(kind);
            return resources.log.accept_motion;
        }
        static bool mapped_blur_safe(const State &state) noexcept
            requires(PUBLIC_MAPPED_ONLY)
        {
            return state.blur_safe;
        }
        static bool supports_open_blur(const Resources &resources)
            requires(PUBLIC_MAPPED_ONLY)
        {
            return resources.log.blur_safe;
        }
        static bool close_blur_safe(const State &state) noexcept
            requires(PUBLIC_MAPPED_ONLY)
        {
            return state.blur_safe;
        }
        static bool open(
            State & /*state*/, const Place & /*place*/, Resources &resources, Effects &effects) {
            ++resources.log.opens;
            effects.opening_edge = resources.log.reported_opening_edge;
            return resources.log.accept_open;
        }
        static Frame advance(
            State &state, const Step &step, Resources &resources, Effects &effects) {
            resources.log.events.push_back(2);
            resources.log.steps.push_back(step);
            const std::weak_ptr<int> lifetimeValue = state.lifetime;
            if (resources.log.during_advance) resources.log.during_advance(step.window);
            CHECK(!lifetimeValue.expired());
            state.progress += step.elapsed * resources.prepared.speed;
            effects.drive_body = resources.log.drive;
            effects.release_body = resources.log.release;
            effects.snap_to_goal = resources.log.snap;
            effects.settle_native_open_alpha = resources.log.alpha;
            return {.running = resources.log.running,
                .bounds = {0, 0, 100, 80},
                .backdrop = resources.log.backdrop,
                .tail = resources.log.tail,
                .native_presentation = resources.log.native_presentation};
        }
        static CloseStart close(State &state, const Place &place, Resources &resources) {
            ++resources.log.closes;
            resources.log.closed_opening_edge = place.opening_edge;
            resources.log.closed_state = &state;
            resources.log.close_progress = state.progress;
            resources.log.close_seed = state.seed;
            state.allow_source_bind = resources.log.bind_succeeds;
            state.blur_safe = resources.log.blur_safe;
            return resources.log.close_result;
        }
        static bool bind_close_source(State &state, Box, const FakeCanvas::Image &image) noexcept
            requires(PUBLIC_MAPPED_ONLY)
        {
            return image.id > 0 && state.allow_source_bind;
        }
        static Frame initial_close_frame(State &, const Step &step, Resources &resources) noexcept
            requires(PUBLIC_CLOSE_ONLY)
        {
            ++resources.log.close_initializations;
            resources.log.initial_close_step = step;
            return resources.log.initial_close;
        }
        static void end(State & /*state*/, Resources &resources, End why) noexcept {
            ++resources.log.ends;
            resources.log.last_end = why;
            resources.log.events.push_back(7);
            if (resources.log.during_end) resources.log.during_end();
        }
        static bool draw(State &state, const Draw<FakeCanvas> &draw, Resources &resources) {
            resources.log.drawn_speed = state.pinned_speed;
            if (draw.real_pass) {
                ++resources.log.real_draws;
            }
            resources.log.draw_monitor = draw.monitor;
            resources.log.draw_window = draw.window;
            resources.log.draw_frame = draw.frame;
            resources.log.draw_backdrop = draw.backdrop != nullptr ? draw.backdrop->id : 0;
            draw.canvas->draws.push_back(draw.image->id);
            const auto seedValue = state.seed;
            const std::weak_ptr<int> lifetimeValue = state.lifetime;
            if (resources.log.during_draw) {
                resources.log.during_draw();
            }
            CHECK(!lifetimeValue.expired());
            if (!lifetimeValue.expired()) {
                CHECK(state.seed == seedValue);
            }
            return resources.log.draw_succeeds;
        }
        struct Screen {
            static void tick(Resources &resources, const ScreenFacts &facts) {
                resources.log.events.push_back(1);
                resources.log.screen_enabled = facts.enabled;
                if (facts.monitor != 0 && resources.log.stop_screen_on_tick) {
                    resources.log.screen_active = false;
                }
            }
            static void under_window(Resources &resources, const ScreenDraw<FakeCanvas> &draw) {
                if (draw.real_pass) {
                    ++resources.log.real_screen_draws;
                }
                resources.log.events.push_back(3);
            }
            static void after_windows(Resources &resources, const ScreenDraw<FakeCanvas> &draw) {
                if (draw.real_pass) {
                    ++resources.log.real_screen_draws;
                }
                resources.log.events.push_back(4);
            }
            static bool needs_frame(const Resources &resources, MonitorId monitor) {
                return resources.log.screen_active && monitor == 1;
            }
            static void clear(Resources &resources, std::optional<MonitorId> /*monitor*/) {
                resources.log.screen_active = false;
                resources.log.events.push_back(5);
            }
        };
    };
    struct MeshStyle : TestStyle<config::Style::Cloth> {
        static bool draw(State &, const Draw<FakeCanvas> &, Resources &) = delete;
        template <Vertex V>
        static Mesh<V> mesh(
            State & /*state*/, const MeshTarget<V> &target, Resources & /*resources*/) {
            target.buffers->window.push_back(V{});
            return {.window = &target.buffers->window, .clip = std::nullopt};
        }
    };
    using Style = TestStyle<config::Style::Liquid>;
    using Other = TestStyle<config::Style::Paper>;
    using Effect = TestStyle<config::Style::Shader>;
    using List = StyleList<Style, Other, Effect>;
    using Module = WindowAnimationBinding<FakeWindowPort, List>;

    struct BubbleScreenStyle : TestStyle<config::Style::Bubble> {
        struct Resources : TestStyle::Resources {
            std::set<MonitorId> active_outputs;
        };
        struct Screen : TestStyle::Screen {
            static void tick(Resources &resources, const ScreenFacts &facts) {
                if (facts.monitor == 0 && !facts.enabled) {
                    resources.active_outputs.clear();
                }
            }
            static bool needs_frame(const Resources &resources, MonitorId monitor) {
                return resources.active_outputs.contains(monitor);
            }
            static void clear(Resources &resources, std::optional<MonitorId> monitor) {
                if (monitor) {
                    resources.active_outputs.erase(*monitor);
                } else {
                    resources.active_outputs.clear();
                }
            }
        };
    };

    struct ScreenCallbackPort : FakeWindowPort {
        std::function<void()> on_damage, on_schedule, on_scanout;

        void damage(const Box &box) {
            FakeWindowPort::damage(box);
            if (on_damage) on_damage();
        }
        void schedule(MonitorId monitor) {
            FakeWindowPort::schedule(monitor);
            if (on_schedule) on_schedule();
        }
        void recheck_scanout(MonitorId monitor) {
            FakeWindowPort::recheck_scanout(monitor);
            if (on_scanout) on_scanout();
        }
    };

    struct BubbleScreenFixture {
        using Controller =
            WindowAnimationBinding<ScreenCallbackPort, StyleList<BubbleScreenStyle, Other>>;
        ScreenCallbackPort port;
        Controller::Resources resources;
        Controller module{port, resources};
        Policy policy{.style = BubbleScreenStyle::KIND, .enabled = true, .opening = true};

        BubbleScreenFixture() {
            module.configure(policy);
            resources.get<BubbleScreenStyle>().active_outputs = {1, 2};
            for (const MonitorId monitor : {1, 2, 3}) {
                const Box box{.x = 800. * static_cast<double>(monitor), .y = 0, .w = 800, .h = 600};
                port.monitors.emplace(monitor, ScreenFacts{.monitor = monitor, .screen = box});
                module.frame({.monitor = monitor, .frame = 1, .now = port.now});
            }
            port.damage_log.clear();
            port.scheduled.clear();
            port.scanout.clear();
            resources.get<Other>().log.events.clear();
        }
    };

    struct Fixture {
        FakeWindowPort port;
        Module::Resources resources;
        Module module;
        Policy policy{.style = Style::KIND,
            .enabled = true,
            .opening = true,
            .movement = true,
            .closing = true,
            .workspace_movement = true,
            .close_available = true};
        FrameId frame_a = 0, frame_b = 0;
        explicit Fixture(std::uint64_t seed = 0) : module(port, resources, seed) {
            port.monitors.emplace(1,
                ScreenFacts{.monitor = 1,
                    .now = {},
                    .screen = {.x = 0, .y = 0, .w = 800, .h = 600},
                    .work_area = {.x = 0, .y = 0, .w = 800, .h = 600}});
            port.monitors.emplace(2,
                ScreenFacts{.monitor = 2,
                    .now = {},
                    .screen = {.x = 800, .y = 0, .w = 800, .h = 600},
                    .work_area = {.x = 800, .y = 0, .w = 800, .h = 600}});
            port.overlapping = {1, 2};
            module.configure(policy);
            module.update_settings<Style>({1});
            module.update_settings<Other>({1});
            module.update_settings<Effect>({2});
        }
        ~Fixture() {
            module.end_all();
        }
        Fixture(const Fixture &) = delete;
        Fixture &operator=(const Fixture &) = delete;
        Fixture(Fixture &&) = delete;
        Fixture &operator=(Fixture &&) = delete;
        Log &log() {
            return resources.get<Style>().log;
        }
        void window(WindowId window_id, MonitorId monitor = 1, bool opening = true) {
            Observation observation{.window = window_id,
                .monitor = monitor,
                .workspace = 1,
                .body = {.x = 100, .y = 100, .w = 100, .h = 80},
                .capture = {.x = 95, .y = 95, .w = 110, .h = 90},
                .goal_body = {.x = 100, .y = 100, .w = 100, .h = 80},
                .screen = {.x = 0, .y = 0, .w = 800, .h = 600},
                .work_area = {.x = 0, .y = 0, .w = 800, .h = 600},
                .mapped = true,
                .animating_in = opening};
            port.windows.emplace(window_id, observation);
            module.track(window_id);
        }
        void frame(MonitorId monitor, double elapsed = 0.016) {
            auto &frame_number = monitor == 1 ? frame_a : frame_b;
            module.frame(
                {.monitor = monitor, .frame = ++frame_number, .now = port.advance(elapsed)});
        }
        Handle handle(WindowId window_id = 1) {
            return port.transformers.at(window_id);
        }
        State *state(Handle handle) {
            return &resources.get<Style>()
                        .animations.get({.index = handle.index, .generation = handle.generation})
                        ->state;
        }
        FadeoutFacts fade(std::uint64_t fadeout_id, MonitorId monitor = 1) {
            FadeoutFacts facts{.now = port.now,
                .fadeout = fadeout_id,
                .monitor = monitor,
                .workspace = 1,
                .native_box = {.x = 95, .y = 95, .w = 110, .h = 90},
                .image_size = {.x = 110, .y = 90},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            port.fadeouts[fadeout_id] = facts;
            return facts;
        }
    };

    struct LifecycleDraw {
        Box source;
        MonitorId monitor = 0;
        WindowId window = 0;
        bool real_pass = false;
    };

    struct LifecycleProbe {
        std::vector<Step> observed, projected;
        std::function<void(WindowId)> during_project;
        std::function<void()> during_authorize;
        std::vector<MotionKind> motions_started;
        std::vector<LifecycleDraw> draws;
        std::optional<Box> drive_body;
        Box advance_bounds{.x = 10, .y = 12, .w = 40, .h = 30};
        Box project_bounds{.x = 10, .y = 12, .w = 40, .h = 30};
        mutable std::size_t starts = 0, authorizations = 0;
        bool release_body = false;
        bool fail_observe = false, fail_project = false, settle_alpha = false;
        bool publish_projected_work = false, native_presentation = false, authorize = true;
        bool continuation_observation = false, project_native_fallback = false;
        bool owner_pending = false;
        bool capture_projection = false;
        std::optional<Observation> captured_observation;
        bool recenter_close = false;
        bool lifecycle_close = true;
        RetainedCloseRecenter retained_recenter{};
        bool partial_close_source = false;
        bool native_close_blur = false;
        bool requires_posed_blur = false;
        bool close_owner_pending = false;
        std::uint64_t close_bridge_serial = 0;
        bool worker_enabled = false;
        bool drawn_close_requested = true;
        int worker_revocations = 0;
        std::vector<int> *events = nullptr;
        bool require_translation = true, allow_handoff = true, running = true;
        bool retain_resize = false;
        bool retain_open_motion = false;
        bool switches_effect = false;
    };
    struct LifecycleStyle : TestStyle<config::Style::Shader> {
        using Base = TestStyle<config::Style::Shader>;
        struct Resources : Base::Resources {
            LifecycleProbe lifecycle;
        };

        static CloseStart close(State &state, const Place &place, Resources &resources) {
            const auto result = Base::close(state, place, resources);
            state.recenter = resources.lifecycle.recenter_close;
            state.lifecycle_close = resources.lifecycle.lifecycle_close;
            state.retained_recenter = resources.lifecycle.retained_recenter;
            state.partial_close_source = resources.lifecycle.partial_close_source;
            state.native_close_blur = resources.lifecycle.native_close_blur;
            state.requires_posed_blur = resources.lifecycle.requires_posed_blur;
            return result;
        }
        static bool recenter_close(const State &state) noexcept {
            return state.recenter;
        }
        static RetainedCloseRecenter retained_close_recenter(const State &state) noexcept {
            return state.retained_recenter;
        }
        static bool accepts_partial_close_source(const State &state) noexcept {
            return state.partial_close_source;
        }
        static bool bind_close_source(
            State &state, Box source, const FakeCanvas::Image &image) noexcept {
            state.retained_source = source;
            return Base::bind_close_source(state, source, image);
        }
        static bool close_uses_native_blur(const State &state) noexcept {
            return state.native_close_blur;
        }
        static bool requires_posed_close_blur(const State &state) noexcept {
            return state.requires_posed_blur;
        }
        static bool bind_recentered_close_source(
            State &state, Box, Box, Vec2, const FakeCanvas::Image &image) noexcept {
            return state.allow_source_bind && image.id > 0;
        }
        static bool bind_interior_close_source(
            State &state, Box, Vec2, const FakeCanvas::Image &image) noexcept {
            return state.allow_source_bind && image.id > 0;
        }

        static bool open(State &state, const Place &place, Resources &resources, Effects &effects) {
            state.worker_workspace = place.workspace;
            state.lifecycle_open_entry = true;
            return Base::open(state, place, resources, effects);
        }
        static bool settles_open_alpha(const State &state, const Resources &resources) noexcept {
            return state.lifecycle_open_entry && resources.lifecycle.settle_alpha;
        }
        static State start(const Resources &resources, std::uint64_t seed) {
            ++resources.lifecycle.starts;
            return Base::start(resources, seed);
        }
        static bool uses_window_lifecycle(const State &state) noexcept {
            return state.lifecycle_close;
        }
        static bool is_window_lifecycle_selection(const Resources &, MotionKind) noexcept {
            return true;
        }
        static bool accepts_motion_sample(
            const Resources &resources, MotionKind, const std::optional<Motion> &motion) noexcept {
            return !resources.lifecycle.require_translation || (motion && motion->translated);
        }
        static bool can_handoff_motion(const State &,
            MotionKind,
            const std::optional<Motion> &,
            const Resources &resources,
            bool) noexcept {
            return resources.lifecycle.allow_handoff;
        }
        static bool switches_motion_effect(
            const State &, const Resources &resources, MotionKind) noexcept {
            return resources.lifecycle.switches_effect;
        }
        static bool switches_close_effect(const State &, const Resources &resources) noexcept {
            return resources.lifecycle.switches_effect;
        }
        static bool retain_move_during_resize(const State &, const Resources &resources) noexcept {
            return resources.lifecycle.retain_resize && !resources.lifecycle.worker_enabled;
        }
        static bool retain_during_motion(
            const State &, const Resources &resources, MotionKind) noexcept {
            return resources.lifecycle.retain_open_motion && !resources.lifecycle.worker_enabled;
        }
        static bool begin_motion(State &, const Place &, Resources &resources, MotionKind kind) {
            resources.lifecycle.motions_started.push_back(kind);
            return true;
        }
        static bool accepts_mapped_capture(const Box &, double) noexcept {
            return true;
        }
        static bool supports_mapped_capture(const State &, Resources &resources) noexcept {
            return resources.lifecycle.capture_projection;
        }
        static bool confirm_mapped_worker_presented(
            State &state, const Draw<FakeCanvas> &) noexcept {
            ++state.mapped_presentations;
            return true;
        }
        static bool uses_drawn_open_close(const State &state) noexcept {
            return state.lifecycle_open_entry;
        }
        static bool requests_drawn_open_close(const Resources &resources) noexcept {
            return resources.lifecycle.drawn_close_requested;
        }
        static bool confirm_mapped_worker_drawn(
            State &state, const Draw<FakeCanvas> &draw) noexcept {
            state.drawn_open_serial = draw.worker_raster_serial;
            return true;
        }
        static bool confirm_mapped_worker_best_effort(
            State &state, std::uint64_t serial, MonitorId, FrameId) noexcept {
            state.confirmed_open_serial = serial;
            return true;
        }
        static std::uint64_t select_mapped_worker_continuation(const State &state) noexcept {
            return state.confirmed_open_serial;
        }
        static bool prepare_drawn_mapped_close(
            State &state, Resources &, std::uint64_t serial) noexcept {
            state.prepared_drawn_close_serial = serial;
            return serial != 0 && serial == state.drawn_open_serial;
        }
        static void release_close_bridge(State &state) noexcept {
            ++state.bridge_releases;
        }
        static bool draw(State &state, const Draw<FakeCanvas> &draw, Resources &resources) {
            if (resources.lifecycle.capture_projection &&
                draw.canvas->pass() == PassKind::WorkspaceSource) {
                if (!draw.queued_source) return false;
                resources.lifecycle.captured_observation = *draw.queued_source;
            }
            resources.lifecycle.draws.push_back({.source = draw.source,
                .monitor = draw.monitor,
                .window = draw.window,
                .real_pass = draw.real_pass});
            return Base::draw(state, draw, resources);
        }
        static Frame advance(
            State &state, const Step &step, Resources &resources, Effects &effects) {
            auto &probe = resources.lifecycle;
            if (probe.events) probe.events->push_back(1);
            probe.observed.push_back(step);
            effects.drive_body = probe.drive_body;
            effects.release_body = probe.release_body;
            if (state.worker_lease && step.workspace_visible &&
                step.workspace != state.worker_workspace) {
                revoke_mapped_worker(state, resources);
                return {.interrupted = true};
            }
            return {.running = probe.running,
                .bounds = probe.advance_bounds,
                .interrupted = probe.fail_observe,
                .native_presentation = probe.native_presentation,
                .owner_pending = step.dying && probe.close_owner_pending,
                .publish_projected_work = step.dying && probe.close_owner_pending,
                .publish_continuation_observation = probe.continuation_observation,
                .close_bridge_serial =
                    step.dying && probe.close_owner_pending ? probe.close_bridge_serial : 0};
        }
        static Frame project_mapped(State &, const Step &step, Resources &resources) {
            auto &probe = resources.lifecycle;
            if (probe.events) probe.events->push_back(3);
            probe.projected.push_back(step);
            if (probe.during_project) probe.during_project(step.window);
            return {.running = probe.running,
                .bounds = probe.project_bounds,
                .interrupted = probe.fail_project,
                .native_presentation = probe.project_native_fallback,
                .owner_pending = probe.owner_pending,
                .publish_projected_work = probe.publish_projected_work};
        }
        static bool authorize_projected_mapped(State &state, Resources &resources) {
            auto &probe = resources.lifecycle;
            ++probe.authorizations;
            if (probe.events) probe.events->push_back(6);
            if (probe.during_authorize) probe.during_authorize();
            if (probe.worker_enabled && probe.authorize) state.worker_lease = true;
            return probe.authorize;
        }
        static bool authorize_projected_mapped(State &state, Resources &resources, const Box &) {
            return authorize_projected_mapped(state, resources);
        }
        static void revoke_mapped_worker(State &state, Resources &resources) noexcept {
            if (resources.lifecycle.worker_enabled && state.worker_lease) {
                state.worker_lease = false;
                ++resources.lifecycle.worker_revocations;
            }
        }
    };
    struct SwarmLifecycleStyle : LifecycleStyle {
        using Base = LifecycleStyle;
        struct Resources : Base::Resources {};
        static constexpr auto KIND = config::Style::Swarm;
        static constexpr bool SUPPORTS_OUTPUT_GEOMETRY_CHANGES = true;
        static constexpr bool DEFAULT_MAPPED_MOVE = true;
        static bool rebind_window_lifecycle(State &state, const Step &step) noexcept {
            ++state.output_rebinds;
            if (!state.allow_output_rebind) return false;
            state.output_monitor = step.monitor;
            state.output_scale = step.scale;
            return true;
        }
    };
    using SwarmLifecycleModule =
        WindowAnimationBinding<FakeWindowPort, StyleList<SwarmLifecycleStyle, LifecycleStyle>>;
    struct SwarmLifecycleFixture {
        FakeWindowPort port;
        SwarmLifecycleModule::Resources resources;
        SwarmLifecycleModule module{port, resources};
        Policy policy{.style = SwarmLifecycleStyle::KIND,
            .open_style = SwarmLifecycleStyle::KIND,
            .enabled = true,
            .opening = true,
            .movement = true,
            .workspace_movement = true};
        FrameId frame_a = 0, frame_b = 0;
        SwarmLifecycleFixture(bool shader_move = false, bool shader_resize = false) {
            if (shader_move) policy.move_style = LifecycleStyle::KIND;
            if (shader_resize) policy.resize_style = LifecycleStyle::KIND;
            port.monitors.emplace(1,
                ScreenFacts{.monitor = 1,
                    .screen = {.x = 0, .y = 0, .w = 800, .h = 600},
                    .work_area = {.x = 0, .y = 0, .w = 800, .h = 600}});
            port.monitors.emplace(2,
                ScreenFacts{.monitor = 2,
                    .screen = {.x = 800, .y = 0, .w = 800, .h = 600},
                    .work_area = {.x = 800, .y = 0, .w = 800, .h = 600},
                    .scale = 1.5});
            port.overlapping = {1, 2};
            module.configure(policy);
            module.update_settings<SwarmLifecycleStyle>({1});
            module.update_settings<LifecycleStyle>({1});
        }
        ~SwarmLifecycleFixture() {
            module.end_all();
        }
        void window(bool opening = true) {
            port.windows.emplace(1,
                Observation{.window = 1,
                    .monitor = 1,
                    .workspace = 1,
                    .body = {.x = 100, .y = 100, .w = 100, .h = 80},
                    .capture = {.x = 95, .y = 95, .w = 110, .h = 90},
                    .goal_body = {.x = 100, .y = 100, .w = 100, .h = 80},
                    .screen = port.monitors.at(1).screen,
                    .work_area = port.monitors.at(1).work_area,
                    .mapped = true,
                    .animating_in = opening});
            module.track(1);
        }
        void frame(MonitorId monitor) {
            auto &number = monitor == 1 ? frame_a : frame_b;
            module.frame({.monitor = monitor, .frame = ++number, .now = port.advance(.016)});
        }
        Handle handle() {
            return port.transformers.at(1);
        }
        State *state(Handle h) {
            return &resources.get<SwarmLifecycleStyle>()
                        .animations.get({.index = h.index, .generation = h.generation})
                        ->state;
        }
        LifecycleProbe &probe() {
            return resources.get<SwarmLifecycleStyle>().lifecycle;
        }
        LifecycleProbe &shader_probe() {
            return resources.get<LifecycleStyle>().lifecycle;
        }
    };
    void swarm_translated_resize_uses_its_own_program_without_stealing_other_events() {
        {
            SwarmLifecycleFixture fixture;
            fixture.window(false);
            fixture.frame(1);
            auto &current = fixture.port.windows.at(1);
            current.body.w += 30;
            current.capture.w += 30;
            current.goal_body = current.body;
            fixture.frame(1);
            CHECK(!fixture.port.transformers.contains(1));
            current.body = {.x = 90, .y = 95, .w = 140, .h = 85};
            current.capture = {.x = 85, .y = 90, .w = 150, .h = 95};
            current.goal_body = current.body;
            fixture.frame(1);
            CHECK(fixture.handle().style == SwarmLifecycleStyle::KIND);
            CHECK(fixture.probe().motions_started.empty());
            CHECK(fixture.shader_probe().motions_started.empty());
        }
        {
            SwarmLifecycleFixture fixture(true, false);
            fixture.window(false);
            fixture.frame(1);
            auto &current = fixture.port.windows.at(1);
            current.body.x += 10;
            current.capture.x += 10;
            current.goal_body = current.body;
            fixture.frame(1);
            CHECK(fixture.handle().style == LifecycleStyle::KIND);
            CHECK(!fixture.shader_probe().motions_started.empty());
            if (!fixture.shader_probe().motions_started.empty()) {
                CHECK(fixture.shader_probe().motions_started.back() == MotionKind::Move);
            }
            CHECK(fixture.probe().motions_started.empty());
        }
        {
            SwarmLifecycleFixture fixture(true, true);
            fixture.window(false);
            fixture.frame(1);
            auto &current = fixture.port.windows.at(1);
            current.body = {.x = 90, .y = 95, .w = 110, .h = 85};
            current.capture = {.x = 85, .y = 90, .w = 120, .h = 95};
            current.goal_body = current.body;
            fixture.frame(1);
            CHECK(fixture.handle().style == LifecycleStyle::KIND);
            CHECK(!fixture.shader_probe().motions_started.empty());
            if (!fixture.shader_probe().motions_started.empty()) {
                CHECK(fixture.shader_probe().motions_started.back() == MotionKind::Resize);
            }
            CHECK(fixture.probe().motions_started.empty());
        }
    }

    void swarm_failed_rebind_retires_then_restarts_fresh_owner() {
        SwarmLifecycleFixture fixture;
        fixture.window();
        fixture.frame(1);
        const auto oldHandle = fixture.handle();
        fixture.state(oldHandle)->allow_output_rebind = false;
        const auto projected = fixture.probe().projected.size();
        auto &current = fixture.port.windows.at(1);
        current.monitor = 2;
        current.scale = 1.5;
        current.body = {.x = 900, .y = 100, .w = 100, .h = 80};
        current.capture = {.x = 895, .y = 95, .w = 110, .h = 90};
        current.goal_body = current.body;
        current.screen = fixture.port.monitors.at(2).screen;
        current.work_area = fixture.port.monitors.at(2).work_area;
        fixture.frame(2);
        CHECK(!fixture.module.active(oldHandle));
        CHECK(fixture.probe().projected.size() == projected);
        CHECK(fixture.port.detached.size() == 1);
        // Recovery requires a new motion event, not an automatic retry of the failed Open.
        current.animating_in = false;
        current.body.x += 20;
        current.capture.x += 20;
        current.goal_body = current.body;
        fixture.frame(2);
        CHECK(fixture.module.active(fixture.handle()));
        CHECK(fixture.handle() != oldHandle);
    }

    void swarm_lifecycle_rebind_keeps_state_and_damages_both_outputs() {
        SwarmLifecycleFixture fixture;
        fixture.window();
        fixture.frame(1);
        const auto handle = fixture.handle();
        const auto *const state = fixture.state(handle);
        const auto seed = state->seed;
        const auto starts = fixture.probe().starts;
        const auto previousSteps = fixture.probe().observed.size();
        Box old_footprint = fixture.probe().project_bounds;
        old_footprint.x += fixture.port.windows.at(1).capture.x;
        old_footprint.y += fixture.port.windows.at(1).capture.y;
        fixture.port.damage_log.clear();
        fixture.port.scheduled.clear();
        auto &current = fixture.port.windows.at(1);
        current.monitor = 2;
        current.scale = 1.5;
        current.body = {.x = 900, .y = 100, .w = 100, .h = 80};
        current.capture = {.x = 895, .y = 95, .w = 110, .h = 90};
        current.goal_body = current.body;
        current.screen = fixture.port.monitors.at(2).screen;
        current.work_area = fixture.port.monitors.at(2).work_area;
        // The old monitor can still have a real pass queued while ownership has
        // changed, before the first destination frame. Never paint its stale pose.
        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 73};
        CHECK(!fixture.module.draw(handle,
            {.canvas = &canvas,
                .image = &image,
                .source = {95, 95, 110, 90},
                .real_pass = true,
                .monitor = 1}));
        CHECK(canvas.draws.empty());
        fixture.frame(2);
        CHECK(fixture.module.active(handle));
        CHECK(fixture.handle() == handle);
        CHECK(fixture.state(handle) == state);
        CHECK(state->seed == seed);
        CHECK(fixture.probe().starts == starts);
        CHECK(state->output_rebinds == 1);
        CHECK(state->output_monitor == 2);
        CHECK(state->output_scale == 1.5);
        CHECK(fixture.probe().observed.size() == previousSteps + 1);
        CHECK(fixture.probe().observed.back().monitor == 2);
        CHECK(fixture.probe().observed.back().scale == 1.5);
        CHECK(std::ranges::find(fixture.port.scheduled, 1) != fixture.port.scheduled.end());
        CHECK(std::ranges::find(fixture.port.scheduled, 2) != fixture.port.scheduled.end());
        CHECK(std::ranges::any_of(fixture.port.damage_log, [&](const Box &box) {
            return box.x == old_footprint.x && box.y == old_footprint.y &&
                   box.w == old_footprint.w && box.h == old_footprint.h;
        }));
        CHECK(std::ranges::any_of(fixture.port.damage_log, [](const Box &box) {
            return box.x == 905 && box.y == 107 && box.w == 40 && box.h == 30;
        }));
    }
    void swarm_lifecycle_rebinds_scale_only_and_rejects_protected_source() {
        {
            SwarmLifecycleFixture fixture;
            fixture.window();
            fixture.frame(1);
            const auto handle = fixture.handle();
            const auto *const state = fixture.state(handle);
            const auto seed = state->seed;
            fixture.port.monitors.at(1).scale = 2;
            fixture.port.windows.at(1).scale = 2;
            fixture.frame(1);
            CHECK(fixture.module.active(handle));
            CHECK(fixture.handle() == handle);
            CHECK(fixture.state(handle) == state);
            CHECK(state->seed == seed);
            CHECK(state->output_rebinds == 1);
            CHECK(state->output_scale == 2);
        }
        {
            SwarmLifecycleFixture fixture;
            fixture.window();
            fixture.frame(1);
            const auto handle = fixture.handle();
            auto &current = fixture.port.windows.at(1);
            current.monitor = 2;
            current.scale = 1.5;
            current.body = {.x = 900, .y = 100, .w = 100, .h = 80};
            current.capture = {.x = 895, .y = 95, .w = 110, .h = 90};
            current.goal_body = current.body;
            current.screen = fixture.port.monitors.at(2).screen;
            current.work_area = fixture.port.monitors.at(2).work_area;
            current.no_screen_share = true;
            fixture.frame(2);
            CHECK(!fixture.module.active(handle));
            CHECK(fixture.port.detached.size() == 1);
        }
        {
            SwarmLifecycleFixture fixture;
            fixture.window();
            fixture.frame(1);
            const auto handle = fixture.handle();
            fixture.port.monitors.erase(1);
            fixture.module.monitor_removed(1);
            CHECK(!fixture.module.active(handle));
            CHECK(fixture.port.detached.size() == 1);
        }
    }
    struct LifecyclePort : FakeWindowPort {
        bool allow_drawn_worker_close = false;
        OwnerPrivacy privacy{OwnerPrivacyState::Live, false, 0};
        std::vector<Handle> continuation_revocations;
        OwnerPrivacy owner_privacy(WindowId) const noexcept {
            return privacy;
        }
        void revoke_continuation(Handle handle) {
            continuation_revocations.push_back(handle);
        }
        bool supports_drawn_worker_close() const noexcept {
            return allow_drawn_worker_close;
        }
        std::vector<Box> warped_bodies;
        std::vector<int> ordered_events;
        std::function<void(WindowRef)> after_warp;

        void warp_body(WindowRef window, const Box &box, BodyWarpGuard continuing) {
            ordered_events.push_back(2);
            warped_bodies.push_back(box);
            FakeWindowPort::warp_body(window, box, continuing);
            if (after_warp) after_warp(window);
        }
        std::function<void()> during_damage;
        void damage(const Box &box) {
            FakeWindowPort::damage(box);
            if (during_damage) during_damage();
        }
        void settle_open_alpha(WindowRef window) {
            ordered_events.push_back(4);
            FakeWindowPort::settle_open_alpha(window);
            if (after_settle) after_settle(window);
        }
        std::function<void(WindowRef)> after_settle;
        void ensure_transformer(WindowRef window, Handle handle) {
            ordered_events.push_back(5);
            FakeWindowPort::ensure_transformer(window, handle);
        }
    };
    using LifecycleNative = TestStyle<config::Style::Liquid>;
    using LifecycleModule =
        WindowAnimationBinding<LifecyclePort, StyleList<LifecycleStyle, LifecycleNative>>;

    // Hides the source-aware authorize_projected_mapped overloads inherited
    // from LifecycleStyle, leaving only the bare (state, resources) form.
    struct BareAuthorizationStyle : LifecycleStyle {
        using Base = LifecycleStyle;
        struct Resources : Base::Resources {};
        static constexpr auto KIND = config::Style::Cloth;
        static bool authorize_projected_mapped(State &state, Resources &resources) {
            return Base::authorize_projected_mapped(state, resources);
        }
    };
    using BareAuthorizationModule =
        WindowAnimationBinding<LifecyclePort, StyleList<BareAuthorizationStyle, LifecycleNative>>;
    struct BareAuthorizationFixture {
        LifecyclePort port;
        BareAuthorizationModule::Resources resources;
        BareAuthorizationModule module{port, resources};
        Policy policy{.style = BareAuthorizationStyle::KIND,
            .open_style = BareAuthorizationStyle::KIND,
            .move_style = BareAuthorizationStyle::KIND,
            .resize_style = BareAuthorizationStyle::KIND,
            .enabled = true,
            .opening = true,
            .movement = true,
            .workspace_movement = true};
        FrameId frame_a = 0, frame_b = 0;
        BareAuthorizationFixture() {
            port.monitors.emplace(1,
                ScreenFacts{.monitor = 1,
                    .screen = {.x = 0, .y = 0, .w = 800, .h = 600},
                    .work_area = {.x = 0, .y = 0, .w = 800, .h = 600}});
            port.monitors.emplace(2,
                ScreenFacts{.monitor = 2,
                    .screen = {.x = 800, .y = 0, .w = 800, .h = 600},
                    .work_area = {.x = 800, .y = 0, .w = 800, .h = 600}});
            port.overlapping = {1, 2};
            module.configure(policy);
            module.update_settings<BareAuthorizationStyle>({1});
        }
        ~BareAuthorizationFixture() {
            module.end_all();
        }
        BareAuthorizationFixture(const BareAuthorizationFixture &) = delete;
        BareAuthorizationFixture &operator=(const BareAuthorizationFixture &) = delete;
        LifecycleProbe &probe() {
            return resources.get<BareAuthorizationStyle>().lifecycle;
        }
        Log &log() {
            return resources.get<BareAuthorizationStyle>().log;
        }
        void window(WindowId window_id = 1, MonitorId monitor = 1, bool opening = true) {
            const auto &facts = port.monitors.at(monitor);
            const double left = monitor == 1 ? 100 : 900;
            Observation observation{.window = window_id,
                .monitor = monitor,
                .workspace = 1,
                .body = {.x = left, .y = 100, .w = 100, .h = 80},
                .capture = {.x = left - 5, .y = 95, .w = 110, .h = 90},
                .goal_body = {.x = left, .y = 100, .w = 100, .h = 80},
                .screen = facts.screen,
                .work_area = facts.work_area,
                .mapped = true,
                .animating_in = opening};
            port.windows.emplace(window_id, observation);
            module.track(window_id);
        }
        void frame(MonitorId monitor = 1, double elapsed = 0.016) {
            auto &number = monitor == 1 ? frame_a : frame_b;
            module.frame({.monitor = monitor, .frame = ++number, .now = port.advance(elapsed)});
        }
        Handle handle(WindowId window_id = 1) {
            return port.transformers.at(window_id);
        }
    };

    struct LifecycleFixture {
        LifecyclePort port;
        LifecycleModule::Resources resources;
        LifecycleModule module{port, resources};
        Policy policy{.style = LifecycleStyle::KIND,
            .open_style = LifecycleStyle::KIND,
            .move_style = LifecycleStyle::KIND,
            .resize_style = LifecycleStyle::KIND,
            .enabled = true,
            .opening = true,
            .movement = true,
            .workspace_movement = true};
        FrameId frame_a = 0, frame_b = 0;

        LifecycleFixture() {
            port.monitors.emplace(1,
                ScreenFacts{.monitor = 1,
                    .screen = {.x = 0, .y = 0, .w = 800, .h = 600},
                    .work_area = {.x = 0, .y = 0, .w = 800, .h = 600}});
            port.monitors.emplace(2,
                ScreenFacts{.monitor = 2,
                    .screen = {.x = 800, .y = 0, .w = 800, .h = 600},
                    .work_area = {.x = 800, .y = 0, .w = 800, .h = 600}});
            port.overlapping = {1, 2};
            module.configure(policy);
            module.update_settings<LifecycleStyle>({1});
        }
        ~LifecycleFixture() {
            module.end_all();
        }
        LifecycleFixture(const LifecycleFixture &) = delete;
        LifecycleFixture &operator=(const LifecycleFixture &) = delete;
        LifecycleProbe &probe() {
            return resources.get<LifecycleStyle>().lifecycle;
        }
        void window(WindowId window_id = 1, MonitorId monitor = 1, bool opening = true) {
            const auto &facts = port.monitors.at(monitor);
            const double left = monitor == 1 ? 100 : 900;
            Observation observation{.window = window_id,
                .monitor = monitor,
                .workspace = 1,
                .body = {.x = left, .y = 100, .w = 100, .h = 80},
                .capture = {.x = left - 5, .y = 95, .w = 110, .h = 90},
                .goal_body = {.x = left, .y = 100, .w = 100, .h = 80},
                .screen = facts.screen,
                .work_area = facts.work_area,
                .mapped = true,
                .animating_in = opening};
            port.windows.emplace(window_id, observation);
            module.track(window_id);
        }
        void frame(MonitorId monitor = 1, double elapsed = 0.016) {
            auto &number = monitor == 1 ? frame_a : frame_b;
            module.frame({.monitor = monitor, .frame = ++number, .now = port.advance(elapsed)});
        }
        Handle handle(WindowId window_id = 1) {
            return port.transformers.at(window_id);
        }
        State *state(Handle handle) {
            return &resources.get<LifecycleStyle>()
                        .animations.get({.index = handle.index, .generation = handle.generation})
                        ->state;
        }
        Log &log() {
            return resources.get<LifecycleStyle>().log;
        }
    };

    void lifecycle_close_clock_interrupts_on_stalls_and_long_gap() {
        for (const bool longGap : {false, true}) {
            LifecycleFixture fixture;
            fixture.policy.closing = true;
            fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.window(1, 1, false);
            fixture.module.close(1, fixture.port.now);
            const auto handle = fixture.module.pending_for(1);
            CHECK(handle);
            if (!handle) continue;
            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 987,
                .monitor = 1,
                .workspace = 1,
                .native_box = {.x = 95, .y = 95, .w = 110, .h = 90},
                .image_size = {.x = 800, .y = 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            fixture.module.bind_fadeout(1, fade, {.id = 87});
            const auto view = fixture.module.dying_view_for(fade.fadeout);
            CHECK(view && view->staged);
            if (!view || !view->staged) continue;
            CHECK(fixture.module.confirm_lifecycle_close_presented(
                *handle, fade.fadeout, view->staged->revision, fixture.port.now));
            fixture.frame();
            CHECK(fixture.module.active(*handle));
            if (longGap) {
                fixture.frame(1, STALL_WINDOW_SECONDS + 0.01);
            } else {
                fixture.frame(1, STALL_SECONDS + 0.01);
                fixture.frame(1, STALL_SECONDS + 0.01);
                CHECK(fixture.module.active(*handle));
                fixture.frame(1, STALL_SECONDS + 0.01);
            }
            CHECK(!fixture.module.active(*handle));
            CHECK(fixture.log().last_end == End::Interrupted);
            CHECK(!fixture.module.suppresses(fade.fadeout));
        }
    }

    void lifecycle_close_terminal_empty_pose_completes_after_commit() {
        const auto confirmStaged = [](LifecycleFixture &fixture, std::uint64_t fadeout) {
            const auto view = fixture.module.dying_view_for(fadeout);
            CHECK(view && view->staged);
            if (!view || !view->staged) return;
            CHECK(fixture.module.confirm_lifecycle_close_presented(
                view->handle, fadeout, view->staged->revision, fixture.port.now));
        };
        const auto beginClose =
            [&](LifecycleFixture &fixture, std::uint64_t fadeout, const Box &initial_bounds) {
                fixture.policy.closing = true;
                fixture.policy.close_available = true;
                fixture.module.configure(fixture.policy);
                fixture.window(1, 1, false);
                fixture.module.close(1, fixture.port.now);
                const auto handle = fixture.module.pending_for(1);
                CHECK(handle);
                fixture.log().initial_close = {.running = true, .bounds = initial_bounds};
                FadeoutFacts fade{.now = fixture.port.now,
                    .fadeout = fadeout,
                    .monitor = 1,
                    .workspace = 1,
                    .native_box = {.x = 95, .y = 95, .w = 110, .h = 90},
                    .image_size = {.x = 800, .y = 600},
                    .scale = 1,
                    .alpha = 1,
                    .alive = true,
                    .image_available = true};
                fixture.port.fadeouts.emplace(fade.fadeout, fade);
                fixture.module.bind_fadeout(1, fade, {.id = 87});
                const auto view = fixture.module.dying_view_for(fadeout);
                if (view && view->staged) {
                    CHECK(fixture.module.confirm_lifecycle_close_presented(
                        view->handle, fadeout, view->staged->revision, fixture.port.now));
                }
                return handle;
            };
        {
            // After a presented commit, a subpixel strip and then a fully
            // empty near-outside pose are a disappearing close: advance must
            // reach completion and the normal live-facts tombstone, which
            // native_finished then releases.
            LifecycleFixture fixture;
            const auto handle = beginClose(fixture, 841, {.x = 10, .y = 12, .w = 40, .h = 30});
            CHECK(handle && fixture.module.active(*handle));
            if (!handle) return;
            fixture.probe().advance_bounds = {.x = 10, .y = -124.6, .w = 40, .h = 30};
            fixture.frame();
            CHECK(fixture.module.active(*handle));
            confirmStaged(fixture, 841);
            fixture.probe().advance_bounds = {.x = 10, .y = -125.5, .w = 40, .h = 30};
            fixture.frame();
            CHECK(fixture.module.active(*handle));
            CHECK(fixture.module.suppresses(841) && fixture.port.suppressed.contains(841));
            confirmStaged(fixture, 841);
            fixture.probe().running = false;
            fixture.frame();
            CHECK(!fixture.module.active(*handle));
            CHECK(fixture.log().last_end == End::Completed);
            CHECK(fixture.module.suppresses(841) && fixture.port.suppressed.contains(841));
            fixture.module.native_finished(841);
            CHECK(!fixture.module.suppresses(841) && !fixture.port.suppressed.contains(841));
        }
        {
            // Born-empty: no commit ever presented, so an empty first pose
            // still interrupts to the native fade.
            LifecycleFixture fixture;
            const auto handle =
                beginClose(fixture, 842, {.x = -1000, .y = -1000, .w = 40, .h = 30});
            CHECK(handle && !fixture.module.active(*handle));
            CHECK(fixture.log().last_end == End::Interrupted);
            CHECK(!fixture.module.suppresses(842));
        }
        {
            // A finite pose wholly beyond the capture after a presented
            // commit completes unchanged: presented-empty confirmation and
            // the terminal frame end it Completed, then native_finished
            // releases the tombstone.
            LifecycleFixture fixture;
            const auto handle = beginClose(fixture, 844, {.x = 10, .y = 12, .w = 40, .h = 30});
            CHECK(handle && fixture.module.active(*handle));
            if (!handle) return;
            fixture.probe().advance_bounds = {.x = 10000, .y = 12, .w = 40, .h = 30};
            fixture.frame();
            CHECK(fixture.module.active(*handle));
            CHECK(fixture.module.suppresses(844) && fixture.port.suppressed.contains(844));
            confirmStaged(fixture, 844);
            fixture.probe().running = false;
            fixture.frame();
            CHECK(!fixture.module.active(*handle));
            CHECK(fixture.log().last_end == End::Completed);
            CHECK(fixture.module.suppresses(844) && fixture.port.suppressed.contains(844));
            fixture.module.native_finished(844);
            CHECK(!fixture.module.suppresses(844) && !fixture.port.suppressed.contains(844));
        }
        for (const auto bad : {Box{.x = 1e300, .y = 12, .w = 40, .h = 30}}) {
            // Raster-unsafe mid-close geometry still interrupts even after a
            // commit.
            LifecycleFixture fixture;
            const auto handle = beginClose(fixture, 843, {.x = 10, .y = 12, .w = 40, .h = 30});
            CHECK(handle && fixture.module.active(*handle));
            if (!handle) continue;
            fixture.probe().advance_bounds = bad;
            fixture.frame();
            CHECK(!fixture.module.active(*handle));
            CHECK(fixture.log().last_end == End::Interrupted);
            CHECK(!fixture.module.suppresses(843));
        }
    }

    bool damaged(const LifecycleFixture &fixture, const Box &box) {
        return std::ranges::any_of(fixture.port.damage_log,
            [&box](const Box &damage) { return detail::same_box(damage, box); });
    }

    Box predicted_capture(const Observation &observation, const Box &drive) {
        return {.x = observation.capture.x + drive.x - observation.body.x,
            .y = observation.capture.y + drive.y - observation.body.y,
            .w = observation.capture.w + drive.w - observation.body.w,
            .h = observation.capture.h + drive.h - observation.body.h};
    }

    void opening_override_pins_settings_and_yields_to_native_movement() {
        Fixture f;
        f.policy.open_style = Effect::KIND;
        f.policy.during_workspace_switch = true;
        f.module.configure(f.policy);
        f.window(1);
        f.frame(1);
        const auto handle = f.handle();
        CHECK(handle.style == Effect::KIND);
        CHECK(f.log().opens == 0 && f.resources.get<Effect>().log.opens == 1);

        f.module.reload();
        f.module.update_settings<Effect>({3});
        f.module.configure(f.policy);
        CHECK(f.handle() == handle && f.module.active(handle));
        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 19};
        CHECK(f.module.draw(handle, {.canvas = &canvas, .image = &image, .real_pass = true}));
        CHECK(f.resources.get<Effect>().log.drawn_speed == 2);
        CHECK(f.resources.get<Effect>().log.real_draws == 1);
        canvas.destination_live = true;
        CHECK(f.module.draw(handle, {.canvas = &canvas, .image = &image, .real_pass = true}));
        CHECK(f.resources.get<Effect>().log.real_draws == 1);
        canvas.destination_live = false;
        CHECK(f.module.draw(
            handle, {.canvas = &canvas, .image = &image, .real_pass = true, .monitor = 2}));
        CHECK(f.resources.get<Effect>().log.real_draws == 1);

        // The host's own opening geometry is not a separate layout event.
        auto &window = f.port.windows.at(1);
        window.layout_animated = true;
        window.body.w -= 5;
        window.capture.w -= 5;
        f.frame(1);
        CHECK(f.handle() == handle && f.module.active(handle));
        CHECK(f.log().steps.empty());

        // A one-sample resize with translation during the long opening must
        // reach the selected movement style immediately, not be swallowed by
        // its previous owner.
        window.goal_body.w += 20;
        const double previousWidth = window.body.w;
        window.body.x -= 5;
        window.body.w += 10;
        window.capture.x -= 5;
        window.capture.w += 10;
        f.frame(1);
        CHECK(!f.module.active(handle));
        CHECK(f.handle().style == Style::KIND && f.log().opens == 0);
        CHECK(f.log().steps.size() == 1 && f.log().steps.back().motion &&
              f.log().steps.back().motion->resized &&
              f.log().steps.back().motion->from_body.w == previousWidth &&
              f.log().steps.back().motion->body.w == previousWidth + 10);
        CHECK(f.resources.get<Effect>().log.last_end == End::Interrupted);
        f.module.close(1, f.port.now);
        CHECK(f.module.pending_for(1) && f.module.pending_for(1)->style == Style::KIND);
    }

    void opening_override_yields_to_a_single_drag_sample() {
        Fixture f;
        f.policy.open_style = Effect::KIND;
        f.module.configure(f.policy);
        f.window(1);
        f.frame(1);
        const auto effect = f.handle();
        auto &window = f.port.windows.at(1);
        window.held = true;
        window.body.x += 10;
        window.capture.x += 10;
        f.frame(1);
        CHECK(!f.module.active(effect) && f.handle().style == Style::KIND);
        CHECK(f.log().steps.size() == 1 && f.log().steps.back().held &&
              f.log().steps.back().motion && f.log().steps.back().motion->translated);
        window.held = false;
        f.frame(1);
        CHECK(f.resources.get<Effect>().log.opens == 1);
    }

    void failed_explicit_open_keeps_native_opening_motion() {
        for (const bool blurred : {false, true}) {
            Fixture f;
            f.policy.open_style = Effect::KIND;
            f.module.configure(f.policy);
            auto &effect = f.resources.get<Effect>().log;
            effect.accept_open = false;
            f.window(1);
            if (blurred) f.port.blurred_windows.insert(1);
            auto &window = f.port.windows.at(1);
            window.layout_animated = true;
            f.frame(1);
            CHECK(!f.port.transformers.contains(1));
            CHECK(effect.opens == (blurred ? 0 : 1));

            window.body.x += 10;
            window.capture.x += 10;
            f.frame(1);
            CHECK(!f.port.transformers.contains(1));
            CHECK(f.log().opens == 0 && f.log().steps.empty());
            CHECK(effect.opens == (blurred ? 0 : 1));

            // Independent movement after the native opening still uses the base style.
            window.animating_in = false;
            window.layout_animated = false;
            f.frame(1);
            window.body.x += 10;
            window.capture.x += 10;
            f.frame(1);
            CHECK(f.handle().style == Style::KIND);
        }
    }

    void floating_window_begins_open_animation() {
        for (const bool animatingIn : {false, true}) {
            Fixture f;
            f.policy.open_style = Effect::KIND;
            f.module.configure(f.policy);
            f.window(1, 1, animatingIn);
            f.port.windows.at(1).floating = true;
            f.port.blurred_windows.insert(1);
            f.resources.get<Effect>().log.blur_safe = true;
            f.frame(1);
            CHECK(f.handle().style == Effect::KIND);
            CHECK(f.resources.get<Effect>().log.opens == 1);
            f.frame(1);
            CHECK(f.resources.get<Effect>().log.opens == 1);
        }
    }

    void explicit_motion_displaces_builtin_when_shader_cannot_admit() {
        for (const auto kind : {MotionKind::Move, MotionKind::Resize}) {
            Fixture f;
            if (kind == MotionKind::Move) {
                f.policy.move_style = Effect::KIND;
            } else {
                f.policy.resize_style = Effect::KIND;
            }
            f.module.configure(f.policy);
            f.window(1);
            f.frame(1);
            const auto builtin = f.handle();
            CHECK(builtin.style == Style::KIND);
            auto &window = f.port.windows.at(1);
            auto &effect = f.resources.get<Effect>().log;
            effect.accept_motion = false;
            window.animating_in = false;
            if (kind == MotionKind::Move) {
                window.held = true;
                window.body.x += 10;
                window.capture.x += 10;
            } else {
                window.resize_held = true;
                window.body.w += 10;
                window.capture.w += 10;
            }
            f.frame(1);
            CHECK(!f.module.active(builtin));
            CHECK(f.log().last_end == End::Interrupted);
            CHECK(!f.port.transformers.contains(1));
            CHECK(effect.motions_started.empty());
            f.frame(1);
            CHECK(!f.port.transformers.contains(1));
        }
    }

    void motion_overrides_preserve_samples_and_pin_the_active_generation() {
        Fixture f;
        f.policy.move_style = Effect::KIND;
        f.policy.resize_style = Effect::KIND;
        f.policy.opening = false;
        f.module.configure(f.policy);
        f.window(1, 1, false);
        auto &window = f.port.windows.at(1);
        window.workspace_offset = {20, 0};
        window.floating_offset = {0, 5};
        auto &effect = f.resources.get<Effect>().log;
        f.frame(1);
        CHECK(!f.port.transformers.contains(1));
        window.capture.x -= 2;
        f.frame(1);
        CHECK(!f.port.transformers.contains(1));  // Decoration-only change is neither event.

        window.held = true;
        window.body.x += 10;
        window.capture.x += 10;
        f.frame(1, .02);
        CHECK(f.port.transformers.contains(1));
        const auto move = f.handle();
        CHECK(move.style == Effect::KIND && effect.motions_started.back() == MotionKind::Move);
        auto sample = effect.steps.back().motion_geometry;
        CHECK(sample && sample->active && effect.steps.back().held);
        CHECK(sample->previous.x == 120 && sample->current.x == 130 && sample->current.y == 105);
        CHECK(std::abs(sample->sample_seconds - .02) < 1e-6);

        f.module.reload();
        f.module.update_settings<Effect>({3});
        f.module.configure(f.policy);
        f.frame(1);
        CHECK(f.handle() == move && effect.motions_started.size() == 1);
        CHECK(effect.steps.back().motion_geometry->active);  // A stationary grab is still active.
        window.held = false;
        f.frame(1);
        CHECK(f.handle() == move && !effect.steps.back().motion_geometry->active);
        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 96};
        CHECK(f.module.draw(move, {.canvas = &canvas, .image = &image, .real_pass = true}));
        CHECK(effect.drawn_speed == 2);
        window.held = true;
        f.frame(1);
        CHECK(f.handle() == move && effect.motions_started.size() == 1);
        CHECK(effect.steps.back().motion_geometry->active);
        window.held = false;

        // An edge resize includes translation. It must acquire the resize
        // program, keep this sample, and receive the newly prepared generation.
        window.body.x -= 6;
        window.body.w += 6;
        window.capture.x -= 6;
        window.capture.w += 6;
        f.frame(1);
        const auto resize = f.handle();
        CHECK(resize.style == Effect::KIND && resize != move && !f.module.active(move));
        CHECK(effect.motions_started.size() == 2 &&
              effect.motions_started.back() == MotionKind::Resize);
        sample = effect.steps.back().motion_geometry;
        CHECK(sample && sample->active && sample->previous.w == 100 && sample->current.w == 106);
        CHECK(sample->previous.x == 130 && sample->current.x == 124);
        CHECK(f.module.draw(resize, {.canvas = &canvas, .image = &image, .real_pass = true}));
        CHECK(effect.drawn_speed == 3);
        window.resize_held = true;
        f.frame(1);
        CHECK(f.handle() == resize && effect.steps.back().motion_geometry->active);
        f.policy.movement = false;
        f.module.configure(f.policy);
        CHECK(!f.port.transformers.contains(1) && !f.module.active(resize));
    }

    void motion_override_hands_off_open_and_falls_back_without_reading_private_pixels() {
        Fixture f;
        f.policy.open_style = Effect::KIND;
        f.policy.move_style = Effect::KIND;
        f.module.configure(f.policy);
        f.window(1);
        auto &window = f.port.windows.at(1);
        auto &effect = f.resources.get<Effect>().log;
        f.frame(1);
        const auto open = f.handle();
        window.layout_animated = true;
        window.body.x -= 5;
        window.capture.x -= 5;
        f.frame(1);
        CHECK(f.handle() == open && effect.motions_started.empty());
        window.held = true;
        f.frame(1);
        const auto move = f.handle();
        CHECK(move != open && !f.module.active(open) && effect.motions_started.size() == 1);

        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 97};
        window.no_screen_share = true;
        CHECK(!f.module.draw(move, {.canvas = &canvas, .image = &image, .real_pass = true}));
        CHECK(canvas.draws.empty());
        f.frame(1);
        CHECK(!f.port.transformers.contains(1));

        window.no_screen_share = false;
        window.animating_in = false;
        window.layout_animated = false;
        effect.accept_motion = false;
        window.body.x += 5;
        window.capture.x += 5;
        f.frame(1);
        CHECK(!f.port.transformers.contains(1) && f.log().steps.empty());

        // Missing resize override delegates to the existing built-in rules:
        // base movement requires translation.
        window.held = false;
        window.body.x -= 5;
        window.body.w += 5;
        window.capture.x -= 5;
        window.capture.w += 5;
        f.frame(1);
        CHECK(f.handle().style == Style::KIND);
    }

    void motion_override_respects_the_acquired_blur_capability() {
        Fixture f;
        f.policy.resize_style = Effect::KIND;
        f.module.configure(f.policy);
        f.window(1, 1, false);
        auto &window = f.port.windows.at(1);
        f.port.blurred_windows.insert(1);
        window.resize_held = true;
        f.frame(1);
        CHECK(!f.port.transformers.contains(1));
        auto &effect = f.resources.get<Effect>().log;
        CHECK(effect.motions_started.empty());

        effect.blur_safe = true;
        f.frame(1);
        const auto resize = f.handle();
        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 98};
        effect.blur_safe = false;
        f.module.reload();
        f.module.configure(f.policy);
        f.frame(1);
        CHECK(f.handle() == resize);
        CHECK(f.module.draw(resize, {.canvas = &canvas, .image = &image, .real_pass = true}));
    }

    void closing_override_replaces_mapped_state_and_restores_native_on_failure() {
        Fixture f;
        f.policy.close_style = Effect::KIND;
        f.module.configure(f.policy);
        f.window(1);
        f.frame(1);
        const auto opened = f.handle();
        CHECK(opened.style == Style::KIND);
        f.module.close(1, f.port.now);
        const auto pending = f.module.pending_for(1);
        CHECK(pending && pending->style == Effect::KIND && !f.module.active(opened));
        if (!pending) return;
        const auto facts = f.fade(51);
        f.module.bind_fadeout(1, facts, {51});
        CHECK(f.module.suppresses(51));
        f.module.reload();
        CHECK(f.module.suppresses(51));
        auto &effect_log = f.resources.get<Effect>().log;
        effect_log.draw_succeeds = false;
        CHECK(effect_log.steps.empty());
        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 51};
        canvas.pass_kind = PassKind::WorkspaceSource;
        CHECK(!f.module.draw(*pending, {.canvas = &canvas, .image = &image, .real_pass = true}));
        CHECK(f.module.suppresses(51));
        CHECK(effect_log.real_draws == 0 && effect_log.steps.empty());
        canvas.pass_kind = PassKind::Live;
        effect_log.draw_succeeds = true;
        CHECK(f.module.draw(*pending, {.canvas = &canvas, .image = &image, .real_pass = true}));
        CHECK(f.module.suppresses(51));
        effect_log.draw_succeeds = false;
        CHECK(!f.module.draw(*pending, {.canvas = &canvas, .image = &image, .real_pass = true}));
        CHECK(!f.module.suppresses(51) && !f.module.active(*pending));
    }

    void completed_override_close_stays_suppressed_across_reload() {
        for (const bool finishNatively : {false, true}) {
            Fixture f;
            f.policy.close_style = Effect::KIND;
            f.module.configure(f.policy);
            f.window(1, 1, false);
            f.module.close(1, f.port.now);
            const auto handle = f.module.pending_for(1);
            CHECK(handle.has_value());
            if (!handle) continue;
            f.module.bind_fadeout(1, f.fade(54), {54});
            f.module.confirm_public_close_presented(*handle, f.port.now, true);
            f.resources.get<Effect>().log.running = false;
            f.frame(1);
            CHECK(!f.module.active(*handle) && f.module.suppresses(54));
            f.module.reload();
            f.module.configure(f.policy);
            CHECK(f.module.suppresses(54) && f.port.suppressed.contains(54));
            if (finishNatively) {
                f.module.native_finished(54);
            } else {
                f.policy.closing = false;
                f.module.configure(f.policy);
            }
            CHECK(!f.module.suppresses(54) && !f.port.suppressed.contains(54));
        }
    }

    void external_effect_declines_unsupported_blur_before_ownership() {
        Fixture f;
        f.policy.open_style = Effect::KIND;
        f.policy.close_style = Effect::KIND;
        f.module.configure(f.policy);
        f.window(1);
        f.port.blurred_windows.insert(1);
        f.frame(1);
        CHECK(!f.port.transformers.contains(1));
        CHECK(f.resources.get<Effect>().log.opens == 0);

        f.window(2);
        f.frame(1);
        const auto handle = f.handle(2);
        f.port.blurred_windows.insert(2);
        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 55};
        CHECK(!f.module.draw(handle, {.canvas = &canvas, .image = &image, .real_pass = true}));
        CHECK(canvas.draws.empty());

        f.module.close(1, f.port.now);
        auto fade = f.fade(55);
        fade.blurred = true;
        f.module.bind_fadeout(1, fade, {55});
        CHECK(!f.module.suppresses(55));
        CHECK(f.log().closes == 0);
        CHECK(f.resources.get<Effect>().log.close_initializations == 0);
    }

    void shader_close_pre_blur_requires_the_pinned_capability() {
        Fixture f;
        f.policy.close_style = Effect::KIND;
        f.module.configure(f.policy);
        f.window(1, 1, false);
        f.module.close(1, f.port.now);
        auto fade = f.fade(56);
        fade.pre_blur = true;
        f.port.fadeouts.at(56) = fade;
        f.module.bind_fadeout(1, fade, {56});
        CHECK(!f.module.suppresses(56));

        auto &effect = f.resources.get<Effect>().log;
        effect.blur_safe = true;
        f.window(2, 1, false);
        f.module.close(2, f.port.now);
        fade = f.fade(57);
        fade.pre_blur = true;
        f.port.fadeouts.at(57) = fade;
        effect.blur_safe = false;
        f.module.reload();
        f.module.configure(f.policy);
        f.module.bind_fadeout(2, fade, {57});
        CHECK(f.module.suppresses(57));

        // Shader support for native preBlur does not authorize textureBlur.
        f.port.fadeouts.at(57).blurred = true;
        f.frame(1);
        CHECK(!f.module.suppresses(57));
    }

    void external_effect_checks_privacy_at_entry_bind_and_draw() {
        Fixture f;
        f.policy.open_style = Effect::KIND;
        f.policy.close_style = Effect::KIND;
        f.module.configure(f.policy);
        f.window(1);
        f.port.windows.at(1).no_screen_share = true;
        f.frame(1);
        CHECK(!f.port.transformers.contains(1));
        f.module.close(1, f.port.now);
        CHECK(!f.module.pending_for(1));

        f.window(2);
        f.frame(1);
        const auto opened = f.handle(2);
        f.port.windows.at(2).no_screen_share = true;
        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 52};
        CHECK(!f.module.draw(opened, {.canvas = &canvas, .image = &image, .real_pass = true}));
        CHECK(f.resources.get<Effect>().log.real_draws == 0);
        f.port.windows.at(2).no_screen_share = false;
        f.port.windows.at(2).window =
            3;  // reused identity must not expose the replacement's pixels
        CHECK(!f.module.draw(opened, {.canvas = &canvas, .image = &image, .real_pass = true}));
        f.port.windows.at(2).window = 2;
        f.module.close(2, f.port.now);
        CHECK(f.module.pending_for(2).has_value());
        f.port.windows.at(2).no_screen_share = true;
        f.module.bind_fadeout(2, f.fade(52), {52});
        CHECK(!f.module.suppresses(52));

        f.window(4);
        f.resources.get<Effect>().log.bind_succeeds = false;
        f.module.close(4, f.port.now);
        CHECK(f.module.pending_for(4).has_value());
        f.module.bind_fadeout(4, f.fade(53), {53});
        CHECK(!f.module.suppresses(53));
        CHECK(!f.module.pending_for(4));
    }

    void locked_close_replay_does_not_mutate_owned_shutdown() {
        Fixture f;
        f.policy.close_style = Effect::KIND;
        f.module.configure(f.policy);
        f.window(1, 1, false);
        f.module.close(1, f.port.now);
        const auto handle = f.module.pending_for(1);
        CHECK(handle.has_value());
        if (!handle) return;
        f.module.bind_fadeout(1, f.fade(56), {56});
        CHECK(f.module.suppresses(56));

        f.port.unlocked = false;
        FakeCanvas canvas;
        canvas.destination_live = true;
        const FakeCanvas::Image image{.id = 56};
        const Draw<FakeCanvas> draw{.canvas = &canvas, .image = &image, .real_pass = true};
        CHECK(!f.module.draw(*handle, draw));
        CHECK(f.module.suppresses(56) && f.module.active(*handle));
        CHECK(canvas.draws.empty());
        canvas.destination_live = false;
        CHECK(!f.module.draw(*handle, draw));
        CHECK(!f.module.suppresses(56) && !f.module.active(*handle));
        CHECK(canvas.draws.empty());
    }

    void seated_interval_uses_native_surfaces_before_slot_end() {
        Fixture f;
        f.window(1);
        f.frame(1);
        const auto handle = f.handle();
        FakeCanvas canvas;
        const FakeCanvas::Image image{7};
        const Draw<FakeCanvas> draw{.canvas = &canvas, .image = &image};
        CHECK(f.module.draw(handle, draw));
        f.log().native_presentation = true;
        f.frame(1);
        f.module.before_window(1, canvas);
        CHECK(!f.port.transformers.contains(1));
        CHECK(f.module.active(handle));
        CHECK(!f.module.draw(handle, draw));
        CHECK(canvas.draws.size() == 1);
        f.log().native_presentation = false;
        f.frame(1);
        CHECK(f.handle() == handle);
        CHECK(f.module.draw(handle, draw));
        f.log().running = false;
        f.frame(1);
        CHECK(!f.module.active(handle));
        CHECK(f.log().last_end == End::Completed);
    }

    void opening_movement_and_settlement() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        CHECK(fixture.log().opens == 1);
        CHECK(fixture.module.active(handleValue));
        fixture.frame(1);
        CHECK(fixture.log().opens == 1);
        fixture.log().drive = Box{.x = 130, .y = 110, .w = 80, .h = 60};
        fixture.frame(1);
        CHECK(fixture.port.windows.at(1).body.x == 130);
        fixture.log().drive.reset();
        fixture.frame(1);
        CHECK(!fixture.log().steps.back().motion.has_value());
        fixture.log().running = false;
        fixture.frame(1);
        CHECK(!fixture.module.active(handleValue));
        CHECK(fixture.log().ends == 1);
        CHECK(fixture.log().last_end == End::Completed);
        CHECK(fixture.port.windows.at(1).body.x == 100);
        CHECK(fixture.port.transformers.empty());
        fixture.port.windows.at(1).body.x += 10;
        fixture.port.windows.at(1).capture.x += 10;
        fixture.frame(1);
        CHECK(!fixture.module.active(handleValue));
    }

    void settled_opening_edge_survives_until_close() {
        Fixture fixture;
        fixture.log().reported_opening_edge = Edge::Left;
        fixture.window(1);
        fixture.frame(1);
        const auto original = fixture.handle();
        fixture.log().running = false;
        fixture.frame(1);
        CHECK(!fixture.module.active(original));
        CHECK(fixture.log().last_end == End::Completed);
        fixture.module.close(1, fixture.port.now);
        CHECK(fixture.module.pending_for(1).has_value());
        CHECK(fixture.log().closed_opening_edge == Edge::Left);
        CHECK(fixture.log().close_seed == 0);

        fixture.window(2, 1, false);
        fixture.module.close(2, fixture.port.now);
        CHECK(!fixture.log().closed_opening_edge.has_value());
    }

    void new_opening_attempt_clears_previous_edge() {
        for (const bool disableOpen : {false, true}) {
            Fixture fixture;
            fixture.log().reported_opening_edge = Edge::Right;
            fixture.window(1);
            fixture.frame(1);
            fixture.log().running = false;
            fixture.frame(1);
            fixture.port.windows.at(1).animating_in = false;
            fixture.frame(1);
            fixture.log().accept_open = false;
            if (disableOpen) {
                fixture.policy.opening = false;
                fixture.module.configure(fixture.policy);
            }
            fixture.port.windows.at(1).animating_in = true;
            fixture.frame(1);
            fixture.module.close(1, fixture.port.now);
            CHECK(fixture.module.pending_for(1).has_value());
            CHECK(!fixture.log().closed_opening_edge.has_value());
            CHECK(fixture.log().opens == (disableOpen ? 1 : 2));
        }
    }
    void disabled_open_and_move() {
        Fixture fixture;
        fixture.policy.opening = false;
        fixture.module.configure(fixture.policy);
        fixture.window(1);
        fixture.frame(1);
        CHECK(fixture.port.transformers.empty());
        CHECK(fixture.log().opens == 0);
        fixture.port.windows.at(1).body.x += 10;
        fixture.port.windows.at(1).capture.x += 10;
        fixture.frame(1);
        CHECK(fixture.module.active(fixture.handle()));
        CHECK(fixture.log().opens == 0);
    }
    void monitor_frames_and_reattach() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        auto const *state = fixture.state(handleValue);
        const auto count = fixture.log().steps.size();
        fixture.frame(2);
        CHECK(fixture.log().steps.size() == count);
        fixture.module.frame({.monitor = 1, .frame = fixture.frame_a, .now = fixture.port.now});
        CHECK(fixture.log().steps.size() == count);
        fixture.port.transformers.erase(1);
        CHECK(fixture.module.needs_frame(1));
        FakeCanvas canvas;
        fixture.module.before_window(1, canvas);
        CHECK(fixture.handle() == handleValue);
        CHECK(fixture.state(handleValue) == state);
        CHECK(fixture.port.scheduled.size() >= 2);
        fixture.port.windows.at(1).monitor = 2;
        fixture.frame(1);
        CHECK(fixture.log().steps.size() == count);
        fixture.frame(2);
        CHECK(fixture.log().steps.back().elapsed == 0);
        CHECK(fixture.state(handleValue) == state);
    }
    void close_continuity_and_association() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        auto const *state = fixture.state(handleValue);
        fixture.frame(1, 0.1);
        const double progressValue = state->progress;
        fixture.module.close(1, fixture.port.now);
        CHECK(fixture.module.pending_for(1) == handleValue);
        CHECK(fixture.log().closed_state == state);
        CHECK(fixture.log().close_progress == progressValue);
        CHECK(fixture.log().closes == 1);
        fixture.module.close(1, fixture.port.now);
        CHECK(fixture.log().closes == 1);
        fixture.module.unmap(1);
        fixture.module.destroyed(1);
        CHECK(fixture.module.active(handleValue));
        auto const fadeValue = fixture.fade(10);
        fixture.module.bind_fadeout(2, fadeValue, {.id = 10});
        CHECK(fixture.module.pending_for(1) == handleValue);
        fixture.module.bind_fadeout(1, fadeValue, {.id = 10});
        CHECK(fixture.module.active(handleValue));
        CHECK(fixture.module.suppresses(10));
        fixture.module.destroyed(1);
        fixture.frame(1);
        CHECK(fixture.module.active(handleValue));
        CHECK(fixture.state(handleValue) == state);
        fixture.log().running = false;
        fixture.frame(1);
        CHECK(!fixture.module.active(handleValue));
        CHECK(fixture.module.suppresses(10));
        fixture.module.native_finished(10);
        CHECK(!fixture.module.suppresses(10));
    }
    void close_timeout_invalid_and_fresh() {
        Fixture fixture;
        fixture.window(1, 1, false);
        fixture.frame(1);
        fixture.module.close(1, fixture.port.now);
        const auto pending = fixture.module.pending_for(1);
        CHECK(pending.has_value());
        if (!pending) {
            return;
        }
        const auto handleValue = *pending;
        CHECK(fixture.log().close_seed == 0);
        fixture.frame(1, 1.1);
        CHECK(!fixture.module.active(handleValue));
        CHECK(fixture.log().last_end == End::Interrupted);
        fixture.window(2);
        fixture.frame(1);
        const auto handleTwo = fixture.handle(2);
        fixture.module.close(2, fixture.port.now);
        auto fade = fixture.fade(11);
        fade.blurred = true;
        fixture.module.bind_fadeout(2, fade, {.id = 11});
        CHECK(!fixture.module.active(handleTwo));
        CHECK(!fixture.module.suppresses(11));
    }
    void invalidation_and_restore() {
        for (int mode = 0; mode < 3; ++mode) {
            Fixture fixture;
            fixture.window(1);
            fixture.frame(1);
            const auto handleValue = fixture.handle();
            fixture.log().drive = Box{.x = 120, .y = 100, .w = 100, .h = 80};
            fixture.frame(1);
            fixture.port.windows.at(1).goal_body = {.x = 200, .y = 100, .w = 100, .h = 80};
            fixture.frame(1);
            if (mode == 0) {
                fixture.port.windows.at(1).fullscreen = true;
                fixture.frame(1);
            }
            if (mode == 1) {
                fixture.module.unmap(1);
            }
            if (mode == 2) {
                fixture.module.destroyed(1);
            }
            CHECK(!fixture.module.active(handleValue));
            CHECK(fixture.log().ends == 1);
            CHECK(fixture.log().last_end == End::Interrupted);
            CHECK(fixture.port.windows.at(1).body.x == 200);
        }
    }

    void expired_windows_release_tracking_without_erasing_closes() {
        Fixture mapped;
        mapped.window(1);
        mapped.frame(1);
        const auto handleValue = mapped.handle();
        mapped.log().drive = Box{.x = 120, .y = 100, .w = 90, .h = 70};
        mapped.frame(1);
        mapped.port.windows.erase(1);
        mapped.frame(2);
        CHECK(!mapped.module.active(handleValue));
        CHECK(mapped.log().last_end == End::Interrupted);
        CHECK(mapped.port.visuals.empty());
        CHECK(std::ranges::find(mapped.port.forgotten, 1) != mapped.port.forgotten.end());

        Fixture pending;
        pending.window(1);
        pending.frame(1);
        const auto pendingHandle = pending.handle();
        pending.module.close(1, pending.port.now);
        pending.port.windows.erase(1);
        pending.frame(1);
        CHECK(pending.module.active(pendingHandle));
        CHECK(pending.module.pending_for(1) == pendingHandle);
        CHECK(pending.port.forgotten.empty());
        pending.frame(1, 1.1);
        CHECK(!pending.module.active(pendingHandle));
        CHECK(std::ranges::find(pending.port.forgotten, 1) != pending.port.forgotten.end());

        Fixture dying;
        dying.window(1);
        dying.frame(1);
        const auto dyingHandle = dying.handle();
        dying.module.close(1, dying.port.now);
        dying.module.bind_fadeout(1, dying.fade(88), {.id = 88});
        dying.port.windows.erase(1);
        dying.frame(1);
        CHECK(dying.module.active(dyingHandle));
        CHECK(dying.module.suppresses(88));
    }

    void monitorless_windows_rebaseline_without_losing_their_animation() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        fixture.port.unobservable.insert(1);
        fixture.frame(1, 3.0);
        CHECK(fixture.module.active(handleValue));
        CHECK(fixture.port.forgotten.empty());
        fixture.port.unobservable.erase(1);
        fixture.frame(1);
        CHECK(fixture.module.active(handleValue));
        CHECK(fixture.handle() == handleValue);
        CHECK(fixture.log().steps.back().elapsed == 0);
        CHECK(!fixture.log().steps.back().motion.has_value());

        Fixture driven;
        driven.window(1);
        driven.frame(1);
        driven.log().drive = Box{.x = 120, .y = 100, .w = 90, .h = 70};
        driven.frame(1);
        driven.port.unobservable.insert(1);
        driven.policy.enabled = false;
        driven.module.configure(driven.policy);
        CHECK(driven.port.windows.at(1).body.x == 100);
    }

    void hidden_windows_require_a_valid_workspace_tail() {
        Fixture hidden;
        hidden.window(1);
        hidden.port.windows.at(1).hidden = true;
        hidden.frame(1);
        CHECK(hidden.port.transformers.empty());
        CHECK(hidden.log().opens == 0);

        Fixture ordinary;
        ordinary.window(1);
        ordinary.frame(1);
        const auto handleValue = ordinary.handle();
        ordinary.port.windows.at(1).hidden = true;
        ordinary.frame(1);
        CHECK(!ordinary.module.active(handleValue));
        CHECK(ordinary.log().last_end == End::Interrupted);

        Fixture tail;
        tail.log().tail = true;
        tail.window(1);
        tail.frame(1);
        const auto tailHandle = tail.handle();
        tail.port.windows.at(1).hidden = true;
        tail.port.windows.at(1).workspace_visible = false;
        tail.frame(1);
        CHECK(tail.module.active(tailHandle));
        tail.port.windows.at(1).pinned = true;
        tail.frame(1);
        CHECK(!tail.module.active(tailHandle));
    }

    void runtime_seed_is_injected_without_changing_fresh_close_seed() {
        Fixture fixture{41};
        fixture.window(1);
        fixture.frame(1);
        CHECK(fixture.state(fixture.handle())->seed == 42);
        fixture.window(2, 1, false);
        fixture.module.close(2, fixture.port.now);
        CHECK(fixture.log().close_seed == 0);
    }
    void settings_style_reload_monitor() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        auto const *state = fixture.state(handleValue);
        fixture.module.update_settings<Style>({3});
        fixture.frame(1, 0.1);
        CHECK(fixture.handle() == handleValue);
        CHECK(fixture.state(handleValue) == state);
        CHECK(std::abs(state->progress - 0.3) < 1e-8);
        fixture.module.close(1, fixture.port.now);
        auto const fadeValue = fixture.fade(20);
        fixture.module.bind_fadeout(1, fadeValue, {.id = 20});
        fixture.window(2);
        fixture.frame(1);
        auto const mapped = fixture.handle(2);
        fixture.policy.style = Other::KIND;
        fixture.module.configure(fixture.policy);
        CHECK(fixture.module.active(handleValue));
        CHECK(!fixture.module.active(mapped));
        fixture.module.monitor_changed(2);
        CHECK(fixture.module.active(handleValue));
        fixture.module.monitor_changed(1);
        CHECK(!fixture.module.active(handleValue));
        fixture.window(3);
        fixture.frame(1);
        auto const newer = fixture.handle(3);
        fixture.module.reload();
        CHECK(!fixture.module.active(newer));
    }
    void stall_bounds() {
        {
            Fixture fixture;
            fixture.window(1);
            fixture.frame(1);
            const auto handleValue2 = fixture.handle();
            fixture.frame(1, 0.25);
            CHECK(!fixture.log().steps.back().stalled);
            fixture.frame(1, 0.251);
            CHECK(fixture.log().steps.back().stalled);
            fixture.frame(1, 0.1);
            fixture.frame(1, 0.251);
            CHECK(fixture.module.active(handleValue2));
            fixture.frame(1, 0.251);
            CHECK(!fixture.module.active(handleValue2));
            CHECK(fixture.log().last_end == End::Interrupted);
        }
        {
            Fixture fixture;
            fixture.window(1);
            fixture.frame(1);
            auto const handleValue2 = fixture.handle();
            fixture.frame(1, 2.0);
            CHECK(fixture.module.active(handleValue2));
        }
        {
            Fixture fixture;
            fixture.window(1);
            fixture.frame(1);
            auto const handleValue2 = fixture.handle();
            fixture.frame(1, 2.001);
            CHECK(!fixture.module.active(handleValue2));
        }
        {
            Fixture fixture;
            fixture.window(1);
            fixture.frame(1);
            auto const handleValue2 = fixture.handle();
            fixture.frame(1, 0.3);
            for (int i = 0; i < 10; ++i) {
                fixture.frame(1, 0.2);
            }
            fixture.frame(1, 0.3);
            fixture.frame(1, 0.3);
            CHECK(fixture.module.active(handleValue2));
        }
    }
    void effects_and_stale_draw() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        auto const old = fixture.handle();
        fixture.log().drive = Box{.x = 140, .y = 100, .w = 90, .h = 70};
        fixture.log().alpha = true;
        fixture.frame(1);
        CHECK(fixture.port.windows.at(1).body.x == 140);
        CHECK(!fixture.port.alpha_settled.empty());
        fixture.log().drive.reset();
        fixture.log().release = true;
        fixture.frame(1);
        CHECK(fixture.port.windows.at(1).body.x == 100);
        CHECK(fixture.module.active(old));
        fixture.log().release = false;
        fixture.log().snap = true;
        fixture.frame(1);
        CHECK(fixture.module.active(old));
        fixture.module.unmap(1);
        FakeCanvas canvas;
        FakeCanvas::Image const imageValue{.id = 17};
        Draw<FakeCanvas> const drawValue{.canvas = &canvas,
            .image = &imageValue,
            .source = {},
            .output = {},
            .canvas_box = {},
            .image_origin = {},
            .image_size = {}};
        CHECK(!fixture.module.draw(old, drawValue));
        CHECK(canvas.draws.empty());
        fixture.window(2);
        fixture.frame(1);
        auto const replacement = fixture.handle(2);
        CHECK(replacement != old);
        CHECK(!fixture.module.draw(old, drawValue));
        CHECK(fixture.module.draw(replacement, drawValue));
        CHECK(canvas.draws.size() == 1);
    }
    void close_modes_and_disable() {
        for (auto const mode : {CloseStart::Native, CloseStart::Declined}) {
            Fixture fixture;
            fixture.log().close_result = mode;
            fixture.window(1);
            fixture.frame(1);
            auto const handleValue2 = fixture.handle();
            fixture.module.close(1, fixture.port.now);
            if (mode == CloseStart::Declined) {
                CHECK(!fixture.module.active(handleValue2));
                CHECK(!fixture.module.pending_for(1));
            } else {
                auto const fadeValue2 = fixture.fade(40);
                fixture.module.bind_fadeout(1, fadeValue2, {.id = 40});
                CHECK(fixture.module.active(handleValue2));
                CHECK(!fixture.module.suppresses(40));
                fixture.module.native_finished(40);
                CHECK(!fixture.module.active(handleValue2));
                CHECK(fixture.log().last_end == End::Completed);
            }
        }
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        auto const handleValue2 = fixture.handle();
        fixture.module.close(1, fixture.port.now);
        auto const fadeValue2 = fixture.fade(41);
        fixture.module.bind_fadeout(1, fadeValue2, {.id = 41});
        fixture.window(2);
        fixture.frame(1);
        auto const mapped = fixture.handle(2);
        fixture.module.close(2, fixture.port.now);
        fixture.policy.closing = false;
        fixture.module.configure(fixture.policy);
        CHECK(!fixture.module.active(handleValue2));
        CHECK(!fixture.module.active(mapped));
        CHECK(!fixture.module.suppresses(41));
    }
    void close_mid_movement() {
        Fixture fixture;
        fixture.policy.opening = false;
        fixture.module.configure(fixture.policy);
        fixture.window(1);
        fixture.frame(1);
        fixture.port.windows.at(1).body.x += 15;
        fixture.port.windows.at(1).capture.x += 15;
        fixture.frame(1);
        auto const handleValue = fixture.handle();
        auto const *state = fixture.state(handleValue);
        fixture.frame(1, 0.1);
        auto const progressValue = state->progress;
        fixture.module.close(1, fixture.port.now);
        CHECK(fixture.module.pending_for(1) == handleValue);
        CHECK(fixture.log().closed_state == state);
        CHECK(fixture.log().close_progress == progressValue);
        CHECK(fixture.log().closes == 1);
    }
    void tail_and_backdrop() {
        Fixture fixture;
        fixture.log().tail = true;
        fixture.log().backdrop = true;
        fixture.window(1);
        fixture.frame(1);
        auto const handleValue = fixture.handle();
        FakeCanvas canvas;
        FakeCanvas::Image const first{.id = 1, .size = {.x = 220, .y = 180}};
        FakeCanvas::Image const matte{.id = 2};
        fixture.module.before_window(1, canvas);
        CHECK(fixture.port.backdrop_captures.size() == 1);
        Draw<FakeCanvas> const drawValue{.canvas = &canvas,
            .image = &first,
            .source = {},
            .output = {},
            .canvas_box = {},
            .image_origin = {.x = 7, .y = 8},
            .image_size = {},
            .real_pass = true,
            .frame = 1};
        CHECK(fixture.module.draw(handleValue, drawValue));
        Draw<FakeCanvas> const second{.canvas = &canvas,
            .image = &matte,
            .source = {},
            .output = {},
            .canvas_box = {},
            .image_origin = {},
            .image_size = {},
            .real_pass = true,
            .frame = 2};
        CHECK(fixture.module.draw(handleValue, second));
        auto retained = fixture.port.retained_mapped_image(handleValue);
        CHECK(retained.has_value());
        if (retained) {
            CHECK(retained->image->id == 1);
            CHECK(retained->image_origin.x == 7);
        }
        fixture.port.windows.at(1).workspace_visible = false;
        fixture.frame(1);
        auto const count = canvas.draws.size();
        fixture.module.after_windows(1, canvas);
        CHECK(canvas.draws.size() == count);
        CHECK(fixture.port.queued_tails.size() == 1);
        if (fixture.port.queued_tails.empty()) {
            return;
        }
        const auto queued = fixture.port.queued_tails.back();
        CHECK(queued.image.id == 1);
        CHECK(queued.draw.image_size.x == 220);
        CHECK(queued.draw.output.x == 95 && queued.draw.output.w == 100);
        Draw<FakeCanvas> const deferred{.canvas = &canvas,
            .image = &queued.image,
            .backdrop = nullptr,
            .source = queued.draw.source,
            .output = queued.draw.output,
            .canvas_box = queued.draw.canvas_box,
            .image_origin = queued.draw.image_origin,
            .image_size = queued.draw.image_size,
            .scale = queued.draw.scale,
            .alpha = queued.draw.alpha,
            .real_pass = true,
            .monitor = queued.draw.monitor,
            .window = 0,
            .frame = queued.draw.frame};
        CHECK(fixture.module.draw_tail(queued.handle, deferred, queued.draw.no_screen_share));
        CHECK(canvas.draws.back() == 1);
        fixture.port.windows.at(1).workspace_visible = true;
        fixture.log().tail = false;
        fixture.frame(1);
        CHECK(!fixture.port.retained_mapped_image(handleValue));
        fixture.log().tail = true;
        fixture.frame(1);
        CHECK(fixture.module.draw(handleValue, second));
        retained = fixture.port.retained_mapped_image(handleValue);
        CHECK(retained && retained->image->id == 2);
        fixture.module.end_all();
        CHECK(!fixture.port.retained_mapped_image(handleValue));
        CHECK(!fixture.module.draw_tail(queued.handle, deferred, queued.draw.no_screen_share));
    }
    void retained_tail_final_draw_privacy() {
        // All images are deterministic synthetic IDs. Queue locally, then change policy
        // without a model tick: the final pass must not trust the cached observation.
        for (int pass = 0; pass < 6; ++pass) {
            for (int change = 0; change < 10; ++change) {
                Fixture fixture;
                fixture.policy.during_workspace_switch = true;
                fixture.module.configure(fixture.policy);
                fixture.log().tail = true;
                fixture.window(1);
                fixture.frame(1);
                const auto handleValue = fixture.handle();
                FakeCanvas canvas;
                const FakeCanvas::Image imageValue{.id = 73};
                const Draw<FakeCanvas> initial{.canvas = &canvas,
                    .image = &imageValue,
                    .source = {},
                    .output = {},
                    .canvas_box = {},
                    .image_origin = {},
                    .image_size = {},
                    .real_pass = true};
                CHECK(fixture.module.draw(handleValue, initial));
                fixture.port.windows.at(1).workspace_visible = false;
                fixture.frame(1);
                fixture.module.after_windows(1, canvas);
                CHECK(fixture.port.queued_tails.size() == 1);
                if (fixture.port.queued_tails.empty()) {
                    continue;
                }
                const auto queued = fixture.port.queued_tails.back();
                if (pass == 1) {
                    canvas.pass_kind = PassKind::WorkspaceSource;
                }
                if (pass == 2) {
                    canvas.pass_kind = PassKind::Inert;
                }
                if (pass == 3) {
                    canvas.rendering_capture = true;
                }
                if (pass == 4) {
                    canvas.rendering_snapshot = true;
                }
                if (pass == 5) {
                    canvas.destination_live = true;
                }
                if (change == 1) {
                    fixture.port.windows.at(1).no_screen_share = true;
                }
                if (change == 2) {
                    fixture.port.windows.erase(1);
                }
                if (change == 3) {
                    fixture.port.unobservable.insert(1);
                }
                if (change == 4) {
                    fixture.port.windows.at(1).window = 999;
                }
                if (change == 5) {
                    fixture.port.windows.at(1).mapped = false;
                }
                if (change == 6) {
                    fixture.port.unlocked = false;
                }
                if (change == 7) {
                    fixture.port.session_available = false;
                }
                if (change == 8) {
                    fixture.policy.enabled = false;
                    fixture.module.configure(fixture.policy);
                }
                if (change == 9) {
                    fixture.policy.inert = true;
                    fixture.module.configure(fixture.policy);
                }
                const Draw<FakeCanvas> deferred{.canvas = &canvas,
                    .image = &queued.image,
                    .source = queued.draw.source,
                    .output = queued.draw.output,
                    .canvas_box = queued.draw.canvas_box,
                    .image_origin = queued.draw.image_origin,
                    .image_size = queued.draw.image_size,
                    .real_pass = true};
                const auto count = canvas.draws.size();
                const bool allowed = change == 0 || (change == 1 && pass == 0);
                CHECK(fixture.module.draw_tail(
                          handleValue, deferred, queued.draw.no_screen_share) == allowed);
                CHECK(canvas.draws.size() == count + (allowed ? 1U : 0U));
                // Queue-time denial is independent of final-pass denial, including local
                // source disappearance. A denied capture never destroys the local tail.
                fixture.port.queued_tails.clear();
                fixture.module.after_windows(1, canvas);
                CHECK(fixture.port.queued_tails.size() == (allowed ? 1U : 0U));
                if (change == 1 && pass != 0) {
                    canvas.pass_kind = PassKind::Live;
                    canvas.rendering_capture = false;
                    canvas.rendering_snapshot = false;
                    canvas.destination_live = false;
                    CHECK(fixture.module.draw_tail(
                        handleValue, deferred, queued.draw.no_screen_share));
                }
            }
        }
    }
    void retained_tail_pixel_provenance() {
        Fixture fixture;
        fixture.log().tail = true;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        fixture.port.windows.at(1).no_screen_share = true;
        FakeCanvas canvas;
        const FakeCanvas::Image privateValue{.id = 81}, publicValue{.id = 82};
        const Draw<FakeCanvas> initial{.canvas = &canvas,
            .image = &privateValue,
            .source = {},
            .output = {},
            .canvas_box = {},
            .image_origin = {},
            .image_size = {},
            .real_pass = true};
        CHECK(fixture.module.draw(handleValue, initial));
        fixture.port.windows.at(1).workspace_visible = false;
        fixture.frame(1);
        fixture.module.after_windows(1, canvas);
        CHECK(fixture.port.queued_tails.size() == 1);
        if (fixture.port.queued_tails.empty()) {
            return;
        }
        const auto queued = fixture.port.queued_tails.back();
        CHECK(queued.draw.no_screen_share);
        fixture.port.windows.at(1).no_screen_share = false;
        const Draw<FakeCanvas> deferred{.canvas = &canvas,
            .image = &queued.image,
            .source = {},
            .output = {},
            .canvas_box = {},
            .image_origin = {},
            .image_size = {},
            .real_pass = true};
        CHECK(fixture.module.draw_tail(handleValue, deferred, queued.draw.no_screen_share));
        canvas.pass_kind = PassKind::WorkspaceSource;
        CHECK(!fixture.module.draw_tail(handleValue, deferred, queued.draw.no_screen_share));
        fixture.port.queued_tails.clear();
        fixture.module.after_windows(1, canvas);
        CHECK(fixture.port.queued_tails.empty());
        // Replacing the retained cache with public pixels must not declassify a
        // previously queued private image from the same live animation handle.
        canvas.pass_kind = PassKind::Live;
        fixture.port.windows.at(1).workspace_visible = true;
        fixture.log().tail = false;
        fixture.frame(1);
        fixture.log().tail = true;
        fixture.frame(1);
        auto fresh = initial;
        fresh.image = &publicValue;
        CHECK(fixture.module.draw(handleValue, fresh));
        canvas.pass_kind = PassKind::WorkspaceSource;
        CHECK(!fixture.module.draw_tail(handleValue, deferred, queued.draw.no_screen_share));
        CHECK(fixture.module.draw_tail(handleValue, fresh, false));
        fixture.port.windows.at(1).workspace_visible = false;
        fixture.frame(1);
        fixture.module.after_windows(1, canvas);
        CHECK(fixture.port.queued_tails.size() == 1);
        CHECK(!fixture.port.queued_tails.empty() &&
              !fixture.port.queued_tails.back().draw.no_screen_share);
    }
    void retained_tail_retention_denial() {
        Fixture fixture;
        fixture.log().tail = true;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        FakeCanvas canvas;
        const FakeCanvas::Image imageValue{.id = 83};
        const Draw<FakeCanvas> drawValue{.canvas = &canvas,
            .image = &imageValue,
            .source = {},
            .output = {},
            .canvas_box = {},
            .image_origin = {},
            .image_size = {},
            .real_pass = true};
        fixture.port.unlocked = false;
        CHECK(fixture.module.draw(handleValue, drawValue));
        CHECK(!fixture.port.retained_mapped_image(handleValue));
        fixture.port.unlocked = true;
        fixture.port.session_available = false;
        CHECK(fixture.module.draw(handleValue, drawValue));
        CHECK(!fixture.port.retained_mapped_image(handleValue));
        fixture.port.session_available = true;
        canvas.rendering_capture = true;
        CHECK(fixture.module.draw(handleValue, drawValue));
        CHECK(!fixture.port.retained_mapped_image(handleValue));
        canvas.rendering_capture = false;
        canvas.rendering_snapshot = true;
        CHECK(fixture.module.draw(handleValue, drawValue));
        CHECK(!fixture.port.retained_mapped_image(handleValue));
        canvas.rendering_snapshot = false;
        CHECK(fixture.module.draw(handleValue, drawValue));
        CHECK(fixture.port.retained_mapped_image(handleValue).has_value());
        // The same framebuffer can be rendered again while private, then become
        // shareable. Its retained pixels stay private until the tail cache is released.
        fixture.port.windows.at(1).no_screen_share = true;
        CHECK(fixture.module.draw(handleValue, drawValue));
        fixture.port.windows.at(1).no_screen_share = false;
        canvas.pass_kind = PassKind::WorkspaceSource;
        CHECK(!fixture.module.draw_tail(handleValue, drawValue, false));
        canvas.pass_kind = PassKind::Live;
        CHECK(fixture.module.draw_tail(handleValue, drawValue, false));
    }
    void retained_tail_desktop_pixels_are_not_replayed() {
        Fixture fixture;
        fixture.log().tail = true;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        FakeCanvas canvas;
        const FakeCanvas::Image imageValue{.id = 84};
        const Draw<FakeCanvas> drawValue{.canvas = &canvas,
            .image = &imageValue,
            .source = {},
            .output = {},
            .canvas_box = {},
            .image_origin = {},
            .image_size = {},
            .real_pass = true,
            .includes_desktop_pixels = true};
        CHECK(!fixture.port.windows.at(1).no_screen_share);
        CHECK(fixture.module.draw(handleValue, drawValue));
        CHECK(fixture.port.retained_mapped_image(handleValue).has_value());
        fixture.port.windows.at(1).workspace_visible = false;
        fixture.frame(1);
        fixture.module.after_windows(1, canvas);
        CHECK(fixture.port.queued_tails.size() == 1);

        canvas.pass_kind = PassKind::Live;
        CHECK(fixture.module.draw_tail(handleValue, drawValue, false));
        canvas.pass_kind = PassKind::WorkspaceSource;
        CHECK(!fixture.module.draw_tail(handleValue, drawValue, false));
        canvas.pass_kind = PassKind::Live;
        canvas.rendering_capture = true;
        CHECK(!fixture.module.draw_tail(handleValue, drawValue, false));
        canvas.rendering_capture = false;
        canvas.rendering_snapshot = true;
        CHECK(!fixture.module.draw_tail(handleValue, drawValue, false));
    }
    void retained_tail_rechecks_final_submission() {
        for (int change = 0; change < 9; ++change) {
            Fixture fixture;
            fixture.policy.during_workspace_switch = true;
            fixture.module.configure(fixture.policy);
            fixture.log().tail = true;
            fixture.window(1);
            fixture.frame(1);
            const auto handleValue = fixture.handle();
            FakeCanvas canvas;
            const FakeCanvas::Image imageValue{.id = 90};
            const Draw<FakeCanvas> drawValue{.canvas = &canvas,
                .image = &imageValue,
                .source = {},
                .output = {},
                .canvas_box = {},
                .image_origin = {},
                .image_size = {},
                .real_pass = true};
            CHECK(fixture.module.draw(handleValue, drawValue));
            fixture.port.windows.at(1).workspace_visible = false;
            fixture.frame(1);
            // DestinationLive remains Live for state advancement, but its target
            // framebuffer is retained and must not receive protected window pixels.
            canvas.destination_live = true;
            fixture.module.after_windows(1, canvas);
            CHECK(fixture.port.queued_tails.size() == 1);
            if (fixture.port.queued_tails.empty()) {
                continue;
            }
            const auto queued = fixture.port.queued_tails.back();
            fixture.log().during_draw = [&] {
                if (change == 1) {
                    fixture.port.windows.at(1).no_screen_share = true;
                }
                if (change == 2) {
                    fixture.port.windows.erase(1);
                }
                if (change == 3) {
                    fixture.port.unobservable.insert(1);
                }
                if (change == 4) {
                    fixture.port.windows.at(1).window = 999;
                }
                if (change == 5) {
                    fixture.port.unlocked = false;
                }
                if (change == 6) {
                    fixture.policy.inert = true;
                    fixture.module.configure(fixture.policy);
                }
                if (change == 7) {
                    fixture.port.visual_cache(handleValue).image = FakeCanvas::Image{.id = 91};
                }
                if (change == 8) {
                    fixture.port.windows.at(1).mapped = false;
                }
            };
            const auto realDraws = fixture.log().real_draws;
            int submissions = 0;
            CHECK(fixture.module.display_tail(
                      handleValue, drawValue, queued.draw.no_screen_share, [&] {
                          ++submissions;
                      }) == (change == 0));
            CHECK(submissions == (change == 0 ? 1 : 0));
            CHECK(fixture.log().real_draws == realDraws + 1);
        }
    }
    void capacity_and_fadeout_validation() {
        Fixture fixture;
        for (WindowId window = 1; window <= 65; ++window) {
            fixture.window(window);
        }
        fixture.frame(1);
        auto const first = fixture.handle(1);
        auto const *first_state = fixture.state(first);
        CHECK(fixture.resources.get<Style>().animations.size() == 65);
        CHECK(fixture.state(first) == first_state);
        for (WindowId window = 1; window <= 16; ++window) {
            fixture.module.close(window, fixture.port.now);
            auto const fadeout = fixture.fade(100 + window);
            fixture.module.bind_fadeout(window, fadeout, {.id = static_cast<int>(window)});
            CHECK(fixture.module.suppresses(100 + window));
        }
        auto const overflow = fixture.handle(17);
        fixture.module.close(17, fixture.port.now);
        fixture.module.bind_fadeout(17, fixture.fade(117), {.id = 17});
        CHECK(!fixture.module.active(overflow));
        CHECK(!fixture.module.suppresses(117));
        auto const orphan = fixture.fade(300);
        fixture.module.bind_fadeout(999, orphan, {.id = 1});
        CHECK(!fixture.module.suppresses(300));
    }
    void pending_invalidation() {
        for (int mode = 0; mode < 6; ++mode) {
            Fixture fixture;
            fixture.window(1);
            fixture.frame(1);
            auto const handleValue = fixture.handle();
            fixture.module.close(1, fixture.port.now);
            auto fadeout = fixture.fade(200);
            if (mode == 0) {
                fixture.frame(1, 1.1);
            }
            if (mode == 1) {
                fixture.port.monitors.erase(1);
                fixture.module.monitor_changed(1);
            }
            if (mode == 2) {
                fixture.port.windows.at(1).scale = 2;
                fixture.module.monitor_changed(1);
            }
            if (mode == 3) {
                fadeout.monitor = 2;
            }
            if (mode == 4) {
                fadeout.image_available = false;
            }
            if (mode == 5) {
                fadeout.now = fixture.port.advance(1.1);
            }
            fixture.module.bind_fadeout(1, fadeout, {.id = 1});
            CHECK(!fixture.module.active(handleValue));
            CHECK(!fixture.module.suppresses(200));
            CHECK(fixture.port.visuals.empty());
        }
    }
    void screen_order_and_shutdown() {
        Fixture fixture;
        fixture.log().events.clear();
        fixture.log().screen_active = true;
        fixture.window(1);
        fixture.frame(1);
        CHECK(fixture.log().events.size() >= 2);
        CHECK(fixture.log().events[0] == 1);
        CHECK(fixture.log().events[1] == 2);
        FakeCanvas canvas;
        fixture.module.before_window(1, canvas);
        fixture.module.after_windows(1, canvas);
        CHECK(fixture.log().events[2] == 3);
        CHECK(fixture.log().events[3] == 4);
        auto const mapped = fixture.handle();
        fixture.window(2);
        fixture.frame(1);
        auto const dying = fixture.handle(2);
        fixture.module.close(2, fixture.port.now);
        fixture.module.bind_fadeout(2, fixture.fade(400), {.id = 2});
        fixture.log().events.clear();
        fixture.port.lifecycle_events = &fixture.log().events;
        fixture.module.detach_transformers();
        CHECK(fixture.port.transformers.empty());
        CHECK(fixture.module.active(mapped));
        CHECK(fixture.module.active(dying));
        fixture.module.end_all();
        CHECK(!fixture.module.active(mapped));
        CHECK(!fixture.module.active(dying));
        const auto firstEnd =
            std::find(fixture.log().events.begin(), fixture.log().events.end(), 7);
        const auto firstRelease =
            std::find(fixture.log().events.begin(), fixture.log().events.end(), 8);
        CHECK(!fixture.log().events.empty());
        CHECK(fixture.log().events.front() == 6);
        CHECK(firstEnd != fixture.log().events.end());
        CHECK(firstRelease != fixture.log().events.end());
        CHECK(firstEnd < firstRelease);
        CHECK(fixture.port.visuals.empty());
        CHECK(fixture.port.suppressed.empty());
        CHECK(!fixture.module.needs_frame(1));
        CHECK(fixture.log().events.back() == 5);
        fixture.module.end_all();
        CHECK(fixture.port.visuals.empty());
    }

    // A throwing port detach during end_all must not strand the remaining
    // records, styles, visuals, or screen state: every later cleanup step is
    // still attempted, and the first failure is reported only afterwards.
    void end_all_continues_past_port_detach_failure() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto first = fixture.handle(1);
        fixture.window(2);
        fixture.frame(1);
        const auto second = fixture.handle(2);
        CHECK(fixture.module.active(first));
        CHECK(fixture.module.active(second));
        bool thrown = false;
        fixture.port.during_detach = [&](auto) {
            if (!thrown) {
                thrown = true;
                throw std::runtime_error("detach fault");
            }
        };
        bool reported = false;
        try {
            fixture.module.end_all();
        } catch (const std::runtime_error &) {
            reported = true;
        }
        CHECK(reported);
        CHECK(fixture.log().ends == 2);
        CHECK(!fixture.module.active(first));
        CHECK(!fixture.module.active(second));
        CHECK(fixture.port.visuals.empty());
        CHECK(fixture.port.suppressed.empty());
        CHECK(!fixture.module.needs_frame(1));
        fixture.port.during_detach = nullptr;
        fixture.module.end_all();
        CHECK(fixture.port.visuals.empty());
    }

    // A throwing interrupt_continuation during finish_retirement must not
    // strand the remaining cleanup steps (damage, release_drive, end_style,
    // suppression, visual release, scanout recheck); the first failure is
    // reported only after all steps are attempted.
    void finish_retirement_continues_past_interrupt_continuation_failure() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle(1);
        CHECK(fixture.module.active(handleValue));
        bool thrown = false;
        fixture.port.during_interrupt_continuation = [&](auto) {
            if (!thrown) {
                thrown = true;
                throw std::runtime_error("interrupt fault");
            }
        };
        bool reported = false;
        try {
            fixture.module.end_all();
        } catch (const std::runtime_error &) {
            reported = true;
        }
        CHECK(reported);
        CHECK(fixture.log().ends == 1);
        CHECK(!fixture.module.active(handleValue));
        CHECK(fixture.port.visuals.empty());
        CHECK(fixture.port.suppressed.empty());
        CHECK(!fixture.module.needs_frame(1));
        fixture.port.during_interrupt_continuation = nullptr;
        fixture.module.end_all();
        CHECK(fixture.port.visuals.empty());
    }

    void screen_policy_requires_an_enabled_feature() {
        Fixture fixture;
        fixture.frame(1);
        CHECK(fixture.log().screen_enabled);
        fixture.log().screen_active = true;
        fixture.policy.style = Other::KIND;
        fixture.module.configure(fixture.policy);
        CHECK(fixture.log().screen_enabled);
        fixture.frame(1);
        CHECK(fixture.log().screen_enabled);
        fixture.policy.opening = false;
        fixture.policy.movement = false;
        fixture.policy.closing = false;
        fixture.module.configure(fixture.policy);
        CHECK(!fixture.log().screen_enabled);
        fixture.frame(1);
        CHECK(!fixture.log().screen_enabled);

        Fixture retained;
        retained.window(1);
        retained.frame(1);
        const auto handleValue = retained.handle();
        retained.module.close(1, retained.port.now);
        retained.module.bind_fadeout(1, retained.fade(99), {.id = 99});
        retained.policy.style = Other::KIND;
        retained.module.configure(retained.policy);
        CHECK(retained.module.active(handleValue));
        CHECK(retained.log().screen_enabled);
        retained.frame(1);
        CHECK(retained.log().screen_enabled);
    }

    void screen_damages_its_final_frame() {
        Fixture fixture;
        fixture.log().screen_active = true;
        fixture.frame(1);
        CHECK(!fixture.port.damage_log.empty());
        if (!fixture.port.damage_log.empty()) {
            const auto &first = fixture.port.damage_log.back();
            CHECK(first.x == 0 && first.y == 0 && first.w == 800 && first.h == 600);
        }
        fixture.port.damage_log.clear();
        fixture.log().stop_screen_on_tick = true;
        fixture.frame(1);
        CHECK(!fixture.module.needs_frame(1));
        CHECK(!fixture.port.damage_log.empty());
        if (!fixture.port.damage_log.empty()) {
            const auto &last = fixture.port.damage_log.back();
            CHECK(last.x == 0 && last.y == 0 && last.w == 800 && last.h == 600);
        }
    }

    void bubble_disable_repaints_each_active_output_before_global_clear() {
        BubbleScreenFixture f;
        CHECK(f.module.needs_frame(1) && f.module.needs_frame(2));
        const auto beforeClear = [&] { CHECK(f.module.needs_frame(1) && f.module.needs_frame(2)); };
        f.port.on_damage = beforeClear;
        f.port.on_schedule = beforeClear;
        f.port.on_scanout = [&] { CHECK(!f.module.needs_frame(1) && !f.module.needs_frame(2)); };

        f.policy.enabled = false;
        f.module.configure(f.policy);
        CHECK(!f.module.needs_frame(1) && !f.module.needs_frame(2));
        CHECK(f.port.damage_log.size() == 2);
        CHECK(f.port.scheduled.size() == 2);
        CHECK(f.port.scanout.size() == 2);
        for (const MonitorId monitor : {1, 2}) {
            const auto &box = f.port.monitors.at(monitor).screen;
            CHECK(std::ranges::count_if(f.port.damage_log, [&](const Box &damage) {
                return damage.x == box.x && damage.y == box.y && damage.w == box.w &&
                       damage.h == box.h;
            }) == 1);
            CHECK(std::ranges::count(f.port.scheduled, monitor) == 1);
            CHECK(std::ranges::count(f.port.scanout, monitor) == 1);
        }
    }

    void nested_configure_supersedes_bubble_disable() {
        BubbleScreenFixture f;
        bool superseded = false;
        f.port.on_damage = [&] {
            CHECK(!superseded);
            if (superseded) return;
            superseded = true;
            CHECK(f.module.needs_frame(1) && f.module.needs_frame(2));
            f.policy.during_workspace_switch = true;
            f.module.configure(f.policy);
            f.resources.get<BubbleScreenStyle>().active_outputs = {3};
        };

        auto disabled = f.policy;
        disabled.enabled = false;
        f.module.configure(disabled);
        CHECK(superseded);
        CHECK(f.module.needs_frame(3));
        CHECK(f.port.scheduled.empty() && f.port.scanout.empty());
        CHECK(f.resources.get<Other>().log.events.size() == 1);
        FakeCanvas canvas;
        canvas.destination_live = true;
        CHECK(f.module.allows_draw(canvas));
    }

    void nested_configure_during_scanout_reconciles_all_cleared_outputs() {
        BubbleScreenFixture f;
        bool superseded = false;
        f.port.on_scanout = [&] {
            if (superseded) return;
            superseded = true;
            f.policy.during_workspace_switch = true;
            f.module.configure(f.policy);
            f.resources.get<BubbleScreenStyle>().active_outputs = {3};
        };

        auto disabled = f.policy;
        disabled.enabled = false;
        f.module.configure(disabled);
        CHECK(superseded);
        CHECK(f.module.needs_frame(3));
        CHECK(f.port.scanout.size() == 2);
        CHECK(std::ranges::count(f.port.scanout, 1) == 1);
        CHECK(std::ranges::count(f.port.scanout, 2) == 1);
        CHECK(f.resources.get<Other>().log.events.size() == 1);
        FakeCanvas canvas;
        canvas.destination_live = true;
        CHECK(f.module.allows_draw(canvas));
    }

    void bubble_reload_then_disable_rechecks_every_cleared_output() {
        BubbleScreenFixture f;
        // Neither output is assumed to be in the host's scanout-inhibited list.
        f.port.on_damage = [&] { CHECK(f.module.needs_frame(1) && f.module.needs_frame(2)); };
        f.port.on_schedule = f.port.on_damage;
        f.port.on_scanout = [&] { CHECK(!f.module.needs_frame(1) && !f.module.needs_frame(2)); };
        f.module.reload();
        f.policy.enabled = false;
        f.module.configure(f.policy);
        CHECK(!f.module.needs_frame(1) && !f.module.needs_frame(2));
        CHECK(f.port.damage_log.size() == 2);
        CHECK(f.port.scheduled.size() == 2);
        CHECK(f.port.scanout.size() == 2);
        for (const MonitorId monitor : {1, 2}) {
            CHECK(std::ranges::count(f.port.scheduled, monitor) == 1);
            CHECK(std::ranges::count(f.port.scanout, monitor) == 1);
        }
    }

    void nested_configure_during_style_switch_finishes_mapped_cleanup() {
        BubbleScreenFixture f;
        f.resources.get<BubbleScreenStyle>().active_outputs.clear();
        for (const WindowId id : {1, 2}) {
            Observation observation{.window = id,
                .monitor = 1,
                .workspace = 1,
                .body = {100, 100, 100, 80},
                .capture = {95, 95, 110, 90},
                .goal_body = {100, 100, 100, 80},
                .screen = {0, 0, 800, 600},
                .work_area = {0, 0, 800, 600},
                .mapped = true,
                .animating_in = true};
            f.port.windows.emplace(id, observation);
            f.module.track(id);
        }
        f.module.frame({.monitor = 1, .frame = 2, .now = f.port.advance(.016)});
        CHECK(f.port.transformers.size() == 2);
        auto switched = f.policy;
        switched.style = Other::KIND;
        bool nested = false;
        f.port.on_scanout = [&] {
            if (!nested) {
                nested = true;
                f.module.configure(switched);
            }
        };
        f.module.configure(switched);
        CHECK(nested);
        CHECK(f.port.transformers.empty());
        CHECK(f.resources.get<BubbleScreenStyle>().log.ends == 2);
        f.port.on_scanout = {};
        f.module.end_all();
    }

    void nested_configure_removing_dying_entry_preserves_mapped_cleanup() {
        BubbleScreenFixture f;
        f.resources.get<BubbleScreenStyle>().active_outputs.clear();
        f.policy.closing = true;
        f.policy.close_available = true;
        f.module.configure(f.policy);
        const auto addWindow = [&](WindowId id) {
            Observation observation{.window = id,
                .monitor = 1,
                .workspace = 1,
                .body = {100, 100, 100, 80},
                .capture = {95, 95, 110, 90},
                .goal_body = {100, 100, 100, 80},
                .screen = {0, 0, 800, 600},
                .work_area = {0, 0, 800, 600},
                .mapped = true,
                .animating_in = true};
            f.port.windows.emplace(id, observation);
            f.module.track(id);
        };
        addWindow(1);
        f.module.frame({.monitor = 1, .frame = 2, .now = f.port.advance(.016)});
        const auto dying = f.port.transformers.at(1);
        f.module.close(1, f.port.now);
        CHECK(f.module.pending_for(1).has_value());
        addWindow(2);
        addWindow(3);
        f.module.frame({.monitor = 1, .frame = 3, .now = f.port.advance(.016)});
        const auto first = f.port.transformers.at(2);
        const auto second = f.port.transformers.at(3);
        auto switched = f.policy;
        switched.style = Other::KIND;
        switched.closing = false;
        bool nested = false;
        f.port.on_scanout = [&] {
            if (!nested) {
                nested = true;
                f.module.configure(switched);
            }
        };
        f.module.configure(switched);
        CHECK(nested);
        CHECK(!f.module.active(dying));
        CHECK(!f.module.active(first));
        CHECK(!f.module.active(second));
        CHECK(f.port.transformers.empty());
        CHECK(f.resources.get<BubbleScreenStyle>().log.ends == 3);
        f.port.on_scanout = {};
        f.module.end_all();
    }

    void screen_survives_window_and_allocation_failure() {
        Fixture fixture;
        fixture.log().screen_active = true;
        fixture.window(1);
        fixture.frame(1);
        fixture.module.unmap(1);
        CHECK(fixture.module.needs_frame(1));
        CHECK(!fixture.port.scanout.empty());
        Fixture failing;
        failing.port.fail_acquire = true;
        failing.window(1);
        bool threw = false;
        try {
            failing.frame(1);
        } catch (const std::runtime_error &) {
            threw = true;
        }
        CHECK(threw);
        CHECK(failing.resources.get<Style>().animations.size() == 0);
        CHECK(failing.port.transformers.empty());
        CHECK(failing.port.visuals.empty());
        CHECK(failing.log().ends == 1);
        CHECK(failing.log().last_end == End::Interrupted);
    }
    void unpublished_style_and_visuals_are_rolled_back_on_reentry() {
        {
            Fixture fixture;
            fixture.window(1);
            int visual_acquires = 0;
            fixture.port.after_acquire_visuals = [&](Handle) { ++visual_acquires; };
            fixture.log().during_start = [&] {
                fixture.module.unmap(1);
                fixture.module.track(1);
            };
            fixture.frame(1);
            CHECK(visual_acquires == 0);
            CHECK(fixture.log().ends == 1);
            CHECK(fixture.resources.get<Style>().animations.size() == 0);
            CHECK(fixture.port.transformers.empty());
            fixture.log().during_start = {};
            fixture.frame(1);
            CHECK(visual_acquires == 1);
            CHECK(fixture.module.active(fixture.handle()));
        }
        {
            Fixture fixture;
            fixture.window(1);
            fixture.port.after_acquire_visuals = [&](Handle handle) {
                CHECK(fixture.port.find_visuals(handle) != nullptr);
                fixture.module.unmap(1);
                throw std::runtime_error("fake visual failure after allocation");
            };
            bool threw = false;
            try {
                fixture.frame(1);
            } catch (const std::runtime_error &) {
                threw = true;
            }
            CHECK(threw);
            CHECK(fixture.port.visuals.empty());
            CHECK(fixture.port.transformers.empty());
            CHECK(fixture.log().ends == 1);
            CHECK(fixture.resources.get<Style>().animations.size() == 0);
        }
    }
    void pass_kind_retention_and_backdrop() {
        Fixture fixture;
        fixture.log().tail = true;
        fixture.log().backdrop = true;
        fixture.window(1);
        fixture.frame(1);
        auto const handleValue = fixture.handle();
        FakeCanvas canvas;
        FakeCanvas::Image const imageValue{.id = 8};
        Draw<FakeCanvas> const drawValue{.canvas = &canvas,
            .image = &imageValue,
            .source = {},
            .output = {},
            .canvas_box = {},
            .image_origin = {},
            .image_size = {},
            .real_pass = true};
        canvas.pass_kind = PassKind::Inert;
        fixture.module.before_window(1, canvas);
        CHECK(fixture.port.backdrop_captures.empty());
        fixture.module.draw(handleValue, drawValue);
        CHECK(!fixture.port.retained_mapped_image(handleValue));
        CHECK(fixture.log().draw_backdrop == 0);
        CHECK(fixture.log().draw_monitor == 1 && fixture.log().draw_window == 1);
        CHECK(fixture.log().draw_frame == fixture.frame_a);
        fixture.module.after_windows(1, canvas);
        CHECK(fixture.log().real_draws == 0);
        CHECK(fixture.log().real_screen_draws == 0);
        canvas.pass_kind = PassKind::WorkspaceSource;
        fixture.module.before_window(1, canvas);
        CHECK(fixture.port.backdrop_captures.size() == 1);
        fixture.module.draw(handleValue, drawValue);
        CHECK(!fixture.port.retained_mapped_image(handleValue));
        CHECK(fixture.log().draw_backdrop == 2);
        fixture.module.after_windows(1, canvas);
        CHECK(fixture.log().real_draws == 0);
        CHECK(fixture.log().real_screen_draws == 0);
        CHECK(fixture.port.visual_cache(handleValue).live_backdrops == 0);
        CHECK(fixture.port.visual_cache(handleValue).scratch_backdrops == 1);
        canvas.pass_kind = PassKind::Live;
        fixture.module.draw(handleValue, drawValue);
        CHECK(fixture.port.retained_mapped_image(handleValue).has_value());
        fixture.module.before_window(1, canvas);
        fixture.module.after_windows(1, canvas);
        fixture.module.draw(handleValue, drawValue);
        CHECK(fixture.log().draw_backdrop == 1);
        CHECK(fixture.log().real_draws == 2);
        CHECK(fixture.log().real_screen_draws == 2);
        CHECK(fixture.port.visual_cache(handleValue).live_backdrops == 1);
    }
    void out_of_order_and_duplicate_fadeouts() {
        Fixture fixture;
        fixture.window(1);
        fixture.window(2);
        fixture.frame(1);
        auto const first = fixture.handle(1);
        auto const second = fixture.handle(2);
        fixture.module.close(1, fixture.port.now);
        fixture.module.close(2, fixture.port.now);
        auto const fadeout = fixture.fade(500);
        fixture.module.bind_fadeout(2, fadeout, {.id = 2});
        CHECK(fixture.module.active(second));
        CHECK(fixture.module.pending_for(1) == first);
        fixture.module.bind_fadeout(1, fadeout, {.id = 1});
        CHECK(!fixture.module.active(first));
        CHECK(fixture.module.active(second));
        std::vector<Handle> dying;
        fixture.module.for_each_dying_view(
            [&](const DyingView &view) { dying.push_back(view.handle); });
        CHECK(dying == std::vector<Handle>{second});
        CHECK(fixture.module.suppresses(500));
    }
    void close_placement_and_invalid_fadeouts() {
        for (int mode = 0; mode < 4; ++mode) {
            Fixture fixture;
            fixture.window(1);
            fixture.frame(1);
            auto const handleValue = fixture.handle();
            fixture.module.close(1, fixture.port.now);
            auto fadeout = fixture.fade(600);
            if (mode == 0) {
                fadeout.scale = 2;
            }
            if (mode == 1) {
                fadeout.alpha = 0;
            }
            if (mode == 2) {
                fadeout.alive = false;
            }
            if (mode == 3) {
                fadeout.native_box.w = 0;
            }
            fixture.module.bind_fadeout(1, fadeout, {.id = 1});
            CHECK(!fixture.module.active(handleValue));
            CHECK(!fixture.module.suppresses(600));
        }
        Fixture fixture;
        fixture.window(1);
        auto &window = fixture.port.windows.at(1);
        window.workspace_offset = {.x = 10, .y = 20};
        window.floating_offset = {.x = 3, .y = 4};
        window.screen = {.x = 50, .y = 30, .w = 800, .h = 600};
        window.scale = 2;
        fixture.frame(1);
        fixture.module.close(1, fixture.port.now);
        auto fadeout = fixture.fade(601);
        fadeout.scale = 2;
        fixture.module.bind_fadeout(1, fadeout, {.id = 1});
        const auto view = fixture.module.dying_view_for(601);
        CHECK(view.has_value());
        if (view) {
            CHECK(view->source_device.x == 116);
            CHECK(view->source_device.y == 178);
            CHECK(view->source_device.w == 220);
            CHECK(view->source_device.h == 180);
        }
    }

    void translated_source_and_retained_close_presentation_offsets() {
        const Observation observation{.capture = {95, 95, 110, 90},
            .screen = {45, 34, 800, 600},
            .workspace_offset = {10, 20},
            .floating_offset = {-3, 4},
            .scale = 1.25};
        const auto source = detail::source_device(observation);
        CHECK(source.x == 71.25 && source.y == 106.25);
        const auto place = detail::place(observation, {}, 0);
        const auto retained = detail::dying_step(place, source, observation.scale, true, 1, 0);
        CHECK(retained.screen.x == 38 && retained.screen.y == 10);
        CHECK(retained.presentation_offset.x == 7 && retained.presentation_offset.y == 24);
        const auto native = detail::dying_step(place, source, observation.scale, false, 1, 0);
        CHECK(native.screen.x == 45 && native.screen.y == 34);
        CHECK(native.presentation_offset.x == 0 && native.presentation_offset.y == 0);
    }

    void refused_retention_keeps_native() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        fixture.module.close(1, fixture.port.now);
        fixture.port.refuse_retention = true;
        const auto fadeValue = fixture.fade(810);
        fixture.module.bind_fadeout(1, fadeValue, {.id = 81});
        CHECK(fixture.log().last_end == End::Interrupted);
        CHECK(!fixture.module.pending_for(1));
        CHECK(!fixture.module.active(handleValue));
        CHECK(fixture.port.find_visuals(handleValue) == nullptr);
        CHECK(!fixture.port.suppressed.contains(810));
        CHECK(fixture.port.suppress_requests == 0);
        CHECK(!fixture.module.suppresses(810));  // No owned entry or completion tombstone.
        fixture.port.refuse_retention = false;
        fixture.module.bind_fadeout(1, fadeValue, {.id = 81});
        CHECK(!fixture.module.dying_view_for(810));  // A late handoff cannot revive it.
        CHECK(!fixture.module.suppresses(810));
    }

    void public_only_close_leaves_restricted_fadeouts_native() {
        enum class Stop { PrivateAtClose, PrivateAtBind, PrivateImage, LockedAtBind };
        for (const auto stop :
            {Stop::PrivateAtClose, Stop::PrivateAtBind, Stop::PrivateImage, Stop::LockedAtBind}) {
            Fixture f;
            f.policy.style = Other::KIND;
            f.module.configure(f.policy);
            f.window(1);
            f.frame(1);
            const auto handle = f.handle();
            f.port.windows.at(1).no_screen_share = stop == Stop::PrivateAtClose;
            f.module.close(1, f.port.now);
            CHECK(f.module.pending_for(1).has_value() == (stop != Stop::PrivateAtClose));
            f.port.windows.at(1).no_screen_share = stop == Stop::PrivateAtBind;
            f.port.unlocked = stop != Stop::LockedAtBind;
            auto fade = f.fade(814);
            fade.no_screen_share = stop == Stop::PrivateImage;
            f.module.bind_fadeout(1, fade, {.id = 21});
            CHECK(!f.module.active(handle));
            CHECK(!f.module.dying_view_for(814));
            CHECK(f.port.suppress_requests == 0);
            CHECK(!f.port.find_visuals(handle));
        }
        for (const bool lock : {false, true}) {
            Fixture f;
            f.policy.style = Other::KIND;
            f.module.configure(f.policy);
            f.window(1);
            f.frame(1);
            const auto handle = f.handle();
            f.module.close(1, f.port.now);
            auto fade = f.fade(814);
            f.module.bind_fadeout(1, fade, {.id = 21});
            CHECK(f.module.dying_view_for(814).has_value());
            f.port.unlocked = !lock;
            fade.no_screen_share = !lock;
            f.port.fadeouts[814] = fade;
            f.frame(1);
            CHECK(!f.module.active(handle));
            CHECK(!f.module.suppresses(814));
            CHECK(!f.port.find_visuals(handle));
        }
    }

    void public_close_publishes_first_frame_at_bind() {
        for (const bool mappedEffect : {false, true}) {
            Fixture f;
            f.policy.style = Other::KIND;
            f.module.configure(f.policy);
            auto &log = f.resources.get<Other>().log;
            f.window(1, 1, mappedEffect);
            auto &window = f.port.windows.at(1);
            window.screen = {45, 34, 800, 600};
            window.workspace_offset = {10, 20};
            window.floating_offset = {-3, 4};
            window.scale = 1.25;
            f.frame(1);
            f.module.close(1, f.port.now);
            const auto handle = f.module.pending_for(1);
            CHECK(handle);
            if (!handle) {
                continue;
            }
            const auto pending = f.module.pending_public_close(*handle);
            CHECK(pending && pending->place.capture.x == 95 && pending->place.screen.x == 45 &&
                  pending->source_device.x == 71.25 && pending->source_device.y == 106.25 &&
                  pending->scale == 1.25);
            CHECK(log.close_initializations == 0);
            f.frame(
                1, 0.32);  // A pending snapshot can take longer than the style's stall threshold.
            auto fade = f.fade(815);
            fade.scale = window.scale;
            f.port.fadeouts[815] = fade;
            f.module.bind_fadeout(1, fade, {.id = 15});
            CHECK(f.module.suppresses(815));
            CHECK(!f.module.pending_public_close(*handle));
            CHECK(log.close_initializations == 1);
            CHECK(
                log.initial_close_step && log.initial_close_step->dying &&
                log.initial_close_step->elapsed == 0 && !log.initial_close_step->stalled &&
                log.initial_close_step->body.x == 100 && log.initial_close_step->capture.y == 95 &&
                log.initial_close_step->screen.x == 38 && log.initial_close_step->screen.y == 10 &&
                log.initial_close_step->screen.w == 800 &&
                log.initial_close_step->presentation_offset.x == 7 &&
                log.initial_close_step->presentation_offset.y == 24);
            const auto first = f.module.dying_view_for(815);
            CHECK(first && first->public_close_only && first->bounds_device.x == 73.75 &&
                  first->bounds_device.y == 110 && first->bounds_device.w == 25 &&
                  first->bounds_device.h == 22.5);
            FakeCanvas canvas;
            const FakeCanvas::Image imageValue{.id = 15};
            const Draw<FakeCanvas> drawValue{.canvas = &canvas,
                .image = &imageValue,
                .source = {},
                .output = {},
                .canvas_box = {},
                .image_origin = {},
                .image_size = imageValue.size,
                .real_pass = true};
            const auto stepCount = log.steps.size();
            f.frame(1, 0.09);  // Stock render.pre runs before the first physical composite.
            CHECK(log.steps.size() == stepCount);
            canvas.rendering_capture = true;
            CHECK(f.module.draw(*handle, drawValue));
            canvas.rendering_capture = false;
            auto stale = *handle;
            ++stale.generation;
            f.module.confirm_public_close_presented(stale, f.port.now, true);
            f.frame(2, 0.09);
            f.frame(1, 0.09);
            CHECK(log.steps.size() == stepCount);
            const auto stillFirst = f.module.dying_view_for(815);
            CHECK(stillFirst && stillFirst->bounds_device.w == 25);
            canvas.draws.clear();
            CHECK(f.module.draw(*handle, drawValue) && canvas.draws == std::vector<int>{15});
            f.module.confirm_public_close_presented(*handle, f.port.now, true);
            CHECK(!f.port.damage_log.empty());
            if (!f.port.damage_log.empty()) {
                const auto &damage = f.port.damage_log.back();
                CHECK(damage.x == 104 && damage.y == 122 && damage.w == 20 && damage.h == 18);
            }
            f.module.bind_fadeout(1, fade, {.id = 15});
            CHECK(log.close_initializations == 1);
            f.frame(1);
            CHECK(!log.steps.empty());
            if (!log.steps.empty()) {
                const auto &step = log.steps.back();
                CHECK(step.dying && !step.stalled && std::abs(step.elapsed - 0.016) < 1e-8 &&
                      step.screen.x == 38 && step.screen.y == 10 &&
                      step.presentation_offset.x == 7 && step.presentation_offset.y == 24);
            }
        }
    }

    void public_close_blank_completion_is_not_native_fallback() {
        for (const bool interrupted : {false, true}) {
            Fixture f;
            f.policy.style = Other::KIND;
            f.module.configure(f.policy);
            auto &log = f.resources.get<Other>().log;
            log.initial_close = {.interrupted = interrupted};
            f.window(1);
            f.frame(1);
            const auto handleValue = f.handle();
            f.module.close(1, f.port.now);
            const auto fadeValue = f.fade(816);
            f.module.bind_fadeout(1, fadeValue, {.id = 16});
            CHECK(log.close_initializations == 1);
            CHECK(log.last_end == (interrupted ? End::Interrupted : End::Completed));
            CHECK(!f.module.active(handleValue) && !f.module.dying_view_for(816));
            CHECK(f.port.find_visuals(handleValue) == nullptr);
            CHECK(f.port.suppress_requests == (interrupted ? 0 : 1));
            f.module.interrupt_public_close(
                handleValue);  // A stale pass must not clear a valid tombstone.
            f.module.bind_fadeout(1, fadeValue, {.id = 16});
            f.frame(1);
            CHECK(log.close_initializations == 1 && log.ends == 1);
            CHECK(f.module.suppresses(816) == !interrupted);
            CHECK(f.port.suppressed.contains(816) == !interrupted);
            f.module.native_finished(816);
            CHECK(!f.module.suppresses(816) && !f.port.suppressed.contains(816));
        }
    }

    void public_close_rejects_unproven_sources_before_initialization() {
        enum class Source {
            BadPlacement,
            IncorrectWorkspace,
            RefusedRetention,
            ProducerMismatch,
            TooLate
        };
        for (const auto source : {Source::BadPlacement,
                 Source::IncorrectWorkspace,
                 Source::RefusedRetention,
                 Source::ProducerMismatch,
                 Source::TooLate}) {
            Fixture f;
            f.policy.style = Other::KIND;
            f.module.configure(f.policy);
            const auto &log = f.resources.get<Other>().log;
            f.window(1);
            f.frame(1);
            const auto handleValue2 = f.handle();
            if (source == Source::BadPlacement) {
                f.port.windows.at(1).workspace_offset.x = std::nan("");
            }
            f.module.interrupt_public_close(handleValue2);  // A mapped generation isn't a close.
            CHECK(f.module.active(handleValue2));
            f.module.close(1, f.port.now);
            auto stale = handleValue2;
            ++stale.generation;
            CHECK(!f.module.pending_public_close(stale));
            f.module.interrupt_public_close(stale);
            CHECK(f.module.pending_public_close(handleValue2));
            if (source == Source::ProducerMismatch) {
                f.module.interrupt_public_close(handleValue2);
            }
            if (source == Source::TooLate) {
                f.port.advance(1.1);
            }
            auto fade = f.fade(817);
            if (source == Source::IncorrectWorkspace) {
                fade.workspace_bound = true;
                fade.workspace = 2;
            }
            f.port.refuse_retention = source == Source::RefusedRetention;
            f.module.bind_fadeout(1, fade, {.id = 17});
            CHECK(log.close_initializations == 0 && log.last_end == End::Interrupted);
            CHECK(!f.module.active(handleValue2) && !f.module.pending_for(1) &&
                  !f.module.dying_view_for(817));
            CHECK(f.port.find_visuals(handleValue2) == nullptr);
            CHECK(f.port.suppress_requests == 0 && !f.module.suppresses(817));
            f.port.refuse_retention = false;
            f.module.bind_fadeout(1, f.fade(817), {.id = 17});
            CHECK(log.close_initializations == 0 && !f.module.suppresses(817));
        }
        Fixture other_style;
        other_style.window(1);
        other_style.frame(1);
        const auto handleValue2 = other_style.handle();
        other_style.module.close(1, other_style.port.now);
        CHECK(!other_style.module.pending_public_close(handleValue2));
        other_style.module.interrupt_public_close(handleValue2);
        CHECK(other_style.module.pending_for(1) == handleValue2);
        other_style.module.bind_fadeout(1, other_style.fade(817), {.id = 17});
        other_style.module.interrupt_public_close(handleValue2);
        CHECK(other_style.module.active(handleValue2) && other_style.module.suppresses(817));
    }

    void public_close_interrupts_only_on_physical_draw_failure_or_revocation() {
        enum class Failure { Draw, Lock, Private, MissingOwner };
        for (const auto failure :
            {Failure::Draw, Failure::Lock, Failure::Private, Failure::MissingOwner}) {
            Fixture f;
            f.policy.style = Other::KIND;
            f.module.configure(f.policy);
            auto &log = f.resources.get<Other>().log;
            f.window(1);
            f.frame(1);
            const auto handleValue = f.handle();
            f.module.close(1, f.port.now);
            f.module.bind_fadeout(1, f.fade(818), {.id = 18});
            CHECK(f.module.suppresses(818));
            FakeCanvas canvas;
            const FakeCanvas::Image imageValue{.id = 18};
            const Draw<FakeCanvas> drawValue{.canvas = &canvas,
                .image = &imageValue,
                .source = {},
                .output = {},
                .canvas_box = {},
                .image_origin = {},
                .image_size = imageValue.size,
                .real_pass = true};
            if (failure == Failure::Draw) {
                log.draw_succeeds = false;
                canvas.rendering_capture = true;
                CHECK(!f.module.draw(
                    handleValue, drawValue));  // Capture can use PassKind::Live, but cannot cancel.
                CHECK(f.module.suppresses(818));
                canvas.rendering_capture = false;
            } else {
                log.during_draw = [&] {
                    if (failure == Failure::Lock) {
                        f.port.unlocked = false;
                    }
                    if (failure == Failure::Private) {
                        f.port.fadeouts.at(818).no_screen_share = true;
                    }
                };
            }
            f.port.scheduled.clear();
            f.port.damage_log.clear();
            if (failure == Failure::MissingOwner) {
                f.module.interrupt_public_close(handleValue);
            } else {
                CHECK(!f.module.draw(handleValue, drawValue));
            }
            CHECK(log.last_end == End::Interrupted && log.ends == 1);
            CHECK(!f.module.active(handleValue) && !f.module.dying_view_for(818));
            CHECK(!f.module.suppresses(818) && !f.port.suppressed.contains(818));
            CHECK(f.port.find_visuals(handleValue) == nullptr && !f.port.damage_log.empty());
            CHECK(f.port.scheduled == std::vector<MonitorId>{1});
            f.port.unlocked = true;
            f.port.fadeouts.at(818).no_screen_share = false;
            f.module.bind_fadeout(1, f.fade(818), {.id = 18});
            CHECK(!f.module.draw(handleValue, drawValue) && !f.module.suppresses(818));
        }
    }

    void public_close_hold_releases_without_a_physical_composite() {
        for (const bool noLayer : {false, true}) {
            Fixture f;
            f.policy.style = Other::KIND;
            f.module.configure(f.policy);
            const auto &log = f.resources.get<Other>().log;
            f.window(1);
            f.frame(1);
            const auto handleValue = f.handle();
            f.module.close(1, f.port.now);
            f.module.bind_fadeout(1, f.fade(821), {.id = 21});
            CHECK(f.module.suppresses(821));
            if (noLayer) {
                f.module.confirm_public_close_presented(handleValue, f.port.now, false);
            } else {
                f.frame(1, STALL_WINDOW_SECONDS + 0.01);
            }
            CHECK(log.last_end == End::Interrupted && !f.module.active(handleValue) &&
                  !f.module.suppresses(821));
            f.module.confirm_public_close_presented(handleValue, f.port.now, true);
            CHECK(!f.module.active(handleValue) && !f.module.suppresses(821));
        }
    }

    void retained_close_privacy_is_monotonic() {
        enum class PrivateSource { BindObservation, Fadeout, LaterRefresh };
        for (const auto mode : {CloseStart::Owned, CloseStart::Native}) {
            for (const auto source : {PrivateSource::BindObservation,
                     PrivateSource::Fadeout,
                     PrivateSource::LaterRefresh}) {
                Fixture fixture;
                fixture.log().close_result = mode;
                fixture.window(1);  // Public at the close event.
                fixture.frame(1);
                fixture.module.close(1, fixture.port.now);
                fixture.port.windows.at(1).no_screen_share =
                    source == PrivateSource::BindObservation;
                fixture.fade(811);
                auto &facts = fixture.port.fadeouts.at(811);
                facts.no_screen_share = source == PrivateSource::Fadeout;
                fixture.module.bind_fadeout(1, facts, {.id = 81});
                const auto bound = fixture.module.dying_view_for(811);
                CHECK(bound && bound->no_screen_share == (source != PrivateSource::LaterRefresh));
                fixture.port.windows.at(1).no_screen_share = false;
                facts.no_screen_share = source == PrivateSource::LaterRefresh;
                fixture.frame(1);
                const auto strict = fixture.module.dying_view_for(811);
                CHECK(strict && strict->no_screen_share);
                facts.no_screen_share = false;
                fixture.frame(1);
                const auto refreshed = fixture.module.dying_view_for(811);
                CHECK(refreshed && refreshed->no_screen_share);
                fixture.port.fadeouts.erase(811);
                fixture.module.native_finished(811);
                fixture.frame(1);
                const auto expired = fixture.module.dying_view_for(811);
                if (mode == CloseStart::Owned) {
                    CHECK(expired && expired->no_screen_share);
                } else {
                    CHECK(!expired);
                }
            }
        }
    }

    void queued_close_rechecks_session() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        fixture.module.close(1, fixture.port.now);
        fixture.module.bind_fadeout(1, fixture.fade(812), {.id = 81});
        fixture.frame(1);
        fixture.fade(813);  // Native sibling has no retained association.

        struct Item {
            std::uint64_t id;
            std::optional<Handle> handle;
        };
        std::vector<Item> queue;
        const auto valid = [&](const Item &item, std::uint64_t current_id) {
            return close_association_valid(fixture.module,
                fixture.port,
                item.handle,
                item.id,
                current_id,
                fixture.port.fadeouts.contains(current_id),
                [](const DyingView &view) { return !view.no_screen_share; });
        };
        auto stale = handleValue;
        ++stale.generation;
        CHECK(!valid({812, handleValue}, 813));
        CHECK(!valid({812, stale}, 812));
        for (const Item &item : {Item{812, handleValue}, Item{813, std::nullopt}}) {
            CHECK(submit_close([&] { return valid(item, item.id); },
                [&] { return &item; },
                [] {},
                [&](const Item *submitted) { queue.push_back(*submitted); }));
        }
        CHECK(queue.size() == 2);
        if (queue.size() != 2) {
            return;
        }
        const auto retainedValid = [&] { return valid(queue.front(), 812); };
        FakeCanvas canvas;
        const FakeCanvas::Image imageValue{.id = 81};
        const Draw<FakeCanvas> drawValue{.canvas = &canvas,
            .image = &imageValue,
            .source = {},
            .output = {},
            .canvas_box = {},
            .image_origin = {},
            .image_size = imageValue.size,
            .real_pass = true};
        const auto replay = [&] {
            with_guarded_display(retainedValid, [&](const auto &guard_display) {
                if (fixture.module.draw(handleValue, drawValue)) {
                    guard_display([&] { canvas.composite(drawValue.output, drawValue.alpha); });
                }
            });
        };
        fixture.log().during_draw = [&] { fixture.port.unlocked = false; };
        replay();  // Lock inside the style callback, before its layer can be composited.
        CHECK(canvas.draws.size() == 1 && canvas.composites.empty());
        replay();  // Already locked on entry: no style call either.
        CHECK(canvas.draws.size() == 1 && canvas.composites.empty());
        CHECK(valid(queue.back(), 813));  // Unassociated native sibling remains eligible.
        fixture.log().during_draw = {};
        fixture.port.unlocked = true;
        replay();
        CHECK(canvas.draws.size() == 2 && canvas.composites.size() == 1);
    }

    void owned_close_draw_failure_restores_native() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        fixture.module.close(1, fixture.port.now);
        fixture.module.bind_fadeout(1, fixture.fade(800), {.id = 80});
        fixture.frame(1);
        CHECK(fixture.module.suppresses(800));
        FakeCanvas canvas;
        const FakeCanvas::Image imageValue{.id = 80};
        const Draw<FakeCanvas> draw{.canvas = &canvas,
            .image = &imageValue,
            .source = {},
            .output = {},
            .canvas_box = {},
            .image_origin = {},
            .image_size = imageValue.size,
            .real_pass = true};
        fixture.log().draw_succeeds = false;
        canvas.pass_kind = PassKind::WorkspaceSource;
        CHECK(!fixture.module.draw(handleValue, draw));
        CHECK(fixture.module.suppresses(800));
        canvas.pass_kind = PassKind::Live;
        CHECK(!fixture.module.draw(handleValue, draw));
        CHECK(!fixture.module.suppresses(800));
        CHECK(!fixture.module.active(handleValue));
        CHECK(fixture.log().last_end == End::Interrupted);
    }

    void dying_draw_adapter_lifecycle() {
        for (const auto mode : {CloseStart::Owned, CloseStart::Native}) {
            Fixture fixture;
            fixture.log().close_result = mode;
            fixture.window(1);
            fixture.port.windows.at(1).no_screen_share = true;
            fixture.frame(1);
            const auto handleValue = fixture.handle();
            fixture.module.close(1, fixture.port.now);
            fixture.module.bind_fadeout(1, fixture.fade(800), {.id = 80});
            fixture.frame(1);
            const auto view = fixture.module.dying_view_for(800);
            CHECK(view.has_value());
            if (!view) continue;
            const auto &view_value = *view;
            CHECK(view_value.no_screen_share);
            CHECK(view_value.ownership == mode);
            CHECK(fixture.module.suppresses(800) == (mode == CloseStart::Owned));
            FakeCanvas canvas;
            const FakeCanvas::Image imageValue{.id = 80};
            const Draw<FakeCanvas> drawValue{.canvas = &canvas,
                .image = &imageValue,
                .source = view_value.render_box,
                .output = view_value.bounds_device,
                .canvas_box = view_value.bounds_device,
                .image_origin = {},
                .image_size = view_value.image_size,
                .scale = view_value.scale,
                .alpha = view_value.alpha,
                .real_pass = true};
            CHECK(fixture.module.draw(handleValue, drawValue));
            CHECK(canvas.draws.size() == 1);
            fixture.module.native_finished(800);
            if (mode == CloseStart::Owned) {
                CHECK(fixture.module.active(handleValue));
                CHECK(fixture.module.draw(handleValue, drawValue));
                fixture.log().running = false;
                fixture.frame(1);
            }
            CHECK(!fixture.module.active(handleValue));
            fixture.log().running = true;
            fixture.window(2);
            fixture.frame(1);
            CHECK(fixture.handle(2) != handleValue);
            const auto count = canvas.draws.size();
            CHECK(!fixture.module.draw(handleValue, drawValue));
            CHECK(canvas.draws.size() == count);
        }
    }

    void dying_damage_follows_native_placement() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        fixture.module.close(1, fixture.port.now);
        fixture.module.bind_fadeout(1, fixture.fade(801), {.id = 81});
        fixture.frame(1);
        fixture.port.damage_log.clear();
        fixture.port.fadeouts.at(801).native_box.x += 40;
        fixture.frame(1);
        const auto view = fixture.module.dying_view_for(801);
        CHECK(view.has_value());
        if (!view) return;
        const auto &box = view->bounds_device;
        CHECK(std::ranges::any_of(fixture.port.damage_log, [&](const Box &damage) {
            return damage.x == box.x && damage.y == box.y && damage.w == box.w && damage.h == box.h;
        }));
    }

    void isolated_mesh_buffers() {
        using MeshModule = WindowAnimationBinding<FakeWindowPort, StyleList<MeshStyle>>;
        Fixture fixture;
        fixture.window(1);
        MeshModule::Resources resources;
        MeshModule module{fixture.port, resources};
        Policy const policy{.style = MeshStyle::KIND, .enabled = true, .opening = true};
        module.configure(policy);
        module.update_settings<MeshStyle>({1});
        module.track(1);
        module.frame({.monitor = 1, .frame = 1, .now = fixture.port.now});
        auto const handle = fixture.port.transformers.at(1);
        FakeCanvas canvas;
        FakeCanvas::Image const imageValue{.id = 1};
        Draw<FakeCanvas> const drawValue{.canvas = &canvas,
            .image = &imageValue,
            .source = {},
            .output = {},
            .canvas_box = {},
            .image_origin = {},
            .image_size = {},
            .real_pass = true};
        CHECK(module.draw(handle, drawValue));
        auto const &cache = fixture.port.visual_cache(handle);
        CHECK(cache.buffers.window.size() == 1);
        CHECK(cache.scratch_buffers.window.empty());
        canvas.pass_kind = PassKind::WorkspaceSource;
        CHECK(module.draw(handle, drawValue));
        CHECK(cache.buffers.window.size() == 1);
        CHECK(cache.scratch_buffers.window.size() == 1);
        canvas.pass_kind = PassKind::Inert;
        CHECK(module.draw(handle, drawValue));
        CHECK(cache.buffers.window.size() == 1);
        CHECK(cache.scratch_buffers.window.size() == 2);
        int submissions = 0;
        canvas.during_mesh_submit = [&](const Mesh<FakeCanvas::Vertex> &mesh) {
            if (++submissions != 1) return;
            CHECK(mesh.window && mesh.window->size() == 3);
            CHECK(!module.draw(handle, drawValue));
            CHECK(mesh.window && mesh.window->size() == 3);
            module.end_all();
            CHECK(!module.active(handle));
            CHECK(fixture.port.find_visuals(handle) != nullptr);
            CHECK(mesh.window && mesh.window->size() == 3);
        };
        CHECK(!module.draw(handle, drawValue));
        CHECK(submissions == 1);
        CHECK(fixture.port.find_visuals(handle) == nullptr);
    }
    void independent_fadeouts_reversed() {
        Fixture fixture;
        fixture.window(1);
        fixture.window(2);
        fixture.frame(1);
        auto const first = fixture.handle(1);
        auto const second = fixture.handle(2);
        fixture.module.close(1, fixture.port.now);
        fixture.module.close(2, fixture.port.now);
        auto const secondFade = fixture.fade(701);
        fixture.module.bind_fadeout(2, secondFade, {.id = 2});
        auto const firstFade = fixture.fade(700);
        fixture.module.bind_fadeout(1, firstFade, {.id = 1});
        CHECK(fixture.module.active(first));
        CHECK(fixture.module.active(second));
        CHECK(fixture.module.suppresses(700));
        CHECK(fixture.module.suppresses(701));
        std::set<std::uint64_t> dying;
        fixture.module.for_each_dying_view(
            [&](const DyingView &view) { dying.insert(view.fadeout); });
        CHECK((dying == std::set<std::uint64_t>{700, 701}));
    }
    void workspace_motion_and_teleport() {
        Fixture fixture;
        fixture.policy.opening = false;
        fixture.module.configure(fixture.policy);
        fixture.window(1, 1, false);
        fixture.frame(1);
        auto &window = fixture.port.windows.at(1);
        window.workspace_moving = true;
        window.workspace_offset.x = 10;
        fixture.frame(1);
        auto const handleValue = fixture.handle();
        const auto motionValue = fixture.log().steps.back().motion;
        CHECK(motionValue.has_value());
        if (motionValue) {
            CHECK(motionValue->translated);
        }
        window.workspace_offset.x = 0;
        fixture.frame(1);
        CHECK(fixture.handle() == handleValue);
        CHECK(fixture.log().steps.back().motion.has_value());
        window.pinned = true;
        fixture.frame(1);
        window.workspace_offset.x = 20;
        fixture.frame(1);
        CHECK(!fixture.log().steps.back().motion.has_value());
        window.body.x += 1000;
        window.capture.x += 1000;
        fixture.frame(1);
        CHECK(fixture.module.active(handleValue));
        CHECK(!fixture.log().steps.back().motion.has_value());
    }
    void capture_failure_releases_entry() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        auto const handleValue = fixture.handle();
        fixture.module.close(1, fixture.port.now);
        auto const fadeout = fixture.fade(702);
        fixture.port.fail_bind = true;
        bool threw = false;
        try {
            fixture.module.bind_fadeout(1, fadeout, {.id = 1});
        } catch (const std::runtime_error &) {
            threw = true;
        }
        CHECK(threw);
        CHECK(!fixture.module.active(handleValue));
        CHECK(fixture.port.visuals.empty());
        CHECK(!fixture.module.suppresses(702));
        CHECK(!fixture.module.pending_for(1));
    }
    struct SyntheticCloseItem {
        CloseBatchKey key;
        bool owned = false;
        bool suppressed = false;
        bool image = true;
        bool private_content = false;
    };
    struct FailingCloseSpill : std::vector<SyntheticCloseItem> {
        void reserve(std::size_t) {
            throw std::bad_alloc{};
        }
    };
    template <class Spill>
    void mixed_close_batch(std::size_t count, bool capture) {
        std::vector<SyntheticCloseItem> source;
        for (std::size_t index = count; index > 0; --index) {
            source.push_back({.key = {.z_index = static_cast<int>(index % 4),
                                  .retained = index % 5 == 0,
                                  .identity = index},
                .owned = index % 3 == 0,
                .suppressed = index % 3 != 1,
                .image = index % 6 != 0,
                .private_content = index % 7 == 0});
        }
        const auto enumerate = [&](auto emit) {
            for (const auto &item : source) {
                if (!capture || !item.private_content) {
                    emit(item);
                }
            }
        };
        std::vector<CloseBatchKey> visited, native, owned;
        bool nested = false;
        draw_close_batch<SyntheticCloseItem, 16, Spill>(enumerate, [&](const auto &item) {
            visited.push_back(item.key);
            if (!nested) {
                nested = true;
                // A nested noncapture pass uses its own scratch. Reallocation invalidates all
                // source pointers/iterators; the outer draw must retain a value, not a borrowed
                // record.
                source.reserve(source.capacity() + 100);
                std::size_t inner_count = 0;
                draw_close_batch<SyntheticCloseItem>(
                    enumerate, [&](const auto &) { ++inner_count; });
                CHECK(inner_count == (capture ? count - count / 7 : count));
            }
            const bool useOwned = item.owned && item.image;
            int preparations = 0;
            submit_close([&] { return useOwned || !item.suppressed; },
                [&] {
                    if (++preparations == 1 && item.key.identity % 4 == 1) {
                        throw std::bad_alloc{};
                    }
                    return std::optional{item.key};
                },
                [&] {
                    if (item.key.identity % 3 == 1) {
                        throw std::bad_alloc{};
                    }
                },
                [&](auto content) { (useOwned ? owned : native).push_back(*content); });
        });
        std::vector<CloseBatchKey> expected, expected_native, expected_owned;
        for (const auto &item : source) {
            if (capture && item.private_content) {
                continue;
            }
            expected.push_back(item.key);
            if (item.owned && item.image) {
                expected_owned.push_back(item.key);
            } else if (!item.suppressed) {
                expected_native.push_back(item.key);
            }
        }
        std::ranges::sort(expected);
        std::ranges::sort(expected_native);
        std::ranges::sort(expected_owned);
        CHECK(visited == expected);
        CHECK(native == expected_native);
        CHECK(owned == expected_owned);
    }
    void close_batch_capacity_fallback_and_reentry() {
        for (const auto count : {16U, 17U, 40U}) {
            for (const bool capture : {false, true}) {
                mixed_close_batch<std::vector<SyntheticCloseItem>>(count, capture);
                mixed_close_batch<FailingCloseSpill>(count, capture);
            }
        }
        int submissions = 0;
        bool threw = false;
        try {
            draw_close_batch<SyntheticCloseItem>(
                [](auto emit) {
                    emit(SyntheticCloseItem{.key = {.identity = 1}});
                    emit(SyntheticCloseItem{.key = {.identity = 2}});
                },
                [&](const auto &) {
                    ++submissions;
                    throw std::bad_alloc{};
                });
        } catch (const std::bad_alloc &) {
            threw = true;
        }
        CHECK(threw);
        CHECK(submissions == 1);  // A partial submit never restarts collection.
    }
    void backdrop_failure_preserves_close_content() {
        for (const bool dimQueued : {false, true}) {
            std::vector<int> passes;
            submit_close([] { return true; },
                [] { return 2; },
                [&] {
                    if (dimQueued) {
                        passes.push_back(1);
                    }
                    throw std::bad_alloc{};  // Building the next optional backdrop pass.
                },
                [&](int content) { passes.push_back(content); });
            CHECK(passes == (dimQueued ? std::vector<int>{1, 2} : std::vector<int>{2}));
        }
        int preparations = 0;
        bool allowed = true;
        CHECK(!submit_close([&] { return allowed; },
            [&]() -> int {
                ++preparations;
                allowed = false;
                throw std::bad_alloc{};
            },
            [] { CHECK(false); },
            [](int) { CHECK(false); }));
        CHECK(preparations == 1);
    }
    void close_draw_rechecks_callback_invalidation() {
        for (const bool succeeded : {false, true}) {
            Fixture fixture;
            fixture.window(1);
            fixture.frame(1);
            const auto handleValue = fixture.handle();
            fixture.module.close(1, fixture.port.now);
            fixture.module.bind_fadeout(1, fixture.fade(704), {.id = 4});
            FakeCanvas canvas;
            const FakeCanvas::Image imageValue{.id = 4};
            const Draw<FakeCanvas> drawValue{.canvas = &canvas,
                .image = &imageValue,
                .source = {},
                .output = {},
                .canvas_box = {},
                .image_origin = {},
                .image_size = {},
                .real_pass = true};
            fixture.log().draw_succeeds = succeeded;
            const std::weak_ptr<int> stateValue = fixture.state(handleValue)->lifetime;
            fixture.log().during_draw = [&] {
                fixture.module.end_all();
                CHECK(!stateValue.expired());
                CHECK(fixture.port.find_visuals(handleValue) != nullptr);
                // Reuse the pool and grow model storage before the outer callback returns.
                for (WindowId id = 2; id < 40; ++id) {
                    fixture.window(id);
                }
                fixture.frame(1);
                CHECK(!stateValue.expired());
            };
            CHECK(!fixture.module.draw(handleValue, drawValue));
            CHECK(!fixture.module.active(handleValue));
            CHECK(fixture.module.active(fixture.handle(2)));
            CHECK(stateValue.expired());
            CHECK(fixture.port.find_visuals(handleValue) == nullptr);
        }
    }
    void nested_close_draw_keeps_outer_state_and_visuals() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        fixture.module.close(1, fixture.port.now);
        fixture.module.bind_fadeout(1, fixture.fade(705), {.id = 5});
        const std::weak_ptr<int> stateValue = fixture.state(handleValue)->lifetime;
        FakeCanvas canvas;
        const FakeCanvas::Image imageValue{.id = 5};
        const Draw<FakeCanvas> drawValue{.canvas = &canvas,
            .image = &imageValue,
            .source = {},
            .output = {},
            .canvas_box = {},
            .image_origin = {},
            .image_size = {},
            .real_pass = true};
        bool inner = false;
        fixture.log().during_draw = [&] {
            if (!inner) {
                inner = true;
                CHECK(!fixture.module.draw(handleValue, drawValue));
                CHECK(!stateValue.expired());
                CHECK(fixture.port.find_visuals(handleValue) != nullptr);
            } else {
                fixture.module.end_all();
            }
        };
        CHECK(!fixture.module.draw(handleValue, drawValue));
        CHECK(stateValue.expired());
        CHECK(fixture.port.find_visuals(handleValue) == nullptr);
        CHECK(fixture.log().ends == 1);
    }
    void close_submission_callback_contract() {
        CallbackLifetime owner;
        const auto ticketValue = owner.ticket();
        std::vector<int> submitted;
        bool associated = true;
        CHECK(!submit_close([&] { return ticketValue.valid() && associated; },
            [] { return 1; },
            [&] { associated = false; },
            [&](int pass) { submitted.push_back(pass); }));
        // A stale association skips only that item; valid siblings still submit exactly once.
        CHECK(submit_close([&] { return ticketValue.valid(); },
            [] { return 2; },
            [] {},
            [&](int pass) { submitted.push_back(pass); }));
        CHECK(submitted == std::vector<int>{2});
        bool queued = false;
        CHECK(submit_close([&] { return ticketValue.valid(); },
            [] { return true; },
            [] {},
            [&](bool pass) { queued = pass; }));
        CHECK(queued);
        owner.invalidate();
        CHECK(!submit_close([&] { return ticketValue.valid(); },
            [] { return 3; },
            [] {},
            [&](int pass) { submitted.push_back(pass); }));
        CHECK(submitted == std::vector<int>{2});
        CHECK(owner.ticket().valid());
        CallbackLifetime::Ticket destroyed;
        {
            const CallbackLifetime temporary;
            destroyed = temporary.ticket();
            CHECK(destroyed.valid());
        }
        CHECK(!destroyed.valid());
        CHECK(!destroyed.alive());
        // Exceptions after a submission must propagate without replaying either stage.
        int backdrops = 0, contents = 0;
        bool threw = false;
        try {
            submit_close([] { return true; },
                [] { return 1; },
                [&] { ++backdrops; },
                [&](int) {
                    ++contents;
                    throw std::bad_alloc{};
                });
        } catch (const std::bad_alloc &) {
            threw = true;
        }
        CHECK(threw);
        CHECK(backdrops == 1);
        CHECK(contents == 1);
    }
    void close_submission_rechecks_model_suppression() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        fixture.module.close(1, fixture.port.now);
        const auto ticket = fixture.module.callback_ticket();
        int native = 0, owned = 0;
        // A native item can acquire an owned association while its backdrop submits.
        CHECK(!submit_close([&] { return ticket.valid() && !fixture.module.suppresses(706); },
            [] { return 1; },
            [&] { fixture.module.bind_fadeout(1, fixture.fade(706), {.id = 6}); },
            [&](int) { ++native; }));
        CHECK(fixture.module.suppresses(706));
        CHECK(submit_close([&] { return ticket.valid() && !fixture.module.suppresses(707); },
            [] { return 1; },
            [] {},
            [&](int) { ++native; }));
        CHECK(native == 1);
        // An owned association removed by a callback cannot display its copied source.
        CHECK(!submit_close(
            [&] {
                const auto view = fixture.module.dying_view_for(706);
                return ticket.valid() && view && view->handle == handleValue;
            },
            [] { return 1; },
            [&] { fixture.module.monitor_changed(1); },
            [&](int) { ++owned; }));
        CHECK(owned == 0);
        CHECK(!fixture.module.active(handleValue));
        fixture.module.end_all();
        CHECK(!ticket.valid());
    }
    void workspace_switch_presentation_policy() {
        Fixture fixture;
        fixture.log().backdrop = true;
        fixture.log().tail = true;
        fixture.window(1);
        fixture.frame(1);
        const auto handleValue = fixture.handle();
        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 91};
        const Draw<FakeCanvas> drawValue{.canvas = &canvas, .image = &image, .real_pass = true};
        CHECK(fixture.module.draw(handleValue, drawValue));
        CHECK(fixture.port.retained_mapped_image(handleValue));

        for (const bool destination : {false, true}) {
            canvas.workspace_source = !destination;
            canvas.destination_live = destination;
            canvas.pass_kind = destination ? PassKind::Live : PassKind::WorkspaceSource;
            CHECK(!fixture.module.draw(
                handleValue, drawValue));  // Default suppresses both endpoint passes.
            fixture.log().events.clear();
            fixture.port.backdrop_captures.clear();
            fixture.port.queued_tails.clear();
            const auto drawsValue = canvas.draws.size();
            fixture.module.before_window(1, canvas, 1, 1);
            fixture.module.before_windows(1, canvas);
            fixture.module.after_windows(1, canvas);
            CHECK(!fixture.module.draw(handleValue, drawValue));
            CHECK(!fixture.module.draw_tail(handleValue, drawValue, false));
            CHECK(canvas.draws.size() == drawsValue);
            CHECK(fixture.port.backdrop_captures.empty());
            CHECK(fixture.port.queued_tails.empty());
            CHECK(fixture.log().events.empty());
            CHECK(fixture.module.active(handleValue));
            fixture.policy.during_workspace_switch = true;
            fixture.module.configure(fixture.policy);
            CHECK(fixture.module.draw(handleValue, drawValue));
            fixture.policy.during_workspace_switch = false;
            fixture.module.configure(fixture.policy);
        }
        canvas.destination_live = false;
        canvas.workspace_source = false;
        canvas.pass_kind = PassKind::WorkspaceSource;  // Isolated inventory preview, not a turn.
        CHECK(fixture.module.draw(handleValue, drawValue));
        canvas.pass_kind = PassKind::Live;
        CHECK(fixture.module.draw(handleValue, drawValue));
        canvas.native_workspace_switch = true;
        CHECK(!fixture.module.draw(handleValue, drawValue));
        canvas.native_workspace_switch = false;
        CHECK(fixture.module.draw(handleValue, drawValue));
        fixture.module.close(1, fixture.port.now);
        fixture.module.bind_fadeout(1, fixture.fade(704), {.id = 91});
        const auto closeValue = fixture.module.dying_view_for(704);
        CHECK(closeValue && fixture.module.suppresses(704));
        if (closeValue) {
            const std::optional<Handle> closeHandle = closeValue->handle;
            CHECK(workspace_native_fallback_valid(
                fixture.module, closeHandle, 704, 704, true, false));
            CHECK(!workspace_native_fallback_valid(
                fixture.module, closeHandle, 704, 705, true, false));
            CHECK(!workspace_native_fallback_valid(
                fixture.module, closeHandle, 704, 704, false, false));
            CHECK(!workspace_native_fallback_valid(
                fixture.module, closeHandle, 704, 704, true, true));
            const std::optional<Handle> noHandle;
            CHECK(workspace_native_fallback_valid(fixture.module, noHandle, 704, 704, true, false));
            CHECK(
                !workspace_native_fallback_valid(fixture.module, noHandle, 705, 705, true, false));
            canvas.workspace_source = true;
            canvas.pass_kind = PassKind::WorkspaceSource;
            CHECK(!fixture.module.draw(closeValue->handle, drawValue));
            canvas.workspace_source = false;
            canvas.destination_live = true;
            canvas.pass_kind = PassKind::Live;
            CHECK(!fixture.module.draw(closeValue->handle, drawValue));
            CHECK(fixture.module.active(closeValue->handle) && fixture.module.suppresses(704));
            canvas.native_workspace_switch = true;
            canvas.destination_live = false;
            CHECK(!fixture.module.draw(closeValue->handle, drawValue));
            CHECK(fixture.module.active(closeValue->handle) && fixture.module.suppresses(704));
            canvas.native_workspace_switch = false;
            canvas.destination_live = false;
            CHECK(fixture.module.draw(closeValue->handle, drawValue));
        }
    }
    void workspace_switch_preserves_public_close_receipt() {
        CHECK(missing_public_close_plane_failed(true, true, true));
        CHECK(!missing_public_close_plane_failed(true, true, false));
        CHECK(!missing_public_close_plane_failed(true, false, true));
        CHECK(!missing_public_close_plane_failed(false, true, true));

        Fixture fixture;
        fixture.policy.close_style = Effect::KIND;
        fixture.policy.during_workspace_switch = false;
        fixture.module.configure(fixture.policy);
        fixture.window(1, 1, false);
        fixture.module.close(1, fixture.port.now);
        const auto handle = fixture.module.pending_for(1);
        CHECK(handle);
        if (!handle) return;
        fixture.module.bind_fadeout(1, fixture.fade(708), {.id = 7});
        CHECK(fixture.module.suppresses(708));
        fixture.port.workspace_switches.insert(1);
        fixture.frame(1, 3.0);
        fixture.frame(1, 3.0);
        CHECK(fixture.module.active(*handle) && fixture.module.suppresses(708));
        CHECK(fixture.resources.get<Effect>().log.steps.empty());
        fixture.port.workspace_switches.erase(1);
        fixture.frame(1);
        CHECK(fixture.module.active(*handle) && fixture.module.suppresses(708));
        fixture.module.confirm_public_close_presented(*handle, fixture.port.now, true);
        fixture.frame(1);
        CHECK(fixture.module.active(*handle));
        CHECK(fixture.resources.get<Effect>().log.steps.size() == 1);
    }
    void workspace_switch_driven_geometry_and_planning() {
        Fixture fixture;
        fixture.policy.during_workspace_switch = false;
        fixture.module.configure(fixture.policy);
        fixture.window(1);
        fixture.window(2, 2);
        const Box goal = fixture.port.windows.at(1).goal_body;
        const Box driven{.x = 130, .y = 140, .w = 35, .h = 25};
        fixture.log().drive = driven;
        fixture.frame(1);
        fixture.frame(2);
        const auto handle = fixture.handle();
        CHECK(detail::same_box(fixture.port.windows.at(1).body, driven));
        CHECK(detail::same_box(fixture.port.windows.at(2).body, driven));

        // Source capture can happen synchronously before a turn becomes active.
        fixture.module.prepare_workspace_capture(1);
        CHECK(detail::same_box(fixture.port.windows.at(1).body, goal));
        CHECK(detail::same_box(fixture.port.windows.at(2).body, driven));
        CHECK(fixture.module.active(handle));
        fixture.port.workspace_switches.insert(1);
        const auto steps = fixture.log().steps.size();
        fixture.frame(1);
        fixture.frame(1);
        CHECK(fixture.log().steps.size() == steps + 2);
        CHECK(detail::same_box(fixture.port.windows.at(1).body, goal));
        CHECK(fixture.module.active(handle));

        // Native extents must remain in the planned output even when the
        // animation's bounds are smaller than its input.
        const Box capture{.x = 10, .y = 20, .w = 160, .h = 140};
        const auto bounds = fixture.module.planned_extents(handle, capture);
        CHECK(detail::same_box(bounds, capture));
        const Box smaller{.x = 10, .y = 20, .w = 30, .h = 20};
        CHECK(detail::same_box(fixture.module.planned_extents(handle, smaller),
            Box{.x = 10, .y = 20, .w = 100, .h = 80}));
        fixture.policy.during_workspace_switch = true;
        fixture.module.configure(fixture.policy);
        const auto animated = fixture.module.planned_extents(handle, capture);
        CHECK(detail::same_box(animated, Box{.x = 10, .y = 20, .w = 100, .h = 80}));
        fixture.frame(1);
        CHECK(detail::same_box(fixture.port.windows.at(1).body, driven));

        // A native switch also releases an already-driven window without a capture.
        fixture.policy.during_workspace_switch = false;
        fixture.module.configure(fixture.policy);
        fixture.frame(1);
        CHECK(detail::same_box(fixture.port.windows.at(1).body, goal));
        fixture.port.workspace_switches.erase(1);
        fixture.frame(1);
        CHECK(detail::same_box(fixture.port.windows.at(1).body, driven));
        fixture.port.workspace_switches.insert(1);
        fixture.log().running = false;
        fixture.frame(1);
        CHECK(detail::same_box(fixture.port.windows.at(1).body, goal));
        CHECK(!fixture.module.active(handle));

        Fixture default_policy;
        default_policy.window(1);
        default_policy.log().drive = driven;
        default_policy.frame(1);
        default_policy.module.prepare_workspace_capture(1);
        CHECK(detail::same_box(default_policy.port.windows.at(1).body, goal));
        default_policy.port.workspace_switches.insert(1);
        default_policy.frame(1);
        CHECK(detail::same_box(default_policy.port.windows.at(1).body, goal));

        Fixture retargeted;
        retargeted.policy.during_workspace_switch = false;
        retargeted.module.configure(retargeted.policy);
        retargeted.window(1);
        retargeted.log().drive = driven;
        retargeted.frame(1);
        const Box newGoal{.x = 220, .y = 110, .w = 140, .h = 100};
        retargeted.port.windows.at(1).goal_body = newGoal;
        retargeted.module.prepare_workspace_capture(1);
        CHECK(detail::same_box(retargeted.port.windows.at(1).body, newGoal));
    }
    void nested_dying_lookup_hides_ending_close() {
        Fixture fixture;
        fixture.window(1);
        fixture.window(2);
        fixture.frame(1);
        fixture.module.close(1, fixture.port.now);
        fixture.module.bind_fadeout(1, fixture.fade(703), {.id = 1});
        fixture.module.close(2, fixture.port.now);
        fixture.module.bind_fadeout(2, fixture.fade(704), {.id = 2});
        CHECK(fixture.module.suppresses(703));
        CHECK(fixture.module.suppresses(704));
        CHECK(!fixture.module.dying_view_for(0));
        CHECK(!fixture.module.dying_view_for(999));

        fixture.log().during_end = [&] {
            // end_all retires newest first. It still has a record during Style::end.
            CHECK(!fixture.module.dying_view_for(704));
            CHECK(!fixture.module.suppresses(704));
            std::vector<std::uint64_t> nested;
            fixture.module.for_each_dying_view(
                [&](const DyingView &view) { nested.push_back(view.fadeout); });
            if (fixture.log().ends == 1) {
                CHECK(nested == std::vector<std::uint64_t>{703});
                CHECK(fixture.module.suppresses(703));
            } else {
                CHECK(nested.empty());
                CHECK(!fixture.module.suppresses(703));
            }
        };
        std::vector<std::uint64_t> visited;
        fixture.module.for_each_dying_view([&](const DyingView &view) {
            visited.push_back(view.fadeout);
            const auto lookup = fixture.module.dying_view_for(view.fadeout);
            CHECK(lookup && lookup->handle == view.handle);
            fixture.module.end_all();
            CHECK(view.fadeout == 703);
            CHECK(lookup && lookup->fadeout == 703);
        });
        fixture.log().during_end = {};
        CHECK(visited == std::vector<std::uint64_t>{703});
        CHECK(fixture.log().ends == 2);
        CHECK(!fixture.module.dying_view_for(703));
    }
    void mapped_lifecycle_motion_requires_raw_translation() {
        LifecycleFixture fixture;
        fixture.policy.opening = false;
        fixture.policy.open_style.reset();
        fixture.module.configure(fixture.policy);
        fixture.window(1, 1, false);
        fixture.frame();

        auto &window = fixture.port.windows.at(1);
        window.body.w += 12;
        window.capture.w += 12;
        window.goal_body.w += 12;
        fixture.frame();
        CHECK(!fixture.port.transformers.contains(1));
        CHECK(fixture.probe().observed.empty());

        const auto before = window.body;
        window.body.x += 7;
        window.body.w += 5;
        window.capture.x += 7;
        window.capture.w += 5;
        window.goal_body.x += 7;
        window.goal_body.w += 5;
        fixture.frame();
        CHECK(fixture.port.transformers.contains(1));
        CHECK(fixture.probe().motions_started.size() == 1);
        if (fixture.probe().motions_started.size() == 1) {
            CHECK(fixture.probe().motions_started.back() == MotionKind::Resize);
        }
        CHECK(fixture.probe().observed.size() == 1);
        if (fixture.probe().observed.size() == 1) {
            const auto &raw = fixture.probe().observed.back().motion;
            CHECK(raw && raw->translated && raw->resized);
            CHECK(raw && detail::same_box(raw->from_body, before));
            CHECK(raw && detail::same_box(raw->body, window.body));
        }
        CHECK(fixture.probe().projected.size() == 1);
    }

    void mapped_translation_move_retains_resize_samples_without_override() {
        LifecycleFixture fixture;
        fixture.policy.opening = false;
        fixture.policy.open_style.reset();
        fixture.policy.resize_style.reset();
        fixture.module.configure(fixture.policy);
        fixture.probe().retain_resize = true;
        fixture.window(1, 1, false);
        fixture.frame();
        auto &window = fixture.port.windows.at(1);

        window.body.w += 10;
        window.capture.w += 10;
        window.goal_body.w += 10;
        fixture.frame();
        CHECK(!fixture.port.transformers.contains(1));

        window.body.x += 8;
        window.capture.x += 8;
        window.goal_body.x += 8;
        fixture.frame();
        const auto owner = fixture.handle();
        CHECK(fixture.probe().motions_started == std::vector<MotionKind>{MotionKind::Move});

        window.resize_held = true;
        window.body.w += 5;
        window.capture.w += 5;
        window.goal_body.w += 5;
        fixture.frame();
        CHECK(fixture.handle() == owner && fixture.module.active(owner));
        CHECK(!fixture.probe().observed.empty());
        if (!fixture.probe().observed.empty()) {
            CHECK(fixture.probe().observed.back().motion &&
                  fixture.probe().observed.back().motion->resized);
            CHECK(fixture.probe().observed.back().motion_geometry &&
                  fixture.probe().observed.back().motion_geometry->active);
        }

        window.body.x -= 3;
        window.capture.x -= 3;
        window.goal_body.x -= 3;
        window.body.w += 3;
        window.capture.w += 3;
        window.goal_body.w += 3;
        fixture.frame();
        CHECK(fixture.handle() == owner);
        CHECK(!fixture.probe().observed.empty());
        if (!fixture.probe().observed.empty()) {
            CHECK(fixture.probe().observed.back().motion &&
                  fixture.probe().observed.back().motion->translated &&
                  fixture.probe().observed.back().motion->resized);
            CHECK(fixture.probe().observed.back().motion_geometry &&
                  fixture.probe().observed.back().motion_geometry->active);
        }

        window.resize_held = false;
        window.body.x += 4;
        window.capture.x += 4;
        window.goal_body.x += 4;
        fixture.frame();
        CHECK(fixture.handle() == owner);
        CHECK(fixture.probe().starts == 1);
        CHECK(fixture.probe().motions_started == std::vector<MotionKind>{MotionKind::Move});
    }

    void mapped_translation_move_yields_to_selected_resize_and_worker_policy() {
        for (const bool worker : {false, true}) {
            LifecycleFixture fixture;
            fixture.policy.opening = false;
            fixture.policy.open_style.reset();
            if (worker) fixture.policy.resize_style.reset();
            fixture.module.configure(fixture.policy);
            fixture.probe().retain_resize = true;
            fixture.probe().worker_enabled = worker;
            fixture.probe().allow_handoff = false;
            fixture.window(1, 1, false);
            fixture.frame();
            auto &window = fixture.port.windows.at(1);
            window.body.x += 8;
            window.capture.x += 8;
            fixture.frame();
            const auto owner = fixture.handle();
            window.body.x -= 2;
            window.capture.x -= 2;
            window.body.w += 2;
            window.capture.w += 2;
            fixture.frame();
            CHECK(!fixture.module.active(owner));
            if (!worker) {
                CHECK(fixture.handle() != owner);
                CHECK(!fixture.probe().motions_started.empty());
                if (!fixture.probe().motions_started.empty()) {
                    CHECK(fixture.probe().motions_started.back() == MotionKind::Resize);
                }
            }
        }
    }

    void mapped_translation_open_continues_motion_until_close() {
        LifecycleFixture fixture;
        fixture.policy.resize_style.reset();
        fixture.policy.closing = true;
        fixture.policy.close_available = true;
        fixture.module.configure(fixture.policy);
        fixture.probe().retain_open_motion = true;
        fixture.window();
        fixture.frame();
        const auto owner = fixture.handle();
        auto &window = fixture.port.windows.at(1);
        window.held = true;
        window.body.x += 8;
        window.capture.x += 8;
        fixture.frame();
        CHECK(fixture.handle() == owner && fixture.module.active(owner));
        CHECK(!fixture.probe().observed.empty());
        if (!fixture.probe().observed.empty()) {
            CHECK(fixture.probe().observed.back().motion &&
                  fixture.probe().observed.back().motion->translated);
        }
        window.held = false;
        window.resize_held = true;
        window.body.w += 5;
        window.capture.w += 5;
        fixture.frame();
        CHECK(fixture.handle() == owner);
        CHECK(!fixture.probe().observed.empty());
        if (!fixture.probe().observed.empty()) {
            CHECK(fixture.probe().observed.back().motion &&
                  fixture.probe().observed.back().motion->resized);
        }
        CHECK(fixture.probe().motions_started.empty());
        fixture.module.close(1, fixture.port.now);
        CHECK(fixture.resources.get<LifecycleStyle>().log.close_seed != 0);
    }

    void mapped_lifecycle_open_handoff_waits_for_drive_release() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto handle = fixture.handle();

        const Box driven{.x = 120, .y = 110, .w = 120, .h = 90};
        fixture.probe().drive_body = driven;
        fixture.frame();
        CHECK(detail::same_box(fixture.port.windows.at(1).body, driven));

        auto &window = fixture.port.windows.at(1);
        const auto rawFrom = window.body;
        window.held = true;
        window.body.x += 8;
        window.capture.x += 8;
        const auto rawTo = window.body;
        fixture.probe().drive_body.reset();
        fixture.probe().release_body = true;
        fixture.frame();
        CHECK(fixture.module.active(handle));
        const auto &raw = fixture.probe().observed.back().motion;
        CHECK(raw && raw->translated && detail::same_box(raw->from_body, rawFrom) &&
              detail::same_box(raw->body, rawTo));
        CHECK(detail::same_box(window.body, Box{.x = 100, .y = 100, .w = 100, .h = 80}));

        fixture.probe().release_body = false;
        const auto observationsBeforeHandoff = fixture.probe().observed.size();
        fixture.frame();
        CHECK(fixture.module.active(handle));
        CHECK(fixture.handle() == handle);
        CHECK(fixture.probe().motions_started == std::vector<MotionKind>{MotionKind::Move});
        CHECK(fixture.probe().observed.size() == observationsBeforeHandoff + 1);
        CHECK(!fixture.probe().observed.back().motion);
    }

    void mapped_lifecycle_projects_the_reread_decorated_capture() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.port.after_warp = [&fixture](WindowId window) {
            auto &capture = fixture.port.windows.at(window).capture;
            capture.x -= 1;
            capture.y -= 2;
            capture.w += 4;
            capture.h += 6;
        };
        fixture.frame();
        const auto handle = fixture.handle();
        const auto observedBefore = fixture.probe().observed.size();
        const auto projectedBefore = fixture.probe().projected.size();
        const Box driven{.x = 120, .y = 110, .w = 120, .h = 90};
        fixture.probe().drive_body = driven;
        fixture.frame();

        const auto &actual = fixture.port.windows.at(1);
        CHECK(fixture.module.active(handle));
        CHECK(fixture.port.warped_bodies.size() == 1);
        CHECK(detail::same_box(fixture.port.warped_bodies.back(), driven));
        CHECK(detail::same_box(actual.body, driven));
        CHECK(detail::same_box(actual.capture, Box{.x = 114, .y = 103, .w = 134, .h = 106}));
        CHECK(fixture.probe().observed.size() == observedBefore + 1);
        CHECK(fixture.probe().projected.size() == projectedBefore + 1);
        if (fixture.probe().projected.size() == projectedBefore + 1) {
            CHECK(fixture.probe().projected.back().elapsed == 0);
            CHECK(detail::same_box(fixture.probe().projected.back().body, actual.body));
            CHECK(detail::same_box(fixture.probe().projected.back().capture, actual.capture));
        }
    }

    void driven_open_yields_only_to_another_effects_motion() {
        for (const bool resized : {false, true}) {
            LifecycleFixture fixture;
            fixture.policy.resize_enabled = resized;
            fixture.module.configure(fixture.policy);
            fixture.window();
            fixture.frame();
            const auto opening = fixture.handle();
            fixture.port.handoffs.clear();
            const Box driven{.x = 120, .y = 110, .w = 90, .h = 70};
            fixture.probe().drive_body = driven;
            fixture.frame();

            // The compositor retargets the window, but its next step has not run yet.
            auto &window = fixture.port.windows.at(1);
            const Box goal{.x = 300, .y = 200, .w = resized ? 140.0 : 100.0, .h = 80};
            window.goal_body = goal;
            fixture.frame();
            CHECK(fixture.handle() == opening && fixture.probe().motions_started.empty());

            const Box next{.x = 340, .y = 200, .w = goal.w, .h = goal.h + (resized ? 20 : 0)};
            window.goal_body = next;
            // With compositor animations off the window is already there, at another size
            // than the driving effect's.
            if (!resized) window.body = next;
            fixture.probe().switches_effect = true;
            fixture.probe().drive_body.reset();
            fixture.frame();
            CHECK(!fixture.module.active(opening) && fixture.handle() != opening);
            const std::vector<FakeWindowPort::Handoff> handoffs{
                {1, opening, false}, {1, fixture.handle(), true}};
            CHECK(fixture.port.handoffs == handoffs);
            CHECK(fixture.probe().motions_started ==
                  std::vector<MotionKind>{resized ? MotionKind::Resize : MotionKind::Move});
            // The next effect follows the compositor from the box on screen.
            CHECK(detail::same_box(window.body, resized ? driven : next));
            CHECK(detail::same_box(window.goal_body, next));
        }
    }

    void disabled_resize_leaves_resizes_to_the_compositor() {
        LifecycleFixture fixture;
        fixture.policy.resize_style.reset();
        fixture.policy.resize_enabled = false;
        fixture.module.configure(fixture.policy);
        fixture.probe().retain_resize = fixture.probe().retain_open_motion = true;
        fixture.window();
        fixture.frame();
        const auto opening = fixture.handle();
        auto &window = fixture.port.windows.at(1);
        const auto change = [&](double x, double w) {
            window.body.x += x;
            window.capture.x += x;
            window.goal_body.x += x;
            window.body.w += w;
            window.capture.w += w;
            window.goal_body.w += w;
            fixture.frame();
        };
        change(6, 9);
        CHECK(fixture.handle() == opening && fixture.probe().motions_started.empty());

        fixture.probe().retain_open_motion = false;
        fixture.probe().allow_handoff = false;
        change(8, 0);
        const auto moving = fixture.handle();
        CHECK(moving != opening);
        CHECK(fixture.probe().motions_started == std::vector<MotionKind>{MotionKind::Move});
        change(4, 5);
        CHECK(!fixture.module.active(moving) && !fixture.port.transformers.contains(1));
        change(5, 0);
        CHECK(fixture.probe().motions_started.size() == 2);

        // Turning one event off stops only its own motion.
        const auto again = fixture.handle();
        fixture.policy.resize_enabled = true;
        fixture.module.configure(fixture.policy);
        CHECK(fixture.module.active(again));
        fixture.policy.move_enabled = false;
        fixture.module.configure(fixture.policy);
        CHECK(!fixture.module.active(again));
    }

    void interrupted_drawn_open_blocks_only_its_own_close() {
        for (const bool other : {false, true}) {
            LifecycleFixture fixture;
            fixture.policy.closing = fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.port.allow_drawn_worker_close = true;
            fixture.window();
            fixture.frame();
            fixture.probe().switches_effect = other;
            fixture.probe().fail_observe = true;
            fixture.frame();
            CHECK(!fixture.port.transformers.contains(1));
            fixture.probe().fail_observe = false;
            fixture.module.close(1, fixture.port.now);
            CHECK(fixture.module.pending_for(1).has_value() == other);
        }
    }

    void mapped_project_refreshes_presentation_offset_after_warp() {
        LifecycleFixture fixture;
        fixture.window();
        auto &window = fixture.port.windows.at(1);
        window.workspace_offset = {2, 3};
        window.floating_offset = {4, -1};
        fixture.frame();
        const auto projectedBefore = fixture.probe().projected.size();
        fixture.port.after_warp = [&fixture](WindowId id) {
            auto &actual = fixture.port.windows.at(id);
            actual.workspace_offset = {12, -8};
            actual.floating_offset = {-5, 11};
        };
        fixture.probe().drive_body = Box{120, 110, 120, 90};
        fixture.frame();

        CHECK(fixture.probe().projected.size() == projectedBefore + 1);
        if (fixture.probe().projected.size() == projectedBefore + 1) {
            const auto &projected = fixture.probe().projected.back();
            CHECK(projected.presentation_offset.x == 7 && projected.presentation_offset.y == 3);
            CHECK(detail::same_box(projected.capture, window.capture));
        }
    }
    void mapped_lifecycle_native_presentation_schedules_a_continuation() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.probe().native_presentation = true;
        fixture.probe().events = &fixture.port.ordered_events;

        fixture.frame();

        CHECK(fixture.probe().starts == 1);
        CHECK(fixture.port.transformers.empty());
        CHECK(!fixture.port.scheduled.empty());
        CHECK(std::ranges::find(fixture.port.scheduled, MonitorId{1}) !=
              fixture.port.scheduled.end());
        CHECK(fixture.probe().projected.empty());
        CHECK(fixture.probe().authorizations == 0);
        CHECK((fixture.port.ordered_events == std::vector<int>{1}));
    }

    void mapped_lifecycle_publishes_only_after_valid_post_apply_projection() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto projectedBefore = fixture.probe().projected.size();
        fixture.port.ordered_events.clear();
        fixture.probe().events = &fixture.port.ordered_events;
        fixture.probe().publish_projected_work = true;
        fixture.probe().drive_body = Box{.x = 120, .y = 110, .w = 120, .h = 90};

        fixture.frame();

        CHECK(fixture.probe().authorizations == 1);
        CHECK(fixture.probe().projected.size() == projectedBefore + 1);
        CHECK(fixture.module.active(fixture.handle()));
        CHECK(fixture.port.transformers.contains(1));
        CHECK((fixture.port.ordered_events == std::vector<int>{1, 2, 3, 6, 5}));

        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 76};
        const auto handle = fixture.handle();
        const auto source = detail::source_device(fixture.port.windows.at(1));
        CHECK(fixture.module.draw(handle,
            {.canvas = &canvas,
                .image = &image,
                .source = source,
                .real_pass = true,
                .monitor = 1,
                .window = 1}));
        CHECK(fixture.probe().draws.size() == 1);
        CHECK(fixture.probe().authorizations == 1);
        CHECK(fixture.probe().projected.size() == projectedBefore + 1);
    }

    // A bare (state, resources) authorization hook is ineligible on both
    // paths: it cannot authorize against the pinned source_device or reserve
    // the continuation worker sample from Step. The seam must deny without
    // invoking it, so projected work never publishes and Close never binds
    // or advances on its say-so.
    void bare_authorization_never_publishes_projected_work() {
        {  // Mapped projection.
            BareAuthorizationFixture fixture;
            fixture.window();
            fixture.frame();
            const auto handle = fixture.handle();
            fixture.probe().publish_projected_work = true;
            fixture.probe().drive_body = Box{.x = 120, .y = 110, .w = 120, .h = 90};
            fixture.frame();
            CHECK(fixture.probe().authorizations == 0);
            CHECK(!fixture.module.active(handle));
        }
        {  // Close bind: the initial frame requests projected work.
            BareAuthorizationFixture fixture;
            fixture.policy.closing = fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.window();
            fixture.frame();
            const auto handle = fixture.handle();
            fixture.probe().close_owner_pending = true;
            fixture.log().initial_close = {.running = true,
                .bounds = {10, 12, 40, 30},
                .owner_pending = true,
                .publish_projected_work = true};
            fixture.module.close(1, fixture.port.now);
            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 89,
                .monitor = 1,
                .workspace = 1,
                .native_box = {95, 95, 110, 90},
                .image_size = {800, 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            const FakeCanvas::Image image{.id = 89};
            fixture.module.bind_fadeout(1, fade, image);
            CHECK(fixture.probe().authorizations == 0);
            CHECK(!fixture.module.active(handle));
            CHECK(!fixture.module.dying_view_for(fade.fadeout));
            CHECK(!fixture.module.suppresses(fade.fadeout));
        }
        {  // Dying advance: bind passes without projected work, then advance requests it.
            BareAuthorizationFixture fixture;
            fixture.policy.closing = fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.window();
            fixture.frame();
            const auto handle = fixture.handle();
            fixture.log().initial_close = {.running = true,
                .bounds = {10, 12, 40, 30},
                .owner_pending = true,
                .publish_projected_work = false};
            fixture.module.close(1, fixture.port.now);
            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 89,
                .monitor = 1,
                .workspace = 1,
                .native_box = {95, 95, 110, 90},
                .image_size = {800, 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            const FakeCanvas::Image image{.id = 89};
            fixture.module.bind_fadeout(1, fade, image);
            CHECK(fixture.module.active(handle));
            fixture.probe().close_owner_pending = true;
            fixture.frame();
            CHECK(fixture.probe().authorizations == 0);
            CHECK(!fixture.module.active(handle));
            CHECK(!fixture.module.dying_view_for(fade.fadeout));
            CHECK(!fixture.module.suppresses(fade.fadeout));
        }
    }

    void mapped_projection_does_not_run_after_damage_retires_owner() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto original = fixture.handle();
        const auto observed = fixture.probe().observed.size();
        const auto projected = fixture.probe().projected.size();
        fixture.probe().publish_projected_work = true;
        int damage_after_advance = 0;
        fixture.port.during_damage = [&] {
            if (fixture.probe().observed.size() > observed && ++damage_after_advance == 3) {
                fixture.module.unmap(1);
            }
        };

        fixture.frame();
        fixture.port.during_damage = {};

        CHECK(!fixture.module.active(original));
        CHECK(!fixture.port.transformers.contains(1));
        CHECK(fixture.probe().projected.size() == projected);
        CHECK(fixture.probe().authorizations == 0);
    }

    void mapped_authorization_defers_teardown_until_callback_returns() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto original = fixture.handle();
        const std::weak_ptr<int> lifetime = fixture.state(original)->lifetime;
        fixture.probe().publish_projected_work = true;
        fixture.probe().during_authorize = [&] {
            fixture.module.unmap(1);
            CHECK(!lifetime.expired());
            CHECK(fixture.port.find_visuals(original) != nullptr);
        };

        fixture.frame();

        CHECK(lifetime.expired());
        CHECK(fixture.port.find_visuals(original) == nullptr);
        CHECK(!fixture.port.transformers.contains(1));
        CHECK(fixture.log().ends == 1);
        CHECK(fixture.log().last_end == End::Interrupted);
    }

    void mapped_projection_defers_teardown_until_callback_returns() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto original = fixture.handle();
        const std::weak_ptr<int> lifetime = fixture.state(original)->lifetime;
        fixture.probe().publish_projected_work = true;
        fixture.probe().during_project = [&](WindowId window) {
            fixture.module.unmap(window);
            CHECK(!lifetime.expired());
            CHECK(fixture.port.find_visuals(original) != nullptr);
            CHECK(!fixture.module.active(original));
        };

        fixture.frame();

        CHECK(lifetime.expired());
        CHECK(fixture.port.find_visuals(original) == nullptr);
        CHECK(!fixture.port.transformers.contains(1));
        CHECK(fixture.log().ends == 1);
        CHECK(fixture.log().last_end == End::Interrupted);
        CHECK(fixture.probe().authorizations == 0);
    }

    void mapped_projection_survives_unrelated_owner_growth() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto original = fixture.handle();
        fixture.probe().project_bounds = {11, 13, 51, 31};
        fixture.probe().during_project = [&](WindowId window) {
            if (window != 1) return;
            for (WindowId added = 2; added <= 17; ++added) fixture.window(added, 2);
            fixture.frame(2);
        };

        fixture.frame();

        CHECK(fixture.handle() == original);
        CHECK(fixture.module.active(fixture.handle(17)));
        const auto view = fixture.module.mapped_view(original);
        CHECK(view && detail::same_box(view->bounds, fixture.probe().project_bounds));
    }

    void mapped_authorization_survives_unrelated_retirement_and_admission() {
        LifecycleFixture fixture;
        fixture.window(9, 2);
        fixture.window(1, 1);
        fixture.frame(2);
        fixture.frame(1);
        const auto original = fixture.handle(1);
        const auto victim = fixture.handle(9);
        const auto seed = fixture.state(original)->seed;
        const std::weak_ptr<int> lifetime = fixture.state(original)->lifetime;
        const Box projectedBounds{11, 13, 51, 31};
        fixture.probe().project_bounds = projectedBounds;
        fixture.probe().publish_projected_work = true;
        bool changed = false;
        fixture.probe().during_authorize = [&] {
            if (changed) return;
            changed = true;
            CHECK(!lifetime.expired());
            CHECK(fixture.module.active(original));
            CHECK(fixture.handle(1) == original);
            CHECK(fixture.state(original)->seed == seed);
            fixture.module.unmap(9);
            CHECK(!fixture.module.active(victim));
            fixture.probe().publish_projected_work = false;
            for (WindowId added = 2; added <= 18; ++added) {
                if (added == 9) continue;
                fixture.window(added, 2);
            }
            fixture.frame(2);
            fixture.probe().publish_projected_work = true;
            CHECK(!lifetime.expired());
            CHECK(fixture.module.active(original));
            CHECK(fixture.handle(1) == original);
            CHECK(fixture.state(original)->seed == seed);
        };

        fixture.frame(1);
        fixture.probe().during_authorize = {};

        CHECK(changed);
        CHECK(fixture.module.active(original));
        CHECK(fixture.handle(1) == original);
        CHECK(!fixture.module.active(victim));
        CHECK(!fixture.port.transformers.contains(9));
        CHECK(fixture.module.active(fixture.handle(18)));
        const auto view = fixture.module.mapped_view(original);
        CHECK(view && detail::same_box(view->bounds, projectedBounds));
        CHECK(fixture.probe().authorizations == 1);
        CHECK(fixture.log().ends == 1 && fixture.log().last_end == End::Interrupted);
        CHECK(!lifetime.expired());
        CHECK(fixture.state(original)->seed == seed);
    }

    void mapped_projection_does_not_overwrite_newer_frame() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto original = fixture.handle();
        const Box newer{11, 13, 51, 31};
        const Box older{12, 14, 52, 32};
        bool nested = false;
        fixture.probe().during_project = [&](WindowId) {
            if (nested) return;
            nested = true;
            fixture.probe().project_bounds = newer;
            fixture.frame();
            fixture.probe().project_bounds = older;
        };

        fixture.frame();

        const auto view = fixture.module.mapped_view(original);
        CHECK(view && detail::same_box(view->bounds, newer));
    }

    void mapped_lifecycle_does_not_publish_invalid_post_apply_work() {
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.frame();
            const auto handle = fixture.handle();
            fixture.probe().publish_projected_work = true;
            fixture.probe().drive_body = Box{.x = 120, .y = 110, .w = 120, .h = 90};
            fixture.port.after_warp = [&fixture](WindowId window) {
                fixture.port.windows.at(window).capture.w = -1;
            };

            fixture.frame();

            CHECK(fixture.probe().authorizations == 0);
            CHECK(!fixture.module.active(handle));
            CHECK(!fixture.port.transformers.contains(1));
        }
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.frame();
            const auto handle = fixture.handle();
            fixture.probe().publish_projected_work = true;
            fixture.probe().drive_body = Box{.x = 120, .y = 110, .w = 120, .h = 90};
            fixture.port.windows.at(1).no_screen_share = true;

            fixture.frame();

            CHECK(fixture.probe().authorizations == 0);
            CHECK(!fixture.module.active(handle));
            CHECK(!fixture.port.transformers.contains(1));
        }
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.frame();
            const auto handle = fixture.handle();
            fixture.probe().publish_projected_work = true;
            fixture.probe().drive_body = Box{.x = 120, .y = 110, .w = 120, .h = 90};
            fixture.probe().project_bounds = {.x = 1e300, .y = 12, .w = 40, .h = 30};

            fixture.frame();

            CHECK(fixture.probe().authorizations == 0);
            CHECK(!fixture.module.active(handle));
            CHECK(!fixture.port.transformers.contains(1));
        }
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.frame();
            const auto handle = fixture.handle();
            fixture.probe().publish_projected_work = true;
            // Beyond mapped_drive_allowed's 256px + quarter-screen placement margin.
            fixture.probe().drive_body = Box{.x = 2000, .y = 110, .w = 120, .h = 90};

            fixture.frame();

            CHECK(fixture.probe().authorizations == 0);
            CHECK(!fixture.module.active(handle));
            CHECK(!fixture.port.transformers.contains(1));
        }
    }

    void mapped_lifecycle_retires_when_projected_work_publish_is_rejected() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto handle = fixture.handle();
        const auto projectedBefore = fixture.probe().projected.size();
        fixture.probe().publish_projected_work = true;
        fixture.probe().authorize = false;
        fixture.probe().drive_body = Box{.x = 120, .y = 110, .w = 120, .h = 90};

        fixture.frame();

        CHECK(fixture.probe().authorizations == 1);
        CHECK(!fixture.module.active(handle));
        CHECK(!fixture.port.transformers.contains(1));
        fixture.frame();
        CHECK(fixture.probe().authorizations == 1);
        CHECK(fixture.probe().projected.size() == projectedBefore + 1);
    }

    void mapped_lifecycle_completion_clears_the_animation() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto handle = fixture.handle();
        fixture.probe().running = false;

        fixture.frame();

        CHECK(!fixture.module.active(handle));
        CHECK(!fixture.port.transformers.contains(1));
        CHECK(fixture.probe().authorizations == 0);
    }

    void mapped_lifecycle_settles_open_alpha_after_project_once() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.port.after_warp = [&fixture](WindowId window) {
            fixture.port.windows.at(window).animating_in = false;
        };
        fixture.probe().settle_alpha = true;
        fixture.probe().events = &fixture.port.ordered_events;
        fixture.probe().drive_body = Box{.x = 120, .y = 110, .w = 120, .h = 90};
        fixture.frame();
        const auto handle = fixture.handle();
        CHECK((fixture.port.ordered_events == std::vector<int>{1, 2, 3, 4, 5}));
        CHECK(fixture.port.alpha_settled == std::vector<WindowId>{1});
        CHECK(fixture.probe().projected.size() == 1);

        fixture.frame();
        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 75};
        const auto source = detail::source_device(fixture.port.windows.at(1));
        CHECK(fixture.module.draw(handle,
            {.canvas = &canvas,
                .image = &image,
                .source = source,
                .real_pass = false,
                .monitor = 1,
                .window = 1}));
        CHECK(fixture.port.alpha_settled == std::vector<WindowId>{1});
    }

    void mapped_lifecycle_alpha_rechecks_after_reentrant_settlement() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.probe().settle_alpha = true;
        fixture.probe().events = &fixture.port.ordered_events;
        fixture.port.after_settle = [&fixture](WindowId) {
            for (WindowId window = 2; window <= 64; ++window) fixture.window(window);
        };
        fixture.frame();

        CHECK(fixture.port.alpha_settled == std::vector<WindowId>{1});
        CHECK(fixture.module.active(fixture.handle()));
        CHECK((fixture.port.ordered_events == std::vector<int>{1, 3, 4, 5}));
    }

    void mapped_lifecycle_alpha_is_not_settled_on_denial_or_bypass() {
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.probe().settle_alpha = true;
            fixture.probe().fail_project = true;
            fixture.frame();
            CHECK(fixture.port.alpha_settled.empty());
        }
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.probe().settle_alpha = true;
            fixture.port.workspace_switches.insert(1);
            fixture.frame();
            CHECK(fixture.port.alpha_settled.empty());
            CHECK(fixture.probe().projected.empty());
        }
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.port.windows.at(1).no_screen_share = true;
            fixture.probe().settle_alpha = true;
            fixture.frame();
            CHECK(fixture.port.alpha_settled.empty());
            CHECK(!fixture.port.transformers.contains(1));
        }
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.probe().settle_alpha = true;
            fixture.probe().fail_observe = true;
            fixture.frame();
            CHECK(fixture.port.alpha_settled.empty());
        }
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.port.unlocked = false;
            fixture.probe().settle_alpha = true;
            fixture.frame();
            CHECK(fixture.port.alpha_settled.empty());
            CHECK(!fixture.port.transformers.contains(1));
        }
    }

    void mapped_lifecycle_bad_observe_restores_without_damaging_unapplied_warp() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto handle = fixture.handle();
        const Box goal{.x = 100, .y = 100, .w = 100, .h = 80};
        fixture.probe().drive_body = {.x = 120, .y = 110, .w = 120, .h = 90};
        fixture.frame();
        CHECK(fixture.module.active(handle));

        const auto &before = fixture.port.windows.at(1);
        const Box priorEffect{
            .x = before.capture.x + 10, .y = before.capture.y + 12, .w = 40, .h = 30};
        const Box attemptedDrive{.x = 190, .y = 150, .w = 130, .h = 100};
        const auto attempted = predicted_capture(before, attemptedDrive);
        const auto warpsBefore = fixture.port.warped_bodies.size();
        const auto projectedBefore = fixture.probe().projected.size();
        fixture.probe().drive_body = attemptedDrive;
        fixture.probe().fail_observe = true;
        fixture.frame();

        CHECK(!fixture.module.active(handle));
        CHECK(!fixture.port.transformers.contains(1));
        CHECK(detail::same_box(fixture.port.windows.at(1).body, goal));
        CHECK(fixture.port.warped_bodies.size() == warpsBefore + 1);
        CHECK(detail::same_box(fixture.port.warped_bodies.back(), goal));
        CHECK(fixture.probe().projected.size() == projectedBefore);
        CHECK(damaged(fixture, priorEffect));
        CHECK(!damaged(fixture, attempted));
        CHECK(damaged(fixture, fixture.port.windows.at(1).capture));

        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 71};
        CHECK(
            !fixture.module.draw(handle, {.canvas = &canvas, .image = &image, .real_pass = true}));
        CHECK(canvas.draws.empty());
        const auto observationsAfterFailure = fixture.probe().observed.size();
        fixture.frame();
        CHECK(fixture.probe().observed.size() == observationsAfterFailure);
    }

    void mapped_lifecycle_bad_project_restores_and_damages_all_footprints() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto handle = fixture.handle();
        const Box goal{.x = 100, .y = 100, .w = 100, .h = 80};
        fixture.probe().drive_body = {.x = 120, .y = 110, .w = 120, .h = 90};
        fixture.frame();
        CHECK(fixture.module.active(handle));

        const auto &before = fixture.port.windows.at(1);
        const Box priorEffect{
            .x = before.capture.x + 10, .y = before.capture.y + 12, .w = 40, .h = 30};
        const Box attemptedDrive{.x = 190, .y = 150, .w = 130, .h = 100};
        const auto attempted = predicted_capture(before, attemptedDrive);
        const auto warpsBefore = fixture.port.warped_bodies.size();
        const auto observationsBefore = fixture.probe().observed.size();
        const auto projectedBefore = fixture.probe().projected.size();
        fixture.probe().drive_body = attemptedDrive;
        fixture.probe().fail_project = true;
        fixture.frame();

        CHECK(!fixture.module.active(handle));
        CHECK(!fixture.port.transformers.contains(1));
        CHECK(detail::same_box(fixture.port.windows.at(1).body, goal));
        CHECK(fixture.port.warped_bodies.size() == warpsBefore + 2);
        CHECK(detail::same_box(fixture.port.warped_bodies[warpsBefore], attemptedDrive));
        CHECK(detail::same_box(fixture.port.warped_bodies.back(), goal));
        CHECK(fixture.probe().observed.size() == observationsBefore + 1);
        CHECK(fixture.probe().projected.size() == projectedBefore + 1);
        CHECK(detail::same_box(fixture.probe().projected.back().capture, attempted));
        CHECK(damaged(fixture, priorEffect));
        CHECK(damaged(fixture, attempted));
        CHECK(damaged(fixture, fixture.port.windows.at(1).capture));

        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 72};
        CHECK(
            !fixture.module.draw(handle, {.canvas = &canvas, .image = &image, .real_pass = true}));
        CHECK(canvas.draws.empty());
        const auto observationsAfterFailure = fixture.probe().observed.size();
        fixture.frame();
        CHECK(fixture.probe().observed.size() == observationsAfterFailure);
    }

    void mapped_lifecycle_workspace_bypass_releases_without_projecting() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto handle = fixture.handle();
        const Box driven{.x = 120, .y = 110, .w = 120, .h = 90};
        fixture.probe().drive_body = driven;
        fixture.frame();
        CHECK(detail::same_box(fixture.port.windows.at(1).body, driven));
        const auto projectsBefore = fixture.probe().projected.size();
        const auto warpsBefore = fixture.port.warped_bodies.size();

        fixture.port.workspace_switches.insert(1);
        const Box bypassDrive{.x = 150, .y = 130, .w = 125, .h = 95};
        fixture.probe().drive_body = bypassDrive;
        fixture.frame(1, 0.05);
        CHECK(fixture.module.active(handle));
        CHECK(fixture.probe().observed.back().workspace_bypass);
        CHECK(fixture.probe().observed.back().elapsed > 0.04);
        CHECK(fixture.probe().projected.size() == projectsBefore);
        CHECK(fixture.port.warped_bodies.size() == warpsBefore + 1);
        CHECK(detail::same_box(
            fixture.port.warped_bodies.back(), Box{.x = 100, .y = 100, .w = 100, .h = 80}));
        CHECK(detail::same_box(
            fixture.port.windows.at(1).body, Box{.x = 100, .y = 100, .w = 100, .h = 80}));

        fixture.port.workspace_switches.erase(1);
        fixture.frame(1, 0.05);
        CHECK(fixture.module.active(handle));
        CHECK(fixture.probe().projected.size() == projectsBefore + 1);
        CHECK(detail::same_box(fixture.port.windows.at(1).body, bypassDrive));
    }

    void mapped_lifecycle_rehome_and_physical_failure_are_owner_scoped() {
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.frame();
            const auto handle = fixture.handle();
            fixture.probe().drive_body = {.x = 120, .y = 110, .w = 120, .h = 90};
            fixture.frame();
            const auto observationsBeforeRehome = fixture.probe().observed.size();
            auto &window = fixture.port.windows.at(1);
            window.monitor = 2;
            window.screen = fixture.port.monitors.at(2).screen;
            window.work_area = fixture.port.monitors.at(2).work_area;
            fixture.frame(2);
            CHECK(!fixture.module.active(handle));
            CHECK(detail::same_box(window.body, Box{.x = 100, .y = 100, .w = 100, .h = 80}));
            CHECK(fixture.probe().observed.size() == observationsBeforeRehome);
        }
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.frame();
            const auto handle = fixture.handle();
            fixture.probe().drive_body = {.x = 120, .y = 110, .w = 120, .h = 90};
            fixture.frame();
            const auto observationsBeforeScaleChange = fixture.probe().observed.size();
            fixture.port.monitors.at(1).scale = 1.5;
            fixture.port.windows.at(1).scale = 1.5;
            fixture.frame();
            CHECK(!fixture.module.active(handle));
            CHECK(detail::same_box(
                fixture.port.windows.at(1).body, Box{.x = 100, .y = 100, .w = 100, .h = 80}));
            CHECK(fixture.probe().observed.size() == observationsBeforeScaleChange);
        }
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.frame();
            const auto handle = fixture.handle();
            const Box goal{.x = 100, .y = 100, .w = 100, .h = 80};
            fixture.probe().drive_body = {.x = 120, .y = 110, .w = 120, .h = 90};
            fixture.frame();

            FakeCanvas canvas;
            const FakeCanvas::Image image{.id = 73};
            fixture.port.scheduled.clear();
            fixture.module.fail_mapped_lifecycle(handle, 2);
            CHECK(fixture.module.active(handle));
            CHECK(fixture.port.scheduled.empty());
            CHECK(fixture.module.draw(
                handle, {.canvas = &canvas, .image = &image, .real_pass = false, .monitor = 1}));
            CHECK(fixture.module.draw(
                handle, {.canvas = &canvas, .image = &image, .real_pass = true, .monitor = 2}));
            CHECK(fixture.module.active(handle));

            const auto observationsBeforeOwnerTick = fixture.probe().observed.size();
            fixture.frame();
            CHECK(fixture.module.active(handle));
            CHECK(fixture.probe().observed.size() == observationsBeforeOwnerTick + 1);

            fixture.port.scheduled.clear();
            fixture.module.fail_mapped_lifecycle(handle, 1);
            CHECK(fixture.module.active(handle));
            CHECK(std::ranges::find(fixture.port.scheduled, 1) != fixture.port.scheduled.end());
            const auto drawsBeforeFailedOwner = canvas.draws.size();
            CHECK(!fixture.module.draw(
                handle, {.canvas = &canvas, .image = &image, .real_pass = true, .monitor = 1}));
            CHECK(canvas.draws.size() == drawsBeforeFailedOwner);

            const auto observationsBeforeRetire = fixture.probe().observed.size();
            fixture.frame();
            CHECK(!fixture.module.active(handle));
            CHECK(detail::same_box(fixture.port.windows.at(1).body, goal));
            CHECK(fixture.probe().observed.size() == observationsBeforeRetire);
        }
    }

    void mapped_lifecycle_draw_requires_exact_physical_source() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto handle = fixture.handle();
        fixture.probe().drive_body = {.x = 120, .y = 110, .w = 120, .h = 90};
        fixture.frame();
        const auto source = detail::source_device(fixture.port.windows.at(1));
        CHECK(detail::same_box(source, fixture.port.windows.at(1).capture));

        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 74};
        const Draw<FakeCanvas> owner{
            .canvas = &canvas, .image = &image, .source = source, .real_pass = true, .monitor = 1};
        CHECK(fixture.module.draw(handle, owner));
        CHECK(fixture.probe().draws.size() == 1);
        if (!fixture.probe().draws.empty()) {
            const auto &received = fixture.probe().draws.back();
            CHECK(received.real_pass);
            CHECK(received.monitor == 1 && received.window == 1);
            CHECK(detail::same_box(received.source, source));
        }

        auto zero_monitor = owner;
        zero_monitor.monitor = 0;
        CHECK(fixture.module.draw(handle, zero_monitor));
        CHECK(fixture.probe().draws.size() == 2);
        if (fixture.probe().draws.size() >= 2) {
            CHECK(!fixture.probe().draws.back().real_pass);
        }

        auto replay = owner;
        replay.real_pass = false;
        CHECK(fixture.module.draw(handle, replay));
        CHECK(fixture.probe().draws.size() == 3);
        if (fixture.probe().draws.size() >= 3) {
            CHECK(!fixture.probe().draws.back().real_pass);
        }
        CHECK(fixture.module.active(handle));
    }
    void mapped_lifecycle_accepts_pass_bound_source_before_shadow_reposition() {
        enum class Change { Shadow, NoReceipt, WrongReceipt, Body, Protection };
        for (const auto change : {Change::Shadow,
                 Change::NoReceipt,
                 Change::WrongReceipt,
                 Change::Body,
                 Change::Protection}) {
            LifecycleFixture fixture;
            auto &monitor = fixture.port.monitors.at(1);
            monitor.screen = monitor.work_area = {0, 0, 1464, 855};
            fixture.window();
            auto &current = fixture.port.windows.at(1);
            current.body = current.goal_body = {250, 170, 700, 430};
            current.capture = {248, 168, 704, 434};
            fixture.frame();
            const auto handle = fixture.handle();
            auto queued = current;
            current.capture = {236, 156, 728, 458};
            if (change == Change::WrongReceipt) queued.capture.x += 1;
            if (change == Change::Body) current.body.x += 1;
            if (change == Change::Protection) current.no_screen_share = true;
            FakeCanvas canvas;
            const FakeCanvas::Image image{.id = 75};
            Draw<FakeCanvas> owner{.canvas = &canvas,
                .image = &image,
                .source = {248, 168, 704, 434},
                .real_pass = true,
                .monitor = 1,
                .queued_source = change == Change::NoReceipt ? nullptr : &queued};
            CHECK(fixture.module.draw(handle, owner) == (change == Change::Shadow));
            if (change == Change::Shadow) {
                fixture.frame();
                owner.source = detail::source_device(current);
                owner.queued_source = nullptr;
                CHECK(fixture.module.draw(handle, owner));
            }
        }
    }
    void mapped_capture_requires_admitted_actual_source_without_revoking_owner() {
        enum class Change {
            None,
            Source,
            Body,
            Workspace,
            Protection,
            Scale,
            Transform,
            Output,
            Desktop,
            DuringDraw
        };
        for (const bool pending : {false, true}) {
            for (const auto change : {Change::None,
                     Change::Source,
                     Change::Body,
                     Change::Workspace,
                     Change::Protection,
                     Change::Scale,
                     Change::Transform,
                     Change::Output,
                     Change::Desktop,
                     Change::DuringDraw}) {
                LifecycleFixture fixture;
                fixture.policy.close_available = true;
                fixture.module.configure(fixture.policy);
                fixture.window();
                fixture.probe().capture_projection = true;
                fixture.probe().owner_pending = pending;
                fixture.probe().publish_projected_work = pending;
                fixture.frame();
                const auto handle = fixture.handle();
                auto &actual = fixture.port.windows.at(1);
                const auto original = actual;
                auto untrusted_queued = original;
                untrusted_queued.capture.x += 17;
                FakeCanvas canvas;
                canvas.pass_kind = PassKind::WorkspaceSource;
                const FakeCanvas::Image image{.id = 76};
                Draw<FakeCanvas> capture{.canvas = &canvas,
                    .image = &image,
                    .source = detail::source_device(original),
                    .real_pass = true,
                    .monitor = 1,
                    .queued_source = &untrusted_queued};
                switch (change) {
                    case Change::None:
                        break;
                    case Change::Source:
                        capture.source.x += 1;
                        break;
                    case Change::Body:
                        actual.body.x += 1;
                        break;
                    case Change::Workspace:
                        actual.workspace += 1;
                        break;
                    case Change::Protection:
                        actual.no_screen_share = true;
                        break;
                    case Change::Scale:
                        capture.scale = 2;
                        break;
                    case Change::Transform:
                        capture.output_transform = 1;
                        break;
                    case Change::Output:
                        fixture.port.monitors.at(1).screen.w -= 1;
                        break;
                    case Change::Desktop:
                        capture.includes_desktop_pixels = true;
                        break;
                    case Change::DuringDraw:
                        fixture.log().during_draw = [&] { actual.no_screen_share = true; };
                        break;
                }
                const bool accepted = fixture.module.draw(handle, capture);
                CHECK(accepted == (change == Change::None));
                CHECK(fixture.module.active(handle));
                CHECK(fixture.probe().captured_observation.has_value() ==
                      (change == Change::None || change == Change::DuringDraw));
                if (fixture.probe().captured_observation) {
                    const auto &received = *fixture.probe().captured_observation;
                    CHECK(detail::same_observation(received, original));
                    CHECK(received.output_transform == original.output_transform);
                    CHECK(detail::same_box(detail::source_device(received), capture.source));
                }
                actual = original;
                fixture.log().during_draw = {};
                fixture.port.monitors.at(1).screen = original.screen;
                canvas.pass_kind = PassKind::Live;
                const Draw<FakeCanvas> owner{.canvas = &canvas,
                    .image = &image,
                    .source = detail::source_device(original),
                    .real_pass = true,
                    .monitor = 1};
                CHECK(fixture.module.draw(handle, owner));
                CHECK(fixture.module.active(handle));
            }
        }
    }

    void mapped_worker_pending_owner_requires_close_snapshot_hook() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.probe().worker_enabled = true;
        fixture.probe().publish_projected_work = true;
        fixture.probe().owner_pending = true;
        fixture.frame();
        CHECK(!fixture.port.transformers.contains(1));
        CHECK(fixture.probe().projected.size() == 1);
        CHECK(fixture.probe().authorizations == 0);
        CHECK(fixture.log().ends == 1 && fixture.log().last_end == End::Interrupted);
    }

    void blank_close_reacquires_after_warp_reentry() {
        for (const bool replace : {false, true}) {
            LifecycleFixture fixture;
            fixture.port.allow_drawn_worker_close = true;
            fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.window();
            fixture.probe().worker_enabled = true;
            fixture.probe().publish_projected_work = true;
            fixture.probe().owner_pending = true;
            fixture.probe().drive_body = Box{.x = 120, .y = 100, .w = 100, .h = 80};
            fixture.frame();
            const auto original = fixture.handle();
            bool called = false;
            fixture.port.during_warp = [&](WindowId id) {
                if (id != 1 || called) return;
                called = true;
                if (replace) {
                    fixture.module.unmap(1);
                    fixture.module.track(1);
                } else {
                    for (WindowId other = 2; other != 40; ++other) fixture.window(other, 1, false);
                }
            };
            fixture.module.close(1, fixture.port.now);
            fixture.port.during_warp = {};
            CHECK(called);
            if (replace) {
                CHECK(!fixture.module.pending_for(1));
                CHECK(!fixture.module.active(original));
                CHECK(fixture.log().ends == 1);
            } else {
                CHECK(fixture.module.pending_for(1) == original);
                CHECK(fixture.module.active(original));
                CHECK(fixture.log().ends == 0);
            }
        }
    }

    void mapped_retirement_reacquires_after_observe_reentry() {
        for (const bool projectFailure : {false, true}) {
            for (const bool replace : {false, true}) {
                LifecycleFixture fixture;
                fixture.window();
                fixture.frame();
                const auto original = fixture.handle();
                fixture.probe().drive_body = Box{.x = 120, .y = 100, .w = 100, .h = 80};
                fixture.frame();
                if (projectFailure)
                    fixture.probe().fail_project = true;
                else
                    fixture.port.windows.at(1).no_screen_share = true;
                bool armed = false, called = false;
                fixture.port.during_detach = [&](WindowId id) {
                    if (id == 1) armed = true;
                };
                fixture.port.during_observe = [&](WindowId id) {
                    if (id != 1 || !armed || called) return;
                    called = true;
                    if (replace) {
                        fixture.module.unmap(1);
                        fixture.module.track(1);
                    } else {
                        for (WindowId other = 2; other != 40; ++other)
                            fixture.window(other, 1, false);
                    }
                };
                fixture.frame();
                fixture.port.during_observe = {};
                fixture.port.during_detach = {};
                CHECK(armed && called);
                CHECK(!fixture.module.active(original));
                CHECK(fixture.log().ends == 1);
                CHECK(!fixture.module.pending_for(1));
                fixture.probe().fail_project = false;
                fixture.probe().drive_body.reset();
                fixture.port.windows.at(1).no_screen_share = false;
                fixture.port.windows.at(1).animating_in = false;
                const auto starts = fixture.probe().starts;
                fixture.frame();
                CHECK(fixture.probe().starts == starts);
                CHECK(fixture.log().ends == 1);
            }
        }
    }

    void mapped_worker_pending_owner_cancels_to_blank_close() {
        for (const auto &[bestEffort, acceptCapture] :
            {std::pair{false, false}, {false, true}, {true, false}, {true, true}}) {
            LifecycleFixture fixture;
            fixture.port.allow_drawn_worker_close = bestEffort;
            // Blank-close ownership requires the host's snapshot hook even
            // when the ordinary closing animation is disabled.
            fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.window();
            fixture.probe().worker_enabled = true;
            fixture.probe().publish_projected_work = true;
            fixture.probe().owner_pending = true;
            fixture.frame();
            const auto handle = fixture.handle();
            CHECK(fixture.probe().authorizations == 1);
            CHECK(fixture.state(handle)->worker_lease);

            FakeCanvas canvas;
            const FakeCanvas::Image image{.id = 87};
            const Draw<FakeCanvas> owner{.canvas = &canvas,
                .image = &image,
                .source = detail::source_device(fixture.port.windows.at(1)),
                .real_pass = true,
                .monitor = 1};
            auto replay = owner;
            replay.real_pass = false;
            CHECK(!fixture.module.draw(handle, replay));
            auto other_monitor = owner;
            other_monitor.monitor = 2;
            CHECK(!fixture.module.draw(handle, other_monitor));
            auto desktop = owner;
            desktop.includes_desktop_pixels = true;
            CHECK(!fixture.module.draw(handle, desktop));
            canvas.rendering_capture = true;
            CHECK(!fixture.module.draw(handle, owner));
            canvas.rendering_capture = false;
            CHECK(fixture.module.draw(handle, owner));
            CHECK(fixture.probe().draws.empty());
            CHECK(canvas.draws.empty());
            CHECK(fixture.state(handle)->worker_lease);

            fixture.module.close(1, fixture.port.now);
            CHECK(fixture.probe().worker_revocations == 1);
            CHECK(!fixture.state(handle)->worker_lease);
            CHECK(fixture.module.pending_for(1) == handle);
            CHECK(!fixture.port.transformers.contains(1));
            CHECK(fixture.log().closes == 0);
            // A property refresh can happen before the native snapshot binds,
            // even though ordinary plugin Close animations are disabled.
            CHECK(!fixture.policy.closing);
            fixture.module.configure(fixture.policy);
            CHECK(fixture.module.pending_for(1) == handle);

            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 87,
                .monitor = 1,
                .workspace = 1,
                .native_box = {.x = 95, .y = 95, .w = 110, .h = 90},
                .image_size = {.x = 110, .y = 90},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            fade.no_screen_share = !acceptCapture;
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            fixture.module.bind_fadeout(1, fade, image);
            CHECK(!fixture.module.active(handle));
            CHECK(fixture.module.suppresses(fade.fadeout) == acceptCapture);
            CHECK(fixture.port.suppressed.contains(fade.fadeout) == acceptCapture);
            CHECK(fixture.log().close_initializations == 0);
            CHECK(fixture.probe().authorizations == 1);
            fixture.module.configure(fixture.policy);
            CHECK(fixture.module.suppresses(fade.fadeout) == acceptCapture);
            CHECK(fixture.port.suppressed.contains(fade.fadeout) == acceptCapture);
            fixture.module.reload();
            fixture.module.configure(fixture.policy);
            CHECK(fixture.module.suppresses(fade.fadeout) == acceptCapture);
            CHECK(fixture.port.suppressed.contains(fade.fadeout) == acceptCapture);
            fixture.module.native_finished(fade.fadeout);
            CHECK(!fixture.module.suppresses(fade.fadeout));
            CHECK(!fixture.port.suppressed.contains(fade.fadeout));
        }
        // Once an actual pose has replaced the transparent owner, closing must
        // take the ordinary close path rather than claiming a blank snapshot.
        LifecycleFixture visible;
        visible.policy.closing = true;
        visible.policy.close_available = true;
        visible.module.configure(visible.policy);
        visible.window();
        visible.probe().worker_enabled = true;
        visible.probe().publish_projected_work = true;
        visible.probe().owner_pending = true;
        visible.frame();
        const auto handle = visible.handle();
        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 88};
        const Draw<FakeCanvas> owner{.canvas = &canvas,
            .image = &image,
            .source = detail::source_device(visible.port.windows.at(1)),
            .real_pass = true,
            .monitor = 1};
        CHECK(visible.module.draw(handle, owner));
        visible.probe().owner_pending = false;
        visible.frame();
        CHECK(visible.module.draw(handle, owner));
        CHECK(visible.probe().draws.size() == 1);
        visible.module.close(1, visible.port.now);
        CHECK(visible.probe().worker_revocations == 1);
        CHECK(visible.log().closes == 1);
        CHECK(visible.module.pending_for(1) == handle);
    }

    void lifecycle_recentered_close_requires_certified_paint() {
        for (unsigned trial = 0; trial < 4; ++trial) {
            LifecycleFixture fixture;
            fixture.policy.closing = true;
            fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.probe().recenter_close = true;
            fixture.window(1, 1, false);
            fixture.module.close(1, fixture.port.now);
            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 88,
                .monitor = 1,
                .workspace = 1,
                .native_box = {.x = 0, .y = 0, .w = 800, .h = 600},
                .image_size = {.x = 800, .y = 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            if (trial != 0) {
                fade.snapshot_paint =
                    CloseSnapshotPaint{.source_device = {.x = 95, .y = 95, .w = 110, .h = 90},
                        .bounds_device = trial == 2 ? Box{94, 95, 111, 90} : Box{95, 95, 110, 90}};
            }
            if (trial == 3) fade.no_screen_share = true;
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            fixture.module.bind_fadeout(1, fade, {.id = 88});
            CHECK(fixture.module.suppresses(fade.fadeout) == (trial == 1));
        }
    }

    void retained_close_recenter_separates_sampling_and_presentation() {
        enum class Route { Lifecycle, Plain, FirstFrameFault };
        for (const auto route : {Route::Lifecycle, Route::Plain, Route::FirstFrameFault}) {
            LifecycleFixture fixture;
            fixture.policy.closing = fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            const bool lifecycle = route == Route::Lifecycle;
            fixture.probe().lifecycle_close = lifecycle;
            fixture.probe().retained_recenter = RetainedCloseRecenter::Required;
            fixture.window(1, 1, false);
            auto &window = fixture.port.windows.at(1);
            window.capture.x = 95.25;
            window.capture.y = 95.5;
            window.scale = 1.25;
            fixture.port.monitors.at(1).scale = window.scale;
            fixture.module.close(1, fixture.port.now);
            const auto handle = fixture.module.pending_for(1);
            CHECK(handle);
            if (!handle) continue;
            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 88,
                .monitor = 1,
                .workspace = 1,
                .native_box = {132, 143, 110, 90},
                .image_size = {1000, 750},
                .scale = 1.25,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            fixture.module.bind_fadeout(1, fade, {.id = 88});
            const auto view = fixture.module.dying_view_for(fade.fadeout);
            CHECK(view && view->retained_close_recenter && view->staged.has_value() == lifecycle);
            if (!view || view->staged.has_value() != lifecycle) continue;

            const Box source{119.0625, 119.375, 137.5, 112.5};
            const Box centered{431.25, 318.75, 137.5, 112.5};
            CHECK(detail::same_box(fixture.state(*handle)->retained_source, source));
            CHECK(detail::same_box(view->render_box, centered));
            const auto nativeAllowed = [&] {
                return close_association_valid(fixture.module,
                    fixture.port,
                    std::optional<Handle>{},
                    fade.fadeout,
                    fade.fadeout,
                    true,
                    [](const auto &) { return false; });
            };
            CHECK(!view->committed && nativeAllowed());

            if (route == Route::FirstFrameFault) {
                fixture.module.confirm_public_close_presented(*handle, fixture.port.now, false);
                CHECK(!fixture.module.dying_view_for(fade.fadeout) && nativeAllowed());
                continue;
            }
            if (lifecycle) {
                CHECK(!fixture.module.lifecycle_close_receipt_valid(
                    *handle, fade.fadeout, *view->staged, false));
                CHECK(fixture.module.confirm_lifecycle_close_presented(
                    *handle, fade.fadeout, view->staged->revision, fixture.port.now));
                CHECK(fixture.module.lifecycle_close_receipt_valid(
                    *handle, fade.fadeout, *view->staged, false));
            } else {
                fixture.module.confirm_public_close_presented(*handle, fixture.port.now, true);
            }
            CHECK(!nativeAllowed());
            fixture.port.fadeouts.at(fade.fadeout).alive = false;
            fixture.frame();
            const auto retained = fixture.module.dying_view_for(fade.fadeout);
            CHECK(retained && detail::same_box(retained->render_box, centered));

            fixture.port.fadeouts.at(fade.fadeout).no_screen_share = true;
            if (lifecycle) {
                CHECK(!fixture.module.lifecycle_close_receipt_valid(
                    *handle, fade.fadeout, *view->staged, false));
            }
            fixture.frame();
            CHECK(!fixture.module.dying_view_for(fade.fadeout));
            CHECK(!fixture.module.suppresses(fade.fadeout) &&
                  !fixture.port.suppressed.contains(fade.fadeout));
        }
    }

    void retained_close_recenter_requirements_control_blurred_admission() {
        for (const auto mode : {RetainedCloseRecenter::Required, RetainedCloseRecenter::Optional}) {
            LifecycleFixture fixture;
            fixture.policy.closing = fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.probe().retained_recenter = mode;
            fixture.log().blur_safe = true;
            fixture.probe().native_close_blur = true;
            fixture.window(1, 1, false);
            fixture.module.close(1, fixture.port.now);
            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 88,
                .monitor = 1,
                .workspace = 1,
                .native_box = {95, 95, 110, 90},
                .image_size = {800, 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true,
                .pre_blur = true,
                .pre_blur_info =
                    ClosePreBlur{.box = {95, 95, 110, 90}, .rounding_power = 2, .alpha = 1}};
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            fixture.module.bind_fadeout(1, fade, {.id = 88});
            const auto view = fixture.module.dying_view_for(fade.fadeout);
            if (mode == RetainedCloseRecenter::Required) {
                CHECK(!view && !fixture.module.suppresses(fade.fadeout));
            } else {
                CHECK(view && view->staged && !view->retained_close_recenter);
                if (view && view->staged) {
                    const Box fixed{95, 95, 110, 90};
                    CHECK(detail::same_box(view->staged->presentation, fixed));
                }
            }
        }
    }

    void retained_close_recenter_rejects_clipped_source() {
        for (const auto mode : {RetainedCloseRecenter::Required, RetainedCloseRecenter::Optional}) {
            LifecycleFixture fixture;
            fixture.policy.closing = fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.probe().retained_recenter = mode;
            fixture.probe().partial_close_source = true;
            fixture.window(1, 1, false);
            fixture.port.windows.at(1).capture.x = -5;
            fixture.module.close(1, fixture.port.now);
            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 88,
                .monitor = 1,
                .workspace = 1,
                .native_box = {0, 0, 800, 600},
                .image_size = {800, 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            fixture.module.bind_fadeout(1, fade, {.id = 88});
            const auto view = fixture.module.dying_view_for(fade.fadeout);
            if (mode == RetainedCloseRecenter::Required) {
                CHECK(!view && !fixture.module.suppresses(fade.fadeout));
            } else {
                CHECK(view && !view->retained_close_recenter && view->staged);
                if (view && view->staged) {
                    CHECK(detail::same_box(view->source_device, Box{-5, 95, 110, 90}));
                    CHECK(detail::same_box(view->staged->presentation, view->source_device));
                }
            }
        }
    }

    void required_posed_close_blur_rejects_denial_and_revocation() {
        enum class Route {
            Missing,
            ZeroAlpha,
            InvalidShape,
            InvalidRadius,
            Disabled,
            Expired,
            Lost
        };
        for (const auto route : {Route::Missing,
                 Route::ZeroAlpha,
                 Route::InvalidShape,
                 Route::InvalidRadius,
                 Route::Disabled,
                 Route::Expired,
                 Route::Lost}) {
            LifecycleFixture fixture;
            fixture.policy.closing = fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.log().blur_safe = true;
            fixture.probe().requires_posed_blur = true;
            fixture.window(1, 1, false);
            fixture.module.close(1, fixture.port.now);
            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 88,
                .monitor = 1,
                .workspace = 1,
                .native_box = {95, 95, 110, 90},
                .image_size = {800, 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true,
                .pre_blur = route != Route::Missing};
            if (fade.pre_blur)
                fade.pre_blur_info = ClosePreBlur{.box = fade.native_box,
                    .round = route == Route::InvalidRadius ? hyprimate::CornerRadii{1, 2, -1, 3}
                                                           : hyprimate::CornerRadii{},
                    .rounding_power = route == Route::InvalidShape ? .5F : 2.F,
                    .alpha = route == Route::ZeroAlpha ? 0.F : .8F};
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            fixture.module.bind_fadeout(1, fade, {.id = 88});
            const auto view = fixture.module.dying_view_for(fade.fadeout);
            if (route == Route::Missing || route == Route::ZeroAlpha ||
                route == Route::InvalidShape || route == Route::InvalidRadius) {
                CHECK(!view && !fixture.module.suppresses(fade.fadeout));
                continue;
            }
            CHECK(view && view->staged && view->staged->pre_blur == fade.pre_blur_info);
            if (!view || !view->staged) continue;
            const auto handle = view->handle;
            CHECK(fixture.module.confirm_lifecycle_close_presented(
                handle, fade.fadeout, view->staged->revision, fixture.port.now));
            CHECK(fixture.module.lifecycle_close_receipt_valid(
                handle, fade.fadeout, *view->staged, false));
            if (route == Route::Lost)
                fixture.port.fadeouts.erase(fade.fadeout);
            else if (route == Route::Expired)
                fixture.port.fadeouts.at(fade.fadeout).alive = false;
            else
                fixture.port.fadeouts.at(fade.fadeout).pre_blur = false;
            CHECK(!fixture.module.lifecycle_close_receipt_valid(
                handle, fade.fadeout, *view->staged, false));
            fixture.frame();
            CHECK(!fixture.module.dying_view_for(fade.fadeout) &&
                  !fixture.module.suppresses(fade.fadeout));
        }
    }

    void lifecycle_native_close_blur_damages_old_new_and_terminal_boxes() {
        for (const bool nativeBlur : {false, true}) {
            LifecycleFixture fixture;
            fixture.policy.closing = true;
            fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.log().blur_safe = true;
            fixture.probe().native_close_blur = nativeBlur;
            fixture.window(1, 1, false);
            fixture.module.close(1, fixture.port.now);
            const ClosePreBlur initialPreBlur{.box = {500, 400, 40, 30},
                .round = {8, 3, 6, 1},
                .rounding_power = 2.25F,
                .xray = false,
                .alpha = .8F};
            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 86,
                .monitor = 1,
                .workspace = 1,
                .native_box = {.x = 95, .y = 95, .w = 110, .h = 90},
                .image_size = {.x = 800, .y = 600},
                .scale = 1,
                .window_rounding = {6, 2, 4, 0},
                .window_rounding_power = 1.75F,
                .alpha = 1,
                .alive = true,
                .image_available = true,
                .pre_blur = true,
                .pre_blur_info = initialPreBlur};
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            fixture.module.bind_fadeout(1, fade, {.id = 86});
            CHECK(fixture.module.suppresses(fade.fadeout));
            auto view = fixture.module.dying_view_for(fade.fadeout);
            CHECK(view && view->native_close_blur == nativeBlur);
            CHECK(view && view->window_rounding == fade.window_rounding);
            CHECK(damaged(fixture, initialPreBlur.box) == nativeBlur);
            if (!view || !view->staged) continue;
            const auto handle = view->handle;
            const Box sourceDevice = view->source_device;
            const auto firstPose = *view->staged;
            CHECK(firstPose.pre_blur == std::optional{initialPreBlur});
            CHECK(detail::same_box(firstPose.presentation, sourceDevice));
            CHECK(fixture.module.lifecycle_close_receipt_valid(
                handle, fade.fadeout, firstPose, true));
            CHECK(fixture.module.confirm_lifecycle_close_presented(
                handle, fade.fadeout, firstPose.revision, fixture.port.now));

            fixture.frame();
            view = fixture.module.dying_view_for(fade.fadeout);
            CHECK(view && view->staged && view->committed);
            if (!view || !view->staged || !view->committed) continue;
            const auto stagedBeforeChange = *view->staged;
            const auto committedBeforeChange = *view->committed;
            CHECK(stagedBeforeChange.pre_blur == std::optional{initialPreBlur});
            CHECK(committedBeforeChange.pre_blur == std::optional{initialPreBlur});
            CHECK(detail::same_box(view->source_device, sourceDevice));
            CHECK(detail::same_box(stagedBeforeChange.presentation, sourceDevice));
            CHECK(fixture.module.lifecycle_close_receipt_valid(
                handle, fade.fadeout, stagedBeforeChange, true));
            CHECK(fixture.module.lifecycle_close_receipt_valid(
                handle, fade.fadeout, committedBeforeChange, false));

            fixture.port.damage_log.clear();
            const Box oldBox = initialPreBlur.box;
            const Box movedBox{550, 420, 30, 20};
            const ClosePreBlur movedPreBlur{.box = movedBox,
                .round = {3, 7, 1, 4},
                .rounding_power = 1.5F,
                .xray = true,
                .alpha = .35F};
            const ClosePreBlur reenabledPreBlur{.box = {580, 440, 24, 18},
                .round = {2, 0, 5, 1},
                .rounding_power = 3.0F,
                .xray = false,
                .alpha = .25F};
            auto &live_fadeout = fixture.port.fadeouts.at(fade.fadeout);
            live_fadeout.native_box = {.x = 105, .y = 105, .w = 70, .h = 60};
            live_fadeout.pre_blur_info = movedPreBlur;
            CHECK(!fixture.module.lifecycle_close_receipt_valid(
                handle, fade.fadeout, stagedBeforeChange, true));
            CHECK(!fixture.module.lifecycle_close_receipt_valid(
                handle, fade.fadeout, committedBeforeChange, false));
            const auto ticksBeforeChange = fixture.probe().observed.size();
            fixture.frame();
            CHECK(fixture.probe().observed.size() == ticksBeforeChange + 1);
            CHECK(damaged(fixture, oldBox) == nativeBlur);
            CHECK(damaged(fixture, movedBox) == nativeBlur);

            view = fixture.module.dying_view_for(fade.fadeout);
            CHECK(view && view->staged && view->committed);
            if (view && view->staged && view->committed) {
                const ClosePreBlur posedPreBlur{.box = initialPreBlur.box,
                    .round = initialPreBlur.round,
                    .rounding_power = initialPreBlur.rounding_power,
                    .xray = movedPreBlur.xray,
                    .alpha = initialPreBlur.alpha};
                CHECK(view->staged->pre_blur ==
                      (nativeBlur ? std::optional{movedPreBlur} : std::optional{posedPreBlur}));
                CHECK(view->committed->pre_blur == std::optional{initialPreBlur});
                CHECK(detail::same_box(view->source_device, sourceDevice));
                CHECK(detail::same_box(view->staged->presentation, sourceDevice));
                CHECK(!fixture.module.lifecycle_close_receipt_valid(
                    handle, fade.fadeout, stagedBeforeChange, true));
                CHECK(!fixture.module.lifecycle_close_receipt_valid(
                    handle, fade.fadeout, committedBeforeChange, false));
                CHECK(fixture.module.lifecycle_close_receipt_valid(
                    handle, fade.fadeout, *view->staged, true));

                const auto enabledPose = *view->staged;
                live_fadeout.pre_blur = false;
                CHECK(!fixture.module.lifecycle_close_receipt_valid(
                    handle, fade.fadeout, enabledPose, true));
                CHECK(!fixture.module.lifecycle_close_receipt_valid(
                    handle, fade.fadeout, committedBeforeChange, false));
                fixture.frame();
                view = fixture.module.dying_view_for(fade.fadeout);
                CHECK(view && view->staged && view->committed);
                if (view && view->staged && view->committed) {
                    CHECK(!view->staged->pre_blur);
                    CHECK(fixture.module.suppresses(fade.fadeout));
                    CHECK(fixture.module.lifecycle_close_receipt_valid(
                        handle, fade.fadeout, *view->staged, true));
                    const auto disabledPose = *view->staged;
                    CHECK(!fixture.module.lifecycle_close_receipt_valid(
                        handle, fade.fadeout, *view->committed, false));

                    live_fadeout.pre_blur = true;
                    live_fadeout.pre_blur_info = reenabledPreBlur;
                    CHECK(!fixture.module.lifecycle_close_receipt_valid(
                        handle, fade.fadeout, disabledPose, true));
                    const auto ticksBeforeReenable = fixture.probe().observed.size();
                    fixture.frame();
                    CHECK(fixture.probe().observed.size() == ticksBeforeReenable + 1);
                    view = fixture.module.dying_view_for(fade.fadeout);
                    CHECK(view && view->staged && view->committed);
                    if (view && view->staged && view->committed) {
                        const ClosePreBlur posedReenabled{.box = initialPreBlur.box,
                            .round = initialPreBlur.round,
                            .rounding_power = initialPreBlur.rounding_power,
                            .xray = reenabledPreBlur.xray,
                            .alpha = initialPreBlur.alpha};
                        CHECK(
                            view->staged->pre_blur == (nativeBlur ? std::optional{reenabledPreBlur}
                                                                  : std::optional{posedReenabled}));
                        CHECK(fixture.module.lifecycle_close_receipt_valid(
                            handle, fade.fadeout, *view->staged, true));
                        CHECK(!fixture.module.lifecycle_close_receipt_valid(
                            handle, fade.fadeout, disabledPose, true));
                        // Restoring the identical posed policy permits the old safe pose;
                        // the native-unwarped rectangle still differs from its receipt.
                        CHECK(fixture.module.lifecycle_close_receipt_valid(
                                  handle, fade.fadeout, *view->committed, false) == !nativeBlur);
                    }
                }
            }

            fixture.port.damage_log.clear();
            fixture.port.fadeouts.at(fade.fadeout).no_screen_share = true;
            fixture.frame();
            CHECK(!fixture.module.suppresses(fade.fadeout));
            CHECK(damaged(fixture, reenabledPreBlur.box) == nativeBlur);
        }

        LifecycleFixture denied;
        denied.policy.closing = true;
        denied.policy.close_available = true;
        denied.module.configure(denied.policy);
        denied.log().blur_safe = true;
        denied.probe().native_close_blur = true;
        denied.window(1, 1, false);
        denied.module.close(1, denied.port.now);
        FadeoutFacts fade{.now = denied.port.now,
            .fadeout = 85,
            .monitor = 1,
            .workspace = 1,
            .native_box = {95, 95, 110, 90},
            .image_size = {800, 600},
            .scale = 1,
            .alpha = 1,
            .alive = true,
            .image_available = true,
            .pre_blur = true};
        denied.port.fadeouts.emplace(fade.fadeout, fade);
        denied.module.bind_fadeout(1, fade, {.id = 85});
        CHECK(!denied.module.suppresses(fade.fadeout));
    }

    void lifecycle_native_close_blur_tracks_live_metadata_before_first_presentation() {
        for (const bool nativeBlurValue : {false, true}) {
            LifecycleFixture fixture;
            fixture.policy.closing = true;
            fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.log().blur_safe = true;
            fixture.probe().native_close_blur = nativeBlurValue;
            fixture.window(1, 1, false);
            fixture.module.close(1, fixture.port.now);
            const ClosePreBlur initialPreBlur{.box = {500, 400, 40, 30},
                .round = 8,
                .rounding_power = 2.25F,
                .xray = false,
                .alpha = .8F};
            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 86,
                .monitor = 1,
                .workspace = 1,
                .native_box = {.x = 95, .y = 95, .w = 110, .h = 90},
                .image_size = {.x = 800, .y = 600},
                .scale = 1,
                .window_rounding = 6,
                .window_rounding_power = 1.75F,
                .alpha = 1,
                .alive = true,
                .image_available = true,
                .pre_blur = true,
                .pre_blur_info = initialPreBlur};
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            fixture.module.bind_fadeout(1, fade, {.id = 86});
            CHECK(fixture.module.suppresses(fade.fadeout));
            auto view = fixture.module.dying_view_for(fade.fadeout);
            CHECK(view && view->native_close_blur == nativeBlurValue && view->staged);
            if (!view || !view->staged) continue;
            const auto handle = view->handle;
            const auto prepared = *view->staged;
            CHECK(prepared.pre_blur == std::optional{initialPreBlur});

            // The host pre-blur moves before any presentation is confirmed: the
            // prepared receipt is stale, but a freshly prepared staged pose must
            // track it (native rectangle/alpha) or keep the pinned posed shape
            // with only xray current, and must still confirm.
            const ClosePreBlur movedPreBlur{.box = {550, 420, 30, 20},
                .round = 3,
                .rounding_power = 1.5F,
                .xray = true,
                .alpha = .35F};
            fixture.port.fadeouts.at(fade.fadeout).pre_blur_info = movedPreBlur;
            CHECK(!fixture.module.lifecycle_close_receipt_valid(
                handle, fade.fadeout, prepared, true));

            fixture.frame();
            view = fixture.module.dying_view_for(fade.fadeout);
            CHECK(view && view->staged);
            if (!view || !view->staged) continue;
            const ClosePreBlur expectedPreBlur =
                nativeBlurValue ? movedPreBlur
                                : ClosePreBlur{.box = initialPreBlur.box,
                                      .round = initialPreBlur.round,
                                      .rounding_power = initialPreBlur.rounding_power,
                                      .xray = movedPreBlur.xray,
                                      .alpha = initialPreBlur.alpha};
            CHECK(view->staged->pre_blur == std::optional{expectedPreBlur});
            CHECK(fixture.module.lifecycle_close_receipt_valid(
                handle, fade.fadeout, *view->staged, true));
            CHECK(fixture.module.confirm_lifecycle_close_presented(
                handle, fade.fadeout, view->staged->revision, fixture.port.now));
            CHECK(!fixture.module.lifecycle_close_receipt_valid(
                handle, fade.fadeout, prepared, true));
        }

        // A pre-blur disable before the first presentation is likewise not frozen
        // into the first receipt, for either policy: the prepared receipt rejects,
        // the freshly prepared staged pose has no blur mask, and it can confirm.
        for (const bool nativeBlurValue : {false, true}) {
            LifecycleFixture fixture;
            fixture.policy.closing = true;
            fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.log().blur_safe = true;
            fixture.probe().native_close_blur = nativeBlurValue;
            fixture.window(1, 1, false);
            fixture.module.close(1, fixture.port.now);
            const ClosePreBlur initialPreBlurValue{.box = {500, 400, 40, 30},
                .round = 8,
                .rounding_power = 2.25F,
                .xray = false,
                .alpha = .8F};
            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 86,
                .monitor = 1,
                .workspace = 1,
                .native_box = {.x = 95, .y = 95, .w = 110, .h = 90},
                .image_size = {.x = 800, .y = 600},
                .scale = 1,
                .window_rounding = 6,
                .window_rounding_power = 1.75F,
                .alpha = 1,
                .alive = true,
                .image_available = true,
                .pre_blur = true,
                .pre_blur_info = initialPreBlurValue};
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            fixture.module.bind_fadeout(1, fade, {.id = 86});
            CHECK(fixture.module.suppresses(fade.fadeout));
            auto view = fixture.module.dying_view_for(fade.fadeout);
            CHECK(view && view->staged);
            if (!view || !view->staged) continue;
            const auto handle = view->handle;
            const auto prepared = *view->staged;
            CHECK(prepared.pre_blur == std::optional{initialPreBlurValue});

            auto &live_fadeout = fixture.port.fadeouts.at(fade.fadeout);
            live_fadeout.pre_blur = false;
            live_fadeout.pre_blur_info = std::nullopt;
            CHECK(!fixture.module.lifecycle_close_receipt_valid(
                handle, fade.fadeout, prepared, true));

            fixture.frame();
            view = fixture.module.dying_view_for(fade.fadeout);
            CHECK(view && view->staged && !view->staged->pre_blur);
            if (!view || !view->staged) continue;
            CHECK(fixture.module.lifecycle_close_receipt_valid(
                handle, fade.fadeout, *view->staged, true));
            CHECK(fixture.module.confirm_lifecycle_close_presented(
                handle, fade.fadeout, view->staged->revision, fixture.port.now));
            CHECK(!fixture.module.lifecycle_close_receipt_valid(
                handle, fade.fadeout, prepared, true));
        }
    }

    void lifecycle_close_blur_obeys_declared_capability() {
        for (const bool nativeBlurValue : {false, true}) {
            for (const bool supportsBlur : {false, true}) {
                LifecycleFixture fixture;
                fixture.policy.closing = true;
                fixture.policy.close_available = true;
                fixture.module.configure(fixture.policy);
                fixture.log().blur_safe = supportsBlur;
                fixture.probe().native_close_blur = nativeBlurValue;
                fixture.window(1, 1, false);
                fixture.module.close(1, fixture.port.now);
                const ClosePreBlur info{.box = {500, 400, 40, 30},
                    .round = 8,
                    .rounding_power = 2.25F,
                    .xray = true,
                    .alpha = .8F};
                FadeoutFacts fade{.now = fixture.port.now,
                    .fadeout = 87,
                    .monitor = 1,
                    .workspace = 1,
                    .native_box = {.x = 95, .y = 95, .w = 110, .h = 90},
                    .image_size = {.x = 800, .y = 600},
                    .scale = 1,
                    .alpha = 1,
                    .alive = true,
                    .image_available = true,
                    .pre_blur = true,
                    .pre_blur_info = info};
                fixture.port.fadeouts.emplace(fade.fadeout, fade);
                fixture.module.bind_fadeout(1, fade, {.id = 87});
                CHECK(fixture.module.suppresses(fade.fadeout) == supportsBlur);
                if (supportsBlur) {
                    fixture.frame();
                    const auto view = fixture.module.dying_view_for(fade.fadeout);
                    CHECK(view && view->staged);
                    if (view && view->staged) {
                        CHECK(view->staged->pre_blur == std::optional{info});
                        CHECK(fixture.module.lifecycle_close_receipt_valid(
                            view->handle, fade.fadeout, *view->staged, true));
                        fixture.port.fadeouts.at(fade.fadeout).blurred = true;
                        CHECK(!fixture.module.lifecycle_close_receipt_valid(
                            view->handle, fade.fadeout, *view->staged, true));
                    }
                }
            }

            LifecycleFixture missing;
            missing.policy.closing = true;
            missing.policy.close_available = true;
            missing.module.configure(missing.policy);
            missing.log().blur_safe = true;
            missing.probe().native_close_blur = nativeBlurValue;
            missing.window(1, 1, false);
            missing.module.close(1, missing.port.now);
            FadeoutFacts fade{.now = missing.port.now,
                .fadeout = 88,
                .monitor = 1,
                .workspace = 1,
                .native_box = {95, 95, 110, 90},
                .image_size = {800, 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true,
                .pre_blur = true};
            missing.port.fadeouts.emplace(fade.fadeout, fade);
            missing.module.bind_fadeout(1, fade, {.id = 88});
            CHECK(!missing.module.suppresses(fade.fadeout));

            LifecycleFixture malformed;
            malformed.policy.closing = true;
            malformed.policy.close_available = true;
            malformed.module.configure(malformed.policy);
            malformed.log().blur_safe = true;
            malformed.probe().native_close_blur = nativeBlurValue;
            malformed.window(1, 1, false);
            malformed.module.close(1, malformed.port.now);
            FadeoutFacts invalid{.now = malformed.port.now,
                .fadeout = 91,
                .monitor = 1,
                .workspace = 1,
                .native_box = {95, 95, 110, 90},
                .image_size = {800, 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true,
                .pre_blur = true,
                .pre_blur_info = ClosePreBlur{.box = {500, 400, 40, 30},
                    .round = 8,
                    .rounding_power = .5F,
                    .xray = false,
                    .alpha = .8F}};
            malformed.port.fadeouts.emplace(invalid.fadeout, invalid);
            malformed.module.bind_fadeout(1, invalid, {.id = 91});
            CHECK(!malformed.module.suppresses(invalid.fadeout));

            LifecycleFixture no_mask;
            no_mask.policy.closing = true;
            no_mask.policy.close_available = true;
            no_mask.module.configure(no_mask.policy);
            no_mask.log().blur_safe = false;
            no_mask.probe().native_close_blur = nativeBlurValue;
            no_mask.window(1, 1, false);
            no_mask.module.close(1, no_mask.port.now);
            FadeoutFacts unmasked{.now = no_mask.port.now,
                .fadeout = 89,
                .monitor = 1,
                .workspace = 1,
                .native_box = {95, 95, 110, 90},
                .image_size = {800, 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            no_mask.port.fadeouts.emplace(unmasked.fadeout, unmasked);
            no_mask.module.bind_fadeout(1, unmasked, {.id = 89});
            CHECK(no_mask.module.suppresses(unmasked.fadeout));
            const auto view = no_mask.module.dying_view_for(unmasked.fadeout);
            CHECK(view && view->staged && !view->staged->pre_blur);
            if (view && view->staged)
                CHECK(no_mask.module.lifecycle_close_receipt_valid(
                    view->handle, unmasked.fadeout, *view->staged, true));
        }

        LifecycleFixture protected_owner;
        protected_owner.policy.closing = true;
        protected_owner.policy.close_available = true;
        protected_owner.module.configure(protected_owner.policy);
        protected_owner.log().blur_safe = true;
        protected_owner.window(1, 1, false);
        protected_owner.module.close(1, protected_owner.port.now);
        const auto pending = protected_owner.module.pending_for(1);
        CHECK(pending.has_value());
        if (!pending) return;
        const auto handle = *pending;
        FadeoutFacts owned{.now = protected_owner.port.now,
            .fadeout = 90,
            .monitor = 1,
            .workspace = 1,
            .native_box = {95, 95, 110, 90},
            .image_size = {800, 600},
            .scale = 1,
            .alpha = 1,
            .alive = true,
            .image_available = true,
            .pre_blur = true,
            .pre_blur_info = ClosePreBlur{.box = {500, 400, 40, 30},
                .round = 8,
                .rounding_power = 2.25F,
                .xray = true,
                .alpha = .8F},
            .continuation_owner = ContinuationCloseIdentity{
                {ScopeKind::Regular, 1}, {1, 10, handle.index, handle.generation}, 1, true}};
        protected_owner.port.fadeouts.emplace(owned.fadeout, owned);
        protected_owner.module.bind_fadeout(1, owned, {.id = 90});
        const auto view = protected_owner.module.dying_view_for(owned.fadeout);
        CHECK(view && view->staged);
        if (view && view->staged) {
            CHECK(protected_owner.module.lifecycle_close_receipt_valid(
                handle, owned.fadeout, *view->staged, true));
            protected_owner.port.privacy = {OwnerPrivacyState::Live, true, 0};
            CHECK(!protected_owner.module.lifecycle_close_receipt_valid(
                handle, owned.fadeout, *view->staged, true));
            protected_owner.frame();
            CHECK(!protected_owner.module.active(handle));
            CHECK(protected_owner.log().last_end == End::Interrupted);
            CHECK(std::find(protected_owner.port.continuation_revocations.begin(),
                      protected_owner.port.continuation_revocations.end(),
                      handle) != protected_owner.port.continuation_revocations.end());
            CHECK(!protected_owner.module.suppresses(owned.fadeout));
        }
        for (const bool nativeBlurValue : {false, true}) {
            LifecycleFixture fixture;
            fixture.policy.closing = true;
            fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.log().blur_safe = true;
            fixture.probe().native_close_blur = nativeBlurValue;
            fixture.window(1, 1, false);
            fixture.module.close(1, fixture.port.now);
            FadeoutFacts unblurred{.now = fixture.port.now,
                .fadeout = 92,
                .monitor = 1,
                .workspace = 1,
                .native_box = {95, 95, 110, 90},
                .image_size = {800, 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            fixture.port.fadeouts.emplace(unblurred.fadeout, unblurred);
            fixture.module.bind_fadeout(1, unblurred, {.id = 92});
            CHECK(fixture.module.suppresses(unblurred.fadeout));
            auto view = fixture.module.dying_view_for(unblurred.fadeout);
            CHECK(view && view->staged && !view->staged->pre_blur);
            if (!view || !view->staged) continue;
            const auto handle = view->handle;
            const auto unblurredPose = *view->staged;
            CHECK(fixture.module.lifecycle_close_receipt_valid(
                handle, unblurred.fadeout, unblurredPose, true));
            CHECK(fixture.module.confirm_lifecycle_close_presented(
                handle, unblurred.fadeout, unblurredPose.revision, fixture.port.now));

            const ClosePreBlur currentInfo{.box = {540, 410, 35, 24},
                .round = 5,
                .rounding_power = 2.5F,
                .xray = true,
                .alpha = .7F};
            auto &live_fadeout = fixture.port.fadeouts.at(unblurred.fadeout);
            live_fadeout.pre_blur = true;
            live_fadeout.pre_blur_info = currentInfo;
            CHECK(!fixture.module.lifecycle_close_receipt_valid(
                handle, unblurred.fadeout, unblurredPose, true));
            fixture.frame();
            if (nativeBlurValue) {
                CHECK(fixture.module.suppresses(unblurred.fadeout));
                view = fixture.module.dying_view_for(unblurred.fadeout);
                CHECK(view && view->staged);
                if (view && view->staged) {
                    CHECK(view->staged->pre_blur == std::optional{currentInfo});
                    CHECK(fixture.module.lifecycle_close_receipt_valid(
                        handle, unblurred.fadeout, *view->staged, true));
                }
            } else {
                CHECK(!fixture.module.suppresses(unblurred.fadeout));
                CHECK(!fixture.module.active(handle));
                const auto after = fixture.module.dying_view_for(unblurred.fadeout);
                CHECK(!after || !after->staged || !after->staged->pre_blur);
            }
        }
    }

    void drawn_open_close_is_scoped_to_the_unchanged_public_owner() {
        enum class Change { None, Capture, Protection, Blur, UnrelatedClose, OtherEffect };
        for (const auto change : {Change::None,
                 Change::Capture,
                 Change::Protection,
                 Change::Blur,
                 Change::UnrelatedClose,
                 Change::OtherEffect}) {
            LifecycleFixture fixture;
            fixture.policy.closing = fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.window();
            fixture.probe().worker_enabled = fixture.probe().publish_projected_work = true;
            fixture.frame();
            const auto handle = fixture.handle();
            auto &observation = fixture.port.windows.at(1);
            FakeCanvas canvas;
            const FakeCanvas::Image image{.id = 89};
            const Draw<FakeCanvas> owner{.canvas = &canvas,
                .image = &image,
                .source = detail::source_device(observation),
                .real_pass = true,
                .monitor = 1,
                .window = 1,
                .frame = fixture.frame_a,
                .worker_raster_serial = 17};
            CHECK(fixture.module.draw(handle, owner));
            CHECK(!fixture.module.confirm_mapped_worker_drawn(
                handle, owner));  // Exact capability is preferred.
            fixture.port.allow_drawn_worker_close = true;
            CHECK(fixture.module.confirm_mapped_worker_drawn(handle, owner));
            CHECK(
                !fixture.module.confirm_mapped_worker_best_effort(handle, 17, 2, fixture.frame_a));
            observation.no_screen_share = true;
            CHECK(
                !fixture.module.confirm_mapped_worker_best_effort(handle, 17, 1, fixture.frame_a));
            observation.no_screen_share = false;
            CHECK(fixture.module.confirm_mapped_worker_best_effort(handle, 17, 1, fixture.frame_a));
            auto future = owner;
            ++future.worker_raster_serial;
            auto stale = handle;
            ++stale.generation;
            CHECK(!fixture.module.confirm_mapped_worker_drawn(stale, future));
            auto wrong = future;
            wrong.source.x += 1;
            CHECK(!fixture.module.confirm_mapped_worker_drawn(handle, wrong));
            wrong = future;
            wrong.monitor = 2;
            CHECK(!fixture.module.confirm_mapped_worker_drawn(handle, wrong));
            canvas.rendering_capture = true;
            CHECK(!fixture.module.confirm_mapped_worker_drawn(handle, future));
            canvas.rendering_capture = false;
            canvas.rendering_matte = true;
            CHECK(!fixture.module.confirm_mapped_worker_drawn(handle, future));
            canvas.rendering_matte = false;
            fixture.port.blurred_windows.insert(1);
            CHECK(!fixture.module.confirm_mapped_worker_drawn(handle, future));
            fixture.port.blurred_windows.erase(1);
            observation.no_screen_share = true;
            CHECK(!fixture.module.confirm_mapped_worker_drawn(handle, future));
            observation.no_screen_share = false;
            CHECK(fixture.state(handle)->drawn_open_serial == 17);
            CHECK(fixture.state(handle)->mapped_presentations == 0);

            if (change == Change::Capture) observation.capture.w += 1;
            if (change == Change::Protection) observation.no_screen_share = true;
            if (change == Change::Blur) fixture.port.blurred_windows.insert(1);
            if (change == Change::UnrelatedClose) fixture.probe().drawn_close_requested = false;
            if (change == Change::OtherEffect) fixture.probe().switches_effect = true;
            fixture.module.close(1, fixture.port.now);
            const auto pending = fixture.module.pending_for(1);
            // Only another effect's Close blends from the running one.
            CHECK(fixture.port.handoffs.size() == (change == Change::OtherEffect ? 2U : 0U));
            if (change == Change::OtherEffect && fixture.port.handoffs.size() == 2)
                CHECK(fixture.port.handoffs[1].handle == pending);
            CHECK(pending.has_value() ==
                  (change == Change::None || change == Change::UnrelatedClose ||
                      change == Change::OtherEffect));
            if (pending) {
                CHECK(fixture.module.pending_public_close(*pending).has_value());
                CHECK((*pending == handle) == (change == Change::None));
                CHECK(fixture.state(*pending)->prepared_drawn_close_serial ==
                      (change == Change::None ? 17U : 0U));
            }
        }
    }

    void pending_close_defers_native_suppression_until_presented() {
        for (int outcome = 0; outcome < 3; ++outcome) {
            LifecycleFixture fixture;
            fixture.policy.closing = fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.window();
            fixture.probe().worker_enabled = true;
            fixture.probe().publish_projected_work = true;
            fixture.frame();
            const auto handle = fixture.handle();
            fixture.probe().close_owner_pending = true;
            fixture.log().initial_close = {.running = true,
                .bounds = {10, 12, 40, 30},
                .owner_pending = true,
                .publish_projected_work = true};
            fixture.module.close(1, fixture.port.now);
            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 89,
                .monitor = 1,
                .workspace = 1,
                .native_box = {95, 95, 110, 90},
                .image_size = {800, 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            FakeCanvas canvas;
            const FakeCanvas::Image image{.id = 89};
            fixture.module.bind_fadeout(1, fade, image);
            CHECK(!fixture.module.suppresses(fade.fadeout));
            CHECK(!fixture.port.suppressed.contains(fade.fadeout));
            fixture.frame();
            const auto pending = fixture.module.dying_view_for(fade.fadeout);
            CHECK(pending && pending->owner_pending && !pending->bridge);
            CHECK(!fixture.module.suppresses(fade.fadeout));
            if (outcome == 1) {
                fixture.port.fadeouts.at(fade.fadeout).no_screen_share = true;
                fixture.frame();
            } else if (outcome == 2) {
                fixture.probe().authorize = false;
                fixture.frame();
            } else {
                fixture.probe().close_owner_pending = false;
                fixture.frame();
                const auto ready = fixture.module.dying_view_for(fade.fadeout);
                CHECK(ready && ready->staged && !ready->owner_pending);
                if (!ready || !ready->staged) continue;
                CHECK(!fixture.module.suppresses(fade.fadeout));
                const Draw<FakeCanvas> draw{.canvas = &canvas,
                    .image = &image,
                    .source = ready->staged->presentation,
                    .real_pass = true,
                    .monitor = 1,
                    .frame = fixture.frame_a};
                CHECK(fixture.module.draw(handle, draw));
                CHECK(!fixture.module.suppresses(fade.fadeout));
                CHECK(fixture.module.confirm_lifecycle_close_presented(
                    handle, fade.fadeout, ready->staged->revision, fixture.port.now));
                CHECK(fixture.module.suppresses(fade.fadeout));
                CHECK(fixture.port.suppressed.contains(fade.fadeout));
                fixture.port.damage_log.clear();
                fixture.module.interrupt_public_close(handle);
                CHECK(!fixture.port.damage_log.empty());
            }
            CHECK(!fixture.module.active(handle));
            CHECK(!fixture.module.suppresses(fade.fadeout));
            CHECK(!fixture.port.suppressed.contains(fade.fadeout));
        }
    }

    void mapped_worker_close_pending_pose_keeps_public_footprint() {
        LifecycleFixture fixture;
        fixture.policy.closing = true;
        fixture.policy.close_available = true;
        fixture.module.configure(fixture.policy);
        fixture.window();
        fixture.probe().worker_enabled = true;
        fixture.probe().publish_projected_work = true;
        fixture.frame();
        const auto handle = fixture.handle();
        FakeCanvas canvas;
        const FakeCanvas::Image image{.id = 89};
        const Draw<FakeCanvas> owner{.canvas = &canvas,
            .image = &image,
            .source = detail::source_device(fixture.port.windows.at(1)),
            .real_pass = true,
            .monitor = 1,
            .window = 1,
            .frame = fixture.frame_a,
            .worker_raster_serial = 17};
        CHECK(fixture.module.draw(handle, owner));
        fixture.module.confirm_mapped_worker_presented(handle, owner);
        CHECK(fixture.state(handle)->mapped_presentations == 1);
        auto rejected_owner = owner;
        rejected_owner.monitor = 2;
        fixture.module.confirm_mapped_worker_presented(handle, rejected_owner);
        rejected_owner = owner;
        rejected_owner.frame++;
        fixture.module.confirm_mapped_worker_presented(handle, rejected_owner);
        rejected_owner = owner;
        rejected_owner.window++;
        fixture.module.confirm_mapped_worker_presented(handle, rejected_owner);
        rejected_owner = owner;
        rejected_owner.output_transform = 1;
        fixture.module.confirm_mapped_worker_presented(handle, rejected_owner);
        canvas.rendering_capture = true;
        fixture.module.confirm_mapped_worker_presented(handle, owner);
        canvas.rendering_capture = false;
        CHECK(fixture.state(handle)->mapped_presentations == 1);
        fixture.probe().close_owner_pending = true;
        fixture.probe().close_bridge_serial = 123;
        fixture.log().initial_close = {.running = true,
            .bounds = {.x = 10, .y = 12, .w = 40, .h = 30},
            .owner_pending = true,
            .publish_projected_work = true};
        fixture.module.close(1, fixture.port.now);
        FadeoutFacts fade{.now = fixture.port.now,
            .fadeout = 89,
            .monitor = 1,
            .workspace = 1,
            .native_box = {.x = 95, .y = 95, .w = 110, .h = 90},
            .image_size = {.x = 800, .y = 600},
            .scale = 1,
            .alpha = 1,
            .alive = true,
            .image_available = true};
        fade.continuation_owner = ContinuationCloseIdentity{
            {ScopeKind::Regular, 1}, {1, 10, handle.index, handle.generation}, 1, true};
        fixture.port.fadeouts.emplace(fade.fadeout, fade);
        int close_approvals = 0;
        fixture.probe().continuation_observation = true;
        fixture.port.continuation_close_approval =
            [&](Handle, const FadeoutFacts &, const FrameStamp &) { ++close_approvals; };
        fixture.module.bind_fadeout(1, fade, image);
        std::optional<CloseBridgeReceipt> previous;
        for (int frame = 0; frame < 2; ++frame) {
            fixture.port.damage_log.clear();
            const auto authorizations = fixture.probe().authorizations;
            fixture.frame();
            const auto pending = fixture.module.dying_view_for(fade.fadeout);
            CHECK(pending && pending->owner_pending && pending->bridge && !pending->staged &&
                  !pending->committed);
            if (!pending || !pending->bridge) return;
            const auto bridge = *pending->bridge;
            CHECK(bridge.serial == 123 && bridge.frame == fixture.frame_a);
            CHECK(damaged(fixture, bridge.bounds_device));
            CHECK(fixture.probe().authorizations == authorizations + 1);
            CHECK(fixture.module.close_bridge_receipt_valid(handle, fade.fadeout, bridge));
            const Draw<FakeCanvas> bridgeDraw{.canvas = &canvas,
                .image = &image,
                .source = bridge.presentation,
                .real_pass = true,
                .monitor = 1,
                .frame = bridge.frame,
                .close_bridge_serial = bridge.serial};
            auto other = bridgeDraw;
            other.monitor = 2;
            CHECK(!fixture.module.draw(handle, other));
            canvas.rendering_capture = true;
            CHECK(!fixture.module.draw(handle, bridgeDraw));
            canvas.rendering_capture = false;
            CHECK(fixture.module.active(handle));
            CHECK(fixture.module.draw(handle, bridgeDraw));
            CHECK(fixture.module.confirm_close_bridge_presented(handle, fade.fadeout, bridge));
            CHECK(!fixture.module.confirm_close_bridge_presented(handle, fade.fadeout, bridge));
            CHECK(!fixture.module.confirm_lifecycle_close_presented(
                handle, fade.fadeout, 1, fixture.port.now));
            if (previous) {
                CHECK(!fixture.module.close_bridge_receipt_valid(handle, fade.fadeout, *previous));
                CHECK(!fixture.module.confirm_close_bridge_presented(
                    handle, fade.fadeout, *previous));
            }
            previous = bridge;
            CHECK(close_approvals == 0);
        }
        CHECK(fixture.module.suppresses(fade.fadeout));
        CHECK(fixture.port.suppressed.contains(fade.fadeout));
        fixture.port.windows.erase(1);
        fixture.probe().close_owner_pending = false;
        fixture.frame();
        CHECK(close_approvals == 1);
        const auto visible = fixture.module.dying_view_for(fade.fadeout);
        CHECK(visible && visible->staged && !visible->owner_pending);
        if (!visible || !visible->staged) return;
        CHECK(previous &&
              !fixture.module.close_bridge_receipt_valid(handle, fade.fadeout, *previous));
        CHECK(previous &&
              !fixture.module.confirm_close_bridge_presented(handle, fade.fadeout, *previous));
        CHECK(fixture.module.active(handle));
        const auto drawn = visible->staged->bounds_device;
        CHECK(fixture.module.confirm_lifecycle_close_presented(
            handle, fade.fadeout, visible->staged->revision, fixture.port.now));
        CHECK(fixture.state(handle)->bridge_releases == 1);
        CHECK(fixture.module.confirm_lifecycle_close_presented(
            handle, fade.fadeout, visible->staged->revision, fixture.port.now));
        CHECK(fixture.state(handle)->bridge_releases == 1);
        fixture.port.damage_log.clear();
        fixture.probe().advance_bounds = {.x = 200, .y = 200, .w = 20, .h = 20};
        fixture.probe().running = false;
        fixture.frame();
        CHECK(!fixture.module.active(handle));
        CHECK(damaged(fixture, drawn));
        CHECK(std::ranges::all_of(fixture.port.damage_log,
            [&drawn](const Box &box) { return detail::same_box(box, drawn); }));
        // A current owner pass must fail closed on changed proof or privacy.
        for (int denial = 0; denial < 3; ++denial) {
            LifecycleFixture denied;
            denied.policy.closing = true;
            denied.policy.close_available = true;
            denied.module.configure(denied.policy);
            denied.window();
            denied.probe().worker_enabled = true;
            denied.probe().publish_projected_work = true;
            denied.frame();
            const auto h = denied.handle();
            denied.probe().close_owner_pending = true;
            denied.probe().close_bridge_serial = 123;
            denied.log().initial_close = {.running = true,
                .bounds = {10, 12, 40, 30},
                .owner_pending = true,
                .publish_projected_work = true};
            denied.module.close(1, denied.port.now);
            FadeoutFacts f{.now = denied.port.now,
                .fadeout = 90,
                .monitor = 1,
                .workspace = 1,
                .native_box = {95, 95, 110, 90},
                .image_size = {800, 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            denied.port.fadeouts.emplace(f.fadeout, f);
            denied.module.bind_fadeout(1, f, image);
            denied.frame();
            const auto pending = denied.module.dying_view_for(f.fadeout);
            CHECK(pending && pending->bridge);
            if (!pending || !pending->bridge) continue;
            const auto bridge = *pending->bridge;
            const Draw<FakeCanvas> request{.canvas = &canvas,
                .image = &image,
                .source = bridge.presentation,
                .real_pass = true,
                .monitor = 1,
                .frame = bridge.frame,
                .close_bridge_serial = bridge.serial};
            if (denial == 0) denied.port.fadeouts.at(f.fadeout).image_size.x += 1;
            if (denial == 1) denied.port.fadeouts.at(f.fadeout).no_screen_share = true;
            if (denial == 2) denied.port.unlocked = false;
            const auto before = canvas.draws.size();
            CHECK(!denied.module.draw(h, request));
            CHECK(canvas.draws.size() == before);
            CHECK(!denied.module.active(h));
            CHECK(!denied.module.suppresses(f.fadeout));
            CHECK(!denied.port.suppressed.contains(f.fadeout));
        }
    }

    void mapped_worker_source_denial_revokes_without_destroying_the_draw() {
        for (const bool workspaceChanged : {false, true}) {
            LifecycleFixture fixture;
            fixture.window();
            fixture.probe().worker_enabled = true;
            fixture.probe().publish_projected_work = true;
            fixture.frame();
            const auto handle = fixture.handle();
            CHECK(fixture.probe().authorizations == 1);
            CHECK(fixture.state(handle)->worker_lease);
            const std::weak_ptr<int> lifetime = fixture.state(handle)->lifetime;

            FakeCanvas canvas;
            const FakeCanvas::Image image{.id = 84};
            fixture.log().during_draw = [&] {
                auto &window = fixture.port.windows.at(1);
                if (workspaceChanged)
                    window.workspace += 1;
                else
                    window.no_screen_share = true;
            };
            CHECK(!fixture.module.draw(handle,
                {.canvas = &canvas,
                    .image = &image,
                    .source = detail::source_device(fixture.port.windows.at(1)),
                    .real_pass = true,
                    .monitor = 1}));
            CHECK(fixture.probe().worker_revocations == 1);
            CHECK(!fixture.state(handle)->worker_lease);
            CHECK(fixture.module.active(handle));
            CHECK(!lifetime.expired());
            CHECK(fixture.probe().authorizations == 1);
        }

        LifecycleFixture rejected;
        rejected.window();
        rejected.probe().worker_enabled = true;
        rejected.probe().publish_projected_work = true;
        rejected.frame();
        const auto direct = rejected.handle();
        CHECK(rejected.state(direct)->worker_lease);
        rejected.module.fail_mapped_lifecycle(direct, 2);
        CHECK(rejected.state(direct)->worker_lease);
        // The native transformer can reject a missing source before draw().
        rejected.module.fail_mapped_lifecycle(direct, 1);
        CHECK(rejected.probe().worker_revocations == 1);
        CHECK(!rejected.state(direct)->worker_lease);
        CHECK(rejected.module.active(direct));
    }

    void mapped_worker_workspace_handoff_revokes_without_reauthorization() {
        for (const bool heldValue : {false, true}) {
            LifecycleFixture fixture;
            fixture.window();
            fixture.probe().worker_enabled = true;
            fixture.probe().publish_projected_work = true;
            fixture.frame();
            const auto handle = fixture.handle();
            CHECK(fixture.probe().authorizations == 1);
            CHECK(fixture.state(handle)->worker_lease);

            auto &window = fixture.port.windows.at(1);
            window.workspace = 2;
            window.held = heldValue;
            fixture.frame();

            CHECK(!fixture.module.active(handle));
            CHECK(fixture.probe().worker_revocations == 1);
            CHECK(fixture.probe().authorizations == 1);
            CHECK(!fixture.probe().observed.empty());
            if (!fixture.probe().observed.empty()) {
                CHECK(fixture.probe().observed.back().workspace == 2);
                CHECK(fixture.probe().observed.back().held == heldValue);
                CHECK(!fixture.probe().observed.back().motion);
            }
        }
    }
    void mapped_worker_readonly_replay_rejects_changed_owner_without_revoking() {
        for (const bool changeWorkspace : {false, true}) {
            LifecycleFixture fixture;
            fixture.window();
            fixture.probe().worker_enabled = true;
            fixture.probe().publish_projected_work = true;
            fixture.frame();
            const auto handle = fixture.handle();
            auto &window = fixture.port.windows.at(1);
            if (changeWorkspace) {
                window.workspace = 2;
            } else {
                window.monitor = 2;
            }
            FakeCanvas canvas;
            canvas.rendering_capture = true;
            const FakeCanvas::Image image{.id = 85};

            CHECK(!fixture.module.draw(handle,
                {.canvas = &canvas,
                    .image = &image,
                    .source = detail::source_device(window),
                    .real_pass = false,
                    .monitor = changeWorkspace ? MonitorId{1} : MonitorId{2}}));
            CHECK(fixture.probe().draws.empty());
            CHECK(fixture.probe().worker_revocations == 0);
            CHECK(fixture.state(handle)->worker_lease);
            CHECK(fixture.module.active(handle));
            CHECK(fixture.probe().authorizations == 1);
        }

        LifecycleFixture synchronous;
        synchronous.window();
        synchronous.frame();
        const auto handle = synchronous.handle();
        synchronous.port.windows.at(1).workspace = 2;
        FakeCanvas canvas;
        canvas.rendering_capture = true;
        const FakeCanvas::Image image{.id = 86};
        CHECK(synchronous.module.draw(handle,
            {.canvas = &canvas,
                .image = &image,
                .source = detail::source_device(synchronous.port.windows.at(1)),
                .real_pass = false,
                .monitor = 1}));
        CHECK(synchronous.probe().draws.size() == 1);
        CHECK(synchronous.probe().worker_revocations == 0);
    }

    void mapped_worker_old_owner_tick_revokes_before_destination_tick() {
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.probe().worker_enabled = true;
            fixture.probe().publish_projected_work = true;
            fixture.frame(1);
            const auto handle = fixture.handle();
            const auto observedBefore = fixture.probe().observed.size();
            fixture.port.windows.at(1).monitor = 2;

            fixture.frame(1);

            CHECK(fixture.module.active(handle));
            CHECK(fixture.port.transformers.contains(1));
            CHECK(fixture.probe().worker_revocations == 1);
            CHECK(!fixture.state(handle)->worker_lease);
            CHECK(fixture.probe().authorizations == 1);
            CHECK(fixture.probe().observed.size() == observedBefore);

            fixture.frame(2);
            CHECK(!fixture.module.active(handle));
            CHECK(!fixture.port.transformers.contains(1));
            CHECK(fixture.probe().worker_revocations == 1);
            CHECK(fixture.probe().authorizations == 1);
        }
        {
            LifecycleFixture fixture;
            fixture.window();
            fixture.frame(1);
            const auto handle = fixture.handle();
            fixture.port.windows.at(1).monitor = 2;

            fixture.frame(1);

            CHECK(fixture.module.active(handle));
            CHECK(fixture.probe().worker_revocations == 0);
            fixture.frame(2);
            CHECK(!fixture.module.active(handle));
            CHECK(fixture.probe().worker_revocations == 0);
        }
    }

    void mapped_lifecycle_rejects_giant_drive_without_reacquiring_held_motion() {
        LifecycleFixture fixture;
        fixture.policy.opening = false;
        fixture.policy.open_style.reset();
        fixture.module.configure(fixture.policy);
        fixture.probe().require_translation = false;
        fixture.window(1, 1, false);
        fixture.frame();

        auto &window = fixture.port.windows.at(1);
        window.held = true;
        window.body.x += 5;
        window.capture.x += 5;
        fixture.frame();
        const auto rejectedHandle = fixture.handle();
        const auto startsBeforeRejection = fixture.probe().starts;
        const auto bodyBeforeRejection = window.body;
        CHECK(fixture.module.active(rejectedHandle));

        fixture.probe().drive_body = Box{.x = 1e20, .y = 1e20, .w = 1e20, .h = 1e20};
        fixture.frame();
        CHECK(!fixture.module.active(rejectedHandle));
        CHECK(!fixture.port.transformers.contains(1));
        CHECK(fixture.port.warped_bodies.empty());
        CHECK(detail::same_box(window.body, bodyBeforeRejection));
        CHECK(fixture.probe().starts == startsBeforeRejection);
        CHECK(std::ranges::none_of(fixture.port.damage_log, [](const Box &box) {
            return std::abs(box.x) > 1e6 || std::abs(box.y) > 1e6 || std::abs(box.w) > 1e6 ||
                   std::abs(box.h) > 1e6;
        }));

        const auto observationsAfterRejection = fixture.probe().observed.size();
        fixture.frame();
        CHECK(!fixture.port.transformers.contains(1));
        CHECK(fixture.probe().starts == startsBeforeRejection);
        CHECK(fixture.probe().observed.size() == observationsAfterRejection);

        window.held = false;
        fixture.frame();
        CHECK(fixture.probe().starts == startsBeforeRejection);
        fixture.probe().drive_body.reset();
        window.held = true;
        fixture.frame();
        CHECK(fixture.port.transformers.contains(1));
        CHECK(fixture.probe().starts == startsBeforeRejection + 1);
        CHECK(fixture.module.active(fixture.handle()));
        CHECK(fixture.handle() != rejectedHandle);
    }

    void mapped_lifecycle_rejects_giant_project_bounds_without_damage() {
        LifecycleFixture fixture;
        fixture.window();
        fixture.frame();
        const auto handle = fixture.handle();
        const auto projectedBefore = fixture.probe().projected.size();
        fixture.probe().project_bounds = {.x = 1e20, .y = 1e20, .w = 1e20, .h = 1e20};
        fixture.frame();

        CHECK(!fixture.module.active(handle));
        CHECK(!fixture.port.transformers.contains(1));
        CHECK(fixture.port.warped_bodies.empty());
        CHECK(fixture.probe().projected.size() == projectedBefore + 1);
        CHECK(std::ranges::none_of(fixture.port.damage_log, [](const Box &box) {
            return std::abs(box.x) > 1e6 || std::abs(box.y) > 1e6 || std::abs(box.w) > 1e6 ||
                   std::abs(box.h) > 1e6;
        }));
    }

    // A constant-size effect box sliding across output edges must keep one canvas
    // extent (so the compositor's exact-extent work-buffer pool is reused), stay
    // inside the output, and still cover every visible pixel.
    void stable_close_canvas_keeps_one_extent_and_covers_the_visible_box() {
        const Vec2 output{.x = 1280, .y = 960};
        const auto sweep = [&](Box start, Vec2 step, int count) {
            std::optional<Box> first;
            for (int index = 0; index <= count; ++index) {
                const Box box{.x = start.x + step.x * index,
                    .y = start.y + step.y * index,
                    .w = start.w,
                    .h = start.h};
                const auto visible = detail::clip_output_bounds(box, output);
                if (!is_usable(visible)) continue;
                const auto canvas = detail::stable_canvas(box, output);
                CHECK(is_usable(canvas));
                CHECK(canvas.x == std::floor(canvas.x) && canvas.y == std::floor(canvas.y));
                CHECK(canvas.x >= 0 && canvas.y >= 0);
                CHECK(canvas.x + canvas.w <= output.x && canvas.y + canvas.h <= output.y);
                CHECK(canvas.x <= std::floor(visible.x) && canvas.y <= std::floor(visible.y));
                CHECK(canvas.x + canvas.w >= std::ceil(visible.x + visible.w));
                CHECK(canvas.y + canvas.h >= std::ceil(visible.y + visible.h));
                if (!first) first = canvas;
                CHECK(canvas.w == first->w && canvas.h == first->h);
            }
            CHECK(first.has_value());
        };
        // The recorded Smoke Bottom Close: larger than the output, left/top then bottom edge.
        sweep({.x = -285.4, .y = -285.4, .w = 1202.8, .h = 1062.8}, {.x = -0.683, .y = 4.29}, 200);
        // Smaller than the output, entering and leaving through every edge with fractional phases.
        sweep({.x = -150.3, .y = 700.7, .w = 300.4, .h = 200.7}, {.x = 7.31, .y = -2.19}, 200);
        sweep({.x = 1200.9, .y = -90.1, .w = 300.4, .h = 200.7}, {.x = -6.97, .y = 5.13}, 200);

        CHECK(!is_usable(detail::stable_canvas({.x = -500, .y = 0, .w = 100, .h = 100}, output)));
        CHECK(!is_usable(
            detail::stable_canvas({.x = 0, .y = 0, .w = 100, .h = 100}, {.x = 0, .y = 960})));
        CHECK(!is_usable(detail::stable_canvas(
            {.x = 0, .y = 0, .w = std::numeric_limits<double>::infinity(), .h = 100}, output)));
        // An output-sized box is the output.
        const auto whole =
            detail::stable_canvas({.x = -40, .y = -40, .w = 2000, .h = 2000}, output);
        CHECK(whole.x == 0 && whole.y == 0 && whole.w == output.x && whole.h == output.y);
        // Slight growth, as the recorded Smoke Close publishes (1202.8 -> 1209.1 wide), stays in
        // one 64 px class; crossing a class boundary changes the extent by exactly one class.
        CHECK(detail::stable_canvas({.x = 10, .y = 10, .w = 1202.8, .h = 100}, output).w == 1216);
        CHECK(detail::stable_canvas({.x = 10, .y = 10, .w = 1209.1, .h = 100}, output).w == 1216);
        CHECK(detail::stable_canvas({.x = 10, .y = 10, .w = 318.9, .h = 100}, output).w == 320);
        CHECK(detail::stable_canvas({.x = 10, .y = 10, .w = 319.1, .h = 100}, output).w == 384);
        // A class never exceeds the output.
        CHECK(detail::stable_canvas({.x = 10, .y = 10, .w = 1270, .h = 100}, output).w == output.x);
    }

    void rest_capture_preserves_integral_decoration_margins() {
        Observation observation{};
        observation.body = {
            121.6138852022653, 113.46401263790816, 388.7722295954694, 265.0719747241837};
        observation.capture = {
            119.6138852022653, 111.46401263790816, 392.7722295954694, 269.0719747241837};
        const Box goal{96, 96, 440, 300};
        const auto rest = detail::rest_capture(observation, goal);
        CHECK(rest.x == 94 && rest.y == 94 && rest.w == 444 && rest.h == 304);
        observation.capture.h += .25;
        CHECK(detail::rest_capture(observation, goal).h == 304.25);
    }

    struct ContinuationFixture {
        static constexpr Admission PAINT{true, false, true};
        static constexpr Admission REPAIR{false, true, true};
        FakeWindowPort port;
        ContinuationBroker broker;
        ContinuationFixture() = default;
        explicit ContinuationFixture(std::function<Clock::time_point()> now)
            : broker(std::move(now)) {
        }
        ContinuationLimits limits{.stride = 4,
            .packet_records = 4,
            .tick_records = 16,
            .packet_bytes = 16,
            .tick_bytes = 64,
            .placements = 3};
        std::array<RecordLane, 1> lanes{{{.offset = 0, .kind = RecordLaneKind::F32}}};
        ScopeKey scope{ScopeKind::Regular, 1};
        ProducerKey producer{1, 10, 0, 1};
        ScopedContinuation aggregate{{10, 0, {1, 1}}, scope};
        SubmissionWitness submission(std::uint64_t monitor, std::uint64_t serial) {
            return port.continuation_submission(monitor, serial);
        }
        bool complete(const SubmissionWitness &w, bool success = true, EraseRevision erase = {}) {
            return broker.composed({w, w.serial + 100, erase}) &&
                   broker.commit_result({w, w.serial + 100, success});
        }
        std::optional<StagedContinuation> stage(
            ProducerKey key, const SubmissionWitness &w, std::uint64_t revision = 1) {
            const std::array<float, 1> record{0.5F};
            return broker.stage_records(
                key, 0, {revision}, {w.model_frame}, 1, std::as_bytes(std::span{record}));
        }
        bool paint(const ScreenTick &tick, const SubmissionWitness &w) {
            return broker.stage_screen(tick, {1, {10, 20, 30, 40}, true}) &&
                   broker.account_placement(tick, w, 1, PlacementResult::Composited) &&
                   broker.accept_screen_draw(tick, w);
        }
    };
    void continuation_stock_abandon_requires_no_started_tick() {
        ContinuationFixture f;
        auto w = f.submission(1, 1);
        w.evidence = ContinuationEvidence::Stock;
        w.stock_token = 7;
        w.exclusion_epoch = w.physical_output = w.swapchain = w.buffer = w.renderbuffer = 0;
        w.scene_resources = w.context = w.backend = w.egl_owner = 0;
        w.primary_pass = w.main_fb = w.main_color = w.out_fb = 0;
        constexpr Admission stock{true, false, false, true};
        CHECK(f.broker.acquire_submission(w, stock));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        const auto staged = f.stage(f.producer, w);
        CHECK(staged);
        if (!staged) return;
        CHECK(f.broker.accept_stock_owner({*staged, w, f.scope, OwnerDrawProof::StockLiveDraw}));
        CHECK(f.broker.retained_work(f.aggregate));
        CHECK(f.broker.seal_collection(w));
        CHECK(f.broker.abandon_stock_submission(w));
        CHECK(!f.broker.abandon_stock_submission(w));
        CHECK(f.broker.retained_work(f.aggregate));
        auto next = w;
        ++next.serial;
        ++next.model_frame;
        ++next.stock_token;
        CHECK(f.broker.acquire_submission(next, stock));
        const auto tick = f.broker.begin_output_tick(f.aggregate, next, f.port.now, true);
        CHECK(tick && tick->packets == 1);
        if (!tick) return;
        CHECK(!f.broker.abandon_stock_submission(next));
        CHECK(f.broker.packet(*tick, 0).has_value());
        CHECK(f.paint(*tick, next));
        CHECK(f.broker.composed({next, 1, {}, ContinuationEvidence::Stock}));
        CHECK(f.broker.commit_result({next, 1, true, ContinuationEvidence::Stock}));
        const auto fence = f.submission(2, 1);
        CHECK(f.broker.acquire_submission(fence, f.PAINT));
        CHECK(!f.broker.abandon_stock_submission(fence));
    }

    void continuation_stock_evidence_cannot_claim_fence_receipts() {
        ContinuationFixture f;
        auto w = f.submission(1, 1);
        w.evidence = ContinuationEvidence::Stock;
        w.stock_token = 7;
        w.exclusion_epoch = w.physical_output = w.swapchain = w.buffer = w.renderbuffer = 0;
        w.scene_resources = w.context = w.backend = w.egl_owner = 0;
        w.primary_pass = w.main_fb = w.main_color = w.out_fb = 0;
        constexpr Admission stock{true, false, false, true};
        auto mixed = w;
        mixed.buffer = 1;
        CHECK(!f.broker.acquire_submission(mixed, stock));
        mixed = w;
        mixed.evidence = ContinuationEvidence::Fence;
        CHECK(!f.broker.acquire_submission(mixed, f.PAINT));
        mixed = w;
        mixed.stock_token = 0;
        CHECK(!f.broker.acquire_submission(mixed, stock));
        CHECK(!f.broker.acquire_submission(w, f.PAINT));
        CHECK(f.broker.acquire_submission(w, stock));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        const auto staged = f.stage(f.producer, w);
        CHECK(staged);
        if (!staged) return;
        CHECK(!f.broker.accept_owner({*staged, w, f.scope, OwnerDrawProof::FinalMappedBody}));
        auto later = w;
        ++later.model_frame;
        CHECK(
            !f.broker.accept_stock_owner({*staged, later, f.scope, OwnerDrawProof::StockLiveDraw}));
        CHECK(f.broker.accept_stock_owner(
            {*staged, w, f.scope, OwnerDrawProof::StockLiveDraw, 0, 42, true}));
        CHECK(!f.broker.accept_stock_owner({*staged, w, f.scope, OwnerDrawProof::StockLiveDraw}));
        CHECK(f.broker.publish_notice(
            {f.producer, 0, {1}, ProducerNoticeKind::OwnerDetached, 0, 42}));
        CHECK(f.broker.seal_collection(w));
        CHECK(!f.broker.composed({w, std::nullopt, {}, ContinuationEvidence::Fence}));
        CHECK(!f.broker.composed({w, std::nullopt, {1}, ContinuationEvidence::Stock}));
        CHECK(f.broker.composed({w, std::nullopt, {}, ContinuationEvidence::Stock}));
        CHECK(f.broker.commit_queued(w, 8));
        CHECK(!f.broker.commit_result({w, 8, true, ContinuationEvidence::Fence}));
        CHECK(f.broker.commit_result({w, 8, true, ContinuationEvidence::Stock}));
        CHECK(!f.broker.begin_owner_detach(w, 1));
        CHECK(!f.broker.revoke_exclusion(w));
        auto next = w;
        ++next.serial;
        ++next.model_frame;
        ++next.stock_token;
        CHECK(f.broker.acquire_submission(next, stock));
        const auto tick = f.broker.begin_output_tick(f.aggregate, next, f.port.now, true);
        CHECK(tick && tick->packets == 1 && tick->notices == 1);
        if (!tick) return;
        const auto notice = f.broker.notice(*tick, 0);
        CHECK(notice && notice->kind == ProducerNoticeKind::OwnerDetached);
        CHECK(f.paint(*tick, next));
        CHECK(!f.broker.erase_debt(next.output));
        CHECK(f.broker.composed({next, std::nullopt, {}, ContinuationEvidence::Stock}));
        // Stock production never queues a broker commit id (see
        // continuation_stock_delayed_present_cannot_settle_successor):
        // next stays composed-unassociated, so even a delayed present
        // translated with a fake backend id cannot settle it.
        CHECK(!f.broker.commit_result({next, 9, true, ContinuationEvidence::Stock}));
        CHECK(!f.broker.commit_result({next, 9, false, ContinuationEvidence::Stock}));
        CHECK(!f.broker.commit_result({next, 0, true, ContinuationEvidence::Stock}));
        CHECK(f.broker.cancel_unassociated(next));
        CHECK(!f.broker.cancel_unassociated(next));
        f.broker.revoke_output(next.output);
        CHECK(!f.broker.retained_work(f.aggregate));
    }
    // Neither a zero nor an unrelated backend commit ID can settle a stock
    // composition. The host cancels the unassociated transaction on the next
    // render_begin, without touching an exact submission on another output.
    void continuation_stock_delayed_present_cannot_settle_successor() {
        ContinuationFixture f;
        auto b = f.submission(1, 1);
        b.evidence = ContinuationEvidence::Stock;
        b.stock_token = 7;
        b.exclusion_epoch = b.physical_output = b.swapchain = b.buffer = b.renderbuffer = 0;
        b.scene_resources = b.context = b.backend = b.egl_owner = 0;
        b.primary_pass = b.main_fb = b.main_color = b.out_fb = 0;
        constexpr Admission stock{true, false, false, true};
        CHECK(f.broker.acquire_submission(b, stock));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        const auto staged = f.stage(f.producer, b);
        CHECK(staged);
        if (!staged) return;
        CHECK(f.broker.accept_stock_owner({*staged, b, f.scope, OwnerDrawProof::StockLiveDraw}));
        CHECK(f.broker.seal_collection(b));
        CHECK(f.broker.composed({b, std::nullopt, {}, ContinuationEvidence::Stock}));

        // Independent exact/fence work on another output, staged before the
        // ambiguous events: its producer sample must survive them and B's
        // fail-closed cancellation untouched.
        const auto exact = f.submission(2, 1);
        CHECK(f.broker.acquire_submission(exact, f.PAINT));
        const ProducerKey exactProducer{2, 10, 1, 1};
        const ScopedContinuation exactAggregate{{10, 0, {2, 1}}, f.scope};
        CHECK(f.broker.reserve_producer(
            exactProducer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        CHECK(f.broker.reserve_scope(exactAggregate, f.limits));
        const auto exactStaged = f.stage(exactProducer, exact);
        CHECK(exactStaged);
        if (!exactStaged) return;
        CHECK(
            f.broker.accept_owner({*exactStaged, exact, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(f.broker.seal_collection(exact));

        // Delayed A success, delayed A failure and zero-ID presents arrive
        // while B is composed. Production dispatches nothing for them;
        // even translated at the broker with a fake backend id (9) or the
        // unassociated zero id, neither outcome settles B: it never queued
        // a commit id, so both receipts reject and B remains in flight.
        CHECK(!f.broker.commit_result({b, 9, true, ContinuationEvidence::Stock}));
        CHECK(!f.broker.commit_result({b, 9, false, ContinuationEvidence::Stock}));
        CHECK(!f.broker.commit_result({b, 0, true, ContinuationEvidence::Stock}));
        CHECK(!f.broker.commit_result({b, 0, false, ContinuationEvidence::Stock}));
        CHECK(f.broker.retained_work(f.aggregate));
        CHECK(f.broker.retained_work(exactAggregate));

        // Next render_begin: B's unresolved unassociated transaction is
        // cancelled closed, once, then its output is revoked. Had a delayed
        // success settled B or a delayed failure revoked it early, this
        // cancellation would now reject (no composed transaction left).
        CHECK(f.broker.cancel_unassociated(b));
        CHECK(!f.broker.cancel_unassociated(b));
        CHECK(!f.broker.retained_work(f.aggregate));
        f.broker.revoke_output(b.output);
        CHECK(f.broker.retained_work(exactAggregate));

        // The exact private path still settles its sample normally.
        CHECK(f.complete(exact));
        CHECK(!f.complete(exact));
    }
    void continuation_publication_receipts_follow_broker_outcomes() {
        ContinuationFixture f;
        const auto w = f.submission(1, 1);
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        const auto receipt = std::make_shared<PublicationReceipt>();
        CHECK(receipt->begin(1));
        CHECK(!receipt->begin(1));
        CHECK(!receipt->begin(2));
        const auto first = f.stage(f.producer, w);
        CHECK(first);
        if (!first) return;
        CHECK(f.broker.bind_publication_receipt(*first, receipt, 1));
        CHECK(receipt->snapshot().id == 0);
        CHECK(f.broker.discard_staged(*first));
        CHECK(receipt->snapshot().id == 1 &&
              receipt->snapshot().result == PublicationResult::Rejected);
        CHECK(!receipt->begin(1));
        CHECK(receipt->begin(2));
        CHECK(receipt->snapshot().id == 1);
        const auto second = f.stage(f.producer, w, 2);
        CHECK(second);
        if (!second) return;
        CHECK(f.broker.bind_publication_receipt(*second, receipt, 2));
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        auto wrong = w;
        ++wrong.buffer;
        CHECK(!f.broker.accept_owner({*second, wrong, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(receipt->snapshot().id == 1);
        CHECK(f.broker.accept_owner({*second, w, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(receipt->snapshot().id == 2 &&
              receipt->snapshot().result == PublicationResult::Accepted);
        CHECK(!receipt->finish(2, PublicationResult::Rejected));
        f.broker.revoke_producer(f.producer);
        CHECK(receipt->snapshot().result == PublicationResult::Accepted);

        ContinuationFixture revoked;
        CHECK(revoked.broker.reserve_producer(revoked.producer,
            0,
            PublicationKind::AcceptedOwnerDraw,
            revoked.limits,
            revoked.lanes));
        const auto pending = std::make_shared<PublicationReceipt>();
        CHECK(pending->begin(1));
        const auto staged = revoked.stage(revoked.producer, revoked.submission(1, 1));
        CHECK(staged);
        if (!staged) return;
        CHECK(revoked.broker.bind_publication_receipt(*staged, pending, 1));
        revoked.broker.revoke_producer(revoked.producer);
        CHECK(pending->snapshot().id == 1 &&
              pending->snapshot().result == PublicationResult::Revoked);

        ContinuationFixture expired;
        CHECK(expired.broker.reserve_producer(expired.producer,
            0,
            PublicationKind::AcceptedOwnerDraw,
            expired.limits,
            expired.lanes));
        const auto deadline = std::make_shared<PublicationReceipt>();
        CHECK(deadline->begin(1));
        const auto expiring = expired.stage(expired.producer, expired.submission(1, 1));
        CHECK(expiring);
        if (!expiring) return;
        CHECK(expired.broker.bind_publication_receipt(*expiring, deadline, 1));
        expired.broker.expire(std::chrono::steady_clock::now() + std::chrono::seconds(3));
        CHECK(deadline->snapshot().id == 1 &&
              deadline->snapshot().result == PublicationResult::Expired);
    }

    // M-02 regression: staged and queued lifetimes must use the broker's
    // injected clock (here a year ahead of the real Clock domain), never a
    // mixed real-clock reading, and shutdown() must refuse late mutations.
    // Every time below is constructed explicitly; nothing sleeps.
    void continuation_injected_clock_exact_deadline_and_post_shutdown_refusal() {
        const auto stagedAt = Clock::now() + std::chrono::hours(24 * 365);
        const auto deadline = stagedAt + std::chrono::seconds(2);
        const auto justPast = std::chrono::milliseconds(1);
        {
            auto injected_now = stagedAt;
            ContinuationFixture f{[&] { return injected_now; }};
            CHECK(f.broker.reserve_producer(
                f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
            auto w = f.submission(1, 1);
            w.time = stagedAt;
            const auto receipt = std::make_shared<PublicationReceipt>();
            CHECK(receipt->begin(1));
            const auto staged = f.stage(f.producer, w);
            CHECK(staged);
            if (!staged) return;
            CHECK(f.broker.bind_publication_receipt(*staged, receipt, 1));
            CHECK(f.broker.acquire_submission(w, f.PAINT));
            CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
            // A deadline stamped from the real clock would already be past
            // at real now + 3s; the injected deadline is a year ahead of it.
            f.broker.expire(Clock::now() + std::chrono::seconds(3));
            CHECK(receipt->snapshot().id == 0);
            f.broker.expire(deadline);
            CHECK(receipt->snapshot().id == 0 &&
                  receipt->snapshot().result == PublicationResult::Pending);
            f.broker.expire(deadline + justPast);
            CHECK(receipt->snapshot().id == 1 &&
                  receipt->snapshot().result == PublicationResult::Expired);
            CHECK(!f.broker.accept_owner({*staged, w, f.scope, OwnerDrawProof::FinalMappedBody}));

            // Restaging reads the injected clock again: the new lifetime
            // ends 2s after the advanced reading, not at the first deadline.
            injected_now = stagedAt + std::chrono::seconds(10);
            const auto restagedDeadline = injected_now + std::chrono::seconds(2);
            const auto secondReceipt = std::make_shared<PublicationReceipt>();
            CHECK(secondReceipt->begin(1));
            const auto restaged = f.stage(f.producer, w, 2);
            CHECK(restaged);
            if (!restaged) return;
            CHECK(f.broker.bind_publication_receipt(*restaged, secondReceipt, 1));
            f.broker.expire(deadline + justPast);
            CHECK(secondReceipt->snapshot().id == 0);
            f.broker.expire(restagedDeadline);
            CHECK(secondReceipt->snapshot().id == 0);
            f.broker.expire(restagedDeadline + justPast);
            CHECK(secondReceipt->snapshot().id == 1 &&
                  secondReceipt->snapshot().result == PublicationResult::Expired);
        }
        {
            // A witnessed time at exactly the deadline still accepts.
            auto injected_now = stagedAt;
            ContinuationFixture f{[&] { return injected_now; }};
            CHECK(f.broker.reserve_producer(
                f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
            auto w = f.submission(1, 1);
            w.time = deadline;
            const auto staged = f.stage(f.producer, w);
            CHECK(staged);
            if (!staged) return;
            CHECK(f.broker.acquire_submission(w, f.PAINT));
            CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
            CHECK(f.broker.accept_owner({*staged, w, f.scope, OwnerDrawProof::FinalMappedBody}));
        }
        {
            // A witnessed time just past the deadline refuses acceptance
            // without expiring the staged packet; expiry then settles it.
            auto injected_now = stagedAt;
            ContinuationFixture f{[&] { return injected_now; }};
            CHECK(f.broker.reserve_producer(
                f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
            auto w = f.submission(1, 1);
            w.time = deadline + justPast;
            const auto receipt = std::make_shared<PublicationReceipt>();
            CHECK(receipt->begin(1));
            const auto staged = f.stage(f.producer, w);
            CHECK(staged);
            if (!staged) return;
            CHECK(f.broker.bind_publication_receipt(*staged, receipt, 1));
            CHECK(f.broker.acquire_submission(w, f.PAINT));
            CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
            CHECK(!f.broker.accept_owner({*staged, w, f.scope, OwnerDrawProof::FinalMappedBody}));
            CHECK(receipt->snapshot().id == 0);
            f.broker.expire(w.time);
            CHECK(receipt->snapshot().id == 1 &&
                  receipt->snapshot().result == PublicationResult::Expired);
        }
        {
            // The queued (accepted) sample expires from its explicit
            // witnessed accept time, not from the stage deadline: witnessed
            // at staged_at + 1s, it outlives the stage deadline and expires
            // exactly 2s after the witnessed time.
            auto injected_now = stagedAt;
            ContinuationFixture f{[&] { return injected_now; }};
            CHECK(f.broker.reserve_producer(
                f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
            auto w = f.submission(1, 1);
            const auto witnessedAt = stagedAt + std::chrono::seconds(1);
            w.time = witnessedAt;
            const auto staged = f.stage(f.producer, w);
            CHECK(staged);
            if (!staged) return;
            CHECK(f.broker.acquire_submission(w, f.PAINT));
            CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
            CHECK(f.broker.accept_owner({*staged, w, f.scope, OwnerDrawProof::FinalMappedBody}));
            CHECK(f.broker.seal_collection(w));
            CHECK(f.broker.retained_work(f.aggregate));
            const auto queuedDeadline = witnessedAt + std::chrono::seconds(2);
            f.broker.expire(deadline + justPast);
            CHECK(f.broker.retained_work(f.aggregate));
            f.broker.expire(queuedDeadline);
            CHECK(f.broker.retained_work(f.aggregate));
            f.broker.expire(queuedDeadline + justPast);
            CHECK(!f.broker.retained_work(f.aggregate));
        }
        {
            // After shutdown(), a late queued commit and its result are
            // refused on both outputs (both succeeded before shutdown()).
            auto injected_now = stagedAt;
            ContinuationFixture f{[&] { return injected_now; }};
            auto queued = f.submission(1, 1);
            queued.time = stagedAt;
            auto late = f.submission(2, 1);
            late.time = stagedAt;
            CHECK(f.broker.acquire_submission(queued, f.PAINT));
            CHECK(f.broker.acquire_submission(late, f.PAINT));
            CHECK(f.broker.composed({queued, std::nullopt, {}}));
            CHECK(f.broker.composed({late, std::nullopt, {}}));
            CHECK(f.broker.commit_queued(queued, 77));
            f.broker.shutdown();
            CHECK(!f.broker.commit_result({queued, 77, true}));
            CHECK(!f.broker.commit_queued(late, 78));
            CHECK(!f.broker.commit_result({late, 78, true}));
        }
        // Both twins reach the exact state where begin_owner_detach succeeds;
        // only the shut-down twin must refuse the late call.
        const auto prepareDetach = [&](ContinuationFixture &f, SubmissionWitness &detached) {
            CHECK(f.broker.reserve_producer(
                f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
            auto w1 = f.submission(1, 1);
            w1.time = stagedAt;
            const auto staged = f.stage(f.producer, w1);
            CHECK(staged);
            if (!staged) return false;
            CHECK(f.broker.acquire_submission(w1, f.PAINT));
            CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
            CHECK(f.broker.accept_owner(
                {*staged, w1, f.scope, OwnerDrawProof::FinalMappedBody, .5F, 17, true}));
            CHECK(f.broker.seal_collection(w1));
            CHECK(f.complete(w1));
            detached = f.submission(1, 2);
            detached.time = stagedAt;
            CHECK(f.broker.acquire_submission(detached, f.PAINT));
            const auto tick = f.broker.begin_output_tick(f.aggregate, detached, f.port.now, true);
            CHECK(tick);
            if (!tick) return false;
            CHECK(f.paint(*tick, detached));
            const auto queued = f.stage(f.producer, detached, 2);
            CHECK(queued);
            if (!queued) return false;
            CHECK(f.broker.accept_owner(
                {*queued, detached, f.scope, OwnerDrawProof::FinalMappedBody, .75F, 18, true}));
            CHECK(f.broker.seal_collection(detached));
            CHECK(f.complete(detached));
            return true;
        };
        {
            auto injected_now = stagedAt;
            ContinuationFixture control{[&] { return injected_now; }};
            SubmissionWitness detached{};
            CHECK(prepareDetach(control, detached));
            CHECK(control.broker.begin_owner_detach(detached, 91));
        }
        {
            auto injected_now = stagedAt;
            ContinuationFixture late{[&] { return injected_now; }};
            SubmissionWitness detached{};
            CHECK(prepareDetach(late, detached));
            late.broker.shutdown();
            CHECK(!late.broker.begin_owner_detach(detached, 91));
        }
    }
    void continuation_fifo_receipts_preserve_terminal_order() {
        PublicationReceipt receipt;
        for (std::uint64_t id = 1; id <= 8; ++id) CHECK(receipt.begin_fifo(id));
        CHECK(!receipt.ready());
        CHECK(!receipt.begin_fifo(9));
        CHECK(receipt.finish(2, PublicationResult::Accepted));
        CHECK(receipt.fifo_snapshot().id == 0);
        CHECK(!receipt.acknowledge(2));
        CHECK(receipt.finish(1, PublicationResult::Rejected));
        CHECK(receipt.fifo_snapshot().id == 1);
        CHECK(receipt.fifo_snapshot().result == PublicationResult::Rejected);
        CHECK(!receipt.acknowledge(2));
        CHECK(receipt.acknowledge(1));
        CHECK(receipt.ready());
        CHECK(receipt.begin_fifo(9));
        CHECK(receipt.fifo_snapshot().id == 2);
        CHECK(receipt.acknowledge(2));
        receipt.revoke_pending();
        for (std::uint64_t id = 3; id <= 9; ++id) {
            CHECK(receipt.fifo_snapshot().id == id);
            CHECK(receipt.fifo_snapshot().result == PublicationResult::Revoked);
            CHECK(receipt.acknowledge(id));
        }
        CHECK(receipt.fifo_snapshot().id == 0);
        CHECK(!receipt.begin_fifo(9));
    }

    void continuation_unassociated_async_failure_discards_pending_state() {
        ContinuationFixture f;
        const auto pending = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(pending, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        const auto tick = f.broker.begin_output_tick(f.aggregate, pending, f.port.now, true);
        CHECK(tick);
        if (!tick) return;
        CHECK(f.paint(*tick, pending));
        CHECK(f.broker.composed({pending, std::nullopt, {}}));

        auto unrelated = pending;
        ++unrelated.buffer;
        CHECK(!f.broker.cancel_unassociated(unrelated));
        CHECK(!f.broker.commit_result({pending, 0, false}));
        CHECK(f.broker.cancel_unassociated(pending));
        CHECK(!f.broker.cancel_unassociated(pending));
        CHECK(!f.broker.commit_queued(pending, 42));
        CHECK(!f.broker.commit_result({pending, 42, true}));
        CHECK(!f.broker.retained_work(f.aggregate));

        const auto debt = f.broker.erase_debt(pending.output);
        CHECK(debt);
        if (!debt) return;
        auto repair = f.submission(1, 2);
        ++repair.exclusion_epoch;
        CHECK(f.broker.acquire_submission(repair, f.REPAIR));
        CHECK(f.broker.composed({repair, 0, {}}));
        CHECK(!f.broker.cancel_unassociated(repair));  // A synchronous zero is already associated.
        CHECK(f.broker.commit_result({repair, 0, true}));
        CHECK(f.broker.acknowledge_native_cleanup(
            {repair.output, debt->revision, repair, 3, NativeCleanupKind::Completed}));
    }

    void continuation_commit_once_and_replay() {
        ContinuationFixture f;
        const auto w1 = f.submission(1, 1);
        CHECK(!f.broker.acquire_submission(w1, {}));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        const auto staged = f.stage(f.producer, w1);  // Project precedes acquisition.
        CHECK(staged);
        if (!staged) return;
        CHECK(f.broker.acquire_submission(w1, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(!f.broker.retained_work(f.aggregate));
        CHECK(!f.broker.scope_needs_tick(f.aggregate, w1));
        auto wrong = w1;
        ++wrong.buffer;
        CHECK(!f.broker.accept_owner({*staged, wrong, f.scope, OwnerDrawProof::FinalMappedBody}));
        wrong = w1;
        ++wrong.model_frame;
        CHECK(!f.broker.accept_owner({*staged, wrong, f.scope, OwnerDrawProof::FinalMappedBody}));
        wrong = w1;
        ++wrong.serial;
        CHECK(!f.broker.accept_owner({*staged, wrong, f.scope, OwnerDrawProof::FinalMappedBody}));
        wrong = w1;
        ++wrong.exclusion_epoch;
        CHECK(!f.broker.accept_owner({*staged, wrong, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(f.broker.accept_owner({*staged, w1, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(!f.broker.accept_owner({*staged, w1, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(f.broker.seal_collection(w1));
        CHECK(f.broker.retained_work(f.aggregate));
        CHECK(!f.broker.scope_needs_tick(f.aggregate, w1));
        CHECK(!f.broker.begin_output_tick(f.aggregate, w1, f.port.now, true));
        CHECK(f.complete(w1));
        const auto w2 = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(w2, f.PAINT));
        CHECK(f.broker.scope_needs_tick(f.aggregate, w2));
        const auto tick = f.broker.begin_output_tick(f.aggregate, w2, f.port.now, true);
        CHECK(tick && tick->packets == 1);
        if (!tick) return;
        CHECK(!f.broker.scope_needs_tick(f.aggregate, w2));
        CHECK(f.broker.packet_bytes(*tick, 0).size() == sizeof(float));
        CHECK(!f.broker.replay(f.aggregate, w2));
        CHECK(f.paint(*tick, w2));
        CHECK(!f.broker.accept_screen_draw(*tick, w2));
        CHECK(!f.broker.replay(f.aggregate, w2));
        const CommitReceipt exact{w2, 102, true};
        CHECK(!f.broker.committed_revision(f.aggregate, exact));
        CHECK(f.complete(w2));
        CHECK(f.broker.committed_revision(f.aggregate, exact) == tick->revision);
        CHECK(!f.broker.committed_revision(f.aggregate, {w2, 103, true}));
        wrong = w2;
        ++wrong.buffer;
        CHECK(!f.broker.committed_revision(f.aggregate, {wrong, 102, true}));
        const auto w3 = f.submission(1, 3);
        CHECK(f.broker.acquire_submission(w3, f.PAINT));
        CHECK(f.broker.scope_needs_tick(f.aggregate, w3));
        CHECK(!f.broker.committed_revision(f.aggregate, exact));
        const auto replay1 = f.broker.replay(f.aggregate, w3);
        const auto replay2 = f.broker.replay(f.aggregate, w3);
        CHECK(replay1 && replay2 && replay1->revision == tick->revision &&
              replay2->revision == replay1->revision);
        CHECK(!f.stage(f.producer, w3, 1));
        const auto afterReplay =
            f.broker.begin_output_tick(f.aggregate, w3, f.port.advance(0.1), true);
        CHECK(afterReplay && afterReplay->packets == 0 &&
              std::abs(afterReplay->elapsed - 0.1) < 1e-6 &&
              afterReplay->revision.value == tick->revision.value + 1);
        if (!afterReplay) return;
        CHECK(f.paint(*afterReplay, w3));
        CHECK(f.complete(w3));
    }

    void continuation_owner_detach_requires_exact_completed_repair() {
        ContinuationFixture f;
        const auto w1 = f.submission(1, 1);
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        const auto staged = f.stage(f.producer, w1);
        CHECK(staged);
        if (!staged) return;
        CHECK(f.broker.acquire_submission(w1, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.accept_owner(
            {*staged, w1, f.scope, OwnerDrawProof::FinalMappedBody, .5F, 17, true}));
        CHECK(f.broker.seal_collection(w1));
        CHECK(f.complete(w1));
        const auto w2 = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(w2, f.PAINT));
        const auto tick = f.broker.begin_output_tick(f.aggregate, w2, f.port.now, true);
        CHECK(tick);
        if (!tick) return;
        CHECK(f.paint(*tick, w2));
        const auto queued = f.stage(f.producer, w2, 2);
        CHECK(queued);
        if (!queued) return;
        CHECK(f.broker.accept_owner(
            {*queued, w2, f.scope, OwnerDrawProof::FinalMappedBody, .75F, 18, true}));
        CHECK(f.broker.seal_collection(w2));
        CHECK(f.complete(w2));
        CHECK(!f.broker.begin_owner_detach(w2, 0));
        CHECK(f.broker.begin_owner_detach(w2, 91));
        auto repair = f.submission(1, 3);
        repair.exclusion_epoch = w2.exclusion_epoch + 1;
        CHECK(f.broker.acquire_submission(repair, f.REPAIR));
        CHECK(!f.broker.finish_owner_detach(repair, 91));
        const auto debt = f.broker.erase_debt(w2.output);
        CHECK(debt);
        if (!debt) return;
        CHECK(f.complete(repair));
        CHECK(f.broker.acknowledge_native_cleanup(
            {w2.output, debt->revision, repair, 91, NativeCleanupKind::Completed}));
        CHECK(!f.broker.finish_owner_detach(repair, 92));
        CHECK(f.broker.finish_owner_detach(repair, 91));
        CHECK(f.broker.publish_notice(
            {f.producer, 0, {2}, ProducerNoticeKind::OwnerDetached, .75F, 18}));
        auto collect = f.submission(1, 4);
        collect.exclusion_epoch = repair.exclusion_epoch;
        CHECK(f.broker.acquire_submission(collect, f.PAINT));
        const auto backlog = f.broker.begin_output_tick(f.aggregate, collect, f.port.now, true);
        CHECK(backlog && backlog->packets == 1 && backlog->notices == 0);
        if (!backlog) return;
        const auto packet = f.broker.packet(*backlog, 0);
        CHECK(packet && packet->revision.value == 2);
        CHECK(f.broker.stage_screen(*backlog, {1, {10, 20, 30, 40}, true}));
        CHECK(f.broker.account_placement(*backlog, collect, 1, PlacementResult::Skipped));
        CHECK(f.broker.accept_screen_draw(*backlog, collect));
        CHECK(f.broker.seal_collection(collect));
        CHECK(f.complete(collect));
        auto next = f.submission(1, 5);
        next.exclusion_epoch = repair.exclusion_epoch;
        CHECK(f.broker.acquire_submission(next, f.PAINT));
        const auto resumed = f.broker.begin_output_tick(f.aggregate, next, f.port.now, true);
        CHECK(resumed && resumed->notices == 1);
        if (resumed) {
            const auto notice = f.broker.notice(*resumed, 0);
            CHECK(notice && notice->kind == ProducerNoticeKind::OwnerDetached &&
                  notice->event_seed == 18);
        }
    }

    void continuation_mixed_revocation_and_failed_commit() {
        ContinuationFixture f;
        const auto w1 = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w1, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        const ProducerKey other{2, 10, 1, 1};
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        CHECK(f.broker.reserve_producer(
            other, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        const auto a = f.stage(f.producer, w1), b = f.stage(other, w1);
        CHECK(a && b);
        if (!a || !b) return;
        CHECK(f.broker.accept_owner({*a, w1, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(f.broker.accept_owner({*b, w1, f.scope, OwnerDrawProof::FinalRetainedComposite}));
        CHECK(f.broker.seal_collection(w1));
        CHECK(f.complete(w1));
        const auto w2 = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(w2, f.PAINT));
        const auto tick = f.broker.begin_output_tick(f.aggregate, w2, f.port.now, true);
        CHECK(tick && tick->packets == 2);
        if (!tick) return;
        CHECK(f.paint(*tick, w2));
        CHECK(f.complete(w2));
        f.broker.revoke_producer(f.producer);
        auto debt = f.broker.erase_debt(w2.output);
        CHECK(debt);
        const auto w3 = f.submission(1, 3);
        CHECK(f.broker.acquire_submission(w3, f.REPAIR));
        CHECK(!f.broker.replay(f.aggregate, w3));
        if (!debt) return;
        CHECK(f.broker.composed({w3, 103, debt->revision}));
        CHECK(!f.broker.commit_result({w3, 999, true}));
        CHECK(f.broker.commit_result({w3, 103, false}));
        CHECK(f.broker.erase_debt(w3.output));
        const auto w4 = f.submission(1, 4);
        CHECK(f.broker.acquire_submission(w4, f.REPAIR));
        CHECK(f.complete(w4, true, debt->revision));
        CHECK(f.broker.erase_debt(w4.output));
        auto wrong_repair = w4;
        ++wrong_repair.buffer;
        CHECK(!f.broker.acknowledge_native_cleanup(
            {w4.output, debt->revision, wrong_repair, 1, NativeCleanupKind::Completed}));
        CHECK(f.broker.acknowledge_native_cleanup(
            {w4.output, debt->revision, w4, 1, NativeCleanupKind::Completed}));
        CHECK(!f.broker.erase_debt(w4.output));
    }

    void continuation_scope_settled_tracks_committed_completion() {
        ContinuationFixture f;
        CHECK(!f.broker.scope_settled(f.aggregate));
        auto w = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(!f.broker.scope_settled(f.aggregate));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        const auto staged = f.stage(f.producer, w);
        CHECK(staged);
        if (!staged) return;
        const ObservationRoute route{
            w.output, w.exclusion_epoch, f.scope, w.time + std::chrono::seconds(1)};
        CHECK(f.broker.accept_observation({*staged, w, f.scope, {&route, 1}, .5F, 17, true}));
        CHECK(!f.broker.scope_settled(f.aggregate));
        CHECK(f.broker.seal_collection(w));
        CHECK(f.complete(w));
        w = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        const auto running = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
        CHECK(running && running->packets == 1);
        if (!running) return;
        CHECK(!f.broker.scope_settled(f.aggregate));
        CHECK(f.paint(*running, w));
        CHECK(f.complete(w));
        CHECK(!f.broker.scope_settled(f.aggregate));
        w = f.submission(1, 3);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        const auto stopped =
            f.broker.begin_output_tick(f.aggregate, w, f.port.advance(0.016), true);
        CHECK(stopped);
        if (!stopped) return;
        CHECK(!f.broker.scope_settled(f.aggregate));
        CHECK(f.broker.stage_screen(*stopped, {0, {}, false}));
        CHECK(f.broker.accept_screen_draw(*stopped, w));
        CHECK(f.complete(w));
        CHECK(f.broker.scope_settled(f.aggregate));
        f.broker.retire_scope(f.aggregate);
        CHECK(!f.broker.scope_settled(f.aggregate));
    }

    void continuation_sealed_observations_preserve_running_scope() {
        ContinuationFixture f;
        const ProducerKey other{2, 10, 1, 1};
        CHECK(!f.broker.seal_observation(f.producer, 0));
        auto w = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        CHECK(f.broker.reserve_producer(
            other, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        const auto first = f.stage(f.producer, w);
        CHECK(first);
        if (!first) return;
        const ObservationRoute route{
            w.output, w.exclusion_epoch, f.scope, w.time + std::chrono::seconds(1)};
        CHECK(f.broker.accept_observation({*first, w, f.scope, {&route, 1}, .5F, 17, true}));
        CHECK(f.broker.seal_observation(f.producer, 0));
        CHECK(f.broker.observation_sealed(f.producer, 0));
        CHECK(!f.broker.observation_sealed(other, 0));
        CHECK(f.broker.seal_collection(w));
        CHECK(f.complete(w));
        w = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        const auto tick = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
        CHECK(tick && tick->packets == 1);
        if (!tick) return;
        CHECK(f.paint(*tick, w));
        CHECK(f.complete(w));
        CHECK(f.broker.needs_frame(w.output));
        w = f.submission(1, 3);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        const auto sealed = f.stage(f.producer, w, 2);
        const auto allowed = f.stage(other, w);
        CHECK(sealed && allowed);
        if (!sealed || !allowed) return;
        const ObservationRoute nextRoute{
            w.output, w.exclusion_epoch, f.scope, w.time + std::chrono::seconds(1)};
        CHECK(!f.broker.accept_observation({*sealed, w, f.scope, {&nextRoute, 1}, .5F, 17, true}));
        CHECK(f.broker.accept_observation({*allowed, w, f.scope, {&nextRoute, 1}, .5F, 18, true}));
        CHECK(f.broker.seal_collection(w));
        CHECK(f.complete(w));
        CHECK(f.broker.needs_frame(w.output));
        f.broker.retire_scope(f.aggregate);
        // Retiring painted aftermath owes the output a repair; it does not just stop drawing.
        CHECK(f.broker.needs_frame(w.output));
        const auto debt = f.broker.erase_debt(w.output);
        CHECK(debt);
        if (!debt) return;
        w = f.submission(1, 4);
        CHECK(f.broker.acquire_submission(w, f.REPAIR));
        CHECK(!f.broker.replay(f.aggregate, w));
        CHECK(f.complete(w, true, debt->revision));
    }

    void continuation_sealed_scope_revocation_and_incarnation() {
        for (const bool revokeOutput : {false, true}) {
            ContinuationFixture f;
            auto w = f.submission(1, 1);
            CHECK(f.broker.acquire_submission(w, f.PAINT));
            CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
            CHECK(f.broker.reserve_producer(
                f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
            const auto staged = f.stage(f.producer, w);
            CHECK(staged);
            if (!staged) continue;
            const ObservationRoute route{
                w.output, w.exclusion_epoch, f.scope, w.time + std::chrono::seconds(1)};
            CHECK(f.broker.accept_observation({*staged, w, f.scope, {&route, 1}, .5F, 17, true}));
            CHECK(f.broker.seal_observation(f.producer, 0));
            CHECK(f.broker.seal_collection(w));
            CHECK(f.complete(w));
            w = f.submission(1, 2);
            CHECK(f.broker.acquire_submission(w, f.PAINT));
            const auto tick = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
            CHECK(tick && tick->packets == 1);
            if (!tick) continue;
            CHECK(f.paint(*tick, w));
            CHECK(f.complete(w));
            CHECK(f.broker.needs_frame(w.output));
            if (revokeOutput)
                f.broker.revoke_output(w.output);
            else
                f.broker.revoke_producer(f.producer);
            CHECK(!f.broker.retained_work(f.aggregate));
            if (!revokeOutput) {
                CHECK(!f.broker.seal_observation(f.producer, 0));
                auto replacement = f.producer;
                ++replacement.incarnation;
                CHECK(f.broker.reserve_producer(replacement,
                    0,
                    PublicationKind::ApprovedPrepaintObservation,
                    f.limits,
                    f.lanes));
                CHECK(!f.broker.observation_sealed(replacement, 0));
                f.broker.retire_scope(f.aggregate);
                w = f.submission(1, 3);
                CHECK(f.broker.acquire_submission(w, f.PAINT));
                CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
                const auto fresh = f.stage(replacement, w);
                CHECK(fresh);
                if (!fresh) continue;
                const ObservationRoute freshRoute{
                    w.output, w.exclusion_epoch, f.scope, w.time + std::chrono::seconds(1)};
                CHECK(f.broker.accept_observation(
                    {*fresh, w, f.scope, {&freshRoute, 1}, .5F, 18, true}));
            }
        }
    }

    void continuation_multi_output_scopes_and_expiry() {
        ContinuationFixture f;
        auto w1 = f.submission(1, 1), w2 = f.submission(2, 1);
        w2.regular_workspace = 7;
        CHECK(f.broker.acquire_submission(w1, f.PAINT));
        CHECK(f.broker.acquire_submission(w2, f.PAINT));
        auto second = f.aggregate;
        second.key.output = w2.output;
        second.scope.workspace = 7;
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_scope(second, f.limits));
        CHECK(f.complete(w2));  // Destination is between output traversals.
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        const auto staged = f.stage(f.producer, w1);
        CHECK(staged);
        if (!staged) return;
        const auto deadline = w1.time + std::chrono::seconds(1);
        const std::array<ObservationRoute, 2> routes{
            {{w1.output, 1, f.scope, deadline}, {w2.output, 1, second.scope, deadline}}};
        auto wrong = routes;
        wrong[1].scope.workspace = 8;
        CHECK(!f.broker.accept_observation({*staged, w1, f.scope, wrong}));
        CHECK(!f.broker.accept_observation({*staged, w1, ScopeKey{ScopeKind::Regular, 9}, routes}));
        CHECK(f.broker.accept_observation({*staged, w1, f.scope, routes}));
        CHECK(!f.broker.accept_observation({*staged, w1, f.scope, routes}));
        CHECK(f.broker.seal_collection(w1));
        CHECK(f.complete(w1));
        w2 = f.submission(2, 2);
        w2.regular_workspace = 7;
        CHECK(f.broker.acquire_submission(w2, f.PAINT));
        CHECK(f.broker.seal_collection(w2));
        CHECK(f.complete(w2));
        w1 = f.submission(1, 2);
        w2 = f.submission(2, 3);
        w2.regular_workspace = 7;
        CHECK(f.broker.acquire_submission(w1, f.PAINT));
        CHECK(f.broker.acquire_submission(w2, f.PAINT));
        const auto t1 = f.broker.begin_output_tick(f.aggregate, w1, f.port.now, true);
        const auto t2 = f.broker.begin_output_tick(second, w2, f.port.advance(0.016), true);
        CHECK(t1 && t2 && t1->packets == 1 && t2->packets == 1 && t2->elapsed == 0);
        if (!t1 || !t2) return;
        CHECK(f.paint(*t1, w1));
        CHECK(f.paint(*t2, w2));
        CHECK(f.complete(w1));
        CHECK(f.complete(w2));
        f.broker.revoke_output(w2.output);
        CHECK(f.broker.erase_debt(w2.output));
        w1 = f.submission(1, 3);
        CHECK(f.broker.acquire_submission(w1, f.PAINT));
        CHECK(!f.broker.begin_output_tick(f.aggregate, w1, f.port.advance(3), true));
        CHECK(f.broker.erase_debt(w1.output));
        CHECK(f.complete(w1));
    }

    void continuation_special_and_pinned_routes_keep_scope_kinds() {
        for (const auto kind : {ScopeKind::Special, ScopeKind::Pinned}) {
            ContinuationFixture f;
            auto w1 = f.submission(1, 1), w2 = f.submission(2, 1);
            w2.special_workspace = 2;
            f.scope = kind == ScopeKind::Pinned ? ScopeKey{kind, 0} : ScopeKey{kind, 2};
            f.aggregate.scope = f.scope;
            auto second = f.aggregate;
            second.key.output = w2.output;
            second.scope = kind == ScopeKind::Pinned ? ScopeKey{kind, 0} : ScopeKey{kind, 2};
            CHECK(f.broker.acquire_submission(w1, f.PAINT));
            CHECK(f.broker.acquire_submission(w2, f.PAINT));
            CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
            CHECK(f.broker.reserve_scope(second, f.limits));
            CHECK(f.broker.reserve_producer(
                f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
            const auto staged = f.stage(f.producer, w1);
            CHECK(staged);
            if (!staged) continue;
            const auto deadline = w1.time + std::chrono::seconds(1);
            const std::array<ObservationRoute, 2> routes{
                {{w1.output, w1.exclusion_epoch, f.scope, deadline},
                    {w2.output, w2.exclusion_epoch, second.scope, deadline}}};
            auto wrong = routes;
            wrong[1].scope = {ScopeKind::Regular, w2.regular_workspace};
            CHECK(!f.broker.accept_observation({*staged, w1, f.scope, wrong}));
            wrong = routes;
            wrong[1].scope.workspace = kind == ScopeKind::Pinned ? 1 : 8;
            CHECK(!f.broker.accept_observation({*staged, w1, f.scope, wrong}));
            CHECK(f.broker.accept_observation({*staged, w1, f.scope, routes}));
            CHECK(f.broker.seal_collection(w1));
            CHECK(f.broker.seal_collection(w2));
            CHECK(f.complete(w1));
            CHECK(f.complete(w2));
            w1 = f.submission(1, 2);
            w2 = f.submission(2, 2);
            w2.special_workspace = 2;
            CHECK(f.broker.acquire_submission(w1, f.PAINT));
            CHECK(f.broker.acquire_submission(w2, f.PAINT));
            const auto firstTick = f.broker.begin_output_tick(f.aggregate, w1, f.port.now, true);
            const auto secondTick = f.broker.begin_output_tick(second, w2, f.port.now, true);
            CHECK(firstTick && secondTick && firstTick->packets == 1 && secondTick->packets == 1);
            if (!firstTick || !secondTick) continue;
            CHECK(f.broker.stage_screen(*firstTick, {0, {}, false}));
            CHECK(f.broker.stage_screen(*secondTick, {0, {}, false}));
            CHECK(f.broker.accept_screen_draw(*firstTick, w1));
            CHECK(f.broker.accept_screen_draw(*secondTick, w2));
            CHECK(f.complete(w1));
            CHECK(f.complete(w2));
        }
    }

    void continuation_rejects_a_different_active_special_workspace() {
        ContinuationFixture f;
        auto source = f.submission(1, 1), destination = f.submission(2, 1);
        destination.special_workspace = 9;
        f.scope = {ScopeKind::Special, 2};
        f.aggregate.scope = f.scope;
        auto other = f.aggregate;
        other.key.output = destination.output;
        other.scope.workspace = 9;
        CHECK(f.broker.acquire_submission(source, f.PAINT));
        CHECK(f.broker.acquire_submission(destination, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_scope(other, f.limits));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        const auto staged = f.stage(f.producer, source);
        CHECK(staged);
        if (!staged) return;
        const auto deadline = source.time + std::chrono::seconds(1);
        const std::array<ObservationRoute, 2> routes{
            {{source.output, source.exclusion_epoch, f.scope, deadline},
                {destination.output, destination.exclusion_epoch, other.scope, deadline}}};
        CHECK(!f.broker.accept_observation({*staged, source, f.scope, routes}));
        // A rejected route batch does not consume the source receipt.
        CHECK(f.broker.accept_observation(
            {*staged, source, f.scope, std::span<const ObservationRoute>{routes.data(), 1}}));
    }

    void continuation_motion_clips_each_output_before_authorizing_it() {
        const Box lower{700, 900, 1920, 1080};
        const Box left{0, 0, 1600, 900};
        const Box right{1600, 0, 1600, 900};
        const Box sweep{1500, 810, 400, 360};
        const auto bottom = motion_fragment(sweep, lower);
        CHECK((bottom == Box{1500, 900, 400, 270}));
        CHECK((motion_fragment(sweep, left) == Box{1500, 810, 100, 90}));
        CHECK((motion_fragment(sweep, right) == Box{1600, 810, 300, 90}));
        CHECK(!is_usable(motion_fragment(bottom, right)));
        CHECK(
            !is_usable(motion_fragment({0, 0, std::numeric_limits<double>::infinity(), 1}, left)));
        const SubmissionWitness witness{.output = {3, 1},
            .logical_x = lower.x,
            .logical_y = lower.y,
            .logical_width = lower.w,
            .logical_height = lower.h};
        const std::array<std::uint64_t, 1> only{3};
        const std::array<std::uint64_t, 2> ambiguous{3, 4};
        CHECK(!current_output_footprint(sweep, witness, only));
        CHECK(current_output_footprint(bottom, witness, only));
        CHECK(!current_output_footprint(bottom, witness, ambiguous));
    }

    void continuation_current_output_footprint_requires_unambiguous_containment() {
        SubmissionWitness witness{};
        witness.output = {1, 7};
        witness.logical_x = -800;
        witness.logical_y = 50;
        witness.logical_width = 800;
        witness.logical_height = 600;
        const std::array<std::uint64_t, 1> current{1};
        const std::array<std::uint64_t, 1> other{2};
        const std::array<std::uint64_t, 2> overlapping{1, 2};
        const Box inside{-790, 60, 100, 80};
        CHECK(current_output_footprint(inside, witness, current));
        CHECK(current_output_footprint({-800, 50, 800, 600}, witness, current));
        CHECK(!current_output_footprint(inside, witness, {}));
        CHECK(!current_output_footprint(inside, witness, other));
        CHECK(!current_output_footprint(inside, witness, overlapping));
        CHECK(!current_output_footprint({-801, 60, 100, 80}, witness, current));
        CHECK(!current_output_footprint({-100, 60, 101, 80}, witness, current));
        CHECK(!current_output_footprint({-790, 49, 100, 80}, witness, current));
        CHECK(!current_output_footprint({-790, 600, 100, 51}, witness, current));
        CHECK(!current_output_footprint({-790, 60, 0, 80}, witness, current));
        const auto infinity = std::numeric_limits<double>::infinity();
        const auto nan = std::numeric_limits<double>::quiet_NaN();
        CHECK(!current_output_footprint({nan, 60, 100, 80}, witness, current));
        CHECK(!current_output_footprint({-790, 60, infinity, 80}, witness, current));
        CHECK(!current_output_footprint(
            {std::numeric_limits<double>::max(), 60, std::numeric_limits<double>::max(), 80},
            witness,
            current));
        auto invalid = witness;
        invalid.logical_width = infinity;
        CHECK(!current_output_footprint(inside, invalid, current));
        invalid = witness;
        invalid.logical_x = nan;
        CHECK(!current_output_footprint(inside, invalid, current));
        invalid = witness;
        invalid.logical_height = 0;
        CHECK(!current_output_footprint(inside, invalid, current));
        invalid = witness;
        invalid.logical_x = std::numeric_limits<double>::max();
        invalid.logical_width = std::numeric_limits<double>::max();
        CHECK(!current_output_footprint(inside, invalid, current));
    }

    void continuation_observation_binds_the_current_output_submission() {
        ContinuationFixture f;
        const auto source = f.submission(1, 1);
        const auto other = f.submission(2, 1);
        CHECK(f.broker.acquire_submission(source, f.PAINT));
        CHECK(f.broker.acquire_submission(other, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        const auto staged = f.stage(f.producer, source);
        CHECK(staged);
        if (!staged) return;
        const ObservationRoute route{
            source.output, source.exclusion_epoch, f.scope, source.time + std::chrono::seconds(1)};
        auto wrong = source;
        ++wrong.output.incarnation;
        CHECK(!f.broker.accept_observation({*staged, wrong, f.scope, {&route, 1}}));
        wrong = source;
        ++wrong.serial;
        CHECK(!f.broker.accept_observation({*staged, wrong, f.scope, {&route, 1}}));
        wrong = source;
        ++wrong.buffer;
        CHECK(!f.broker.accept_observation({*staged, wrong, f.scope, {&route, 1}}));
        auto stale_route = route;
        ++stale_route.output.incarnation;
        CHECK(!f.broker.accept_observation({*staged, source, f.scope, {&stale_route, 1}}));
        stale_route = route;
        ++stale_route.exclusion_epoch;
        CHECK(!f.broker.accept_observation({*staged, source, f.scope, {&stale_route, 1}}));
        CHECK(f.broker.accept_observation({*staged, source, f.scope, {&route, 1}}));
        CHECK(f.broker.seal_collection(source));
        CHECK(f.broker.seal_collection(other));
        CHECK(f.complete(source));
        CHECK(f.complete(other));
        const auto next = f.submission(1, 2);
        const auto otherNext = f.submission(2, 2);
        CHECK(f.broker.acquire_submission(next, f.PAINT));
        CHECK(f.broker.acquire_submission(otherNext, f.PAINT));
        auto other_scope = f.aggregate;
        other_scope.key.output = otherNext.output;
        CHECK(f.broker.reserve_scope(other_scope, f.limits));
        const auto tick = f.broker.begin_output_tick(f.aggregate, next, f.port.now, true);
        const auto otherTick = f.broker.begin_output_tick(other_scope, otherNext, f.port.now, true);
        CHECK(tick && tick->packets == 1);
        CHECK(otherTick && otherTick->packets == 0);
    }

    void continuation_stock_observation_rejects_cross_output_routes() {
        ContinuationFixture f;
        auto source = f.submission(1, 1);
        auto other = f.submission(2, 1);
        for (auto *w : {&source, &other}) {
            w->evidence = ContinuationEvidence::Stock;
            w->stock_token = w->output.monitor;
            w->exclusion_epoch = w->physical_output = w->swapchain = w->buffer = w->renderbuffer =
                0;
            w->scene_resources = w->context = w->backend = w->egl_owner = 0;
            w->primary_pass = w->main_fb = w->main_color = w->out_fb = 0;
        }
        constexpr Admission stock{true, false, false, true};
        CHECK(f.broker.acquire_submission(source, stock));
        CHECK(f.broker.acquire_submission(other, stock));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        auto other_scope = f.aggregate;
        other_scope.key.output = other.output;
        CHECK(f.broker.reserve_scope(other_scope, f.limits));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        const auto staged = f.stage(f.producer, source);
        CHECK(staged);
        if (!staged) return;
        const auto deadline = source.time + std::chrono::seconds(1);
        const std::array<ObservationRoute, 2> routes{
            {{source.output, source.exclusion_epoch, f.scope, deadline},
                {other.output, other.exclusion_epoch, f.scope, deadline}}};
        CHECK(!f.broker.accept_observation({*staged, source, f.scope, routes}));
        CHECK(!f.broker.accept_observation(
            {*staged, source, f.scope, std::span<const ObservationRoute>{routes.data() + 1, 1}}));
        auto wrong_scope = routes[0];
        wrong_scope.scope = {ScopeKind::Pinned, 0};
        CHECK(!f.broker.accept_observation({*staged, source, f.scope, {&wrong_scope, 1}}));
        auto expired = routes[0];
        expired.expires = source.time;
        CHECK(!f.broker.accept_observation({*staged, source, f.scope, {&expired, 1}}));
        auto excessive = routes[0];
        excessive.expires = source.time + std::chrono::seconds(3);
        CHECK(!f.broker.accept_observation({*staged, source, f.scope, {&excessive, 1}}));
        CHECK(f.broker.accept_observation(
            {*staged, source, f.scope, std::span<const ObservationRoute>{routes.data(), 1}}));
    }

    void continuation_stock_motion_waits_for_independent_output() {
        ContinuationFixture f;
        const auto stamp = [&](std::uint64_t monitor, std::uint64_t serial) {
            auto w = f.submission(monitor, serial);
            w.evidence = ContinuationEvidence::Stock;
            w.stock_token = serial;
            w.exclusion_epoch = w.physical_output = w.swapchain = w.buffer = w.renderbuffer = 0;
            w.scene_resources = w.context = w.backend = w.egl_owner = 0;
            w.primary_pass = w.main_fb = w.main_color = w.out_fb = 0;
            w.regular_workspace = monitor == 1 ? 1 : 7;
            return w;
        };
        constexpr Admission stock{true, false, false, true};
        const ScopedContinuation other{{10, 0, {2, 1}}, {ScopeKind::Regular, 7}};
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        const auto publish = [&](const SubmissionWitness &source, std::uint64_t revision) {
            const auto staged = f.stage(f.producer, source, revision);
            CHECK(staged);
            if (!staged) return std::uint64_t{};
            const ObservationRoute route{
                source.output, 0, f.scope, source.time + std::chrono::seconds(1)};
            CHECK(f.broker.accept_observation(
                {*staged, source, f.scope, {&route, 1}, .4F, 73, true, true}));
            CHECK(!f.broker.defer_stock_motion(*staged, source, f.aggregate));
            const auto ticket = f.broker.defer_stock_motion(*staged, source, other);
            CHECK(ticket);
            CHECK(!f.broker.defer_stock_motion(*staged, source, other));
            CHECK(f.broker.publish_notice(
                {f.producer, 0, {revision}, ProducerNoticeKind::Progress, .4F, 73}));
            return ticket;
        };
        const auto first = stamp(1, 1);
        CHECK(f.broker.acquire_submission(first, stock));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        const auto ticket = publish(first, 1);
        CHECK(!f.broker.collect_stock_motion(ticket, first));
        CHECK(f.broker.finish_stock_frame(first));
        // A faster source produces another revision before the neighbour renders.
        const auto second = stamp(1, 2);
        CHECK(f.broker.acquire_submission(second, stock));
        const auto next = publish(second, 2);
        const auto own = f.broker.begin_output_tick(f.aggregate, second, second.time, true);
        CHECK(own && f.paint(*own, second));
        CHECK(f.broker.finish_stock_frame(second));
        auto dest = stamp(2, 3);
        dest.regular_workspace = 8;
        CHECK(f.broker.acquire_submission(dest, stock));
        CHECK(f.broker.reserve_scope(other, f.limits));
        CHECK(!f.broker.collect_stock_motion(ticket, dest));
        CHECK(f.broker.finish_stock_frame(dest));
        dest = stamp(2, 4);
        CHECK(f.broker.acquire_submission(dest, stock));
        CHECK(f.broker.collect_stock_motion(ticket, dest));
        CHECK(!f.broker.collect_stock_motion(ticket, dest));
        CHECK(f.broker.collect_stock_motion(next, dest));
        CHECK(f.broker.finish_stock_frame(dest));
        dest = stamp(2, 5);
        CHECK(f.broker.acquire_submission(dest, stock));
        const auto tick = f.broker.begin_output_tick(other, dest, dest.time, true);
        CHECK(tick && tick->packets == 2 && tick->notices == 0);
        if (!tick) return;
        const auto a = f.broker.packet(*tick, 0), b = f.broker.packet(*tick, 1);
        CHECK(a && b && a->revision.value == 1 && b->revision.value == 2);
        CHECK(f.paint(*tick, dest));
        CHECK(f.broker.finish_stock_frame(dest));
        const auto third = stamp(1, 6);
        CHECK(f.broker.acquire_submission(third, stock));
        const auto revoked = publish(third, 3);
        f.broker.revoke_producer(f.producer);
        dest = stamp(2, 7);
        CHECK(f.broker.acquire_submission(dest, stock));
        CHECK(!f.broker.collect_stock_motion(revoked, dest));
    }

    void continuation_revoked_stock_observation_cannot_publish() {
        ContinuationFixture f;
        auto source = f.submission(1, 1);
        source.evidence = ContinuationEvidence::Stock;
        source.stock_token = 1;
        source.exclusion_epoch = source.physical_output = source.swapchain = source.buffer =
            source.renderbuffer = 0;
        source.scene_resources = source.context = source.backend = source.egl_owner = 0;
        source.primary_pass = source.main_fb = source.main_color = source.out_fb = 0;
        constexpr Admission stock{true, false, false, true};
        CHECK(f.broker.acquire_submission(source, stock));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        const auto staged = f.stage(f.producer, source);
        CHECK(staged);
        if (!staged) return;
        const auto receipt = std::make_shared<PublicationReceipt>();
        CHECK(receipt->begin(1));
        CHECK(f.broker.bind_publication_receipt(*staged, receipt, 1));
        f.broker.revoke_producer(f.producer);
        CHECK(receipt->snapshot().result == PublicationResult::Revoked);
        const ObservationRoute route{
            source.output, source.exclusion_epoch, f.scope, source.time + std::chrono::seconds(1)};
        CHECK(!f.broker.accept_observation({*staged, source, f.scope, {&route, 1}}));
        CHECK(!f.broker.retained_work(f.aggregate));
    }

    void continuation_stock_output_replacement_does_not_inherit_queued_work() {
        ContinuationFixture f;
        auto source = f.submission(1, 1);
        source.evidence = ContinuationEvidence::Stock;
        source.stock_token = 1;
        source.exclusion_epoch = source.physical_output = source.swapchain = source.buffer =
            source.renderbuffer = 0;
        source.scene_resources = source.context = source.backend = source.egl_owner = 0;
        source.primary_pass = source.main_fb = source.main_color = source.out_fb = 0;
        constexpr Admission stock{true, false, false, true};
        CHECK(f.broker.acquire_submission(source, stock));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        const auto staged = f.stage(f.producer, source);
        CHECK(staged);
        if (!staged) return;
        const ObservationRoute route{
            source.output, 0, f.scope, source.time + std::chrono::seconds(1)};
        CHECK(f.broker.accept_observation({*staged, source, f.scope, {&route, 1}}));
        CHECK(f.broker.seal_collection(source));
        CHECK(f.broker.composed({source, 1, {}, ContinuationEvidence::Stock}));
        CHECK(f.broker.commit_result({source, 1, true, ContinuationEvidence::Stock}));
        f.broker.revoke_output(source.output);

        auto replacement = source;
        ++replacement.output.incarnation;
        ++replacement.serial;
        ++replacement.model_frame;
        ++replacement.stock_token;
        CHECK(f.broker.acquire_submission(replacement, stock));
        auto replacement_scope = f.aggregate;
        replacement_scope.key.output = replacement.output;
        CHECK(f.broker.reserve_scope(replacement_scope, f.limits));
        CHECK(!f.broker.begin_output_tick(f.aggregate, replacement, f.port.now, true));
        CHECK(!f.broker.replay(f.aggregate, replacement));
        const auto tick =
            f.broker.begin_output_tick(replacement_scope, replacement, f.port.now, true);
        CHECK(tick && tick->packets == 0);
        CHECK(!f.broker.acquire_submission(source, stock));
    }

    void continuation_stock_observation_rejects_stale_output_witness() {
        ContinuationFixture f;
        auto old = f.submission(1, 1);
        old.evidence = ContinuationEvidence::Stock;
        old.stock_token = 1;
        old.exclusion_epoch = old.physical_output = old.swapchain = old.buffer = old.renderbuffer =
            0;
        old.scene_resources = old.context = old.backend = old.egl_owner = 0;
        old.primary_pass = old.main_fb = old.main_color = old.out_fb = 0;
        constexpr Admission stock{true, false, false, true};
        CHECK(f.broker.acquire_submission(old, stock));
        f.broker.revoke_output(old.output);

        auto current = old;
        ++current.output.incarnation;
        ++current.serial;
        ++current.stock_token;
        CHECK(f.broker.acquire_submission(current, stock));
        auto scope = f.aggregate;
        scope.key.output = current.output;
        CHECK(f.broker.reserve_scope(scope, f.limits));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        const auto staged = f.stage(f.producer, current);
        CHECK(staged);
        if (!staged) return;
        const ObservationRoute oldRoute{old.output, 0, f.scope, old.time + std::chrono::seconds(1)};
        const ObservationRoute currentRoute{
            current.output, 0, f.scope, current.time + std::chrono::seconds(1)};
        CHECK(!f.broker.accept_observation({*staged, old, f.scope, {&oldRoute, 1}}));
        CHECK(!f.broker.accept_observation({*staged, old, f.scope, {&currentRoute, 1}}));
        CHECK(!f.broker.accept_observation({*staged, current, f.scope, {&oldRoute, 1}}));
        CHECK(!f.broker.retained_work(scope));
        CHECK(f.broker.accept_observation({*staged, current, f.scope, {&currentRoute, 1}}));
        CHECK(f.broker.retained_work(scope));
    }

    void continuation_stock_replaced_producer_rejects_old_stage_and_commit() {
        ContinuationFixture f;
        auto old = f.submission(1, 1);
        old.evidence = ContinuationEvidence::Stock;
        old.stock_token = 1;
        old.exclusion_epoch = old.physical_output = old.swapchain = old.buffer = old.renderbuffer =
            0;
        old.scene_resources = old.context = old.backend = old.egl_owner = 0;
        old.primary_pass = old.main_fb = old.main_color = old.out_fb = 0;
        constexpr Admission stock{true, false, false, true};
        CHECK(f.broker.acquire_submission(old, stock));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        const auto oldStage = f.stage(f.producer, old);
        CHECK(oldStage);
        if (!oldStage) return;
        CHECK(f.broker.composed({old, 1, {}, ContinuationEvidence::Stock}));
        CHECK(f.broker.commit_result({old, 1, true, ContinuationEvidence::Stock}));
        f.broker.revoke_producer(f.producer);

        auto replacement = f.producer;
        ++replacement.incarnation;
        CHECK(f.broker.reserve_producer(
            replacement, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        auto current = old;
        ++current.serial;
        ++current.model_frame;
        ++current.stock_token;
        CHECK(f.broker.acquire_submission(current, stock));
        const auto staged = f.stage(replacement, current);
        CHECK(staged);
        if (!staged) return;
        const ObservationRoute route{
            current.output, 0, f.scope, current.time + std::chrono::seconds(1)};
        CHECK(!f.broker.accept_observation({*oldStage, current, f.scope, {&route, 1}}));
        CHECK(!f.broker.retained_work(f.aggregate));
        CHECK(f.broker.accept_observation({*staged, current, f.scope, {&route, 1}}));
        CHECK(f.broker.seal_collection(current));
        CHECK(f.broker.composed({current, 2, {}, ContinuationEvidence::Stock}));
        CHECK(!f.broker.commit_result({old, 1, true, ContinuationEvidence::Stock}));
        CHECK(f.broker.commit_result({current, 2, true, ContinuationEvidence::Stock}));

        auto next = current;
        ++next.serial;
        ++next.model_frame;
        ++next.stock_token;
        CHECK(f.broker.acquire_submission(next, stock));
        const auto tick = f.broker.begin_output_tick(f.aggregate, next, f.port.now, true);
        CHECK(tick && tick->packets == 1);
        if (!tick) return;
        const auto packet = f.broker.packet(*tick, 0);
        CHECK(packet && packet->producer == replacement);
        CHECK(f.paint(*tick, next));
        CHECK(f.broker.composed({next, 3, {}, ContinuationEvidence::Stock}));
        CHECK(!f.broker.commit_result({old, 1, true, ContinuationEvidence::Stock}));
        CHECK(
            !f.broker.committed_revision(f.aggregate, {old, 1, true, ContinuationEvidence::Stock}));
        CHECK(f.broker.commit_result({next, 3, true, ContinuationEvidence::Stock}));
        CHECK(f.broker.committed_revision(
                  f.aggregate, {next, 3, true, ContinuationEvidence::Stock}) == tick->revision);
    }

    void continuation_failed_stock_present_does_not_retire_another_output() {
        ContinuationFixture f;
        auto first = f.submission(1, 1);
        auto second = f.submission(2, 1);
        for (auto *w : {&first, &second}) {
            w->evidence = ContinuationEvidence::Stock;
            w->stock_token = w->output.monitor;
            w->exclusion_epoch = w->physical_output = w->swapchain = w->buffer = w->renderbuffer =
                0;
            w->scene_resources = w->context = w->backend = w->egl_owner = 0;
            w->primary_pass = w->main_fb = w->main_color = w->out_fb = 0;
        }
        constexpr Admission stock{true, false, false, true};
        CHECK(f.broker.acquire_submission(first, stock));
        CHECK(f.broker.acquire_submission(second, stock));
        auto other_scope = f.aggregate;
        other_scope.key.output = second.output;
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_scope(other_scope, f.limits));
        const auto a = f.broker.begin_output_tick(f.aggregate, first, f.port.now, true);
        const auto b = f.broker.begin_output_tick(other_scope, second, f.port.now, true);
        CHECK(a && b);
        if (!a || !b) return;
        CHECK(f.paint(*a, first));
        CHECK(f.paint(*b, second));
        CHECK(f.broker.composed({first, 1, {}, ContinuationEvidence::Stock}));
        CHECK(f.broker.composed({second, 2, {}, ContinuationEvidence::Stock}));
        CHECK(f.broker.commit_result({first, 1, false, ContinuationEvidence::Stock}));
        CHECK(f.broker.commit_result({second, 2, true, ContinuationEvidence::Stock}));
        CHECK(!f.broker.committed_revision(
            f.aggregate, {first, 1, true, ContinuationEvidence::Stock}));
        CHECK(f.broker.committed_revision(
            other_scope, {second, 2, true, ContinuationEvidence::Stock}));
        CHECK(!f.broker.erase_debt(first.output));
        CHECK(!f.broker.erase_debt(second.output));
    }

    void continuation_observation_requires_explicit_final_approval() {
        LifecycleFixture f;
        int approved = 0;
        f.port.continuation_approval = [&](Handle, const Observation &, const FrameStamp &) {
            ++approved;
        };
        f.probe().native_presentation = true;
        f.window();
        f.frame();
        CHECK(approved == 0);
        f.probe().continuation_observation = true;
        f.frame();
        CHECK(approved == 1);
        f.port.workspace_switches.insert(1);
        f.frame();
        CHECK(approved == 1);
        f.port.workspace_switches.clear();
        f.port.windows.at(1).no_screen_share = true;
        f.frame();
        CHECK(approved == 1);
        LifecycleFixture fallback;
        int fallback_approvals = 0;
        fallback.port.continuation_approval = [&](Handle, const Observation &, const FrameStamp &) {
            ++fallback_approvals;
        };
        fallback.probe().continuation_observation = true;
        fallback.probe().project_native_fallback = true;
        fallback.window();
        fallback.frame();
        CHECK(fallback_approvals == 0);
    }

    void continuation_owner_does_not_approve_an_unsettled_observation() {
        LifecycleFixture f;
        f.probe().settle_alpha = true;
        f.probe().continuation_observation = true;
        f.probe().publish_projected_work = true;
        f.window();
        auto &window = f.port.windows.at(1);
        window.goal_body.x += 25;
        f.frame();
        CHECK(f.port.alpha_settled.size() == 1);
        CHECK(f.port.continuation_geometries.empty());
        CHECK(f.port.continuation_owner_geometries.size() == 1);
        if (f.port.continuation_owner_geometries.empty()) return;
        const auto &geometry = f.port.continuation_owner_geometries.front();
        CHECK(!geometry.observation_requested && geometry.owner_requested);
        CHECK(detail::same_box(geometry.capture, window.capture));
        CHECK(detail::same_box(geometry.footprint, window.capture));
    }

    void continuation_reentrant_settlement_and_reload_deny() {
        for (int action = 0; action != 4; ++action) {
            LifecycleFixture f;
            int approved = 0, settled = 0;
            f.port.continuation_approval = [&](Handle, const Observation &, const FrameStamp &) {
                ++approved;
            };
            f.probe().continuation_observation = true;
            f.probe().settle_alpha = true;
            f.port.after_settle = [&](WindowId window) {
                ++settled;
                if (action == 0)
                    f.module.reload();  // Shader entries intentionally survive reload.
                else if (action == 1)
                    f.module.monitor_changed(1);
                else if (action == 2)
                    f.module.unmap(window);
                else {
                    auto disabled = f.policy;
                    disabled.enabled = false;
                    f.module.configure(disabled);
                }
            };
            f.window();
            f.frame();
            CHECK(settled == 1);
            CHECK(approved == 0);
        }
    }

    void continuation_stage_rejects_bad_data_and_discarded_revisions() {
        ContinuationFixture f;
        const auto w = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        const std::array<float, 1> invalid{std::numeric_limits<float>::quiet_NaN()};
        CHECK(!f.broker.stage_records(
            f.producer, 0, {1}, {w.model_frame}, 1, std::as_bytes(std::span{invalid})));
        const auto staged = f.stage(f.producer, w);
        CHECK(staged);
        if (!staged) return;
        CHECK(f.broker.discard_staged(*staged));
        CHECK(!f.broker.accept_owner({*staged, w, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(!f.stage(f.producer, w, 1));
        const auto expiring = f.stage(f.producer, w, 2);
        CHECK(expiring);
        f.broker.expire(Clock::now() + std::chrono::seconds(3));
        if (expiring)
            CHECK(!f.broker.accept_owner({*expiring, w, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(!f.stage(f.producer, w, 2));
        f.broker.revoke_producer(f.producer);
        CHECK(!f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
    }

    void continuation_unpainted_candidate_does_not_create_erase_debt() {
        ContinuationFixture f;
        const auto w = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        const auto tick = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
        CHECK(tick);
        if (!tick) return;
        CHECK(f.broker.stage_screen(*tick, {1, {10, 20, 30, 40}, true}));
        auto unrelated = w;
        ++unrelated.buffer;
        CHECK(!f.broker.note_screen_paint(f.aggregate, tick->revision, unrelated));
        // Dropped native pass: no actual paint began, so repair isn't needed.
        CHECK(f.broker.reject_screen(*tick, w));
        CHECK(!f.broker.erase_debt(w.output));
    }

    void continuation_failed_candidate_retires_mutated_state() {
        ContinuationFixture f;
        auto w = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        const auto tick = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
        CHECK(tick);
        if (!tick) return;
        CHECK(f.paint(*tick, w));
        CHECK(f.complete(w, false));
        CHECK(f.broker.erase_debt(w.output));
        w = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(!f.broker.replay(f.aggregate, w));
        CHECK(!f.broker.begin_output_tick(f.aggregate, w, f.port.now, true));
        CHECK(f.complete(w));
    }

    void continuation_revoke_during_observation_cannot_publish() {
        LifecycleFixture model;
        ContinuationFixture f;
        const auto w = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        const auto staged = f.stage(f.producer, w);
        CHECK(staged);
        if (!staged) return;
        const std::array<ObservationRoute, 1> routes{
            {{w.output, w.exclusion_epoch, f.scope, w.time + std::chrono::seconds(1)}}};
        bool attempted = false, published = false;
        model.port.continuation_approval = [&](Handle, const Observation &, const FrameStamp &) {
            f.broker.revoke_producer(f.producer);
            attempted = true;
            published = f.broker.accept_observation({*staged, w, f.scope, routes});
        };
        model.probe().continuation_observation = true;
        model.window();
        model.frame();
        CHECK(attempted && !published);
    }

    void continuation_simultaneous_declarations_have_separate_outcomes() {
        ContinuationFixture f;
        const auto w = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        CHECK(f.broker.reserve_producer(
            f.producer, 1, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        const std::array<float, 1> data{0.2F};
        const auto bytes = std::as_bytes(std::span{data});
        const auto first = f.stage(f.producer, w);
        const auto second = f.broker.stage_records(f.producer, 1, {1}, {w.model_frame}, 1, bytes);
        CHECK(first && second);
        if (!first || !second) return;
        CHECK(!f.stage(f.producer, w));
        CHECK(!f.broker.stage_records(f.producer, 1, {1}, {w.model_frame}, 1, bytes));

        const auto firstReceipt = std::make_shared<PublicationReceipt>();
        const auto secondReceipt = std::make_shared<PublicationReceipt>();
        CHECK(firstReceipt->begin(1));
        CHECK(secondReceipt->begin(1));
        CHECK(f.broker.bind_publication_receipt(*first, firstReceipt, 1));
        CHECK(f.broker.bind_publication_receipt(*second, secondReceipt, 1));
        CHECK(f.broker.discard_staged(*second));
        CHECK(secondReceipt->snapshot().id == 1 &&
              secondReceipt->snapshot().result == PublicationResult::Rejected);
        CHECK(firstReceipt->snapshot().id == 0);
        CHECK(f.broker.accept_owner({*first, w, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(firstReceipt->snapshot().id == 1 &&
              firstReceipt->snapshot().result == PublicationResult::Accepted);
        CHECK(secondReceipt->snapshot().result == PublicationResult::Rejected);
        CHECK(!f.stage(f.producer, w));
        CHECK(!f.broker.stage_records(f.producer, 1, {1}, {w.model_frame}, 1, bytes));
    }

    void continuation_declarations_have_independent_receipts() {
        ContinuationFixture f;
        auto w = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        auto other = f.aggregate;
        other.key.declaration = 1;
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_scope(other, f.limits));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        CHECK(f.broker.reserve_producer(
            f.producer, 1, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        const std::array<float, 1> data{0.2F};
        const auto first = f.stage(f.producer, w);
        const auto second = f.broker.stage_records(
            f.producer, 1, {1}, {w.model_frame}, 1, std::as_bytes(std::span{data}));
        CHECK(first && second);
        if (!first || !second) return;
        CHECK(f.broker.accept_owner(
            {*first, w, f.scope, OwnerDrawProof::FinalMappedBody, 0, 0, true}));
        CHECK(f.broker.accept_owner({*second, w, f.scope, OwnerDrawProof::FinalMappedBody}));
        const ProducerNotice uncertified{f.producer, 1, {1}, ProducerNoticeKind::Interrupted, 1};
        CHECK(!f.broker.publish_notice(uncertified));
        const ProducerNotice completion{f.producer, 0, {1}, ProducerNoticeKind::Completed, 1};
        CHECK(f.broker.publish_notice(completion));
        CHECK(!f.broker.publish_notice(completion));
        CHECK(f.broker.seal_collection(w));
        CHECK(f.complete(w));
        w = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        const auto tick1 = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
        const auto tick2 = f.broker.begin_output_tick(other, w, f.port.now, true);
        CHECK(tick1 && tick2 && tick1->packets == 1 && tick2->packets == 1);
        if (!tick1 || !tick2) return;
        const auto notice = f.broker.notice(*tick1, 0);
        CHECK(tick1->notices == 1 && notice && notice->kind == ProducerNoticeKind::Completed);
        CHECK(tick2->notices == 0);
        CHECK(f.paint(*tick1, w));
        CHECK(f.paint(*tick2, w));
        CHECK(f.complete(w));
        f.broker.revoke_producer(f.producer);
        CHECK(f.broker.erase_debt(w.output));
    }

    void continuation_interruption_notices_are_scoped_and_ordered() {
        ContinuationFixture f;
        auto source = f.submission(1, 1), target = f.submission(2, 1);
        target.regular_workspace = 7;
        auto target_scope = f.aggregate;
        target_scope.key.output = target.output;
        target_scope.scope.workspace = 7;
        auto hidden_scope = f.aggregate;
        hidden_scope.scope.workspace = 99;
        CHECK(f.broker.acquire_submission(source, f.PAINT));
        CHECK(f.broker.acquire_submission(target, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_scope(target_scope, f.limits));
        CHECK(f.broker.reserve_scope(hidden_scope, f.limits));
        const ProducerKey later{2, 10, 1, 1};
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        CHECK(f.broker.reserve_producer(
            later, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        const auto original = f.stage(f.producer, source);
        const auto laterStaged = f.stage(later, source);
        CHECK(original && laterStaged);
        if (!original || !laterStaged) return;
        const auto deadline = source.time + std::chrono::seconds(1);
        const std::array<ObservationRoute, 2> routes{
            {{source.output, source.exclusion_epoch, f.scope, deadline},
                {target.output, target.exclusion_epoch, target_scope.scope, deadline}}};
        CHECK(f.broker.accept_observation({*original, source, f.scope, routes, .5F, 77, true}));
        ProducerNotice notice{f.producer,
            0,
            {1},
            ProducerNoticeKind::Progress,
            .5F,
            77,
            {ScopeKind::Pinned, 0}};  // Publisher cannot choose the delivered scope.
        auto wrong = notice;
        wrong.event_seed = 78;
        CHECK(!f.broker.publish_notice(wrong));
        wrong = notice;
        wrong.revision.value = 2;
        CHECK(!f.broker.publish_notice(wrong));
        CHECK(f.broker.publish_notice(notice));
        CHECK(!f.broker.publish_notice(notice));
        notice.kind = ProducerNoticeKind::Interrupted;
        CHECK(f.broker.publish_notice(notice));  // Terminal capacity is independent of progress.
        CHECK(!f.broker.publish_notice(notice));
        notice.kind = ProducerNoticeKind::OwnerDetached;
        CHECK(f.broker.publish_notice(notice));
        CHECK(!f.broker.publish_notice(notice));
        CHECK(!f.broker.accept_owner(
            {*laterStaged, source, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(f.broker.seal_collection(source));
        CHECK(f.broker.seal_collection(target));
        CHECK(f.complete(source));
        CHECK(f.complete(target));
        source = f.submission(1, 2);
        target = f.submission(2, 2);
        target.regular_workspace = 7;
        CHECK(f.broker.acquire_submission(source, f.PAINT));
        CHECK(f.broker.acquire_submission(target, f.PAINT));
        const auto first = f.broker.begin_output_tick(f.aggregate, source, f.port.now, true);
        const auto second = f.broker.begin_output_tick(target_scope, target, f.port.now, true);
        const auto hidden = f.broker.begin_output_tick(hidden_scope, source, f.port.now, false);
        CHECK(first && second && hidden);
        if (!first || !second || !hidden) return;
        CHECK(first->packets == 1 && second->packets == 1 && hidden->packets == 0);
        CHECK(first->notices == 3 && second->notices == 3 && hidden->notices == 0);
        const auto progress = f.broker.notice(*first, 0);
        const auto interrupted = f.broker.notice(*first, 1);
        const auto targetInterrupted = f.broker.notice(*second, 1);
        const auto detached = f.broker.notice(*first, 2);
        CHECK(progress && progress->kind == ProducerNoticeKind::Progress &&
              progress->scope == f.scope);
        CHECK(interrupted && interrupted->kind == ProducerNoticeKind::Interrupted &&
              interrupted->revision.value == 1 && interrupted->event_seed == 77 &&
              interrupted->scope == f.scope);
        CHECK(targetInterrupted && targetInterrupted->scope == target_scope.scope &&
              targetInterrupted->event_seed == 77);
        CHECK(detached && detached->kind == ProducerNoticeKind::OwnerDetached &&
              detached->revision.value == 1 && detached->event_seed == 77 &&
              detached->scope == f.scope);
        CHECK(f.paint(*first, source));
        CHECK(f.paint(*second, target));
        CHECK(f.broker.stage_screen(*hidden, {0, {}, false}));
        CHECK(f.broker.accept_screen_draw(*hidden, source));
        CHECK(f.complete(source));
        CHECK(f.complete(target));
        CHECK(f.broker.discard_staged(*laterStaged));
        source = f.submission(1, 3);
        CHECK(f.broker.acquire_submission(source, f.PAINT));
        const auto resumed = f.stage(later, source, 2);
        CHECK(resumed);
        if (resumed)
            CHECK(f.broker.accept_owner(
                {*resumed, source, f.scope, OwnerDrawProof::FinalMappedBody}));
    }

    void continuation_interrupt_discards_unaccepted_newer_stage() {
        ContinuationFixture f;
        auto w = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        const auto first = f.stage(f.producer, w);
        CHECK(first);
        if (!first) return;
        CHECK(f.broker.accept_owner(
            {*first, w, f.scope, OwnerDrawProof::FinalMappedBody, .5F, 17, true}));
        CHECK(f.broker.seal_collection(w));
        CHECK(f.complete(w));
        w = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        const auto tick = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
        CHECK(tick);
        if (!tick) return;
        CHECK(f.paint(*tick, w));
        CHECK(f.complete(w));
        w = f.submission(1, 3);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        const auto newer = f.stage(f.producer, w, 2);
        CHECK(newer);
        if (!newer) return;
        ProducerNotice notice{f.producer, 0, {2}, ProducerNoticeKind::Interrupted, .5F, 17};
        CHECK(!f.broker.publish_notice(notice));
        notice.revision = {1};
        CHECK(f.broker.publish_notice(notice));
        CHECK(!f.broker.accept_owner({*newer, w, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(!f.broker.discard_staged(*newer));
        CHECK(f.broker.seal_collection(w));
        CHECK(f.complete(w));
        w = f.submission(1, 4);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        const auto interrupted = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
        CHECK(interrupted && interrupted->packets == 0 && interrupted->notices == 1);
        if (!interrupted) return;
        const auto delivered = f.broker.notice(*interrupted, 0);
        CHECK(delivered && delivered->kind == ProducerNoticeKind::Interrupted &&
              delivered->revision.value == 1 && delivered->event_seed == 17);
        CHECK(f.paint(*interrupted, w));
        CHECK(f.complete(w));
    }

    void continuation_terminal_capacity_survives_full_data_and_progress() {
        ContinuationFixture f;
        f.limits.tick_records = ContinuationBroker::MAX_PRODUCERS;
        f.limits.tick_bytes = ContinuationBroker::MAX_PRODUCERS * sizeof(float);
        auto w = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        for (std::uint32_t i = 0; i < ContinuationBroker::MAX_PRODUCERS; ++i) {
            const ProducerKey key{std::uint64_t(i) + 1, 10, i, 1};
            CHECK(f.broker.reserve_producer(
                key, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
            const auto staged = f.stage(key, w);
            CHECK(staged);
            if (!staged) return;
            CHECK(f.broker.accept_owner(
                {*staged, w, f.scope, OwnerDrawProof::FinalMappedBody, .5F, i, true}));
        }
        for (std::uint32_t i = 0; i < ContinuationBroker::MAX_PRODUCERS; ++i) {
            const ProducerKey key{std::uint64_t(i) + 1, 10, i, 1};
            CHECK(f.broker.publish_notice({key, 0, {1}, ProducerNoticeKind::Progress, .5F, i}));
        }
        for (std::uint32_t i = 0; i < ContinuationBroker::MAX_PRODUCERS; ++i) {
            const ProducerKey key{std::uint64_t(i) + 1, 10, i, 1};
            CHECK(f.broker.publish_notice({key, 0, {1}, ProducerNoticeKind::Interrupted, .5F, i}));
        }
        for (std::uint32_t i = 0; i < ContinuationBroker::MAX_PRODUCERS; ++i) {
            const ProducerKey key{std::uint64_t(i) + 1, 10, i, 1};
            CHECK(
                f.broker.publish_notice({key, 0, {1}, ProducerNoticeKind::OwnerDetached, .5F, i}));
        }
        CHECK(f.broker.seal_collection(w));
        CHECK(f.complete(w));
        w = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        const auto tick = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
        CHECK(tick && tick->packets == ContinuationBroker::MAX_PRODUCERS &&
              tick->notices == 3 * ContinuationBroker::MAX_PRODUCERS);
        if (!tick) return;
        const auto first = f.broker.notice(*tick, 0);
        const auto last = f.broker.notice(*tick, 3 * ContinuationBroker::MAX_PRODUCERS - 1);
        CHECK(first && first->kind == ProducerNoticeKind::Progress);
        CHECK(last && last->kind == ProducerNoticeKind::OwnerDetached &&
              last->event_seed == ContinuationBroker::MAX_PRODUCERS - 1);
        CHECK(f.paint(*tick, w));
        CHECK(f.complete(w));
    }

    void continuation_notice_growth_preserves_rotating_banks() {
        ContinuationFixture f;
        const ProducerKey second{2, 10, 1, 1}, third{3, 10, 2, 1};
        auto w = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        for (const auto key : {f.producer, second, third})
            CHECK(f.broker.reserve_producer(
                key, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        const auto accept = [&](ProducerKey key, std::uint64_t revision, std::uint64_t seed) {
            const auto staged = f.stage(key, w, revision);
            return staged &&
                   f.broker.accept_owner(
                       {*staged, w, f.scope, OwnerDrawProof::FinalMappedBody, .5F, seed, true});
        };
        CHECK(accept(f.producer, 1, 41));
        CHECK(f.broker.publish_notice(
            {f.producer, 0, {1}, ProducerNoticeKind::OwnerDetached, .25F, 41}));
        CHECK(f.broker.seal_collection(w));
        CHECK(f.complete(w));

        w = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        const auto first = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
        CHECK(first && first->packets == 1 && first->notices == 1);
        if (!first) return;
        CHECK(accept(f.producer, 2, 42));  // Detachment must not block later accepted data.
        CHECK(accept(second, 1, 51));
        CHECK(
            f.broker.publish_notice({second, 0, {1}, ProducerNoticeKind::OwnerDetached, .5F, 51}));
        CHECK(f.broker.seal_collection(w));
        CHECK(accept(third, 1, 61));  // Grow while both sealed and in-flight banks have notices.
        CHECK(f.broker.publish_notice({third, 0, {1}, ProducerNoticeKind::Interrupted, .75F, 61}));
        const auto detached = f.broker.notice(*first, 0);
        CHECK(detached && detached->producer == f.producer && detached->revision.value == 1 &&
              detached->kind == ProducerNoticeKind::OwnerDetached && detached->event_seed == 41 &&
              detached->progress == .25F);
        CHECK(f.paint(*first, w));
        CHECK(f.complete(w));
        CHECK(!f.broker.notice(*first, 0));

        w = f.submission(1, 3);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        const auto sealed = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
        CHECK(sealed && sealed->packets == 2 && sealed->notices == 1);
        if (!sealed) return;
        const auto stillSealed = f.broker.notice(*sealed, 0);
        CHECK(stillSealed && stillSealed->producer == second &&
              stillSealed->kind == ProducerNoticeKind::OwnerDetached &&
              stillSealed->event_seed == 51);
        CHECK(f.paint(*sealed, w));
        CHECK(f.broker.seal_collection(w));
        CHECK(f.complete(w));

        w = f.submission(1, 4);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        const auto collecting = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
        CHECK(collecting && collecting->packets == 1 && collecting->notices == 1);
        if (!collecting) return;
        const auto interrupted = f.broker.notice(*collecting, 0);
        CHECK(interrupted && interrupted->producer == third &&
              interrupted->kind == ProducerNoticeKind::Interrupted &&
              interrupted->event_seed == 61);
        CHECK(f.paint(*collecting, w));
        CHECK(f.complete(w));
    }

    void continuation_output_slots_recycle_only_after_settled_removal() {
        ContinuationFixture f;
        for (std::uint64_t monitor = 1; monitor <= ContinuationBroker::MAX_AGGREGATES + 1;
            ++monitor) {
            const auto w = f.submission(monitor, 1);
            CHECK(f.broker.acquire_submission(w, f.PAINT));
            CHECK(f.broker.composed({w, 0, {}}));
            f.broker.revoke_output(w.output);
            CHECK(!f.broker.forget_monitor(monitor));  // Wait for the correlated backend result.
            CHECK(f.broker.commit_result({w, 0, true}));
            CHECK(f.broker.forget_monitor(monitor));
        }
    }

    void continuation_replacement_repairs_before_paint() {
        ContinuationFixture f;
        const auto old = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(old, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        const auto tick = f.broker.begin_output_tick(f.aggregate, old, f.port.now, true);
        CHECK(tick);
        if (!tick) return;
        CHECK(f.paint(*tick, old));
        CHECK(f.complete(old));
        f.broker.revoke_output(old.output);
        const auto debt = f.broker.erase_debt(old.output);
        CHECK(debt);
        CHECK(!f.broker.forget_monitor(old.output.monitor));
        if (!debt) return;
        auto replacement = f.submission(1, 2);
        replacement.output.incarnation = 2;
        CHECK(!f.broker.acquire_submission(replacement, f.PAINT));
        CHECK(f.broker.acquire_submission(replacement, f.REPAIR));
        auto next_scope = f.aggregate;
        next_scope.key.output = replacement.output;
        CHECK(!f.broker.reserve_scope(next_scope, f.limits));
        CHECK(!f.broker.begin_output_tick(next_scope, replacement, f.port.now, true));
        CHECK(!f.broker.replay(next_scope, replacement));
        CHECK(f.broker.composed({replacement, std::nullopt, {}}));
        CHECK(!f.broker.commit_result({replacement, 0, true}));
        CHECK(!f.broker.commit_result({replacement, 55, true}));
        CHECK(f.broker.commit_queued(replacement, 55));
        CHECK(!f.broker.commit_result({replacement, 56, true}));
        CHECK(f.broker.commit_result({replacement, 55, true}));
        CHECK(f.broker.erase_debt(old.output));
        CHECK(f.broker.acknowledge_native_cleanup(
            {old.output, debt->revision, replacement, 10, NativeCleanupKind::Completed}));
        replacement.serial = 3;
        replacement.model_frame = 3;
        replacement.buffer = 3;
        CHECK(f.broker.acquire_submission(replacement, f.PAINT));
        CHECK(f.broker.reserve_scope(next_scope, f.limits));
        CHECK(f.broker.composed({replacement, 0, {}}));
        CHECK(f.broker.commit_result({replacement, 0, true}));
    }

    void continuation_hidden_scope_ages_without_visible_material() {
        ContinuationFixture f;
        auto w = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        auto hidden = f.aggregate;
        hidden.scope = {ScopeKind::Special, 3};
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_scope(hidden, f.limits));
        CHECK(!f.broker.begin_output_tick(hidden, w, f.port.now, true));
        const auto regularTick = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
        const auto hiddenTick = f.broker.begin_output_tick(hidden, w, f.port.now, false);
        CHECK(regularTick && hiddenTick);
        if (!regularTick || !hiddenTick) return;
        CHECK(f.paint(*regularTick, w));
        CHECK(!f.broker.stage_screen(*hiddenTick, {1, {10, 20, 30, 40}, true}));
        CHECK(f.broker.stage_screen(*hiddenTick, {0, {}, true}));
        CHECK(f.broker.accept_screen_draw(*hiddenTick, w));
        CHECK(f.complete(w));
        w = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(!f.broker.replay(hidden, w));
        const auto nextHidden = f.broker.begin_output_tick(hidden, w, f.port.advance(0.05), false);
        CHECK(nextHidden && nextHidden->elapsed > 0);
        if (!nextHidden) return;
        CHECK(f.broker.stage_screen(*nextHidden, {0, {}, false}));
        CHECK(f.broker.accept_screen_draw(*nextHidden, w));
        CHECK(f.complete(w));
    }

    void continuation_deferred_expiry_retires_already_mixed_state() {
        ContinuationFixture f;
        auto first = f.submission(1, 1);
        auto second = f.submission(2, 1);
        CHECK(f.broker.acquire_submission(first, f.PAINT));
        CHECK(f.broker.acquire_submission(second, f.PAINT));
        auto other = f.aggregate;
        other.key.output = second.output;
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(f.broker.reserve_scope(other, f.limits));
        CHECK(f.complete(second));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        const auto staged = f.stage(f.producer, first);
        CHECK(staged);
        if (!staged) return;
        const auto deadline = first.time + std::chrono::seconds(1);
        const std::array<ObservationRoute, 2> routes{
            {{first.output, first.exclusion_epoch, f.scope, deadline},
                {second.output, second.exclusion_epoch, f.scope, deadline}}};
        CHECK(f.broker.accept_observation({*staged, first, f.scope, routes}));
        CHECK(f.broker.seal_collection(first));
        CHECK(f.complete(first));
        first = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(first, f.PAINT));
        const auto tick = f.broker.begin_output_tick(f.aggregate, first, f.port.now, true);
        CHECK(tick);
        if (!tick) return;
        CHECK(f.paint(*tick, first));
        CHECK(f.complete(first));
        f.broker.expire(deadline + std::chrono::milliseconds(1));
        CHECK(f.broker.erase_debt(first.output));
        first = f.submission(1, 3);
        CHECK(f.broker.acquire_submission(first, f.PAINT));
        CHECK(!f.broker.replay(f.aggregate, first));
        CHECK(!f.broker.begin_output_tick(f.aggregate, first, f.port.now, true));
        CHECK(f.complete(first));
    }

    void continuation_close_owner_privacy_survives_destroyed_owner() {
        for (const auto privacy : {OwnerPrivacy{OwnerPrivacyState::Live, true, 0},
                 OwnerPrivacy{OwnerPrivacyState::Unknown, false, 0},
                 OwnerPrivacy{OwnerPrivacyState::Destroyed, false, 1}}) {
            LifecycleFixture f;
            f.policy.closing = true;
            f.policy.close_available = true;
            f.module.configure(f.policy);
            f.window();
            f.probe().worker_enabled = true;
            f.probe().publish_projected_work = true;
            f.frame();
            const auto handle = f.handle();
            FakeCanvas canvas;
            const FakeCanvas::Image image{.id = 89};
            CHECK(f.module.draw(handle,
                {.canvas = &canvas,
                    .image = &image,
                    .source = detail::source_device(f.port.windows.at(1)),
                    .real_pass = true,
                    .monitor = 1}));
            f.probe().close_owner_pending = true;
            f.log().initial_close = {.running = true,
                .bounds = {.x = 10, .y = 12, .w = 40, .h = 30},
                .owner_pending = true,
                .publish_projected_work = true};
            f.module.close(1, f.port.now);
            FadeoutFacts fade{.now = f.port.now,
                .fadeout = 89,
                .monitor = 1,
                .workspace = 1,
                .native_box = {.x = 95, .y = 95, .w = 110, .h = 90},
                .image_size = {.x = 800, .y = 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            fade.continuation_owner = ContinuationCloseIdentity{
                {ScopeKind::Regular, 1}, {1, 10, handle.index, handle.generation}, 1, true};
            f.port.fadeouts.emplace(fade.fadeout, fade);
            f.module.bind_fadeout(1, fade, image);
            const auto before = f.module.continuation_close_facts(fade.fadeout);
            CHECK(before && before->alive && before->continuation_owner == fade.continuation_owner);
            f.port.privacy = privacy;
            if (privacy.state == OwnerPrivacyState::Destroyed) f.port.windows.erase(1);
            f.frame();
            if (privacy.state == OwnerPrivacyState::Destroyed) {
                const auto after = f.module.continuation_close_facts(fade.fadeout);
                CHECK(after && after->alive && !after->no_screen_share &&
                      after->continuation_owner == fade.continuation_owner);
                CHECK(f.module.active(handle));
                CHECK(f.port.continuation_revocations.empty());
            } else {
                CHECK(!f.module.active(handle));
                CHECK(f.log().last_end == End::Interrupted);
                CHECK(std::find(f.port.continuation_revocations.begin(),
                          f.port.continuation_revocations.end(),
                          handle) != f.port.continuation_revocations.end());
                const auto after = f.module.continuation_close_facts(fade.fadeout);
                CHECK(!after || !after->alive);
            }
        }
    }

    void continuation_retained_scope_requires_certified_association() {
        for (int variant = 0; variant < 6; ++variant) {
            LifecycleFixture fixture;
            fixture.policy.closing = true;
            fixture.policy.close_available = true;
            fixture.module.configure(fixture.policy);
            fixture.window();
            fixture.port.windows.at(1).pinned = variant == 2;
            fixture.probe().worker_enabled = true;
            fixture.probe().publish_projected_work = true;
            fixture.frame();
            const auto handle = fixture.handle();
            FakeCanvas canvas;
            const FakeCanvas::Image image{.id = 89};
            CHECK(fixture.module.draw(handle,
                {.canvas = &canvas,
                    .image = &image,
                    .source = detail::source_device(fixture.port.windows.at(1)),
                    .real_pass = true,
                    .monitor = 1}));
            fixture.probe().close_owner_pending = true;
            fixture.log().initial_close = {.running = true,
                .bounds = {.x = 10, .y = 12, .w = 40, .h = 30},
                .owner_pending = true,
                .publish_projected_work = true};
            fixture.module.close(1, fixture.port.now);
            FadeoutFacts fade{.now = fixture.port.now,
                .fadeout = 89,
                .monitor = 1,
                .workspace = 1,
                .native_box = {.x = 95, .y = 95, .w = 110, .h = 90},
                .image_size = {.x = 800, .y = 600},
                .scale = 1,
                .alpha = 1,
                .alive = true,
                .image_available = true};
            const ScopeKey scope =
                variant == 2 ? ScopeKey{ScopeKind::Pinned, 0}
                             : ScopeKey{variant == 1 ? ScopeKind::Special : ScopeKind::Regular, 1};
            if (variant != 3)
                fade.continuation_owner = ContinuationCloseIdentity{scope,
                    {1, 10, handle.index, handle.generation},
                    variant == 5 ? WindowId{99} : WindowId{1},
                    variant != 4};
            fixture.port.fadeouts.emplace(fade.fadeout, fade);
            int approved = 0;
            fixture.port.continuation_close_approval =
                [&](Handle, const FadeoutFacts &, const FrameStamp &) { ++approved; };
            fixture.probe().continuation_observation = true;
            fixture.module.bind_fadeout(1, fade, image);
            fixture.frame();
            fixture.port.windows.erase(1);  // Only the certified value survives unmap.
            fixture.probe().close_owner_pending = false;
            fixture.frame();
            CHECK(approved == (variant < 3 ? 1 : 0));
        }
    }

    void continuation_exclusion_epoch_requires_clean_repair() {
        ContinuationFixture f;
        auto w = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        const auto tick = f.broker.begin_output_tick(f.aggregate, w, f.port.now, true);
        CHECK(tick);
        if (!tick) return;
        CHECK(f.paint(*tick, w));
        CHECK(f.complete(w));
        w = f.submission(1, 2);
        ++w.exclusion_epoch;
        CHECK(!f.broker.acquire_submission(w, f.PAINT));
        const auto debt = f.broker.erase_debt(w.output);
        CHECK(debt);
        if (!debt) return;
        CHECK(f.broker.acquire_submission(w, f.REPAIR));
        CHECK(!f.broker.replay(f.aggregate, w));
        CHECK(f.complete(w));
        CHECK(f.broker.acknowledge_native_cleanup(
            {w.output, debt->revision, w, 1, NativeCleanupKind::Completed}));
        w = f.submission(1, 3);
        ++w.exclusion_epoch;
        CHECK(f.broker.acquire_submission(w, f.PAINT));
        CHECK(!f.broker.replay(f.aggregate, w));
        CHECK(f.complete(w));
    }

    void continuation_revocation_reopens_only_under_new_exclusion_authority() {
        ContinuationFixture f;
        const auto initial = f.submission(1, 1);
        CHECK(f.broker.acquire_submission(initial, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        const auto tick = f.broker.begin_output_tick(f.aggregate, initial, f.port.now, true);
        CHECK(tick);
        if (!tick) return;
        CHECK(f.paint(*tick, initial));
        CHECK(f.complete(initial));
        auto unrelated = initial;
        ++unrelated.buffer;
        CHECK(!f.broker.revoke_exclusion(unrelated));
        CHECK(f.broker.revoke_exclusion(initial));
        const auto debt = f.broker.erase_debt(initial.output);
        CHECK(debt);
        if (!debt) return;

        auto repair = f.submission(1, 2);
        CHECK(!f.broker.acquire_submission(repair, f.PAINT));
        ++repair.exclusion_epoch;
        CHECK(!f.broker.acquire_submission(repair, f.PAINT));
        CHECK(f.broker.acquire_submission(repair, f.REPAIR));
        CHECK(f.complete(repair));
        auto pending_cleanup = f.submission(1, 3);
        pending_cleanup.exclusion_epoch = repair.exclusion_epoch;
        CHECK(!f.broker.acquire_submission(pending_cleanup, f.PAINT));
        CHECK(f.broker.acknowledge_native_cleanup(
            {repair.output, debt->revision, repair, 2, NativeCleanupKind::Completed}));

        auto resumed = f.submission(1, 3);
        CHECK(!f.broker.acquire_submission(resumed, f.PAINT));  // Older policy cannot be replayed.
        resumed.exclusion_epoch = repair.exclusion_epoch + 1;
        CHECK(f.broker.acquire_submission(resumed, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(!f.broker.replay(f.aggregate, resumed));  // New authority never inherits mixed state.
        CHECK(f.complete(resumed));
        CHECK(f.broker.revoke_exclusion(resumed));

        // A subsequent revocation before anything paints requires no repair frame.
        auto unpainted = f.submission(1, 4);
        unpainted.exclusion_epoch = resumed.exclusion_epoch + 1;
        CHECK(f.broker.acquire_submission(unpainted, f.PAINT));
        CHECK(!f.broker.revoke_exclusion(resumed));
        CHECK(f.complete(unpainted));
    }

    void continuation_reserved_owner_requires_exact_early_proof() {
        const auto exercise = [](bool prove, bool revoke, bool wrong_scope) {
            ContinuationFixture f;
            const auto source = f.submission(1, 1);
            CHECK(f.broker.reserve_producer(
                f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
            CHECK(f.broker.reserve_sample(f.producer, 1, {1}, {source.model_frame}, 41));
            CHECK(f.broker.acquire_submission(source, f.PAINT));
            CHECK(!f.broker.prove_reserved_owner(f.producer, 42, source, f.scope));
            if (prove) CHECK(f.broker.prove_reserved_owner(f.producer, 41, source, f.scope));
            std::vector<std::byte> bytes(f.limits.packet_bytes);
            const float value = .5F;
            std::memcpy(bytes.data(), &value, sizeof(value));
            ReservedBlock input{std::move(bytes), sizeof(value)}, recycled;
            const auto staged =
                f.broker.adopt_reserved(f.producer, 0, 41, 1, std::move(input), recycled);
            CHECK(staged);
            if (!staged) return;
            if (revoke)
                CHECK(f.broker.revoke_exclusion(source));
            else
                CHECK(f.complete(source));
            auto current = f.submission(1, 2);
            if (revoke) ++current.exclusion_epoch;
            CHECK(f.broker.acquire_submission(current, f.PAINT));
            CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
            const auto scope = wrong_scope ? ScopeKey{ScopeKind::Special, 2} : f.scope;
            CHECK(
                f.broker.accept_owner({*staged, current, scope, OwnerDrawProof::FinalMappedBody}) ==
                (prove && !revoke && !wrong_scope));
        };
        exercise(true, false, false);
        exercise(false, false, false);
        exercise(true, true, false);
        exercise(true, false, true);
    }

    void continuation_reused_handle_keeps_incarnation_authority_separate() {
        ContinuationFixture f;
        const auto old = f.producer;
        auto replacement = old;
        ++replacement.incarnation;
        const auto source = f.submission(1, 1);
        CHECK(f.broker.reserve_producer(
            old, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        CHECK(f.broker.reserve_producer(
            replacement, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        CHECK(f.broker.reserve_sample(old, 1, {1}, {source.model_frame}, 41));
        CHECK(f.broker.reserve_sample(replacement, 1, {1}, {source.model_frame}, 41));
        CHECK(f.broker.acquire_submission(source, f.PAINT));
        CHECK(f.broker.prove_reserved_owner(old, 41, source, f.scope));

        const auto adopt = [&](ProducerKey producer) {
            std::vector<std::byte> bytes(f.limits.packet_bytes);
            const float value = .5F;
            std::memcpy(bytes.data(), &value, sizeof(value));
            ReservedBlock input{std::move(bytes), sizeof(value)}, recycled;
            return f.broker.adopt_reserved(producer, 0, 41, 1, std::move(input), recycled);
        };
        const auto oldStage = adopt(old);
        const auto newStage = adopt(replacement);
        CHECK(oldStage && newStage && *oldStage != *newStage);
        if (!oldStage || !newStage) return;
        const auto oldReceipt = std::make_shared<PublicationReceipt>();
        const auto newReceipt = std::make_shared<PublicationReceipt>();
        CHECK(oldReceipt->begin(1));
        CHECK(newReceipt->begin(1));
        CHECK(f.broker.bind_publication_receipt(*oldStage, oldReceipt, 1));
        CHECK(f.broker.bind_publication_receipt(*newStage, newReceipt, 1));
        CHECK(f.complete(source));
        const auto current = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(current, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(
            !f.broker.accept_owner({*newStage, current, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(newReceipt->snapshot().id == 0);
        CHECK(
            f.broker.accept_owner({*oldStage, current, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(oldReceipt->snapshot().result == PublicationResult::Accepted);
        f.broker.revoke_producer(old);
        CHECK(!f.broker.producer_ready(old, 0).has_value());
        CHECK(f.broker.producer_ready(replacement, 0) == false);
        CHECK(newReceipt->snapshot().id == 0);
        CHECK(f.broker.discard_staged(*newStage));
        CHECK(newReceipt->snapshot().result == PublicationResult::Rejected);
        CHECK(f.broker.producer_ready(replacement, 0) == true);
    }

    void continuation_owned_block_moves_without_a_second_copy() {
        ContinuationFixture f;
        auto witness = f.submission(1, 1);
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        std::array<float, 1> guest{0.5F};
        std::vector<std::byte> storage(f.limits.packet_bytes);
        const auto guestBytes = std::as_bytes(std::span{guest});
        std::copy(guestBytes.begin(), guestBytes.end(), storage.begin());  // Guest -> worker, once.
        const auto *const transferredAddress = storage.data();
        // Compare allocation identity across ownership transfer, not container iterators.
        const auto address_identity = [](const std::vector<std::byte> &bytes) {
            return reinterpret_cast<std::uintptr_t>(bytes.data());
        };
        const auto transferredIdentity = address_identity(storage);
        ReservedBlock input{std::move(storage), guestBytes.size()};
        ReservedBlock recycled;
        const auto staged = f.broker.adopt_staged(
            f.producer, 0, {1}, {witness.model_frame}, 1, std::move(input), recycled);
        // NOLINTNEXTLINE(bugprone-use-after-move): success consumes input; asserted here
        CHECK(staged && !input && recycled && recycled.storage_size() == f.limits.packet_bytes);
        if (!staged) return;
        const auto reusable = std::move(recycled).release();
        CHECK(reusable.size() == f.limits.packet_bytes &&
              address_identity(reusable) != transferredIdentity);
        // NOLINTNEXTLINE(bugprone-use-after-move): release() must leave recycled empty
        CHECK(!recycled && std::move(recycled).release().empty());
        guest[0] = 9.0F;  // No guest or worker-slot span is retained.
        CHECK(f.broker.acquire_submission(witness, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        CHECK(!f.broker.replay(f.aggregate, witness));  // A block is not authority.
        CHECK(f.broker.accept_owner({*staged, witness, f.scope, OwnerDrawProof::FinalMappedBody}));
        CHECK(f.broker.seal_collection(witness));
        CHECK(f.complete(witness));
        witness = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(witness, f.PAINT));
        const auto tick = f.broker.begin_output_tick(f.aggregate, witness, f.port.now, true);
        CHECK(tick && tick->packets == 1);
        if (!tick) return;
        const auto packet = f.broker.packet_bytes(*tick, 0);
        const std::array<float, 1> expected{0.5F};
        CHECK(packet.data() == transferredAddress);
        CHECK(std::ranges::equal(packet, std::as_bytes(std::span{expected})));
        CHECK(f.paint(*tick, witness));
        CHECK(f.complete(witness));
    }

    void continuation_owned_block_rejection_discard_and_expiry_recycle_once() {
        {
            ContinuationFixture reserved;
            const auto sample = reserved.submission(1, 1);
            CHECK(reserved.broker.reserve_producer(reserved.producer,
                0,
                PublicationKind::AcceptedOwnerDraw,
                reserved.limits,
                reserved.lanes));
            CHECK(reserved.broker.reserve_sample(
                reserved.producer, 1, {1}, {sample.model_frame}, 19));
            CHECK(reserved.broker.producer_ready(reserved.producer, 0) == false);
            const float value = 0.5F;
            const auto bytes = std::as_bytes(std::span{&value, std::size_t{1}});
            CHECK(!reserved.broker.stage_records(
                reserved.producer, 0, {1}, {sample.model_frame}, 1, bytes));
            const auto block = [&] {
                std::vector<std::byte> storage(reserved.limits.packet_bytes);
                std::copy(bytes.begin(), bytes.end(), storage.begin());
                return ReservedBlock{std::move(storage), bytes.size()};
            };
            ReservedBlock recycled;
            CHECK(!reserved.broker.adopt_reserved(reserved.producer, 0, 20, 1, block(), recycled));
            CHECK(recycled);
            (void)std::move(recycled).release();
            auto stale = reserved.producer;
            ++stale.handle_generation;
            CHECK(!reserved.broker.adopt_reserved(stale, 0, 19, 1, block(), recycled));
            (void)std::move(recycled).release();
            const auto staged =
                reserved.broker.adopt_reserved(reserved.producer, 0, 19, 1, block(), recycled);
            CHECK(staged && staged->revision.value == 1);
            CHECK(!reserved.broker.adopt_reserved(reserved.producer, 0, 19, 1, block(), recycled));
            if (staged) CHECK(reserved.broker.discard_staged(*staged));
            CHECK(reserved.broker.reserve_sample(
                reserved.producer, 1, {2}, {sample.model_frame}, 21));
            reserved.broker.expire(Clock::now() + std::chrono::seconds(3));
            CHECK(reserved.broker.producer_ready(reserved.producer, 0) == true);
            (void)std::move(recycled).release();
            CHECK(!reserved.broker.adopt_reserved(reserved.producer, 0, 21, 1, block(), recycled));
        }
        ContinuationFixture f;
        const auto witness = f.submission(1, 1);
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        const auto block = [&](float value) {
            std::vector<std::byte> storage(f.limits.packet_bytes);
            const auto data = std::as_bytes(std::span{&value, std::size_t{1}});
            std::copy(data.begin(), data.end(), storage.begin());
            return ReservedBlock{std::move(storage), data.size()};
        };
        auto occupied = block(0.5F);
        auto blocked = block(0.75F);
        const auto *blocked_address = blocked.bytes().data();
        const auto *occupied_address = occupied.bytes().data();
        CHECK(!f.broker.adopt_staged(
            f.producer, 0, {1}, {witness.model_frame}, 1, std::move(blocked), occupied));
        // NOLINTNEXTLINE(bugprone-use-after-move): rejection above left blocked intact
        CHECK(blocked && occupied && blocked.bytes().data() == blocked_address &&
              occupied.bytes().data() == occupied_address);
        CHECK(!f.broker.adopt_staged(
            f.producer, 0, {1}, {witness.model_frame}, 1, std::move(blocked), blocked));
        CHECK(blocked && blocked.bytes().data() == blocked_address);
        auto invalid = block(std::numeric_limits<float>::quiet_NaN());
        const auto *invalid_address = invalid.bytes().data();
        ReservedBlock recycled;
        CHECK(!f.broker.adopt_staged(
            f.producer, 0, {1}, {witness.model_frame}, 1, std::move(invalid), recycled));
        // NOLINTNEXTLINE(bugprone-use-after-move): rejection moves invalid into recycled
        CHECK(!invalid && recycled && recycled.bytes().data() == invalid_address);
        auto returned = std::move(recycled).release();
        CHECK(returned.data() == invalid_address);
        // NOLINTNEXTLINE(bugprone-use-after-move): release() must leave recycled empty
        CHECK(!recycled && std::move(recycled).release().empty());
        std::vector<std::byte> oversized(f.limits.packet_bytes);
        oversized.reserve(f.limits.packet_bytes * 2);
        const std::array<float, 1> one{0.5F};
        const auto oneBytes = std::as_bytes(std::span{one});
        std::copy(oneBytes.begin(), oneBytes.end(), oversized.begin());
        const auto *oversized_address = oversized.data();
        // Compare allocation identity across ownership transfer, not container iterators.
        const auto address_identity = [](const std::vector<std::byte> &bytes) {
            return reinterpret_cast<std::uintptr_t>(bytes.data());
        };
        const auto oversized_identity = address_identity(oversized);
        ReservedBlock wrong_capacity{std::move(oversized), oneBytes.size()};
        CHECK(!f.broker.adopt_staged(
            f.producer, 0, {1}, {witness.model_frame}, 1, std::move(wrong_capacity), recycled));
        // NOLINTNEXTLINE(bugprone-use-after-move): rejection moves the block to recycled
        CHECK(!wrong_capacity && recycled && recycled.bytes().data() == oversized_address);
        const auto oversized_returned = std::move(recycled).release();
        CHECK(address_identity(oversized_returned) == oversized_identity);

        auto input = block(0.25F);
        const auto *first_address = input.bytes().data();
        const auto staged = f.broker.adopt_staged(
            f.producer, 0, {1}, {witness.model_frame}, 1, std::move(input), recycled);
        // NOLINTNEXTLINE(bugprone-use-after-move): success consumes input; asserted here
        CHECK(staged && !input && recycled);
        if (!staged) return;
        CHECK(f.broker.discard_staged(*staged));
        CHECK(!f.broker.discard_staged(*staged));
        auto spare = std::move(recycled).release();
        const std::array<float, 1> valid{0.75F};
        const auto validBytes = std::as_bytes(std::span{valid});
        std::copy(validBytes.begin(), validBytes.end(), spare.begin());
        ReservedBlock second{std::move(spare), validBytes.size()};
        const auto *second_address = second.bytes().data();
        const auto expiring = f.broker.adopt_staged(
            f.producer, 0, {2}, {witness.model_frame}, 1, std::move(second), recycled);
        // NOLINTNEXTLINE(bugprone-use-after-move): success consumes second; asserted here
        CHECK(expiring && !second && recycled && recycled.bytes().empty());
        CHECK(recycled.storage_size() == f.limits.packet_bytes);
        auto first_returned = std::move(recycled).release();
        CHECK(first_returned.data() ==
              first_address);  // The discarded allocation transferred exactly once.
        // NOLINTNEXTLINE(bugprone-use-after-move): release() must leave recycled empty
        CHECK(!recycled && std::move(recycled).release().empty());
        f.broker.expire(Clock::now() + std::chrono::seconds(3));
        if (expiring) CHECK(!f.broker.discard_staged(*expiring));
        CHECK(!f.broker.adopt_staged(f.producer,
            0,
            {2},
            {witness.model_frame},
            1,
            ReservedBlock{std::move(first_returned), validBytes.size()},
            recycled));
        CHECK(recycled && recycled.storage_size() == f.limits.packet_bytes);
        auto reusable_after_expiry = std::move(recycled).release();
        ReservedBlock third{std::move(reusable_after_expiry), validBytes.size()};
        const auto next = f.broker.adopt_staged(
            f.producer, 0, {3}, {witness.model_frame}, 1, std::move(third), recycled);
        // NOLINTNEXTLINE(bugprone-use-after-move): success consumes third; asserted here
        CHECK(next && !third && recycled);
        auto expired_returned = std::move(recycled).release();
        CHECK(expired_returned.data() == second_address);
        // NOLINTNEXTLINE(bugprone-use-after-move): release() must leave recycled empty
        CHECK(!recycled && std::move(recycled).release().empty());
        if (next) {
            CHECK(f.broker.discard_staged(*next));
            CHECK(!f.broker.discard_staged(*next));
        }
    }

    void continuation_retains_ordered_source_samples_until_commit() {
        ContinuationFixture f;
        const auto source = f.submission(1, 1);
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::AcceptedOwnerDraw, f.limits, f.lanes));
        CHECK(f.broker.acquire_submission(source, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        for (std::size_t i = 0; i < ContinuationBroker::MAX_SAMPLES_PER_PRODUCER; ++i) {
            const std::array<float, 1> data{static_cast<float>(i)};
            const auto staged = f.broker.stage_records(
                f.producer, 0, {i + 1}, {source.model_frame}, 1, std::as_bytes(std::span{data}));
            CHECK(staged);
            if (!staged) return;
            CHECK(f.broker.producer_ready(f.producer, 0) == false);
            CHECK(f.broker.producer_full(f.producer, 0) == false);
            CHECK(f.broker.accept_owner({*staged,
                source,
                f.scope,
                OwnerDrawProof::FinalMappedBody,
                static_cast<float>(i) / ContinuationBroker::MAX_SAMPLES_PER_PRODUCER}));
        }
        CHECK(f.broker.producer_ready(f.producer, 0) == false);
        CHECK(f.broker.producer_full(f.producer, 0) == true);
        CHECK(!f.stage(f.producer, source, ContinuationBroker::MAX_SAMPLES_PER_PRODUCER + 1));
        CHECK(f.broker.seal_collection(source));
        CHECK(f.complete(source));
        const auto next = f.submission(1, 2);
        CHECK(f.broker.acquire_submission(next, f.PAINT));
        const auto tick = f.broker.begin_output_tick(f.aggregate, next, f.port.now, true);
        CHECK(tick && tick->packets == ContinuationBroker::MAX_SAMPLES_PER_PRODUCER);
        if (!tick) return;
        for (std::size_t i = 0; i < tick->packets; ++i) {
            const auto packet = f.broker.packet(*tick, i);
            const auto bytes = f.broker.packet_bytes(*tick, i);
            float value = -1;
            if (bytes.size() == sizeof(value)) std::memcpy(&value, bytes.data(), sizeof(value));
            CHECK(packet && packet->revision.value == i + 1 && value == static_cast<float>(i));
        }
        CHECK(f.paint(*tick, next));
        CHECK(f.complete(next));
        CHECK(f.broker.producer_ready(f.producer, 0) == true);
        CHECK(f.broker.producer_full(f.producer, 0) == false);
        const auto later = f.submission(1, 3);
        CHECK(f.broker.acquire_submission(later, f.PAINT));
        CHECK(f.broker.replay(f.aggregate, later));
        const auto replayTick = f.broker.begin_output_tick(f.aggregate, later, f.port.now, true);
        CHECK(replayTick && replayTick->packets == 0);
    }

    void continuation_stale_first_close_releases_producer_without_publication() {
        for (const bool expire : {false, true}) {
            ContinuationFixture f;
            const auto first = f.submission(1, 1);
            CHECK(f.broker.reserve_producer(
                f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
            const auto receipt = std::make_shared<PublicationReceipt>();
            CHECK(receipt->begin(1));
            const std::array<float, 1> record{0.5F};
            const auto stale = f.broker.stage_records(
                f.producer, 0, {1}, {first.model_frame, 44}, 1, std::as_bytes(std::span{record}));
            CHECK(stale);
            if (!stale) return;
            CHECK(f.broker.bind_publication_receipt(*stale, receipt, 1));
            CHECK(f.broker.producer_ready(f.producer, 0) == false);
            CHECK(!f.broker.retained_work(f.aggregate));
            if (expire) {
                f.broker.expire(std::chrono::steady_clock::now() + std::chrono::seconds(3));
            } else {
                CHECK(f.broker.revoke_staged(*stale));
            }
            CHECK(receipt->snapshot().id == 1);
            CHECK(receipt->snapshot().result ==
                  (expire ? PublicationResult::Expired : PublicationResult::Revoked));
            CHECK(f.broker.producer_ready(f.producer, 0) == true);
            CHECK(!f.broker.retained_work(f.aggregate));
            CHECK(!f.broker.revoke_staged(*stale));

            const auto later = f.submission(1, 2);
            const auto next = f.stage(f.producer, later, 2);
            CHECK(next);
            if (!next) return;
            CHECK(!f.broker.revoke_staged(*stale));
            CHECK(f.broker.acquire_submission(later, f.PAINT));
            CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
            const ObservationRoute route{
                later.output, later.exclusion_epoch, f.scope, later.time + std::chrono::seconds(2)};
            CHECK(
                !f.broker.accept_observation({*stale, later, f.scope, {&route, 1}, 1.F, 0, true}));
            CHECK(f.broker.accept_observation({*next, later, f.scope, {&route, 1}, 1.F, 0, true}));
            CHECK(f.broker.retained_work(f.aggregate));
        }
    }

    void continuation_first_close_rebind_is_private_and_exact() {
        ContinuationFixture f;
        const auto first = f.submission(1, 1);
        CHECK(!f.broker.producer_ready(f.producer, 0));
        CHECK(f.broker.reserve_producer(
            f.producer, 0, PublicationKind::ApprovedPrepaintObservation, f.limits, f.lanes));
        CHECK(f.broker.producer_ready(f.producer, 0) == true);
        const std::array<float, 1> bytes{1.F};
        const ProducerSample original{first.model_frame, 44};
        const auto staged = f.broker.stage_records(
            f.producer, 0, {1}, original, 1, std::as_bytes(std::span{bytes}));
        CHECK(staged);
        if (!staged) return;
        CHECK(f.broker.producer_ready(f.producer, 0) == false);
        auto wrong = *staged;
        wrong.revision.value++;
        CHECK(!f.broker.rebind_staged(wrong, original, {first.model_frame + 1}));
        CHECK(!f.broker.rebind_staged(*staged, {first.model_frame, 45}, {first.model_frame + 1}));
        CHECK(!f.broker.rebind_staged(*staged, original, {first.model_frame}));
        CHECK(f.broker.rebind_staged(*staged, original, {first.model_frame + 1}));
        CHECK(!f.broker.rebind_staged(*staged, original, {first.model_frame + 2}));
        const auto witness = f.submission(1, 2);
        CHECK(witness.model_frame == first.model_frame + 1);
        CHECK(f.broker.acquire_submission(witness, f.PAINT));
        CHECK(f.broker.reserve_scope(f.aggregate, f.limits));
        const ObservationRoute route{witness.output,
            witness.exclusion_epoch,
            f.scope,
            witness.time + std::chrono::seconds(2)};
        auto stale = witness;
        stale.model_frame = first.model_frame;
        CHECK(!f.broker.accept_observation({*staged, stale, f.scope, {&route, 1}, 1.F, 0, true}));
        CHECK(f.broker.accept_observation({*staged, witness, f.scope, {&route, 1}, 1.F, 0, true}));
        CHECK(f.broker.producer_ready(f.producer, 0) == true);
        CHECK(!f.broker.rebind_staged(*staged, {witness.model_frame}, {witness.model_frame + 1}));
        CHECK(f.broker.seal_collection(witness));
        CHECK(f.complete(witness));
        const auto next = f.submission(1, 3);
        CHECK(f.broker.acquire_submission(next, f.PAINT));
        const auto tick = f.broker.begin_output_tick(f.aggregate, next, f.port.now, true);
        CHECK(tick && tick->packets == 1);
        if (!tick) return;
        const auto payload = f.broker.packet_bytes(*tick, 0);
        CHECK(payload.size() == sizeof(float));
        CHECK(payload.size() == sizeof(float) &&
              std::memcmp(payload.data(), bytes.data(), sizeof(float)) == 0);
        CHECK(f.paint(*tick, next));
        CHECK(f.complete(next));
        CHECK(f.broker.producer_ready(f.producer, 0) == true);
    }
    void reentrant_unmap_during_advance_preserves_other_window() {
        Fixture fixture;
        fixture.window(1);
        fixture.window(2);
        fixture.frame(1);
        const auto first = fixture.handle(1);
        const auto second = fixture.handle(2);
        const auto stepsValue = fixture.log().steps.size();
        bool called = false;
        fixture.log().during_advance = [&](WindowId id) {
            if (id == 1 && !called) {
                called = true;
                fixture.module.unmap(1);
            }
        };
        fixture.frame(1);
        CHECK(called);
        CHECK(!fixture.module.active(first));
        CHECK(fixture.module.active(second));
        CHECK(fixture.log().ends == 1);
        CHECK(fixture.log().steps.size() == stepsValue + 2);
        fixture.log().during_advance = {};
    }

    void reentrant_close_advance_reborrows_after_growth() {
        Fixture f;
        f.policy.close_style = Effect::KIND;
        f.module.configure(f.policy);
        const auto close = [&](WindowId id) {
            f.window(id, 1, false);
            f.module.close(id, f.port.now);
            const auto handle = f.module.pending_for(id);
            CHECK(handle.has_value());
            f.module.bind_fadeout(id, f.fade(id), {static_cast<int>(id)});
            if (handle) f.module.confirm_public_close_presented(*handle, f.port.now, true);
            return handle;
        };
        const auto first = close(1), second = close(2);
        if (!first || !second) return;
        auto &log = f.resources.get<Effect>().log;
        bool called = false;
        log.during_advance = [&](WindowId id) {
            if (id != 2 || called) return;
            called = true;
            for (WindowId added = 3; added != 19; ++added) {
                f.window(added, 1, false);
                f.module.close(added, f.port.now);
                CHECK(f.module.pending_for(added).has_value());
            }
        };
        f.frame(1);
        log.during_advance = {};
        CHECK(called);
        CHECK(log.steps.size() == 2);
        CHECK(log.steps[0].window == 2 && log.steps[1].window == 1);
        CHECK(log.ends == 0);
        for (const auto handle : {*first, *second}) {
            const auto view = f.module.view(handle);
            CHECK(view && view->running && view->bounds.w == 100 && view->bounds.h == 80);
        }
    }

    void reentrant_close_advance_retires_exact_handle() {
        for (const bool retireSelf : {false, true}) {
            Fixture f;
            f.policy.close_style = Effect::KIND;
            f.module.configure(f.policy);
            std::array<Handle, 2> handles;
            for (WindowId id = 1; id <= 2; ++id) {
                f.window(id, 1, false);
                f.module.close(id, f.port.now);
                const auto handle = f.module.pending_for(id);
                CHECK(handle.has_value());
                if (!handle) return;
                handles[id - 1] = *handle;
                f.module.bind_fadeout(id, f.fade(id), {static_cast<int>(id)});
                f.module.confirm_public_close_presented(*handle, f.port.now, true);
            }
            auto &log = f.resources.get<Effect>().log;
            bool called = false;
            log.during_advance = [&](WindowId id) {
                if (id != 2 || called) return;
                called = true;
                f.module.interrupt_public_close(handles[retireSelf ? 1 : 0]);
                CHECK(log.ends == (retireSelf ? 0 : 1));
            };
            f.frame(1);
            log.during_advance = {};
            CHECK(called && log.ends == 1 && log.last_end == End::Interrupted);
            CHECK(!f.module.active(handles[retireSelf ? 1 : 0]));
            CHECK(f.module.active(handles[retireSelf ? 0 : 1]));
            CHECK(!f.module.suppresses(retireSelf ? 2 : 1));
            CHECK(f.module.suppresses(retireSelf ? 1 : 2));
            CHECK(log.steps.size() == (retireSelf ? 2 : 1));
        }
    }

    void reentrant_warp_and_detach_release_once() {
        Fixture fixture;
        fixture.window(1);
        fixture.window(2);
        fixture.frame(1);
        const auto first = fixture.handle(1);
        const auto second = fixture.handle(2);
        fixture.log().drive = Box{.x = 120, .y = 100, .w = 100, .h = 80};
        fixture.log().events.clear();
        fixture.port.lifecycle_events = &fixture.log().events;
        int warps = 0;
        int detaches = 0;
        fixture.port.during_warp = [&](WindowId id) {
            if (id == 1 && ++warps == 1) {
                fixture.window(3);
                fixture.module.unmap(1);
                CHECK(!fixture.module.active(first));
                CHECK(fixture.log().ends == 0);
                CHECK(detaches == 0);
                CHECK(fixture.port.windows.at(1).body.x == 120);
            }
        };
        fixture.port.during_detach = [&](WindowId id) {
            if (id == 1) {
                ++detaches;
                fixture.module.unmap(1);
            }
        };
        fixture.frame(1);
        CHECK(warps == 2);
        CHECK(fixture.port.maximum_warp_depth == 1);
        CHECK(detaches == 1);
        CHECK(!fixture.module.active(first));
        CHECK(fixture.module.active(second));
        CHECK(fixture.log().ends == 1);
        CHECK(fixture.port.windows.at(1).body.x == 100);
        const auto firstWarp =
            std::find(fixture.log().events.begin(), fixture.log().events.end(), 9);
        const auto restore = firstWarp == fixture.log().events.end()
                                 ? firstWarp
                                 : std::find(firstWarp + 1, fixture.log().events.end(), 9);
        const auto detach = std::find(fixture.log().events.begin(), fixture.log().events.end(), 6);
        const auto endValue =
            std::find(fixture.log().events.begin(), fixture.log().events.end(), 7);
        const auto release = std::find(fixture.log().events.begin(), fixture.log().events.end(), 8);
        CHECK(firstWarp != fixture.log().events.end());
        CHECK(restore != fixture.log().events.end());
        CHECK(detach != fixture.log().events.end());
        CHECK(endValue != fixture.log().events.end());
        CHECK(release != fixture.log().events.end());
        CHECK(firstWarp < restore && restore < detach && detach < endValue && endValue < release);
        fixture.port.lifecycle_events = nullptr;
        fixture.port.during_warp = {};
        fixture.port.during_detach = {};
        fixture.frame(1);
        CHECK(fixture.module.active(second));
        CHECK(fixture.module.active(fixture.handle(3)));
    }

    void close_during_warp_keeps_synchronous_association() {
        Fixture fixture;
        fixture.window(1);
        fixture.window(2);
        fixture.frame(1);
        const auto first = fixture.handle(1);
        const auto second = fixture.handle(2);
        CHECK(fixture.module.mapped_view(first).has_value());
        fixture.log().drive = Box{.x = 120, .y = 100, .w = 100, .h = 80};
        bool called = false;
        fixture.port.during_warp = [&](WindowId id) {
            if (id != 1 || called) return;
            called = true;
            fixture.module.close(1, fixture.port.now);
            CHECK(fixture.module.pending_for(1) == first);
            CHECK(!fixture.module.mapped_view(first));
            CHECK(!fixture.module.prepare_workspace_capture(1));
            fixture.module.bind_fadeout(1, fixture.fade(912), {.id = 1});
            CHECK(fixture.module.suppresses(912));
            CHECK(fixture.port.windows.at(1).body.x == 120);
        };
        fixture.frame(1);
        CHECK(called);
        CHECK(fixture.module.active(first));
        CHECK(fixture.module.active(second));
        CHECK(fixture.module.suppresses(912));
        CHECK(fixture.log().ends == 0);
        CHECK(fixture.port.maximum_warp_depth == 1);
        CHECK(fixture.port.windows.at(1).body.x == 100);
        fixture.port.during_warp = {};
    }

    void close_after_unmap_inside_warp_keeps_snapshot_association() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto first = fixture.handle();
        fixture.log().drive = Box{.x = 120, .y = 100, .w = 100, .h = 80};
        bool called = false;
        fixture.port.during_warp = [&](WindowId id) {
            if (id != 1 || called) return;
            called = true;
            fixture.module.unmap(1);
            CHECK(!fixture.module.active(first));
            fixture.module.close(1, fixture.port.now);
            const auto pending = fixture.module.pending_for(1);
            CHECK(pending && *pending != first);
            fixture.module.bind_fadeout(1, fixture.fade(913), {.id = 1});
            CHECK(fixture.module.suppresses(913));
        };
        fixture.frame(1);
        CHECK(called);
        CHECK(!fixture.module.active(first));
        CHECK(fixture.module.suppresses(913));
        CHECK(fixture.log().ends == 1);
        CHECK(fixture.port.maximum_warp_depth == 1);
        CHECK(fixture.port.windows.at(1).body.x == 100);
        fixture.port.during_warp = {};
    }

    void close_during_detach_keeps_pending_generation() {
        Fixture fixture;
        fixture.window(1);
        fixture.window(2);
        fixture.frame(1);
        const auto first = fixture.handle(1);
        const auto second = fixture.handle(2);
        fixture.log().native_presentation = true;
        bool called = false;
        fixture.port.during_detach = [&](WindowId id) {
            if (id != 1 || called) return;
            called = true;
            fixture.module.close(1, fixture.port.now);
            CHECK(fixture.module.pending_for(1) == first);
        };
        fixture.frame(1);
        CHECK(called);
        CHECK(fixture.module.pending_for(1) == first);
        CHECK(fixture.module.active(second));
        CHECK(fixture.log().ends == 0);
        fixture.port.during_detach = {};
    }

    void reacquire_during_release_keeps_new_generation() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto first = fixture.handle();
        fixture.log().drive = Box{.x = 120, .y = 100, .w = 100, .h = 80};
        fixture.frame(1);
        bool called = false;
        fixture.port.during_warp = [&](WindowId id) {
            if (id == 1 && !called) {
                called = true;
                fixture.module.close(1, fixture.port.now);
            }
        };
        fixture.module.unmap(1);
        const auto pending = fixture.module.pending_for(1);
        CHECK(called);
        CHECK(!fixture.module.active(first));
        CHECK(pending && *pending != first);
        CHECK(pending && fixture.module.active(*pending));
        CHECK(fixture.log().ends == 1);
        fixture.port.during_warp = {};
    }
    void position_callback_close_override_uses_new_generation() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto first = fixture.handle();
        fixture.policy.close_style = Other::KIND;
        fixture.module.configure(fixture.policy);
        fixture.log().drive = Box{.x = 120, .y = 110, .w = 60, .h = 40};
        bool closed = false;
        fixture.port.during_warp_part = [&](WindowId id, FakeWindowPort::WarpPart part) {
            if (id != 1 || part != FakeWindowPort::WarpPart::Position || closed) return;
            closed = true;
            fixture.module.close(1, fixture.port.now);
            const auto pending = fixture.module.pending_for(1);
            CHECK(pending && *pending != first && pending->style == Other::KIND);
            CHECK(!fixture.module.active(first));
            fixture.module.bind_fadeout(1, fixture.fade(916), {.id = 1});
            CHECK(fixture.module.suppresses(916));
        };
        fixture.frame(1);
        CHECK(closed);
        CHECK(!fixture.module.active(first));
        CHECK(fixture.module.suppresses(916));
        CHECK(fixture.log().ends == 1);
        CHECK(fixture.port.maximum_warp_depth == 1);
        fixture.port.during_warp_part = {};
    }

    void position_callback_unmap_stops_stale_size() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto first = fixture.handle();
        fixture.log().drive = Box{.x = 120, .y = 110, .w = 60, .h = 40};
        fixture.log().alpha = true;
        bool unmapped = false;
        bool stale_size = false;
        fixture.port.during_warp_part = [&](WindowId id, FakeWindowPort::WarpPart part) {
            if (id != 1) return;
            if (part == FakeWindowPort::WarpPart::Size) {
                stale_size |= fixture.port.windows.at(1).body.w == 60;
            } else if (!unmapped) {
                unmapped = true;
                fixture.module.unmap(1);
                CHECK(!fixture.module.active(first));
            }
        };
        fixture.frame(1);
        CHECK(unmapped);
        CHECK(!stale_size);
        CHECK(fixture.port.alpha_settled.empty());
        CHECK(fixture.port.maximum_warp_depth == 1);
        CHECK(fixture.log().ends == 1);
        CHECK(fixture.port.windows.at(1).body.w == 100);
        fixture.port.during_warp_part = {};
    }

    void position_callback_cross_window_retirement_waits() {
        Fixture fixture;
        fixture.window(1);
        fixture.window(2);
        fixture.frame(1);
        const auto first = fixture.handle(1);
        const auto second = fixture.handle(2);
        fixture.log().drive = Box{.x = 120, .y = 110, .w = 60, .h = 40};
        fixture.frame(1);
        fixture.port.detached.clear();
        bool called = false;
        fixture.port.during_warp_part = [&](WindowId id, FakeWindowPort::WarpPart part) {
            if (id != 1 || part != FakeWindowPort::WarpPart::Position || called) return;
            called = true;
            fixture.module.unmap(2);
            CHECK(!fixture.module.active(second));
            CHECK(fixture.port.maximum_warp_depth == 1);
            CHECK(fixture.port.detached.empty());
        };
        fixture.frame(1);
        CHECK(called);
        CHECK(fixture.port.maximum_warp_depth == 1);
        CHECK(fixture.module.active(first));
        CHECK(!fixture.module.active(second));
        CHECK(fixture.port.windows.at(2).body.x == 100);
        fixture.port.during_warp_part = {};
    }

    void size_callback_close_stops_alpha() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto first = fixture.handle();
        fixture.log().drive = Box{.x = 120, .y = 110, .w = 60, .h = 40};
        fixture.log().alpha = true;
        bool closed = false;
        fixture.port.during_warp_part = [&](WindowId id, FakeWindowPort::WarpPart part) {
            if (id != 1 || part != FakeWindowPort::WarpPart::Size || closed) return;
            closed = true;
            CHECK(fixture.port.windows.at(1).body.w == 60);
            fixture.module.close(1, fixture.port.now);
            CHECK(fixture.module.pending_for(1) == first);
            fixture.module.bind_fadeout(1, fixture.fade(915), {.id = 1});
            CHECK(fixture.module.suppresses(915));
        };
        fixture.frame(1);
        CHECK(closed);
        CHECK(fixture.port.alpha_settled.empty());
        CHECK(fixture.port.maximum_warp_depth == 1);
        CHECK(fixture.port.windows.at(1).body.w == 100);
        fixture.port.during_warp_part = {};
    }

    void position_callback_close_stops_stale_size() {
        Fixture fixture;
        fixture.window(1);
        fixture.frame(1);
        const auto first = fixture.handle();
        fixture.log().drive = Box{.x = 120, .y = 110, .w = 60, .h = 40};
        fixture.log().alpha = true;
        fixture.port.detached.clear();
        bool closed = false;
        int stale_size_writes = 0;
        fixture.port.during_warp_part = [&](WindowId id, FakeWindowPort::WarpPart part) {
            if (id != 1) return;
            if (part == FakeWindowPort::WarpPart::Size) {
                if (fixture.port.windows.at(1).body.w == 60) ++stale_size_writes;
                return;
            }
            if (closed) return;
            closed = true;
            CHECK(fixture.port.windows.at(1).body.x == 120);
            CHECK(fixture.port.windows.at(1).body.w == 100);
            fixture.module.close(1, fixture.port.now);
            CHECK(fixture.module.pending_for(1) == first);
            CHECK(fixture.port.detached.empty());
            fixture.module.bind_fadeout(1, fixture.fade(914), {.id = 1});
            CHECK(fixture.module.suppresses(914));
            CHECK(fixture.port.detached.empty());
        };
        fixture.frame(1);
        CHECK(closed);
        CHECK(stale_size_writes == 0);
        CHECK(fixture.port.alpha_settled.empty());
        CHECK(fixture.port.maximum_warp_depth == 1);
        CHECK(fixture.port.detached.size() == 1);
        CHECK(fixture.port.windows.at(1).body.w == 100);
        fixture.port.during_warp_part = {};
    }

    void native_warp_reentrant_frame_waits() {
        Fixture fixture;
        fixture.window(1);
        fixture.window(2);
        fixture.frame(1);
        fixture.log().drive = Box{.x = 120, .y = 110, .w = 90, .h = 70};
        bool called = false;
        fixture.port.during_warp = [&](WindowId id) {
            if (id != 1 || called) return;
            called = true;
            const auto stepsValue = fixture.log().steps.size();
            fixture.frame(1);
            CHECK(fixture.log().steps.size() == stepsValue);
            CHECK(fixture.port.maximum_warp_depth == 1);
        };
        fixture.frame(1);
        CHECK(called);
        CHECK(fixture.port.maximum_warp_depth == 1);
        fixture.port.during_warp = {};
    }

    void stale_transformer_detach_preserves_replacement() {
        FakeWindowPort port;
        const Handle old{config::Style::Paper, 3, 1};
        const Handle replacement{config::Style::Paper, 3, 2};
        port.ensure_transformer(1, replacement);
        port.detach_transformer(1, old);
        CHECK(port.transformers.at(1) == replacement);
        CHECK(port.detached.empty());
        port.detach_transformer(1, replacement);
        CHECK(!port.transformers.contains(1));
        CHECK(port.detached.size() == 1);
    }

    void native_values_preserve_owned_and_borrowed_lifetimes() {
        auto native = std::make_shared<int>(17);
        using Image = decltype(native);
        const std::weak_ptr<int> observed = native;
        const auto window = NativeWindowRef::from(observed);
        auto owned = OwnedWindowImage::from(std::move(native));
        auto copy = owned;
        CHECK(observed.use_count() == 2);
        auto retained = std::move(copy);
        CHECK(observed.use_count() == 2);
        const auto borrowed = WindowImageView::from(&retained.get<Image>());
        CHECK(borrowed.try_get<int>() == nullptr);
        CHECK(*borrowed.get<Image>() == 17);
        CHECK(observed.use_count() == 2);
        owned = {};
        CHECK(!window.get<std::weak_ptr<int>>().expired());
        retained = {};
        CHECK(window.get<std::weak_ptr<int>>().expired());
    }

}  // namespace
int main() try {
    native_values_preserve_owned_and_borrowed_lifetimes();
    pending_close_defers_native_suppression_until_presented();
    required_posed_close_blur_rejects_denial_and_revocation();
    lifecycle_close_clock_interrupts_on_stalls_and_long_gap();
    lifecycle_close_terminal_empty_pose_completes_after_commit();
    translated_source_and_retained_close_presentation_offsets();
    mapped_project_refreshes_presentation_offset_after_warp();
    mapped_projection_does_not_run_after_damage_retires_owner();
    mapped_authorization_defers_teardown_until_callback_returns();
    mapped_projection_defers_teardown_until_callback_returns();
    mapped_projection_survives_unrelated_owner_growth();
    mapped_authorization_survives_unrelated_retirement_and_admission();
    mapped_projection_does_not_overwrite_newer_frame();
    continuation_stale_first_close_releases_producer_without_publication();
    continuation_first_close_rebind_is_private_and_exact();
    continuation_retains_ordered_source_samples_until_commit();
    continuation_reserved_owner_requires_exact_early_proof();
    continuation_reused_handle_keeps_incarnation_authority_separate();
    continuation_owned_block_moves_without_a_second_copy();
    continuation_owned_block_rejection_discard_and_expiry_recycle_once();
    continuation_exclusion_epoch_requires_clean_repair();
    continuation_revocation_reopens_only_under_new_exclusion_authority();
    continuation_close_owner_privacy_survives_destroyed_owner();
    continuation_retained_scope_requires_certified_association();
    continuation_deferred_expiry_retires_already_mixed_state();
    continuation_hidden_scope_ages_without_visible_material();
    continuation_replacement_repairs_before_paint();
    continuation_output_slots_recycle_only_after_settled_removal();
    continuation_simultaneous_declarations_have_separate_outcomes();
    continuation_declarations_have_independent_receipts();
    continuation_interruption_notices_are_scoped_and_ordered();
    continuation_interrupt_discards_unaccepted_newer_stage();
    continuation_terminal_capacity_survives_full_data_and_progress();
    continuation_notice_growth_preserves_rotating_banks();
    continuation_stage_rejects_bad_data_and_discarded_revisions();
    continuation_failed_candidate_retires_mutated_state();
    continuation_unpainted_candidate_does_not_create_erase_debt();
    continuation_revoke_during_observation_cannot_publish();
    continuation_commit_once_and_replay();
    continuation_owner_detach_requires_exact_completed_repair();
    continuation_stock_abandon_requires_no_started_tick();
    continuation_stock_evidence_cannot_claim_fence_receipts();
    continuation_stock_delayed_present_cannot_settle_successor();
    continuation_publication_receipts_follow_broker_outcomes();
    continuation_injected_clock_exact_deadline_and_post_shutdown_refusal();
    continuation_fifo_receipts_preserve_terminal_order();
    continuation_unassociated_async_failure_discards_pending_state();
    continuation_mixed_revocation_and_failed_commit();
    continuation_multi_output_scopes_and_expiry();
    continuation_scope_settled_tracks_committed_completion();
    continuation_sealed_observations_preserve_running_scope();
    continuation_sealed_scope_revocation_and_incarnation();
    continuation_special_and_pinned_routes_keep_scope_kinds();
    continuation_rejects_a_different_active_special_workspace();
    continuation_motion_clips_each_output_before_authorizing_it();
    continuation_current_output_footprint_requires_unambiguous_containment();
    continuation_observation_binds_the_current_output_submission();
    continuation_stock_observation_rejects_cross_output_routes();
    continuation_stock_motion_waits_for_independent_output();
    continuation_revoked_stock_observation_cannot_publish();
    continuation_stock_output_replacement_does_not_inherit_queued_work();
    continuation_stock_observation_rejects_stale_output_witness();
    continuation_stock_replaced_producer_rejects_old_stage_and_commit();
    continuation_failed_stock_present_does_not_retire_another_output();
    continuation_observation_requires_explicit_final_approval();
    continuation_owner_does_not_approve_an_unsettled_observation();
    continuation_reentrant_settlement_and_reload_deny();
    position_callback_close_override_uses_new_generation();
    position_callback_unmap_stops_stale_size();
    position_callback_cross_window_retirement_waits();
    size_callback_close_stops_alpha();
    position_callback_close_stops_stale_size();
    native_warp_reentrant_frame_waits();
    stale_transformer_detach_preserves_replacement();
    reentrant_unmap_during_advance_preserves_other_window();
    reentrant_close_advance_reborrows_after_growth();
    reentrant_close_advance_retires_exact_handle();
    close_after_unmap_inside_warp_keeps_snapshot_association();
    reentrant_warp_and_detach_release_once();
    reacquire_during_release_keeps_new_generation();
    close_during_warp_keeps_synchronous_association();
    close_during_detach_keeps_pending_generation();
    opening_override_pins_settings_and_yields_to_native_movement();
    opening_override_yields_to_a_single_drag_sample();
    failed_explicit_open_keeps_native_opening_motion();
    floating_window_begins_open_animation();
    explicit_motion_displaces_builtin_when_shader_cannot_admit();
    motion_overrides_preserve_samples_and_pin_the_active_generation();
    motion_override_hands_off_open_and_falls_back_without_reading_private_pixels();
    motion_override_respects_the_acquired_blur_capability();
    swarm_lifecycle_rebind_keeps_state_and_damages_both_outputs();
    closing_override_replaces_mapped_state_and_restores_native_on_failure();
    completed_override_close_stays_suppressed_across_reload();
    external_effect_declines_unsupported_blur_before_ownership();
    shader_close_pre_blur_requires_the_pinned_capability();
    external_effect_checks_privacy_at_entry_bind_and_draw();
    locked_close_replay_does_not_mutate_owned_shutdown();
    opening_movement_and_settlement();
    settled_opening_edge_survives_until_close();
    seated_interval_uses_native_surfaces_before_slot_end();
    public_only_close_leaves_restricted_fadeouts_native();
    public_close_publishes_first_frame_at_bind();
    public_close_blank_completion_is_not_native_fallback();
    public_close_rejects_unproven_sources_before_initialization();
    retained_tail_desktop_pixels_are_not_replayed();
    public_close_interrupts_only_on_physical_draw_failure_or_revocation();
    public_close_hold_releases_without_a_physical_composite();
    new_opening_attempt_clears_previous_edge();
    disabled_open_and_move();
    monitor_frames_and_reattach();
    close_continuity_and_association();
    close_timeout_invalid_and_fresh();
    invalidation_and_restore();
    expired_windows_release_tracking_without_erasing_closes();
    monitorless_windows_rebaseline_without_losing_their_animation();
    hidden_windows_require_a_valid_workspace_tail();
    runtime_seed_is_injected_without_changing_fresh_close_seed();
    settings_style_reload_monitor();
    stall_bounds();
    effects_and_stale_draw();
    close_modes_and_disable();
    close_mid_movement();
    tail_and_backdrop();
    retained_tail_final_draw_privacy();
    retained_tail_pixel_provenance();
    retained_tail_retention_denial();
    retained_tail_rechecks_final_submission();
    capacity_and_fadeout_validation();
    pending_invalidation();
    screen_order_and_shutdown();
    end_all_continues_past_port_detach_failure();
    finish_retirement_continues_past_interrupt_continuation_failure();
    screen_survives_window_and_allocation_failure();
    unpublished_style_and_visuals_are_rolled_back_on_reentry();
    screen_damages_its_final_frame();
    bubble_disable_repaints_each_active_output_before_global_clear();
    nested_configure_supersedes_bubble_disable();
    nested_configure_during_scanout_reconciles_all_cleared_outputs();
    bubble_reload_then_disable_rechecks_every_cleared_output();
    nested_configure_during_style_switch_finishes_mapped_cleanup();
    nested_configure_removing_dying_entry_preserves_mapped_cleanup();
    screen_policy_requires_an_enabled_feature();
    out_of_order_and_duplicate_fadeouts();
    close_placement_and_invalid_fadeouts();
    pass_kind_retention_and_backdrop();
    independent_fadeouts_reversed();
    workspace_motion_and_teleport();
    capture_failure_releases_entry();
    isolated_mesh_buffers();
    dying_draw_adapter_lifecycle();
    dying_damage_follows_native_placement();
    owned_close_draw_failure_restores_native();
    refused_retention_keeps_native();
    retained_close_privacy_is_monotonic();
    queued_close_rechecks_session();
    close_batch_capacity_fallback_and_reentry();
    workspace_switch_presentation_policy();
    workspace_switch_preserves_public_close_receipt();
    workspace_switch_driven_geometry_and_planning();
    nested_dying_lookup_hides_ending_close();
    backdrop_failure_preserves_close_content();
    close_draw_rechecks_callback_invalidation();
    close_submission_callback_contract();
    nested_close_draw_keeps_outer_state_and_visuals();
    close_submission_rechecks_model_suppression();
    mapped_lifecycle_motion_requires_raw_translation();
    mapped_translation_move_retains_resize_samples_without_override();
    mapped_translation_move_yields_to_selected_resize_and_worker_policy();
    mapped_translation_open_continues_motion_until_close();
    mapped_lifecycle_open_handoff_waits_for_drive_release();
    driven_open_yields_only_to_another_effects_motion();
    disabled_resize_leaves_resizes_to_the_compositor();
    interrupted_drawn_open_blocks_only_its_own_close();
    mapped_lifecycle_projects_the_reread_decorated_capture();
    mapped_lifecycle_native_presentation_schedules_a_continuation();
    mapped_lifecycle_publishes_only_after_valid_post_apply_projection();
    bare_authorization_never_publishes_projected_work();
    mapped_lifecycle_does_not_publish_invalid_post_apply_work();
    mapped_lifecycle_retires_when_projected_work_publish_is_rejected();
    mapped_lifecycle_completion_clears_the_animation();
    mapped_lifecycle_settles_open_alpha_after_project_once();
    mapped_lifecycle_alpha_rechecks_after_reentrant_settlement();
    mapped_lifecycle_alpha_is_not_settled_on_denial_or_bypass();
    mapped_lifecycle_bad_observe_restores_without_damaging_unapplied_warp();
    mapped_lifecycle_bad_project_restores_and_damages_all_footprints();
    mapped_lifecycle_workspace_bypass_releases_without_projecting();
    mapped_lifecycle_rehome_and_physical_failure_are_owner_scoped();
    mapped_lifecycle_draw_requires_exact_physical_source();
    mapped_lifecycle_accepts_pass_bound_source_before_shadow_reposition();
    mapped_capture_requires_admitted_actual_source_without_revoking_owner();
    swarm_lifecycle_rebinds_scale_only_and_rejects_protected_source();
    swarm_translated_resize_uses_its_own_program_without_stealing_other_events();
    swarm_failed_rebind_retires_then_restarts_fresh_owner();
    mapped_worker_source_denial_revokes_without_destroying_the_draw();
    mapped_worker_pending_owner_requires_close_snapshot_hook();
    mapped_worker_pending_owner_cancels_to_blank_close();
    blank_close_reacquires_after_warp_reentry();
    mapped_retirement_reacquires_after_observe_reentry();
    lifecycle_close_blur_obeys_declared_capability();
    lifecycle_recentered_close_requires_certified_paint();
    retained_close_recenter_separates_sampling_and_presentation();
    retained_close_recenter_requirements_control_blurred_admission();
    retained_close_recenter_rejects_clipped_source();
    lifecycle_native_close_blur_damages_old_new_and_terminal_boxes();
    lifecycle_native_close_blur_tracks_live_metadata_before_first_presentation();
    drawn_open_close_is_scoped_to_the_unchanged_public_owner();
    mapped_worker_close_pending_pose_keeps_public_footprint();
    mapped_worker_workspace_handoff_revokes_without_reauthorization();
    mapped_worker_readonly_replay_rejects_changed_owner_without_revoking();
    mapped_worker_old_owner_tick_revokes_before_destination_tick();
    mapped_lifecycle_rejects_giant_drive_without_reacquiring_held_motion();
    mapped_lifecycle_rejects_giant_project_bounds_without_damage();
    stable_close_canvas_keeps_one_extent_and_covers_the_visible_box();
    rest_capture_preserves_integral_decoration_margins();

    return g_failures == 0 ? 0 : 1;
} catch (const std::exception &error) {
    (void)std::fprintf(stderr, "unexpected test exception: %s\n", error.what());
    return 1;
} catch (...) {
    (void)std::fprintf(stderr, "unexpected non-standard test exception\n");
    return 1;
}
