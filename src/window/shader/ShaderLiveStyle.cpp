#include "window/shader/ShaderStyle.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <exception>
#include <string_view>
#include <utility>

#include <hyprland/src/debug/log/Logger.hpp>

#include "shader/GlesRuntime.hpp"
#include "perf/WorkerReceiptMarker.hpp"
#include "window/shared/EdgeFrame.hpp"
#include "perf/SmokeEvidence.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;

namespace {
    constexpr std::array EVENTS{shader::Event::Open, shader::Event::Close,
        shader::Event::Move, shader::Event::Resize};
    constexpr std::array EVENT_NAMES{"open", "close", "move", "resize"};
    constexpr std::size_t OPEN = 0, CLOSE = 1, MOVE = 2, RESIZE = 3;

    constexpr std::size_t motion_index(MotionKind kind) noexcept {
        return kind == MotionKind::Move ? MOVE : RESIZE;
    }

    bool motion_event(shader::Event event) noexcept {
        return event == shader::Event::Move || event == shader::Event::Resize;
    }

    void trace_failure(shader::Event event, std::string_view reason) noexcept {
        try {
            LOG(Log::WARN, "[hyprimate] shader {} using native fallback: {}",
                EVENT_NAMES[static_cast<std::size_t>(event)], reason);
        } catch (const std::bad_alloc &) {}
    }

    void store_box(double (&out)[4], const Box &box) noexcept {
        out[0] = box.x; out[1] = box.y; out[2] = box.w; out[3] = box.h;
    }

    std::uint32_t edge_code(std::optional<Edge> edge) noexcept {
        if (!edge) return HYPRIMATE_WINDOW_EDGE_NONE;
        switch (*edge) {
            case Edge::Top: return HYPRIMATE_WINDOW_EDGE_TOP;
            case Edge::Bottom: return HYPRIMATE_WINDOW_EDGE_BOTTOM;
            case Edge::Left: return HYPRIMATE_WINDOW_EDGE_LEFT;
            case Edge::Right: return HYPRIMATE_WINDOW_EDGE_RIGHT;
        }
        return HYPRIMATE_WINDOW_EDGE_NONE;
    }

    Edge configured_edge(shader::WindowEdge edge) noexcept {
        switch (edge) {
            case shader::WindowEdge::Top: return Edge::Top;
            case shader::WindowEdge::Bottom: return Edge::Bottom;
            case shader::WindowEdge::Left: return Edge::Left;
            case shader::WindowEdge::Right: return Edge::Right;
        }
        return Edge::Bottom;
    }

    CloseSide configured_side(shader::WindowCloseSide side) noexcept {
        switch (side) {
            case shader::WindowCloseSide::Auto: return CloseSide::Auto;
            case shader::WindowCloseSide::Nearest: return CloseSide::Nearest;
            case shader::WindowCloseSide::Origin: return CloseSide::Origin;
            case shader::WindowCloseSide::Top: return CloseSide::Top;
            case shader::WindowCloseSide::Bottom: return CloseSide::Bottom;
            case shader::WindowCloseSide::Left: return CloseSide::Left;
            case shader::WindowCloseSide::Right: return CloseSide::Right;
        }
        return CloseSide::Auto;
    }

    std::optional<Edge> preferred_edge(const shader::WindowEdgeFrame &rule,
        const shader::Values &values) noexcept {
        switch (values[*rule.preferred_parameter].integer) {
            case -1: return rule.fallback ? std::optional{configured_edge(*rule.fallback)} : std::nullopt;
            case HYPRIMATE_WINDOW_EDGE_TOP: return Edge::Top;
            case HYPRIMATE_WINDOW_EDGE_BOTTOM: return Edge::Bottom;
            case HYPRIMATE_WINDOW_EDGE_LEFT: return Edge::Left;
            case HYPRIMATE_WINDOW_EDGE_RIGHT: return Edge::Right;
            default: return std::nullopt;
        }
    }
    std::uint32_t edge_side_bits(EdgeSet sides) noexcept {
        std::uint32_t bits = HYPRIMATE_WINDOW_EDGE_SIDES_AVAILABLE;
        if (sides.has(Edge::Top)) bits |= 1U << HYPRIMATE_WINDOW_EDGE_TOP;
        if (sides.has(Edge::Bottom)) bits |= 1U << HYPRIMATE_WINDOW_EDGE_BOTTOM;
        if (sides.has(Edge::Left)) bits |= 1U << HYPRIMATE_WINDOW_EDGE_LEFT;
        if (sides.has(Edge::Right)) bits |= 1U << HYPRIMATE_WINDOW_EDGE_RIGHT;
        return bits;
    }


    std::uint64_t next_continuation_epoch() noexcept {
        static std::atomic<std::uint64_t> next{0};
        auto value = next.load(std::memory_order_relaxed);
        while (value != UINT64_MAX) {
            if (next.compare_exchange_weak(value, value + 1, std::memory_order_relaxed))
                return value + 1;
        }
        return 0;
    }

    bool configure_event(SShaderStyle &state, const Place &place, shader::Event event, bool retained) {
        const auto &selection = state.banks[static_cast<std::size_t>(event)];
        const auto &profile = *selection.program->program.package().window_lifecycle;
        const auto epoch = selection.program->program.package().continuations.empty() ? 0 : next_continuation_epoch();
        if (!selection.program->program.package().continuations.empty() && !epoch) return false;
        if (profile.worker_obstacles) {
            if (place.near.obstacles.size() > HYPRIMATE_WINDOW_WORKER_MAX_OBSTACLES) return false;
            state.worker_obstacles = {};
            state.worker_obstacles.count = static_cast<std::uint32_t>(place.near.obstacles.size());
            for (std::size_t i = 0; i < place.near.obstacles.size(); ++i) {
                const auto &box = place.near.obstacles[i];
                state.worker_obstacles.boxes[i][0] = box.x;
                state.worker_obstacles.boxes[i][1] = box.y;
                state.worker_obstacles.boxes[i][2] = box.w;
                state.worker_obstacles.boxes[i][3] = box.h;
            }
            if (!wasm::valid_worker_obstacles(state.worker_obstacles)) return false;
        }
        if (profile.edge_sides && (event == shader::Event::Open || event == shader::Event::Close)) {
            const auto &body = event == shader::Event::Open ? place.goal_body : place.body;
            if (place.near.alone) {
                state.edge_sides =
                    HYPRIMATE_WINDOW_EDGE_SIDES_AVAILABLE | HYPRIMATE_WINDOW_EDGE_SIDES_ALONE;
            } else {
                const auto resolved = resolve_edge_sides(body, place.screen, place.near.tiled_goals);
                state.edge_sides = edge_side_bits(resolved);
            }
        }
        const auto &rule = event == shader::Event::Open ? profile.open_edge : profile.close_edge;
        state.edge_frame.reset();
        if ((event == shader::Event::Open || event == shader::Event::Close) && rule) {
            const bool open = event == shader::Event::Open;
            const auto &body = open ? place.goal_body : place.body;
            const auto &capture = open ? place.rest_capture : place.capture;
            const auto &bounds = rule->bounds == shader::WindowEdgeBounds::Screen ? place.screen : place.work_area;
            if (rule->preferred_parameter) {
                if (const auto edge = preferred_edge(*rule, selection.values))
                    state.edge_frame = resolve_edge_frame(body, capture, bounds,
                        place.near.tiled_goals, *edge, true);
            } else {
                const auto fallback = configured_edge(*rule->fallback);
                state.edge_frame = open
                    ? resolve_edge_frame(body, capture, bounds, place.near.tiled_goals,
                        fallback, place.near.alone)
                    : resolve_close_edge_frame(body, capture, bounds, place.near.tiled_goals,
                        fallback, configured_side(rule->side),
                        state.opening_edge ? state.opening_edge : place.opening_edge, place.near.alone);
                if (!state.edge_frame) return false;
            }
        }
        state.previous_event = retained ? static_cast<std::uint32_t>(state.event) : HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
        state.event = event;
        state.event_seed = place.seed;
        state.continuation_epoch = epoch;
        state.event_entry = true;
        state.retained_entry = retained;
        state.elapsed = 0;
        state.window_elapsed = 0;
        state.duration = selection.duration;
        store_box(state.observation.body, place.body);
        store_box(state.observation.capture, place.capture);
        store_box(state.observation.goal_body, place.goal_body);
        store_box(state.observation.rest_capture, place.rest_capture);
        store_box(state.observation.screen, place.screen);
        store_box(state.observation.work_area, place.work_area);
        state.pointer_valid = place.near.cursor.has_value();
        if (place.near.cursor) {
            state.observation.pointer[0] = place.near.cursor->x;
            state.observation.pointer[1] = place.near.cursor->y;
        }
        if (event == shader::Event::Open && state.edge_frame) state.opening_edge = state.edge_frame->edge;
        return true;
    }

