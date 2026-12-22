#include <algorithm>
#include <cmath>
#include <utility>

#include "workspace/WorkspaceTurn.hpp"

namespace hyprimate::workspace {
    namespace {
        // Issued on the compositor thread; a removed/recreated turn cannot reuse a live ticket.
        std::uint64_t next_ticket() {
            static std::uint64_t ticket = 0;
            return ++ticket;
        }
    }  // namespace

    WorkspaceTurn::WorkspaceTurn(IWorkspaceTurnPort &port) : m_port(&port) {
    }

    bool WorkspaceTurn::intercept_mutation(const MutationFacts &facts) {
        return facts.enabled && facts.capture_depth <= 0 && facts.mutation_depth <= 0;
    }
    bool WorkspaceTurn::queue_context(const QueueFacts &facts) {
        return facts.monitor && facts.capture_depth <= 0 && !facts.capture && !facts.snapshot &&
               !facts.read_only;
    }
    bool WorkspaceTurn::prime_native(const NativePrimeFacts &facts) {
        return facts.enabled && facts.output_configured && !facts.presented;
    }

    WorkspaceTurn::StageReceipt WorkspaceTurn::stage(const Composition &current) {
        invalidate_frame();
        const auto revision = m_revision;
        const bool buffered = m_port->buffers(m_active);
        if (m_revision != revision) {
            return {};
        }
        if (!buffered) {
            cancel("stage-buffers");
            return {};
        }
        if (m_active) {
            if (!m_presented) {
                return {true, revision};
            }
            bool captured = true;
            if (current.identity == m_source.identity &&
                should_refresh(CaptureKind::SourceIsolated)) {
                captured = capture(CaptureKind::SourceIsolated, current);
                if (m_revision != revision) {
                    return {};
                }
            } else if (current.identity == m_destination.identity &&
                       should_refresh(CaptureKind::DestinationLive)) {
                captured = capture(CaptureKind::DestinationLive, current);
                if (m_revision != revision) {
                    return {};
                }
                m_destination_ready = captured;
            }
            if (!captured) {
                cancel("stage-capture");
            }
            return captured ? StageReceipt{true, revision} : StageReceipt{};
        }
        if (m_staged && m_staged_identity == current.identity) {
            return {true, revision};
        }
        const bool captured = capture(CaptureKind::SourceIsolated, current);
        if (m_revision != revision) {
            return {};
        }
        m_staged = captured;
        m_staged_identity = current.identity;
        return {m_staged, revision};
    }

    void WorkspaceTurn::release_gesture() {
        invalidate_frame();
        if (!m_active) {
            m_staged = false;
        }
    }

    std::optional<std::uint64_t> WorkspaceTurn::begin(Composition before,
        Composition after,
        double base_duration,
        Transition::Curve curve,
        std::optional<Direction> native_direction) {
        invalidate_frame();
        const auto revision = m_revision;
        preserve_logical_hop(before, after);
        if (before.identity == after.identity) {
            if (!m_active) {
                m_staged = false;
            }
            return revision;
        }
        if (!m_active && !m_staged) {
            cancel("unstaged-request");
            return std::nullopt;
        }
        const Composition *from = &before;
        if (m_active && !m_presented) {
            from = &m_source;
        } else if (m_active && after.identity != m_source.identity &&
                   after.identity != m_destination.identity) {
            from = m_transition.target_destination() ? &m_destination : &m_source;
        }
        const bool retargetValue =
            m_active && m_presented &&
            (after.identity == m_source.identity || after.identity == m_destination.identity);
        // A reversal traverses the original pair, not the last (possibly queued) native
        // workspace.
        const double durationValue =
            retargetValue
                ? m_port->duration(m_source.endpoint(), m_destination.endpoint(), base_duration)
                : m_port->duration(from->endpoint(), after.endpoint(), base_duration);
        if (m_revision != revision) {
            return std::nullopt;
        }
        if (!std::isfinite(durationValue) || durationValue <= 0.0) {
            cancel("invalid-duration");
            return std::nullopt;
        }
        const auto direction = native_direction.value_or(
            direction_between(from->numbered, after.numbered, from->special, after.special));
        m_duration = durationValue;
        m_curve = std::move(curve);
        if (!m_active) {
            m_source = before;
            m_destination = after;
            m_active = m_transition.begin(direction, durationValue, m_curve);
            start_presentation_clock(durationValue);
            m_destination_ready = false;
        } else if (!m_presented) {
            if (after.identity == m_source.identity) {
                cancel();
                return std::nullopt;
            }
            m_destination = after;
            m_pending.reset();
            m_transition.begin(direction, durationValue, m_curve);
            start_presentation_clock(durationValue);
            m_destination_ready = false;
        } else if (after.identity == m_source.identity ||
                   after.identity == m_destination.identity) {
            m_pending.reset();
            const bool destination = after.identity == m_destination.identity;
            if (destination != m_transition.target_destination()) {
                const double started = m_port->now();
                if (!sample_transition(revision, [&](Transition &next) {
                        next.retarget(
                            destination, durationValue, m_last_presented, m_port->travel());
                    })) {
                    if (m_revision == revision) {
                        cancel("curve-sample");
                    }
                    return std::nullopt;
                }
                m_retarget_time = started;
            }
        } else {
            m_pending = after;
            m_pending_direction = direction;
        }
        m_staged = false;
        m_port->damage();
        return m_revision == revision ? std::optional{revision} : std::nullopt;
    }

    WorkspaceTurn::FrameOutcome WorkspaceTurn::frame(
        const Composition &current, double elapsed, double completed_render) {
        invalidate_frame();
        const auto revision = m_revision;
        const auto finish = [&](std::string_view reason = {}) {
            cancel_impl(reason, false);
            return m_revision == revision ? FrameOutcome::Finished : FrameOutcome::Superseded;
        };
        if (!m_active) {
            return FrameOutcome::Continued;
        }
        if (!m_port->scene_safe()) {
            return finish("scene-unsafe");
        }
        if (m_port->native_hud() && !m_port->hud_safe()) {
            return finish("hud-unsafe");
        }
        const bool buffered = m_port->buffers(true);
        if (m_revision != revision) {
            return FrameOutcome::Superseded;
        }
        if (!buffered) {
            return finish("frame-buffers");
        }
        if (m_presented) {
            if (!std::isfinite(elapsed) || elapsed < 0.0) {
                return finish("clock-stall");
            }
            const double gap = m_port->max_frame_gap();
            // Keep normal cadence; if a render ran long, only the idle portion
            // may trip the stall guard.
            if (elapsed > gap) elapsed -= std::clamp(completed_render, 0.0, elapsed);
            const double step = m_retarget_time
                                    ? std::clamp(m_port->now() - *m_retarget_time, 0.0, elapsed)
                                    : elapsed;
            m_retarget_time.reset();
            if (step > gap) {
                return finish("clock-stall");
            }
            if (!sample_transition(revision, [&](Transition &next) { next.advance(step); })) {
                if (m_revision != revision) {
                    return FrameOutcome::Superseded;
                }
                return finish("curve-sample");
            }
            m_elapsed += step;
            // Sampled completion is provisional until the endpoint was actually
            // drawn. A request between pre-render and draw still uses the last visible frame.
            if (!m_transition.active() && m_last_presented.position == m_transition.progress() &&
                m_last_presented.velocity == 0.0) {
                m_port->landed();
                if (m_revision != revision) {
                    return FrameOutcome::Superseded;
                }
                if (!m_pending) {
                    return finish({});
                }
                {
                    const auto &landed =
                        m_transition.target_destination() ? m_destination : m_source;
                    auto next = m_port->next_pair(landed.endpoint(), m_pending->endpoint());
                    if (m_revision != revision) {
                        return FrameOutcome::Superseded;
                    }
                    if (next) {
                        auto &[duration, curve] = *next;
                        if (!std::isfinite(duration) || duration <= 0.0 || !curve) {
                            return finish({});
                        }
                        m_duration = duration;
                        m_curve = std::move(curve);
                    }
                }
                if (m_transition.target_destination()) {
                    m_port->swap_slots();
                    std::swap(m_source_blend, m_destination_blend);
                    m_source = m_destination;
                }
                reset_blend(CaptureKind::SourceIsolated);
                reset_blend(CaptureKind::DestinationLive);
                m_destination = *m_pending;
                m_pending.reset();
                m_presented = false;
                m_destination_ready = false;
                m_transition.begin(m_pending_direction, m_duration, m_curve);
                start_presentation_clock(m_duration);
            }
        }
        bool captured = true;
        const bool liveSource = should_refresh(CaptureKind::SourceIsolated);
        if (current.identity == m_source.identity && liveSource) {
            captured = capture(CaptureKind::SourceIsolated, current);
            if (m_revision != revision) {
                return FrameOutcome::Superseded;
            }
        } else if (current.identity == m_destination.identity) {
            if (m_presented && liveSource) {
                captured = refresh_inactive_source();
                if (m_revision != revision) {
                    return FrameOutcome::Superseded;
                }
            }
            if (captured &&
                (!m_destination_ready || should_refresh(CaptureKind::DestinationLive))) {
                captured = capture(CaptureKind::DestinationLive, current);
                if (m_revision != revision) {
                    return FrameOutcome::Superseded;
                }
                m_destination_ready = captured;
            }
        }
        if (!captured || !m_destination_ready) {
            return finish(captured ? "destination-not-ready" : "frame-capture");
        }
        m_port->damage();
        return m_revision == revision ? FrameOutcome::Continued : FrameOutcome::Superseded;
    }