    bool begin(SShaderStyle &state, const Place &place, const SShaderModule::Settings &settings,
        shader::Event event, shader::WindowHandoff handoff = {}) try {
        const auto &selection = settings[static_cast<std::size_t>(event)];
        if (!selection.program || selection.duration <= 0 || !is_usable(place.capture)) return false;
        const bool profile = selection.program->program.package().window_lifecycle.has_value();
        auto renderer = std::make_unique<shader::WindowRenderer>(selection.program);
        if (!handoff.bytes.empty() && !renderer->set_window_handoff(std::move(handoff))) return false;
        std::string error;
        const auto &initial_capture = profile && event == shader::Event::Open &&
            selection.program->program.package().window_lifecycle->worker_version
            ? place.rest_capture : place.capture;
        if ((!profile || event != shader::Event::Close) && !renderer->resize(initial_capture, place.scale, error)) {
            trace_failure(event, error);
            return false;
        }
        const auto seed = state.seed;
        state = SShaderStyle{.renderer = std::move(renderer), .seed = profile ? seed : place.seed,
            .duration = selection.duration, .event = event};
        if (profile) {
            state.banks = settings;
            state.monitor = place.monitor;
            state.scale = place.scale;
            state.workspace = place.workspace;
            state.opening_edge = place.opening_edge;
            if (!configure_event(state, place, event, false)) return false;
        }
        if (place.near.cursor) {
            state.pointer_x = static_cast<float>((place.near.cursor->x - place.capture.x) / place.capture.w);
            state.pointer_y = static_cast<float>((place.near.cursor->y - place.capture.y) / place.capture.h);
            state.pointer_valid = std::isfinite(state.pointer_x) && std::isfinite(state.pointer_y);
            if (!state.pointer_valid) state.pointer_x = state.pointer_y = 0.5F;
        }
        if (event == shader::Event::Open) {
            try {
                LOG(Log::DEBUG, "[hyprimate] shader open source copies=0 copy_bytes=0");
            } catch (const std::bad_alloc &) {}
        }
        return true;
    } catch (const std::exception &error) {
        trace_failure(event, error.what());
        return false;
    }
    std::array<float, 4> geometry(const Box &box) noexcept {
        return {static_cast<float>(box.x), static_cast<float>(box.y),
            static_cast<float>(box.w), static_cast<float>(box.h)};
    }

    hyprimate::animation::Frame tick(SShaderStyle &state, const Step &step) noexcept {
        const bool MOTION = motion_event(state.event);
        const auto DELTA = static_cast<float>(step.elapsed);
        const auto PREVIOUS = state.elapsed;
        state.elapsed = MOTION ? PREVIOUS + DELTA : std::min(state.duration, PREVIOUS + DELTA);
        const auto *sample = step.motion_geometry ? &*step.motion_geometry : nullptr;
        const bool SETTLING = MOTION && sample && !sample->active;
        if (MOTION) {
            state.settle_elapsed = SETTLING ? std::min(state.duration, state.settle_elapsed + DELTA) : 0;
        }
        shader::Frame frame{.tick = ++state.tick, .seed = state.seed, .event = state.event,
            .progress = (MOTION ? state.settle_elapsed : state.elapsed) / state.duration,
            .elapsed = state.elapsed, .delta = MOTION ? DELTA : state.elapsed - PREVIOUS,
            .duration = state.duration,
            .width = static_cast<float>(step.capture.w), .height = static_cast<float>(step.capture.h),
            .scale = static_cast<float>(step.scale), .pointer_x = state.pointer_x,
            .pointer_y = state.pointer_y, .pointer_valid = state.pointer_valid,
            .fullscreen = step.fullscreen,
            .geometry = geometry(sample ? sample->current : step.body),
            .previous_geometry = geometry(sample ? sample->previous : step.body),
            .held = MOTION && (state.event == shader::Event::Move ? step.held : step.resize_held),
            .settling = SETTLING};
        if (sample && sample->active && sample->sample_seconds > 0) {
            const auto &from = sample->previous;
            const auto &to = sample->current;
            frame.velocity = geometry({(to.x - from.x) / sample->sample_seconds,
                (to.y - from.y) / sample->sample_seconds, (to.w - from.w) / sample->sample_seconds,
                (to.h - from.h) / sample->sample_seconds});
            for (auto &component : frame.velocity) {
                if (!std::isfinite(component)) component = 0;
            }
        }
        state.renderer->advance(frame);
        return {.running = true, .bounds = state.renderer->bounds({0, 0, step.capture.w, step.capture.h})};
    }
}

std::array<std::string, SShaderModule::EVENT_COUNT> SShaderModule::refresh(Resources &resources,
    std::array<Request, EVENT_COUNT> requests, bool force) {
    auto next = resources.prepared;
    std::array<std::string, EVENT_COUNT> errors;
    for (std::size_t i = 0; i < requests.size(); ++i) {
        auto &request = requests[i];
        if (!force && resources.requested[i] == request) continue;
        const bool selected = !request.path.empty();
        if (!selected || request.duration == 0) {
            next[i] = {.program = {}, .values = {}, .duration = 0, .selected = selected};
        } else {
            shader::WindowSelection candidate;
            try {
                if (!std::isfinite(request.duration) || request.duration < 0 || request.duration > 60000) {
                    errors[i] = "invalid effect duration";
                } else {
                    candidate = shader::prepare_window_selection(EVENTS[i],
                        request.path, request.parameters, errors[i]);
                    if (candidate.program && !resources.workers) {
                        const auto &profile = candidate.program->program.package().window_lifecycle;
                        if (profile && profile->worker_version) {
                            resources.workers = shader::make_window_worker_pool();
                            if (!resources.workers) {
                                candidate = {};
                                errors[i] = "window worker pool unavailable";
                            }
                        }
                    }
                }
            } catch (const std::exception &error) {
                candidate = {};
                errors[i] = error.what();
            }
            if (candidate.program) {
                next[i] = {std::move(candidate.program), std::move(candidate.values),
                    static_cast<float>(request.duration * 0.001), true, candidate.bundled_paper_crumple};
            } else {
                // Keep the explicit event selected, but never reuse a different
                // prepared package when this request cannot be prepared.
                next[i] = {.program = {}, .values = {}, .duration = 0,
                    .selected = true, .request_valid = false};
            }
        }
        resources.requested[i] = std::move(request);
    }
    resources.update(next, prepare_settings);
    return errors;
}

SShaderModule::Prepared SShaderModule::prepare_settings(const Settings &settings) {
    return settings;
}

SShaderModule::State SShaderModule::start(const Resources &, std::uint64_t seed) {
    return {.renderer = {}, .seed = seed};
}

bool SShaderModule::open(State &state, const Place &place, Resources &resources, Effects &effects) {
    // Keep the compositor fade live for native fallback.
    if (!begin(state, place, resources.prepared, EVENTS[OPEN])) return false;
    if (state.edge_frame) effects.opening_edge = state.edge_frame->edge;
    return true;
}


bool SShaderModule::uses_window_lifecycle(const State &state) noexcept {
    return state.renderer && state.renderer->uses_window_lifecycle();
}