    WorkspaceTurn::PresentationSample WorkspaceTurn::presentation_sample() const {
        return {.generation = m_generation,
            .tick = m_presented_frames + 1,
            .progress = progress(),
            .elapsed = m_elapsed,
            .delta = m_elapsed - m_presented_elapsed,
            .duration = m_pair_duration,
            .direction = direction()};
    }

    std::optional<WorkspaceTurn::PresentationSample> WorkspaceTurn::queued_sample(
        TurnTicket ticket) const {
        if (!ticket.ticket || m_queued != ticket.ticket || m_revision != ticket.revision ||
            !drawable()) {
            return std::nullopt;
        }
        return presentation_sample();
    }

    WorkspaceTurn::Presentation WorkspaceTurn::draw_queued(
        std::optional<TurnTicket> ticket, TurnResolver resolve, FrameDraw draw) {
        if (!ticket || ticket->ticket == 0) {
            return Presentation::Skipped;
        }
        WorkspaceTurn *turn = resolve();
        if (!turn || turn->m_queued != ticket->ticket || turn->m_revision != ticket->revision ||
            !turn->drawable()) {
            return Presentation::Skipped;
        }
        turn->m_queued = 0;
        turn->m_drawing = ticket->ticket;
        auto result = Presentation::Skipped;
        const auto currentValue = [&]() -> WorkspaceTurn * {
            WorkspaceTurn *current = resolve();
            return current && current->m_drawing == ticket->ticket &&
                           current->m_revision == ticket->revision && current->drawable()
                       ? current
                       : nullptr;
        };
        const auto allowed = [&](WorkspaceTurn *current) -> WorkspaceTurn * {
            if (!current) {
                return nullptr;
            }
            bool safe = current->m_port->scene_safe();
            if (!(current = currentValue())) {
                return nullptr;
            }
            if (safe && current->m_port->native_hud()) {
                safe = current->m_port->hud_safe();
                if (!(current = currentValue())) {
                    return nullptr;
                }
            }
            if (!safe) {
                current->cancel("draw-unsafe");
                result = Presentation::Cancelled;
                return nullptr;
            }
            return current;
        };
        const auto mayPresent = [&]() -> bool { return allowed(currentValue()) != nullptr; };
        turn = allowed(turn);
        if (!turn) {
            return result;
        }
        bool displayed = false;
        try {
            displayed = draw(turn->presentation_sample(), mayPresent);
        } catch (...) {
            // A failed callback may already have submitted output. Never replay it.
            if (WorkspaceTurn *current = currentValue()) {
                current->cancel("workspace-display");
                return Presentation::Cancelled;
            }
            return result;
        }
        if (!displayed) {
            if (WorkspaceTurn *current = allowed(currentValue())) {
                current->presented(false);
                return Presentation::Cancelled;
            }
            return result;
        }
        if ((turn = allowed(currentValue()))) {
            turn->m_drawing = 0;
            result = turn->presented_once() ? Presentation::Displayed : Presentation::FirstDisplay;
            turn->presented(true);
        }
        return result;
    }