bool SShaderModule::settles_open_alpha(const State &state, const Resources &) noexcept {
    return state.renderer && state.event == shader::Event::Open &&
        (state.event_entry || state.renderer->uses_window_worker()) &&
        !state.retained_entry && state.renderer->settles_open_alpha();
}

bool SShaderModule::accepts_mapped_capture(const Box &capture, double scale) noexcept {
    return shader::WindowRenderer::accepts_mapped_capture(capture, scale);
}

bool SShaderModule::accepts_motion_sample(const Resources &resources, MotionKind kind,
    const std::optional<Motion> &motion) noexcept {
    const auto &selection = resources.prepared[motion_index(kind)];
    if (!selection.program) return false;
    const auto &profile = selection.program->program.package().window_lifecycle;
    return !profile || profile->motion_trigger != shader::WindowMotionTrigger::Translation ||
        (motion && motion->translated);
}

bool SShaderModule::needs_visible_outputs(const Resources &resources) noexcept {
    for (const auto index : {MOVE, RESIZE}) {
        const auto &selection = resources.prepared[index];
        if (!selection.program || selection.duration <= 0) continue;
        const auto &profile = selection.program->program.package().window_lifecycle;
        if (profile && profile->output_layout) return true;
    }
    return false;
}

bool SShaderModule::is_window_lifecycle_selection(const Resources &resources, MotionKind kind) noexcept {
    const auto &program = resources.prepared[motion_index(kind)].program;
    return program && program->program.package().window_lifecycle.has_value();
}

bool SShaderModule::can_handoff_motion(const State &state, MotionKind kind,
    const std::optional<Motion> &motion, const Resources &resources, bool require_sample) noexcept {
    if (!uses_window_lifecycle(state)) return false;
    const auto index = motion_index(kind);
    const auto &target = state.banks[index];
    const auto &current = state.banks[static_cast<std::size_t>(state.event)];
    if (!target.program || target.duration <= 0 || target.program != resources.prepared[index].program ||
        resources.prepared[index].duration <= 0) return false;
    const auto &from = current.program->program.package().window_lifecycle;
    const auto &to = target.program->program.package().window_lifecycle;
    if (!from || !to || from->worker_version != 3 || to->worker_version != 3 ||
        !from->handoff_bytes || from->handoff_bytes != to->handoff_bytes) return false;
    return !require_sample || to->motion_trigger != shader::WindowMotionTrigger::Translation ||
        (motion && motion->translated);
}

bool SShaderModule::retain_move_during_resize(const State &state, const Resources &) noexcept {
    if (state.event != shader::Event::Move || !uses_window_lifecycle(state)) return false;
    const auto &selection = state.banks[MOVE];
    if (!selection.program) return false;
    const auto &profile = selection.program->program.package().window_lifecycle;
    return profile && !profile->worker_version &&
        profile->motion_trigger == shader::WindowMotionTrigger::Translation;
}

bool SShaderModule::retain_open_during_motion(const State &state, const Resources &resources) noexcept {
    if (state.event != shader::Event::Open || !uses_window_lifecycle(state)) return false;
    const auto &open = state.banks[OPEN];
    const auto &move = state.banks[MOVE];
    if (!open.program || open.program != move.program ||
        move.program != resources.prepared[MOVE].program || move.duration <= 0 ||
        resources.prepared[MOVE].duration <= 0) return false;
    const auto &profile = open.program->program.package().window_lifecycle;
    return profile && !profile->worker_version &&
        profile->motion_trigger == shader::WindowMotionTrigger::Translation;
}

bool SShaderModule::can_retain_close(const State &state, const Resources &resources) noexcept {
    if (!uses_window_lifecycle(state)) return true;
    const auto &target = state.banks[CLOSE];
    if (!target.program || target.duration <= 0 || target.program != resources.prepared[CLOSE].program ||
        resources.prepared[CLOSE].duration <= 0) return false;
    if (target.program == state.banks[static_cast<std::size_t>(state.event)].program) return true;
    const auto &source = state.banks[static_cast<std::size_t>(state.event)].program;
    const auto &to = target.program->program.package().window_lifecycle;
    const auto &from = source->program.package().window_lifecycle;
    return motion_event(state.event) && from && to && to->worker_version == 3 &&
        from->handoff_bytes && from->handoff_bytes == to->handoff_bytes;
}

bool SShaderModule::recenter_close(const State &state) noexcept {
    if (!uses_window_lifecycle(state)) return false;
    const auto &profile = state.banks[static_cast<std::size_t>(state.event)].program->program.package().window_lifecycle;
    return profile && profile->close_placement == shader::WindowClosePlacement::Recenter;
}
bool SShaderModule::can_begin_motion(const Resources &resources, MotionKind kind, bool blurred) noexcept {
    const auto &selection = resources.prepared[motion_index(kind)];
    // The Hyprland adapter cannot accept an exact posed color/matte pair.
    return selection.program && selection.duration > 0 && !blurred;
}
bool SShaderModule::requests_large_sweep(const Resources &resources, MotionKind kind) noexcept {
    const auto &selection = resources.prepared[motion_index(kind)];
    if (!selection.program) return false;
    const auto &package = selection.program->program.package();
    return package.window_lifecycle && !package.window_lifecycle->worker_version &&
        std::ranges::any_of(package.continuations, [](const auto &decl) {
            return !decl.diagnostic_only &&
                decl.ingress == hyprimate::animation::PublicationKind::ApprovedPrepaintObservation;
        });
}

bool SShaderModule::supports_open_blur(const Resources &) noexcept {
    return false;
}

bool SShaderModule::mapped_blur_safe(const State &) noexcept {
    return false;
}

bool SShaderModule::close_blur_safe(const State &state) noexcept {
    // This is an explicit native presentation policy, not a fallback matte.
    return close_uses_native_blur(state) && state.renderer && state.renderer->supports_blur();
}

bool SShaderModule::close_uses_native_blur(const State &state) noexcept {
    if (!uses_window_lifecycle(state) || state.event != shader::Event::Close) return false;
    const auto &profile = state.banks[static_cast<std::size_t>(state.event)].program->program.package().window_lifecycle;
    return profile && profile->close_blur == shader::WindowCloseBlur::NativeUnwarped;
}

bool SShaderModule::begin_motion(State &state, const Place &place, Resources &resources, MotionKind kind) {
    const auto INDEX = motion_index(kind);
    if (!state.renderer) return begin(state, place, resources.prepared, EVENTS[INDEX]);
    if (uses_window_lifecycle(state) && state.banks[INDEX].program == resources.prepared[INDEX].program &&
        state.banks[INDEX].program == state.banks[static_cast<std::size_t>(state.event)].program &&
        state.banks[INDEX].duration > 0) {
        return configure_event(state, place, EVENTS[INDEX], true);
    }
    auto handoff = state.renderer && uses_window_lifecycle(state) ?
        state.renderer->take_window_handoff() : shader::WindowHandoff{};
    if (handoff.bytes.empty()) return false;
    return begin(state, place, resources.prepared, EVENTS[INDEX], std::move(handoff));
}

bool SShaderModule::uses_drawn_open_close(const State &state) noexcept {
    if (state.event != shader::Event::Open || !state.renderer || !state.renderer->uses_window_worker() ||
        !state.banks[OPEN].program) return false;
    const auto &profile = state.banks[OPEN].program->program.package().window_lifecycle;
    return profile && profile->presentation_checkpoints && profile->continue_open_to_close;
}
bool SShaderModule::requests_drawn_open_close(const Resources &resources) noexcept {
    const auto &target = resources.prepared[CLOSE];
    if (!target.program) return target.bundled_paper_crumple;
    const auto &profile = target.program->program.package().window_lifecycle;
    return profile && profile->presentation_checkpoints && profile->continue_open_to_close;
}


CloseStart SShaderModule::close(State &state, const Place &place, Resources &resources) {
    if (uses_window_lifecycle(state) && can_retain_close(state, resources)) {
        const auto previous = state.event;
        const auto &target = state.banks[CLOSE];
        if (state.renderer->uses_window_worker() &&
                ((!state.accepted_worker_serial && !(state.worker_close_continuation && state.drawn_worker_serial)) ||
                    (state.accepted_worker_serial && (state.accepted_worker_monitor != place.monitor ||
                    state.accepted_worker_workspace != place.workspace || state.accepted_worker_scale != place.scale ||
                    state.accepted_worker_transform != place.output_transform))))
            return CloseStart::Declined;
        // Synchronous motion and Close share one Store; no worker handoff is needed.
        if (target.program == state.banks[static_cast<std::size_t>(previous)].program &&
            (!state.renderer->uses_window_worker() || previous == shader::Event::Open)) {
            if (state.renderer->uses_window_worker() && !state.worker_close_continuation)
                return CloseStart::Declined;
            return configure_event(state, place, EVENTS[CLOSE], true) ? CloseStart::Owned : CloseStart::Declined;
        }
        auto handoff = std::move(state.close_handoff);
        auto predecessor = state.worker_retired_for_close ? std::move(state.renderer) : nullptr;
        const auto accepted_serial = state.accepted_worker_serial;
        const auto accepted_source = state.accepted_worker_source;
        const auto accepted_monitor = state.accepted_worker_monitor;
        const auto accepted_workspace = state.accepted_worker_workspace;
        const auto accepted_scale = state.accepted_worker_scale;
        const auto accepted_transform = state.accepted_worker_transform;
        if (handoff.bytes.empty()) return CloseStart::Declined;
        if (!begin(state, place, resources.prepared, EVENTS[CLOSE]) ||
            !state.renderer->set_window_handoff(std::move(handoff)))
            return CloseStart::Declined;
        state.close_bridge = std::move(predecessor);
        state.accepted_worker_serial = accepted_serial;
        state.accepted_worker_source = accepted_source;
        state.accepted_worker_monitor = accepted_monitor;
        state.accepted_worker_workspace = accepted_workspace;
        state.accepted_worker_scale = accepted_scale;
        state.accepted_worker_transform = accepted_transform;
        state.previous_event = static_cast<std::uint32_t>(previous);
        return CloseStart::Owned;
    }
    return begin(state, place, resources.prepared, EVENTS[CLOSE]) ? CloseStart::Owned : CloseStart::Declined;
}

bool SShaderModule::bind_close_source(State &state, const Box &source,
    const CHyprAnimationCanvas::Image &image) noexcept {
    try {
        std::string error;
        if (uses_window_lifecycle(state)) {
            const auto &v = state.observation.capture;
            if (recenter_close(state) ||
                !state.renderer->resize({v[0], v[1], v[2], v[3]}, state.scale, error)) {
                trace_failure(shader::Event::Close, error);
                return false;
            }
        }
        if (state.renderer && state.renderer->bind_close_source(source, image, error)) {
            const auto &capture = state.observation.capture;
            state.bridge_source_bound = source.w == capture[2] && source.h == capture[3];
            return true;
        }
        trace_failure(shader::Event::Close, error);
    } catch (const std::exception &error) {
        trace_failure(shader::Event::Close, error.what());
    }
    return false;
}

bool SShaderModule::bind_recentered_close_source(State &state, const Box &source,
    const Box &paint, Vec2 backing_size, const CHyprAnimationCanvas::Image &image) noexcept {
    try {
        std::string error;
        const auto &v = state.observation.capture;
        if (state.renderer && state.renderer->resize({v[0], v[1], v[2], v[3]}, state.scale, error) &&
            state.renderer->bind_recentered_close_source(source, paint, backing_size, image, error))
            return true;
        trace_failure(shader::Event::Close, error);
    } catch (const std::exception &error) {
        trace_failure(shader::Event::Close, error.what());
    }
    return false;
}

bool SShaderModule::bind_interior_close_source(State &state, const Box &source, Vec2 backing_size,
    const CHyprAnimationCanvas::Image &image) noexcept {
    try {
        std::string error;
        const auto &v = state.observation.capture;
        if (state.renderer && state.renderer->resize({v[0], v[1], v[2], v[3]}, state.scale, error) &&
            state.renderer->bind_interior_close_source(source, backing_size, image, error)) return true;
        trace_failure(shader::Event::Close, error);
    } catch (const std::exception &error) {
        trace_failure(shader::Event::Close, error.what());
    }
    return false;
}


namespace {
    HyprimateWindowObservationV1 observe_wire(SShaderStyle &state, const Step &step) {
        HyprimateWindowObservationV1 wire{};
        if (state.pointer_valid) {
            wire.pointer[0] = state.observation.pointer[0];
            wire.pointer[1] = state.observation.pointer[1];
        }
        wire.tick = ++state.tick;
        wire.acquisition_seed = state.seed;
        wire.event_seed = state.event_seed;
        wire.event = static_cast<std::uint32_t>(state.event);
        wire.previous_event = state.previous_event;
        wire.phase = HYPRIMATE_WINDOW_OBSERVE;
        wire.flags = (state.event_entry ? HYPRIMATE_WINDOW_EVENT_ENTRY : 0) |
            (state.retained_entry ? HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY : 0) |
            (step.dying ? HYPRIMATE_WINDOW_DYING : 0) |
            (step.stalled ? HYPRIMATE_WINDOW_STALLED : 0) |
            (step.held ? HYPRIMATE_WINDOW_MOVE_HELD : 0) |
            (step.resize_held ? HYPRIMATE_WINDOW_RESIZE_HELD : 0) |
            (step.movement_enabled ? HYPRIMATE_WINDOW_MOVEMENT_ENABLED : 0) |
            (step.open_enabled ? HYPRIMATE_WINDOW_OPEN_ENABLED : 0) |
            (step.workspace_visible ? HYPRIMATE_WINDOW_WORKSPACE_VISIBLE : 0) |
            (step.workspace_moving ? HYPRIMATE_WINDOW_WORKSPACE_MOVING : 0) |
            (step.pinned ? HYPRIMATE_WINDOW_PINNED : 0) |
            (state.pointer_valid ? HYPRIMATE_WINDOW_POINTER_VALID : 0) |
            (step.workspace_bypass ? HYPRIMATE_WINDOW_WORKSPACE_BYPASS : 0);
        wire.motion_flags = 0;
        wire.edge = edge_code(state.edge_frame ? std::optional<Edge>{state.edge_frame->edge} : std::nullopt);
        wire.opening_edge = edge_code(state.opening_edge);
        if (state.edge_frame) {
            const auto &f = *state.edge_frame;
            wire.edge_frame[0] = f.edge_distance; wire.edge_frame[1] = f.capture_far;
            wire.edge_frame[2] = f.body_near; wire.edge_frame[3] = f.body_far;
            wire.edge_frame[4] = f.body_t0; wire.edge_frame[5] = f.body_t1;
        } else std::fill(std::begin(wire.edge_frame), std::end(wire.edge_frame), 0.0);
        wire.delta_s = step.elapsed;
        state.window_elapsed += step.elapsed;
        wire.event_elapsed_s = state.window_elapsed;
        wire.requested_duration_s = state.duration;
        wire.scale = step.scale;
        store_box(wire.body, step.body); store_box(wire.capture, step.capture);
        store_box(wire.goal_body, step.goal_body); store_box(wire.rest_capture, step.rest_capture);
        store_box(wire.screen, step.screen); store_box(wire.work_area, step.work_area);
        if (step.motion) {
            const auto &m = *step.motion;
            wire.motion_flags |= HYPRIMATE_WINDOW_MOTION_SAMPLE |
                (m.translated ? HYPRIMATE_WINDOW_TRANSLATED : 0) |
                (m.resized ? HYPRIMATE_WINDOW_RESIZED : 0) |
                (m.capture_changed ? HYPRIMATE_WINDOW_CAPTURE_CHANGED : 0) |
                (m.layout_animated ? HYPRIMATE_WINDOW_LAYOUT_ANIMATED : 0) |
                (m.workspace_shifted ? HYPRIMATE_WINDOW_WORKSPACE_SHIFTED : 0);
            store_box(wire.motion_from_body, m.from_body); store_box(wire.motion_from_capture, m.from_capture);
            store_box(wire.motion_body, m.body); store_box(wire.motion_capture, m.capture);
            wire.sample_s = m.sample_seconds;
        } else {
            wire.sample_s = 0;
            std::fill(std::begin(wire.motion_from_body), std::end(wire.motion_from_body), 0.0);
            std::fill(std::begin(wire.motion_from_capture), std::end(wire.motion_from_capture), 0.0);
            std::fill(std::begin(wire.motion_body), std::end(wire.motion_body), 0.0);
            std::fill(std::begin(wire.motion_capture), std::end(wire.motion_capture), 0.0);
        }
        if (step.motion_geometry) {
            wire.motion_flags |= HYPRIMATE_WINDOW_PRESENTED_GEOMETRY |
                (step.motion_geometry->active ? HYPRIMATE_WINDOW_SELECTED_MOTION_ACTIVE : 0);
            store_box(wire.presented_body, step.motion_geometry->current);
            store_box(wire.previous_presented_body, step.motion_geometry->previous);
        } else {
            std::fill(std::begin(wire.presented_body), std::end(wire.presented_body), 0.0);
            std::fill(std::begin(wire.previous_presented_body), std::end(wire.previous_presented_body), 0.0);
        }
        return wire;
    }