    void WorkspaceTurn::prepare_inventory(IWorkspaceInventoryPort &port) {
        if (drawable()) {
            m_inventory.prepare(port, m_source.endpoint(), m_destination.endpoint());
        }
    }

    void WorkspaceTurn::presented(bool success) {
        if (!m_active) {
            return;
        }
        if (!success) {
            cancel("style-draw");
            return;
        }
        m_presented = true;
        ++m_presented_frames;
        m_presented_elapsed = m_elapsed;
        m_last_presented = m_transition.motion();
        m_port->damage();
    }
    void WorkspaceTurn::cancel(std::string_view reason) {
        cancel_impl(reason, true);
    }

    std::optional<TurnTicket> WorkspaceTurn::queue(
        bool resources_ready, std::function_ref<bool()> prepare) {
        invalidate_frame();
        const auto revision = m_revision;
        if (!drawable()) {
            return std::nullopt;
        }
        if (!resources_ready) {
            cancel("queue-resources");
            return std::nullopt;
        }
        if (!m_port->scene_safe()) {
            cancel("queue-scene-unsafe");
            return std::nullopt;
        }
        if (m_port->native_hud() && !m_port->hud_safe()) {
            cancel("queue-hud-unsafe");
            return std::nullopt;
        }
        const bool prepared = prepare();
        if (m_revision != revision) {
            return std::nullopt;
        }
        if (!prepared) {
            cancel("queue-prepare");
            return std::nullopt;
        }
        m_queued = next_ticket();
        return TurnTicket{.ticket = m_queued, .revision = m_revision};
    }

    void WorkspaceTurn::replay_hud(std::function_ref<void(HudReplay)> replay) const {
        if (!m_port->native_hud()) {
            return;
        }
        const auto revision = m_revision;
        for (const auto step : {HudReplay::Bottom,
                 HudReplay::Blur,
                 HudReplay::Top,
                 HudReplay::Overlay,
                 HudReplay::Popups,
                 HudReplay::RestoreBlur}) {
            replay(step);
            if (m_revision != revision) {
                return;
            }
        }
    }

    void WorkspaceTurn::start_presented_blend(CaptureKind kind) {
        auto &blend = blend_state(kind);
        blend.started = m_port->now();
        blend.start_distance = std::max(1e-6, std::min(progress(), 1.0 - progress()));
    }

    double WorkspaceTurn::blend_mix(CaptureKind kind) {
        auto &blend = blend_state(kind);
        if (!blend.active) {
            return 1.0;
        }
        const double time = (m_port->now() - blend.started) / .08;
        const double distance = std::max(0.0, std::min(progress(), 1.0 - progress()));
        blend.mix = std::clamp(
            std::max({blend.mix, time, 1.0 - (distance / blend.start_distance)}), 0.0, 1.0);
        if (blend.mix >= 1.0) {
            m_port->release_blend(kind);
            blend.active = false;
        }
        return blend.mix;
    }

    bool WorkspaceTurn::present_floating(
        CaptureKind kind, IFloatingPresentationPort &port, double mix) {
        auto &blend = blend_state(kind);
        try {
            index_floating(blend, port);
            blend.commands.clear();
            blend.commands.reserve(port.old_count() + port.live_count());
            std::ranges::fill(blend.matched, 0);
            for (std::size_t index = 0; index < port.live_count(); ++index) {
                auto facts = port.live_window(index);
                const auto found = std::ranges::lower_bound(
                    blend.old_order, facts.identity, {}, [](const auto &item) {
                        return item.first;
                    });
                FloatingPresentation command{.index = index, .facts = facts};
                if (found == blend.old_order.end() || found->first != facts.identity) {
                    command.facts.opacity *= static_cast<float>(mix);
                } else {
                    const auto previousValue = found->second;
                    blend.matched[previousValue] = 1;
                    const auto old = port.old_window(previousValue);
                    command.previous = previousValue;
                    command.live_mix = static_cast<float>(mix);
                    for (std::size_t axis = 0; axis < facts.rect.size(); ++axis) {
                        command.facts.rect[axis] = std::lerp(old.rect[axis], facts.rect[axis], mix);
                    }
                    command.facts.order = std::lerp(old.order, facts.order, mix);
                }
                blend.commands.push_back(command);
            }
            append_retired_floating(blend, port, mix);
            std::ranges::sort(
                blend.commands, {}, [](const auto &command) { return command.facts.order; });
            port.begin(blend.commands.size());
            for (const auto &command : blend.commands) {
                port.emit(command);
            }
        } catch (...) {
            return false;
        }
        return true;
    }