    HyprimateContinuationObserveGeometryV1 continuation_geometry(const Step &step) noexcept {
        HyprimateContinuationObserveGeometryV1 result{};
        result.presentation_offset[0] = step.presentation_offset.x;
        result.presentation_offset[1] = step.presentation_offset.y;
        const auto translated = [&](const Box &box) {
            return Box{box.x + step.presentation_offset.x, box.y + step.presentation_offset.y, box.w, box.h};
        };
        store_box(result.body, translated(step.body));
        store_box(result.capture, translated(step.capture));
        if (step.motion && !step.motion->workspace_shifted &&
            (step.motion->translated || step.motion->resized)) {
            result.flags = HYPRIMATE_CONTINUATION_HAS_MOTION;
            store_box(result.from_capture, translated(step.motion->from_capture));
        }
        return result;
    }

    hyprimate::animation::Frame observe_profile(SShaderStyle &state, const Step &step, Effects &effects) {
        if (state.failed || step.monitor != state.monitor || step.scale != state.scale)
            return {.interrupted = true};
        std::string error;
        if (!state.renderer->validate_window_capture(step.capture, step.scale, error)) {
            trace_failure(state.event, error); return {.interrupted = true};
        }
        auto wire = observe_wire(state, step);
        const auto &profile = state.banks[static_cast<std::size_t>(state.event)].program->program.package().window_lifecycle;
        if (state.event_entry && profile && profile->worker_obstacles &&
            !state.renderer->set_window_obstacles(state.worker_obstacles)) {
            trace_failure(state.event, "invalid worker obstacle snapshot"); return {.interrupted = true};
        }
        HyprimateWindowOutputLayoutV1 layout;
        const HyprimateWindowOutputLayoutV1 *layout_snapshot = nullptr;
        if (profile && profile->output_layout && motion_event(state.event) && !step.workspace_bypass &&
            step.visible_output_owner && !step.visible_outputs.empty() &&
            step.visible_outputs.size() <= HYPRIMATE_WINDOW_MAX_OUTPUTS) {
            store_box(layout.owner, *step.visible_output_owner);
            layout.count = static_cast<std::uint32_t>(step.visible_outputs.size());
            layout.reserved = 0;
            for (std::size_t i = 0; i < layout.count; ++i)
                store_box(layout.boxes[i], step.visible_outputs[i]);
            for (std::size_t i = layout.count; i < HYPRIMATE_WINDOW_MAX_OUTPUTS; ++i)
                std::fill(std::begin(layout.boxes[i]), std::end(layout.boxes[i]), 0.0);
            layout_snapshot = &layout;
        }
        HyprimateWindowStepResultV1 result{};
        std::array<hyprimate::animation::StagedContinuation, 8> staged{};
        std::size_t staged_count = 0;
        const auto *advance = step.continuation;
        const auto &program = state.banks[static_cast<std::size_t>(state.event)].program;
        const auto reservation = advance && advance->host && step.model_frame && step.window &&
                !state.renderer->uses_window_worker() && !step.workspace_bypass ?
            advance->host->prepare_advance(advance->handle, program,
                hyprimate::animation::PublicationKind::ApprovedPrepaintObservation, state.continuation_epoch) : std::nullopt;
        if (advance && advance->host && !state.renderer->uses_window_worker() &&
            !step.workspace_bypass && !reservation &&
            std::ranges::any_of(program->program.package().continuations, [](const auto &decl) {
                return !decl.diagnostic_only &&
                    decl.ingress == hyprimate::animation::PublicationKind::ApprovedPrepaintObservation;
            })) {
            trace_failure(state.event, "continuation observation reservation unavailable");
            return {.interrupted = true};
        }
#ifdef HYPRIMATE_DIAGNOSTICS
        const auto lifecycle_log = [&](const char *branch) {
            if (!smoke_evidence::lifecycle_enabled() || state.event != shader::Event::Close) return;
            std::fprintf(stderr, "[hyprimate] smoke-lifecycle model branch=%s window=%llu handle=%u:%u monitor=%llu fadeout=%llu frame=%llu tick=%llu event=%u requested_duration_s=%.17g delta_s=%.17g event_elapsed_s=%.17g\n",
                branch, static_cast<unsigned long long>(step.window),
                advance ? advance->handle.index : 0, advance ? advance->handle.generation : 0,
                static_cast<unsigned long long>(step.monitor),
                static_cast<unsigned long long>(advance ? advance->fadeout : 0),
                static_cast<unsigned long long>(step.model_frame), static_cast<unsigned long long>(wire.tick),
                wire.event, wire.requested_duration_s, wire.delta_s, wire.event_elapsed_s);
        };
        if (state.event_entry) lifecycle_log("entry");
#endif
#ifdef HYPRIMATE_DIAGNOSTICS
        if (smoke_evidence::enabled() && state.event == shader::Event::Close && state.event_entry) {
            const auto *committed = state.renderer->window_pose(shader::WindowPoseSelection::Committed);
            std::fprintf(stderr, "[hyprimate] smoke-evidence entry renderer=%p window=%llu handle=%u:%u monitor=%llu frame=%llu tick=%llu incoming=%llu acquisition=%llu previous=%u retained=%u fadeout=%llu\n",
                static_cast<void *>(state.renderer.get()), static_cast<unsigned long long>(step.window),
                advance ? advance->handle.index : 0, advance ? advance->handle.generation : 0,
                static_cast<unsigned long long>(step.monitor), static_cast<unsigned long long>(step.model_frame),
                static_cast<unsigned long long>(committed ? committed->tick : 0),
                static_cast<unsigned long long>(wire.tick), static_cast<unsigned long long>(wire.acquisition_seed),
                state.previous_event, state.retained_entry ? 1U : 0U,
                static_cast<unsigned long long>(advance ? advance->fadeout : 0));
        }
#endif
        bool observed = false;
        if (reservation && reservation->declarations) {
            const auto geometry = continuation_geometry(step);
            const float progress = state.duration > 0 ? std::clamp(state.window_elapsed / state.duration, 0.0, 1.0) : 0;
            shader::ContinuationIngress ingress{*advance->host, advance->handle, reservation->producer,
                reservation->revision, {step.model_frame, advance->first_close ? advance->fadeout : 0},
                step.window, progress,
                staged, 0, step.event_seed, true, reservation->declarations, geometry};
            observed = state.renderer->observe_window_with_continuations(wire,
                state.banks[static_cast<std::size_t>(state.event)].values, result, ingress, error,
                step.workspace_bypass ? 0 : state.edge_sides, layout_snapshot);
            staged_count = ingress.count;
        } else {
            observed = state.renderer->observe_window(wire, state.banks[static_cast<std::size_t>(state.event)].values,
                result, error, step.workspace_bypass ? 0 : state.edge_sides, layout_snapshot);
        }
#ifdef HYPRIMATE_DIAGNOSTICS
        if (!observed) lifecycle_log("observe-failed");
        else if (result.status == HYPRIMATE_WINDOW_DECLINE) lifecycle_log("decline");
        else if (result.status == HYPRIMATE_WINDOW_COMPLETE) lifecycle_log("complete");
#endif
        if (!observed) {
            trace_failure(state.event, error); return {.interrupted = true};
        }
        state.observation = wire;
        state.event_entry = state.retained_entry = false;
        if (result.action == HYPRIMATE_WINDOW_DRIVE)
            effects.drive_body = Box{result.body[0], result.body[1], result.body[2], result.body[3]};
        else if (result.action == HYPRIMATE_WINDOW_RELEASE) effects.release_body = true;
        if (result.status == HYPRIMATE_WINDOW_DECLINE) {
            if (advance && advance->host) while (staged_count) advance->host->discard_staged(staged[--staged_count]);
            return {.interrupted = true};
        }
        const bool requested = staged_count != 0;
        if (result.status == HYPRIMATE_WINDOW_COMPLETE) return {.publish_continuation_observation = requested};
        if (result.status == HYPRIMATE_WINDOW_NATIVE || step.workspace_bypass)
            return {.running = true, .native_presentation = true, .publish_continuation_observation = requested};
        return {.running = true, .publish_continuation_observation = requested};
    }
}