    bool WorkspaceTurn::previews_current(std::uint64_t revision,
        std::function_ref<bool(WorkspaceAssociation, std::uint64_t)> owns) const {
        return m_inventory.current(revision, owns);
    }
    double WorkspaceTurn::progress() const {
        return m_transition.progress();
    }
    Direction WorkspaceTurn::direction() const {
        return m_transition.direction();
    }
    void WorkspaceTurn::invalidate_callbacks() {
        invalidate_frame();
    }

    void WorkspaceTurn::start_presentation_clock(double duration) {
        ++m_generation;
        m_presented_frames = 0;
        m_elapsed = m_presented_elapsed = 0.0;
        m_pair_duration = duration;
    }

    void WorkspaceTurn::cancel_impl(std::string_view reason, bool invalidate) {
        if (invalidate) {
            invalidate_frame();
        }
        const auto revision = m_revision;
        const bool wasActive = m_active;
        m_active = m_presented = m_destination_ready = m_staged = false;
        m_pending.reset();
        m_transition.cancel();
        m_retarget_time.reset();
        reset_blend(CaptureKind::SourceIsolated);
        if (m_revision != revision) {
            return;
        }
        reset_blend(CaptureKind::DestinationLive);
        if (m_revision != revision) {
            return;
        }
        if (!reason.empty()) {
            m_port->diagnostic(reason);
        }
        if (m_revision != revision) {
            return;
        }
        if (wasActive) {
            m_port->damage();
        }
    }

    bool WorkspaceTurn::sample_transition(
        std::uint64_t revision, std::function_ref<void(Transition &)> sample) {
        // Keep the last committed timeline available to a nested gesture/retarget.
        // A callback may invalidate this sample without cancelling the turn.
        auto next = m_transition;
        try {
            sample(next);
        } catch (...) {
            return false;
        }
        if (m_revision != revision) {
            return false;
        }
        m_transition = std::move(next);
        return true;
    }

    void WorkspaceTurn::invalidate_frame() {
        ++m_revision;
        m_queued = 0;
        m_drawing = 0;
    }

    void WorkspaceTurn::index_floating(BlendState &blend, const IFloatingPresentationPort &port) {
        if (blend.indexed) {
            return;
        }
        blend.old_order.clear();
        blend.old_order.reserve(port.old_count());
        for (std::size_t index = 0; index < port.old_count(); ++index) {
            blend.old_order.emplace_back(port.old_window(index).identity, index);
        }
        std::ranges::sort(blend.old_order, {}, [](const auto &item) { return item.first; });
        blend.matched.resize(port.old_count());
        blend.indexed = true;
    }

    void WorkspaceTurn::append_retired_floating(
        BlendState &blend, const IFloatingPresentationPort &port, double mix) {
        for (std::size_t index = 0; index < port.old_count(); ++index) {
            if (blend.matched[index] != 0) {
                continue;
            }
            auto facts = port.old_window(index);
            facts.opacity *= static_cast<float>(1.0 - mix);
            blend.commands.push_back({.index = index, .stale = true, .facts = facts});
        }
    }

    void WorkspaceTurn::preserve_logical_hop(Composition &before, Composition &after) {
        if (before.numbered && after.numbered && before.numbered != after.numbered &&
            before.logical_order == after.logical_order) {
            if (*before.numbered < *after.numbered) {
                ++after.logical_order;
            } else {
                ++before.logical_order;
            }
        }
    }