hyprimate::animation::Frame SShaderModule::initial_close_frame(State &state, const Step &step,
    Resources &resources) noexcept {
    try {
        if (!state.renderer) return {.interrupted = true};
        if (state.blank_close) return {};
        if (!uses_window_lifecycle(state)) return tick(state, step);
        Effects effects;
        const auto observed = observe_profile(state, step, effects);
        if (!observed.running || observed.native_presentation) return {.interrupted = true};
        auto projected = project_mapped(state, step, resources);
        projected.publish_continuation_observation = observed.publish_continuation_observation;
        return projected;
    } catch (const std::exception &error) {
        trace_failure(shader::Event::Close, error.what());
        return {.interrupted = true};
    }
}

hyprimate::animation::Frame SShaderModule::advance(State &state, const Step &step, Resources &resources,
    Effects &effects) {
    if (uses_window_lifecycle(state)) {
        if (state.renderer->uses_window_worker() && step.workspace_visible &&
            step.workspace != state.workspace) {
            state.renderer->revoke_window_worker();
            return {.interrupted = true};
        }
        auto result = observe_profile(state, step, effects);
        if (state.event == shader::Event::Close && result.running && !result.native_presentation) {
            auto projected = project_mapped(state, step, resources);
            projected.publish_continuation_observation = result.publish_continuation_observation;
            return projected;
        }
        if (state.event == shader::Event::Close && result.native_presentation)
            return {.interrupted = true};
        return result;
    }
    const bool CLOSING = state.event == shader::Event::Close;
    const bool MOTION = motion_event(state.event);
    if (!state.renderer || state.failed || (state.event == shader::Event::Open && !step.open_enabled) ||
        (MOTION && (!step.movement_enabled || !step.motion_geometry))) {
        return {.interrupted = true};
    }
    if (MOTION ? (!step.motion_geometry->active && state.settle_elapsed >= state.duration)
               : state.elapsed >= state.duration) return {};
    if (!CLOSING) {
        try {
            std::string error;
            if (!state.renderer->resize(step.capture, step.scale, error)) {
                trace_failure(state.event, error);
                return {.interrupted = true};
            }
        } catch (const std::exception &error) {
            trace_failure(state.event, error.what());
            return {.interrupted = true};
        }
    }
    return tick(state, step);
}

hyprimate::animation::Frame SShaderModule::project_mapped(State &state, const Step &actual, Resources &) {
    if (!uses_window_lifecycle(state) || actual.monitor != state.monitor || actual.scale != state.scale)
        return {.interrupted = true};
    if (state.renderer->uses_window_worker() && actual.workspace_visible &&
        actual.workspace != state.workspace) {
        state.renderer->revoke_window_worker();
        return {.interrupted = true};
    }
    std::string error;
    if (!state.renderer->validate_window_capture(actual.capture, actual.scale, error)) {
        trace_failure(state.event, error); return {.interrupted = true};
    }
    auto wire = state.observation;
    wire.phase = HYPRIMATE_WINDOW_PROJECT;
    wire.delta_s = 0;
    wire.scale = actual.scale;
    store_box(wire.body, actual.body);
    store_box(wire.capture, actual.capture);
    store_box(wire.goal_body, actual.goal_body);
    store_box(wire.rest_capture, actual.rest_capture);
    store_box(wire.screen, actual.screen);
    store_box(wire.work_area, actual.work_area);
    if (actual.motion_geometry) {
        store_box(wire.presented_body, actual.motion_geometry->current);
        store_box(wire.previous_presented_body, actual.motion_geometry->previous);
    }
    shader::Frame frame{.tick = wire.tick, .seed = state.seed, .event = state.event,
        .elapsed = static_cast<float>(state.window_elapsed),
        .delta = static_cast<float>(state.observation.delta_s), .duration = state.duration,
        .width = static_cast<float>(actual.capture.w), .height = static_cast<float>(actual.capture.h),
        .scale = static_cast<float>(actual.scale), .pointer_x = state.pointer_x,
        .pointer_y = state.pointer_y, .pointer_valid = state.pointer_valid,
        .fullscreen = actual.fullscreen,
        .geometry = geometry(actual.motion_geometry ? actual.motion_geometry->current : actual.body),
        .previous_geometry = geometry(actual.motion_geometry ? actual.motion_geometry->previous : actual.body),
        .held = actual.held || actual.resize_held,
        .settling = actual.motion_geometry && !actual.motion_geometry->active};
    if (actual.motion_geometry && actual.motion_geometry->active && actual.motion_geometry->sample_seconds > 0) {
        const auto &from = actual.motion_geometry->previous;
        const auto &to = actual.motion_geometry->current;
        const auto dt = actual.motion_geometry->sample_seconds;
        frame.velocity = geometry({(to.x - from.x) / dt, (to.y - from.y) / dt,
            (to.w - from.w) / dt, (to.h - from.h) / dt});
        for (auto &component : frame.velocity) if (!std::isfinite(component)) component = 0;
    }
    if (state.renderer->uses_window_worker()) {
        switch (state.renderer->project_worker_window(wire, frame, error)) {
            case shader::WindowProjectStatus::Awaiting:
                if (state.event == shader::Event::Open) {
                    state.worker_open_pending = true;
                    state.worker_capture_width = actual.capture.w;
                    state.worker_capture_height = actual.capture.h;
                    return {.running = true, .bounds = {0, 0, actual.capture.w, actual.capture.h},
                        .owner_pending = true, .publish_projected_work = true};
                }
                if (state.event == shader::Event::Close) {
                    const Box source{(actual.capture.x + actual.presentation_offset.x - actual.screen.x) * actual.scale,
                        (actual.capture.y + actual.presentation_offset.y - actual.screen.y) * actual.scale,
                        actual.capture.w * actual.scale, actual.capture.h * actual.scale};
                    const auto &accepted = state.accepted_worker_source;
                    const bool same_anchor = source.x == accepted.x && source.y == accepted.y;
                    const bool same_extent = source.w == accepted.w && source.h == accepted.h;
                    const bool compatible = state.close_bridge && state.bridge_source_bound &&
                        state.accepted_worker_serial && state.accepted_worker_monitor == actual.monitor &&
                        state.accepted_worker_workspace == actual.workspace && !actual.workspace_bypass &&
                        state.accepted_worker_scale == 1 && actual.scale == 1 && same_anchor &&
                        (state.close_bridge->uses_normalized_worker() || same_extent) &&
                        std::floor(source.w) == source.w && std::floor(source.h) == source.h;
                    if (compatible) {
                        const auto *pose = state.close_bridge->retired_window_pose(state.accepted_worker_serial);
                        const bool fixed_geometry = pose && (state.close_bridge->uses_normalized_worker() ||
                            (pose->frame.width == accepted.w && pose->frame.height == accepted.h));
                        const auto bounds = fixed_geometry ? state.close_bridge->retired_window_bounds(
                            state.accepted_worker_serial, actual.capture) : Box{};
                        if (is_usable(bounds))
                            return {.running = true, .bounds = bounds, .owner_pending = true,
                                .publish_projected_work = true, .close_bridge_serial = state.accepted_worker_serial};
                    }
                    return {.running = true, .bounds = {0, 0, actual.capture.w, actual.capture.h},
                        .owner_pending = true, .publish_projected_work = true};
                }
                return {.running = true, .bounds = {0, 0, actual.capture.w, actual.capture.h},
                    .native_presentation = true, .publish_projected_work = true};
            case shader::WindowProjectStatus::Staged:
            case shader::WindowProjectStatus::Committed:
                state.worker_open_pending = false;
                return {.running = true, .bounds = state.renderer->window_bounds(actual.capture),
                    .publish_projected_work = true};
            case shader::WindowProjectStatus::Complete:
                return {};
            case shader::WindowProjectStatus::Error:
                trace_failure(state.event, error);
                return {.interrupted = true};
        }
    }
    std::array<hyprimate::animation::StagedContinuation, 8> staged{};
    const auto *advance = actual.continuation;
    const auto &program = state.banks[static_cast<std::size_t>(state.event)].program;
    const auto reservation = advance && advance->host && actual.model_frame && actual.window && !advance->first_close ?
        advance->host->prepare_advance(advance->handle, program,
            hyprimate::animation::PublicationKind::AcceptedOwnerDraw, state.continuation_epoch) : std::nullopt;
    if (advance && advance->host && actual.model_frame && actual.window && !advance->first_close && !reservation &&
        std::ranges::any_of(program->program.package().continuations, [](const auto &decl) {
            return !decl.diagnostic_only && decl.ingress == hyprimate::animation::PublicationKind::AcceptedOwnerDraw;
        })) {
        trace_failure(state.event, "continuation projection reservation unavailable");
        return {.interrupted = true};
    }
    std::size_t staged_count = 0;
    bool projected = false;
    if (reservation && reservation->declarations) {
        const float progress = state.duration > 0 ? std::clamp(state.window_elapsed / state.duration, 0.0, 1.0) : 0;
        shader::ContinuationIngress ingress{*advance->host, advance->handle, reservation->producer,
            reservation->revision, {actual.model_frame}, actual.window,
            progress,
            staged, 0, actual.event_seed, true, reservation->declarations, continuation_geometry(actual)};
        projected = state.renderer->project_window_with_continuations(wire, frame, ingress, error);
        staged_count = ingress.count;
    } else projected = state.renderer->project_window(wire, frame, error);
    if (!projected) {
        trace_failure(state.event, error); return {.interrupted = true};
    }
    return {.running = true, .bounds = state.renderer->window_bounds(actual.capture),
        .publish_continuation_owner = staged_count != 0};
}