    WorkspaceTurn::Blend &WorkspaceTurn::blend_state(CaptureKind kind) {
        return kind == CaptureKind::SourceIsolated ? m_source_blend : m_destination_blend;
    }

    void WorkspaceTurn::reset_blend(CaptureKind kind) {
        auto &blend = blend_state(kind);
        blend.started = blend.start_distance = blend.mix = 0.0;
        blend.active = blend.cached = blend.indexed = false;
        blend.old_order.clear();
        blend.matched.clear();
        blend.commands.clear();
        m_port->release_blend(kind);
    }

    bool WorkspaceTurn::should_refresh(CaptureKind kind) {
        if (m_port->reuse_captures()) {
            return false;
        }
        const double boundary = std::clamp(m_port->live_boundary(), 0.0, 1.0);
        const bool refresh = progress() <= boundary ||
                             (kind == CaptureKind::DestinationLive && progress() >= 1.0 - boundary);
        if (!refresh) {
            blend_state(kind).cached = true;
        }
        return refresh;
    }

    bool WorkspaceTurn::begin_refresh(CaptureKind kind) {
        auto &blend = blend_state(kind);
        const auto revision = m_revision;
        if (!m_port->layered() || !m_presented || !blend.cached || blend.active) {
            return true;
        }
        if (!m_port->clone_capture(kind)) {
            return false;
        }
        if (m_revision != revision) {
            return false;
        }
        blend.start_distance = std::max(1e-6, std::min(progress(), 1.0 - progress()));
        blend.started = m_port->now();
        blend.mix = 0.0;
        blend.active = true;
        blend.indexed = false;
        return true;
    }

    bool WorkspaceTurn::capture(CaptureKind kind, const Composition &composition) {
        const auto revision = m_revision;
        if (!begin_refresh(kind)) {
            // The caller checks revision before modifying or cancelling the turn.
            m_port->diagnostic("capture-clone");
            return false;
        }
        if (m_revision != revision) {
            return false;
        }
        const bool captured = m_port->capture(kind, composition);
        if (m_revision != revision) {
            return false;
        }
        if (!captured) {
            m_port->diagnostic(
                kind == CaptureKind::SourceIsolated ? "capture-source" : "capture-destination");
            return false;
        }
        blend_state(kind).cached = false;
        return true;
    }

    bool WorkspaceTurn::refresh_inactive_source() {
        if (!m_port->layered()) {
            return true;
        }
        const auto facts = m_port->inactive_source_facts(m_source);
        const auto revision = m_revision;
        if (!facts.monitor || !m_port->scene_safe()) {
            return false;
        }
        if (!facts.source || m_source.special || facts.active_special ||
            (!m_port->native_hud() && facts.popup) || !facts.shell_matches) {
            return true;
        }
        const auto source = m_source;
        if (!begin_refresh(CaptureKind::SourceIsolated) || m_revision != revision ||
            !m_port->capture_inactive_source(source)) {
            return false;
        }
        if (m_revision != revision) {
            return false;
        }
        m_source_blend.cached = false;
        return true;
    }

    std::shared_ptr<WorkspaceTurn> WorkspaceTurns::get(
        std::uint64_t monitor, IWorkspaceTurnPort &port) {
        if (auto existing = pin(monitor)) {
            return existing;
        }
        return m_turns.emplace(monitor, std::make_shared<Turn>(port)).first->second;
    }

    WorkspaceTurn *WorkspaceTurns::find(std::uint64_t monitor) {
        const auto found = m_turns.find(monitor);
        return found == m_turns.end() ? nullptr : found->second.get();
    }

    std::shared_ptr<WorkspaceTurn> WorkspaceTurns::pin(std::uint64_t monitor) const {
        const auto found = m_turns.find(monitor);
        return found == m_turns.end() ? nullptr : found->second;
    }

    void WorkspaceTurns::remove(std::uint64_t monitor) {
        const auto found = m_turns.find(monitor);
        if (found == m_turns.end()) {
            return;
        }
        const auto turn = std::move(found->second);
        m_turns.erase(found);
        turn->cancel();
    }