void SShaderModule::prepare_mapped_close(State &state, Resources &resources) noexcept {
    if (!state.renderer) return;
    const auto &target = resources.prepared[CLOSE];
    const auto &current = state.banks[static_cast<std::size_t>(state.event)];
    if (state.event == shader::Event::Open && target.program && target.program == current.program &&
        state.accepted_worker_serial &&
        state.accepted_worker_serial == state.renderer->committed_worker_serial() &&
        state.renderer->suspend_window_worker_for_close()) {
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
        perf::worker_receipt::selected(static_cast<std::uint32_t>(state.event), state.renderer->drawn_worker_serial());
#endif
        state.worker_close_continuation = true;
        return;
    }
    if (motion_event(state.event) && target.program &&
        can_retain_close(state, resources) && state.renderer->uses_window_worker()) {
        const auto &profile = current.program->program.package().window_lifecycle;
        const auto selected = profile && profile->presentation_checkpoints
            ? state.renderer->select_continuation() : state.accepted_worker_serial;
        if (selected && selected == state.accepted_worker_serial) {
            state.close_handoff = state.renderer->take_window_handoff();
            if (state.close_handoff.serial == selected && !state.close_handoff.bytes.empty()) {
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
                perf::worker_receipt::selected(static_cast<std::uint32_t>(state.event), selected);
#endif
                return;
            }
        }
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
        if (perf::worker_receipt::enabled())
            std::fprintf(stderr, "[hyprimate] window worker cross-package refused accepted=%llu candidate=%llu\n",
                static_cast<unsigned long long>(state.accepted_worker_serial),
                static_cast<unsigned long long>(state.candidate_worker_serial));
#endif
        state.close_handoff = {};
        state.renderer->revoke_window_worker();
        return;
    }
    if (state.renderer->uses_window_worker()) {
        // A scratch checkpoint is not scene acceptance.
        state.close_handoff = {};
        state.renderer->revoke_window_worker();
        return;
    }
    if (target.program && target.program != current.program) {
        const auto &profile = target.program->program.package().window_lifecycle;
        if (profile && profile->worker_version) {
            // Synchronous scratch has no exact native scene receipt suitable
            // for inheriting a worker Close checkpoint.
            state.close_handoff = {};
            return;
        }
    }
    state.close_handoff = state.renderer->take_window_handoff();
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
    perf::worker_receipt::selected(static_cast<std::uint32_t>(state.event), state.close_handoff.serial);
#endif
}

bool SShaderModule::confirm_mapped_worker_drawn(State &state,
    const Draw<CHyprAnimationCanvas> &draw) noexcept {
    const auto &candidate = state.candidate_worker_raster;
    if (!state.renderer || !state.renderer->uses_window_worker() || !candidate.serial ||
        candidate.serial != draw.worker_raster_serial ||
        candidate.serial != state.renderer->committed_worker_serial() ||
        candidate.frame != draw.frame || candidate.window != draw.window ||
        candidate.monitor != draw.monitor || candidate.scale != draw.scale ||
        candidate.output_transform != draw.output_transform ||
        candidate.source.x != draw.source.x || candidate.source.y != draw.source.y ||
        candidate.source.w != draw.source.w || candidate.source.h != draw.source.h)
        return false;
    if (!state.renderer->note_owner_draw(candidate.serial, candidate.monitor, candidate.frame)) return false;
    state.presentation_rasters[state.next_presentation_raster] = candidate;
    state.next_presentation_raster = (state.next_presentation_raster + 1) % state.presentation_rasters.size();
    state.drawn_worker_serial = candidate.serial;
    return true;
}

bool SShaderModule::confirm_mapped_worker_best_effort(State &state, std::uint64_t serial,
    MonitorId monitor, FrameId frame) noexcept {
    if (!state.renderer) return false;
    const auto &current = state.candidate_worker_raster;
    for (const auto &raster : state.presentation_rasters) {
        if (raster.serial != serial || raster.monitor != monitor || raster.frame != frame ||
            raster.source.x != current.source.x || raster.source.y != current.source.y ||
            raster.source.w != current.source.w || raster.source.h != current.source.h ||
            raster.scale != current.scale || raster.output_transform != current.output_transform) continue;
        if (!state.renderer->confirm_presented(serial, monitor, frame,
                shader::PresentationProvenance::BestEffort)) return false;
        state.accepted_worker_serial = serial;
        state.accepted_worker_source = raster.source;
        state.accepted_worker_monitor = monitor;
        state.accepted_worker_workspace = state.workspace;
        state.accepted_worker_scale = raster.scale;
        state.accepted_worker_transform = raster.output_transform;
        return true;
    }
    return false;
}
void SShaderModule::discard_mapped_worker_presentation(State &state, std::uint64_t serial,
    MonitorId monitor, FrameId frame) noexcept {
    if (state.renderer) state.renderer->discard_pending_presentation(serial, monitor, frame);
}
std::uint64_t SShaderModule::select_mapped_worker_continuation(const State &state) noexcept {
    return state.renderer ? state.renderer->select_continuation() : 0;
}

bool SShaderModule::prepare_drawn_mapped_close(State &state, Resources &resources,
    std::uint64_t serial) noexcept {
    const auto &target = resources.prepared[CLOSE];
    if (!uses_drawn_open_close(state) || !serial || serial != state.renderer->select_continuation() ||
        !target.request_valid || target.duration <= 0 ||
        !state.banks[CLOSE].request_valid ||
        target.program != state.banks[OPEN].program ||
        !resources.requested[CLOSE] || resources.requested[CLOSE]->path.empty() ||
        resources.requested[CLOSE]->duration <= 0 ||
        !state.renderer->suspend_window_worker_for_drawn_close(serial)) {
        revoke_mapped_worker(state, resources);
        return false;
    }
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
    perf::worker_receipt::selected(static_cast<std::uint32_t>(state.event), serial);
#endif
    state.worker_close_continuation = true;
    return true;
}

bool SShaderModule::confirm_mapped_worker_presented(State &state,
    const Draw<CHyprAnimationCanvas> &draw) noexcept {
    const auto &candidate = state.candidate_worker_raster;
    if (!state.renderer || !state.renderer->uses_window_worker() ||
        !candidate.serial || candidate.serial != draw.worker_raster_serial ||
        candidate.frame != draw.frame || candidate.window != draw.window ||
        candidate.monitor != draw.monitor || candidate.scale != draw.scale ||
        candidate.output_transform != draw.output_transform ||
        candidate.source.x != draw.source.x || candidate.source.y != draw.source.y ||
        candidate.source.w != draw.source.w || candidate.source.h != draw.source.h) return false;
    const auto &current = state.banks[static_cast<std::size_t>(state.event)];
    const auto *profile = current.program ? &current.program->program.package().window_lifecycle : nullptr;
    const bool opted_in = profile && *profile && (*profile)->presentation_checkpoints;
    const bool exact = opted_in && state.renderer->confirm_presented(candidate.serial, candidate.monitor,
        candidate.frame, shader::PresentationProvenance::Exact);
    const bool legacy = state.renderer->accept_window_worker_raster(candidate.serial);
    if (opted_in ? !exact : !legacy) return false;
    state.accepted_worker_serial = candidate.serial;
    state.candidate_worker_serial = 0;
    state.candidate_worker_raster = {};
    state.accepted_worker_source = draw.source;
    state.accepted_worker_monitor = draw.monitor;
    state.accepted_worker_workspace = state.workspace;
    state.accepted_worker_scale = draw.scale;
    state.accepted_worker_transform = draw.output_transform;
    return true;
}

void SShaderModule::release_close_bridge(State &state) noexcept {
    state.close_bridge.reset();
    state.accepted_worker_serial = 0;
    state.bridge_source_bound = false;
}

void SShaderModule::revoke_mapped_worker(State &state, Resources &) noexcept {
    state.close_handoff = {};
    state.drawn_worker_serial = 0;
    state.worker_close_continuation = false;
    release_close_bridge(state);
    if (state.renderer && state.renderer->uses_window_worker()) state.renderer->revoke_window_worker();
}

bool SShaderModule::authorize_projected_mapped(State &state, Resources &resources, const Box &source_device,
    const Step &step) {
    if (!state.renderer || !state.renderer->uses_window_worker()) return true;
    std::string error;
    const auto *advance = step.continuation;
    const auto &program = state.banks[static_cast<std::size_t>(state.event)].program;
    const float progress = state.duration > 0 ? std::clamp(state.window_elapsed / state.duration, 0.0, 1.0) : 0;
    shader::WorkerSampleReservation source{};
    if (advance && advance->host && !advance->first_close && step.window && step.model_frame &&
        program && !program->program.package().continuations.empty())
        source = advance->host->reserve_worker_sample(advance->handle, program,
            hyprimate::animation::PublicationKind::AcceptedOwnerDraw, {step.model_frame}, step.window,
            progress, step.event_seed, state.continuation_epoch);
    bool source_queued = false;
    if (resources.workers && state.renderer->authorize_worker_window(state.observation.tick, *resources.workers,
            source_device, error, source.token, source.declarations, &source_queued)) {
        if (source.token && !source_queued && advance && advance->host)
            advance->host->cancel_worker_sample(advance->handle, source.token);
        if (state.worker_open_pending)
            LOG(Log::DEBUG, "[hyprimate] shader worker open pending tick={} capture={}x{}",
                state.observation.tick, static_cast<int>(state.worker_capture_width),
                static_cast<int>(state.worker_capture_height));
        return true;
    }
    if (source.token && advance && advance->host)
        advance->host->cancel_worker_sample(advance->handle, source.token);
    trace_failure(state.event, error.empty() ? "window worker pool unavailable" : error);
    return false;
}

bool SShaderModule::stage_approved_mapped(State &state, const Step &step) {
    if (!state.renderer || !state.renderer->uses_window_worker()) return true;
    const auto *advance = step.continuation;
    const auto &program = state.banks[static_cast<std::size_t>(state.event)].program;
    if (!advance || !advance->host || advance->first_close || !step.window || !step.model_frame ||
        !state.renderer->window_pose(shader::WindowPoseSelection::Staged) || !program ||
        program->program.package().continuations.empty()) return true;
    const float progress = state.duration > 0 ? std::clamp(state.window_elapsed / state.duration, 0.0, 1.0) : 0;
    std::array<hyprimate::animation::StagedContinuation, 8> staged{};
    shader::ContinuationIngress ingress{*advance->host, advance->handle, {}, {}, {step.model_frame},
        step.window, progress,
        staged, 0, step.event_seed, true, 0};
    std::string error;
    if (state.renderer->stage_worker_continuations(ingress, error)) return true;
    trace_failure(state.event, error);
    return false;
}

bool SShaderModule::draw(State &state, const Draw<CHyprAnimationCanvas> &draw, Resources &) {
    if (!state.renderer || state.failed || !draw.canvas ||
        (draw.canvas->pass() == PassKind::Inert && !uses_window_lifecycle(state))) return false;
    const bool live = draw.real_pass && !draw.canvas->captures_pixels() && !draw.canvas->blur_mask();
    try {
        std::string error;
        if (draw.close_bridge_serial) {
            if (state.event != shader::Event::Close || !state.close_bridge ||
                draw.close_bridge_serial != state.accepted_worker_serial || !state.bridge_source_bound)
                return false;
            if (state.renderer->draw_close_bridge(draw, *state.close_bridge, error)) return true;
        } else if (state.renderer->draw(draw, state.event == shader::Event::Close, error)) {
            if (live && state.event != shader::Event::Close && state.renderer->uses_window_worker()) {
                state.candidate_worker_serial = state.renderer->committed_worker_serial();
                state.candidate_worker_raster = {.serial = state.candidate_worker_serial,
                    .frame = draw.frame, .window = draw.window, .monitor = draw.monitor,
                    .source = draw.source, .scale = draw.scale, .output_transform = draw.output_transform};
                if (draw.worker_raster) *draw.worker_raster = state.candidate_worker_raster;
            }
            return true;
        }
        if (live) trace_failure(state.event, error);
    } catch (const std::exception &error) {
        if (live) trace_failure(state.event, error.what());
    }
    // Mirror/readonly failures must not abort the authoritative live instance.
    if (live) state.failed = true;
    return false;
}

void SShaderModule::end(State &state, Resources &, End) noexcept {
    state.renderer.reset();
    state.close_bridge.reset();
}