    void WorkspaceTurns::clear() {
        const auto turns = std::exchange(m_turns, {});
        for (const auto &item : turns) {
            item.second->cancel();
        }
    }

    void WorkspaceTurns::configure(bool enabled,
        std::uint64_t style,
        double duration,
        std::string_view curve_name,
        bool settings_changed,
        std::function_ref<std::optional<Transition::Curve>(std::string_view)> resolve) {
        const auto revision = ++m_configuration_revision;
        const bool hasDuration = std::isfinite(duration) && duration > 0.0;
        const bool valid = enabled && hasDuration;
        if (m_enabled && (!valid || style != m_style)) {
            clear();
            if (m_configuration_revision != revision) {
                return;
            }
        }
        if (settings_changed || m_enabled != valid || m_style != style || m_duration != duration ||
            m_curve_name != curve_name) {
            m_curve_dirty = true;
        }
        if (style != m_style) {
            m_curve = {};
        }
        m_enabled = valid;
        m_style = style;
        m_duration = duration;
        if (m_curve_name != curve_name) {
            m_curve_name = curve_name;
        }
        if (hasDuration && (m_curve_dirty || !m_curve)) {
            const auto name = m_curve_name;
            auto curve = resolve(name);
            if (m_configuration_revision != revision) {
                return;
            }
            if (curve && *curve) {
                m_curve = std::move(*curve);
                m_curve_dirty = false;
            }
        }
    }

    void WorkspaceTurns::reload() {
        ++m_configuration_revision;
        m_curve_dirty = true;
        for (const auto &item : m_turns) {
            item.second->invalidate_callbacks();
        }
    }

    // WorkspaceInventory core (definitions live here so the inventory is compiled
    // in exactly one translation unit, alongside the turn core).

    void WorkspaceInventory::prepare(IWorkspaceInventoryPort &port,
        const JourneyEndpoint &source,
        const JourneyEndpoint &destination) {
        const auto allowedValue = [&]() {
            const bool ownersMatch =
                owners_current([&](WorkspaceAssociation workspace, std::uint64_t owner) {
                    return port.owns(workspace, owner);
                });
            if (port.allowed() && ownersMatch) {
                return true;
            }
            // Published vectors may still be retained by a style. Revoke every
            // image, including wallpaper fallbacks and crossfade predecessors.
            if (m_previews) {
                m_previews->clear();
            }
            m_previews.reset();
            m_jobs.clear();
            m_owners.clear();
            m_next = m_blending = 0;
            return false;
        };
        if (!allowedValue()) {
            return;
        }
        const auto revisionValue = port.revision();
        if (!m_previews || m_source != source.identity || m_destination != destination.identity ||
            m_revision != revisionValue) {
            index(port, source, destination);
            if (!allowedValue()) {
                return;
            }
            m_source = source.identity;
            m_destination = destination.identity;
            m_revision = revisionValue;
        }
        const double nowValue = port.now();
        if (m_next < m_jobs.size()) {
            const auto selected = m_next++;
            const auto &job = m_jobs[selected];
            const auto facts = port.capture_facts(job.workspace);
            if (!allowedValue()) {
                return;
            }
            // Remote full-size scratch allocations have the same hard ceiling as before.
            if (facts.ready && (facts.local || facts.pixels <= 16'777'216.0)) {
                const auto imageValue = port.capture(job.workspace,
                    job.wallpaper,
                    PreviewCapturePlan{.side = m_side,
                        .remote = !facts.local,
                        .native_background = !job.wallpaper});
                if (!allowedValue()) {
                    return;
                }
                if (imageValue) {
                    auto &preview = (*m_previews)[job.index];
                    preview.previous_image = std::move(preview.image);
                    preview.image = imageValue;
                    preview.live_mix = 0.F;
                    m_jobs[selected].started = nowValue;
                }
            }
        }
        blend(nowValue);
        port.publish(m_previews);
    }

    bool WorkspaceInventory::current(std::uint64_t revision,
        std::function_ref<bool(WorkspaceAssociation, std::uint64_t)> owns) const {
        return m_previews && m_revision == revision && owners_current(owns);
    }

    bool WorkspaceInventory::owners_current(
        std::function_ref<bool(WorkspaceAssociation, std::uint64_t)> owns) const {
        return std::ranges::all_of(
            m_owners, [&](const auto &value) { return owns(value.workspace, value.owner); });
    }

    double WorkspaceInventory::priority(const JourneyEndpoint &candidate,
        const JourneyEndpoint &source,
        const JourneyEndpoint &destination) {
        if (!candidate.numbered || !source.numbered || !destination.numbered) {
            return 1e12;
        }
        const auto limits = std::minmax(*source.numbered, *destination.numbered);
        const double distance =
            std::abs(static_cast<double>(*candidate.numbered) - *source.numbered);
        return distance + (*candidate.numbered < limits.first || *candidate.numbered > limits.second
                                  ? 1e10
                                  : 0.0);
    }

    void WorkspaceInventory::index(IWorkspaceInventoryPort &port,
        const JourneyEndpoint &source,
        const JourneyEndpoint &destination) {
        // Retire the published images before any callback can interrupt their replacement.
        if (m_previews) {
            m_previews->clear();
        }
        const auto &facts = port.workspaces();
        m_previews = std::make_shared<std::vector<InventoryPreview>>();
        m_previews->reserve(facts.size());
        m_jobs.clear();
        m_owners.clear();
        m_owners.reserve(facts.size());
        m_jobs.reserve(facts.size());
        m_next = 0;
        m_blending = 0;
        // 2M texels including mip levels and one local wallpaper fallback.
        constexpr double baseTexels = (2'097'152 * .75) - (256 * 256);
        m_side = std::clamp(static_cast<int>(std::sqrt(
                                baseTexels / std::max<std::size_t>(1, port.workspace_count()))),
            1,
            384);
        std::shared_ptr<void> shared_wallpaper{};
        bool sampled_local = false;
        CompositionPlacements &placements = port.placements();
        for (const auto &fact : facts) {
            auto endpoint = fact.endpoint;
            endpoint.placement = endpoint.special
                                     ? placements.get(std::nullopt, {}, fact.name)
                                     : placements.get(endpoint.numbered, fact.name, std::nullopt);
            // Membership is independent of capture readiness; scope filters run
            // before scheduling expensive remote captures.
            if (!port.includes(endpoint, source, destination)) {
                continue;
            }
            if (endpoint.placement == source.placement ||
                endpoint.placement == destination.placement) {
                continue;
            }
            auto &preview = m_previews->emplace_back(
                InventoryPreview{.endpoint = endpoint, .image = {}, .previous_image = {}});
            if (!fact.owner_ready) {
                continue;
            }
            m_owners.push_back({.workspace = fact.workspace, .owner = endpoint.owner});
            if (!fact.wallpaper && fact.local && !sampled_local) {
                sampled_local = true;
                shared_wallpaper = port.local_wallpaper(256);
                if (!port.allowed()) {
                    return;
                }
            }
            preview.image = fact.wallpaper;
            if (!preview.image && fact.local) {
                preview.image = shared_wallpaper;
            }
            if (preview.image && !fact.has_windows && !fact.has_retiring) {
                continue;
            }
            m_jobs.push_back({.workspace = fact.workspace,
                .index = m_previews->size() - 1,
                .priority = priority(endpoint, source, destination),
                .wallpaper = fact.wallpaper});
        }
        std::ranges::sort(m_jobs, [&](const Job &left, const Job &right) {
            return left.priority != right.priority
                       ? left.priority < right.priority
                       : (*m_previews)[left.index].endpoint.placement <
                             (*m_previews)[right.index].endpoint.placement;
        });
    }

    void WorkspaceInventory::blend(double now) {
        for (auto index = m_blending; index < m_next; ++index) {
            auto &preview = (*m_previews)[m_jobs[index].index];
            const float fraction =
                std::clamp(static_cast<float>(now - m_jobs[index].started) / .08F, 0.F, 1.F);
            preview.live_mix = (fraction * fraction) * (3.F - (2.F * fraction));
            if (fraction == 1.F) {
                preview.previous_image.reset();
                if (m_blending == index) {
                    ++m_blending;
                }
            }
        }
    }
}  // namespace hyprimate::workspace
