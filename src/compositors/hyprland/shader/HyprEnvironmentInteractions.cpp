#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>

#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/types/Geometric.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/managers/SessionLockManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/WindowRenderPresentation.hpp>
#include <hyprland/src/render/scene/SceneSelection.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#include "compositors/hyprland/shader/HyprEnvironmentInteractions.hpp"
#include "compositors/hyprland/window/HyprWindowPort.hpp"
#include "shared/Core.hpp"

namespace hyprimate::shader {
    namespace {
        using Clock = std::chrono::steady_clock;
        constexpr std::size_t MAX_TRACKED_OUTPUTS = 32;
        constexpr std::uint64_t MAX_EXACT_FLOAT_ID = 0x00ff'ffffULL;

        // Share common geometry; alias avoids Hyprland's namesake.
        using BodyBox = hyprimate::Box;

        constexpr double MIN_SAMPLE_SECONDS = 0.001;

        // Monotonic, finite intervals only; very short intervals clamp to 1ms
        // so heading/velocity cannot blow up on back-to-back samples.
        [[nodiscard]] std::optional<double> clamped_sample_dt(
            bool valid, Clock::time_point previous, Clock::time_point now) noexcept {
            if (!valid || now < previous) {
                return std::nullopt;
            }
            const double seconds = std::chrono::duration<double>(now - previous).count();
            if (!std::isfinite(seconds)) {
                return std::nullopt;
            }
            return std::max(seconds, MIN_SAMPLE_SECONDS);
        }

        struct Snapshot {
            BodyBox body;
            PHLWORKSPACEREF workspace;
            PHLMONITORREF owner;
        };

        struct OutputHistory {
            PHLMONITORREF monitor;
            PHLWORKSPACEREF close_workspace, close_special;
            BodyBox previous;
            Clock::time_point sampled{};
            bool used = false;
            bool previous_valid = false;
            bool open_delivered = false;
            bool close_pending = false;
            bool interaction_delivered = false;

            [[nodiscard]] bool can_deliver_close(const PHLMONITOR &target) const {
                return close_pending && close_workspace.lock() == target->m_activeWorkspace &&
                       close_special.lock() == target->m_activeSpecialWorkspace;
            }
        };

        struct Track {
            PHLWINDOWREF window;
            // Lazy and stable: grows only with outputs this track actually
            // observes, bounded by MAX_TRACKED_OUTPUTS in output_for().
            std::deque<OutputHistory> outputs{};
            BodyBox close_body;
            PHLWORKSPACEREF workspace;
            PHLMONITORREF owner;
            std::uint64_t token = 0, last_active_sample = 0;
            float opaque_id = 0;
            bool used = false;
            bool open_pending = false;
            bool closed = false;
            bool close_body_valid = false;
            bool destroyed = false;
            bool workspace_known = false;
            bool priority = false, held = false;

            [[nodiscard]] bool contributed() const {
                return std::ranges::any_of(outputs,
                    [](const OutputHistory &history) { return history.interaction_delivered; });
            }
        };

        struct OutputEpoch {
            PHLMONITORREF monitor;
            std::uint64_t epoch = 0;
            std::uint64_t privacy_epoch = 0;
            bool used = false;
        };

        bool usable_output(const PHLMONITOR &monitor) {
            if (!monitor || !monitor->m_enabled || !monitor->m_dpmsStatus || monitor->isMirror()) {
                return false;
            }
            const auto box = monitor->logicalBox();
            return std::isfinite(box.x) && std::isfinite(box.y) && std::isfinite(box.w) &&
                   std::isfinite(box.h) && box.w > 0 && box.h > 0;
        }

        bool unlocked() {
            return g_pSessionLockManager && !g_pSessionLockManager->isSessionLocked();
        }

        BodyBox sweep_box(const BodyBox &previous, const BodyBox &current) {
            const double left = std::min(previous.x, current.x);
            const double top = std::min(previous.y, current.y);
            const double right = std::max(previous.x + previous.w, current.x + current.w);
            const double bottom = std::max(previous.y + previous.h, current.y + current.h);
            return {left, top, right - left, bottom - top};
        }

        BodyBox presented_body(
            const PHLWINDOW &window, const Render::SWindowRenderPresentation &presentation) {
            const auto body = window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            return {body.x + presentation.workspaceOffset.x + presentation.floatingOffset.x,
                body.y + presentation.workspaceOffset.y + presentation.floatingOffset.y,
                body.w,
                body.h};
        }

        bool resize_mode(eMouseBindMode mode) {
            return mode == MBIND_RESIZE || mode == MBIND_RESIZE_FORCE_RATIO ||
                   mode == MBIND_RESIZE_BLOCK_RATIO;
        }

        bool pinned(const PHLWINDOW &window) {
            return static_cast<bool>(window->m_state & Desktop::View::WINDOW_STATE_PINNED);
        }

        bool visible_for_monitor(const PHLWINDOW &window,
            const PHLMONITOR &owner,
            const Render::SWindowRenderPresentation &presentation) {
            const auto workspace = window->m_workspace;
            return window->mapped() && !window->isHidden() && presentation.alphaVisible &&
                   (pinned(window) || !workspace || workspace->visible()) && owner;
        }

        bool is_no_screen_share(const PHLWINDOW &window) {
            return window && window->m_ruleApplicator &&
                   window->m_ruleApplicator->noScreenShare().valueOrDefault();
        }

        std::array<float, 4> normalized(const BodyBox &box, const BodyBox &output) {
            return {static_cast<float>((box.x - output.x) / output.w),
                static_cast<float>((box.y - output.y) / output.h),
                static_cast<float>(box.w / output.w),
                static_cast<float>(box.h / output.h)};
        }
    }  // namespace

    class HyprEnvironmentInteractions::Impl {
      public:
        explicit Impl(CHyprWindowPort &port) : m_port(port) {
            const auto &bus = ::Event::bus();
            m_open = bus->m_events.window.openLate.listen([this](const PHLWINDOW &window) {
                if (m_active && window) {
                    admit_open(window);
                }
            });
            m_close = bus->m_events.window.close.listen([this](const PHLWINDOW &window) {
                if (m_active && window) {
                    admit_close(window);
                }
            });
            m_destroy = bus->m_events.window.destroy.listen([this](const PHLWINDOWREF &window) {
                if (m_active) {
                    mark_destroyed(window);
                }
            });
            m_layout = bus->m_events.monitor.layoutChanged.listen([this] { clear(); });
            if (g_pSessionLockManager) {
                m_lock = g_pSessionLockManager->m_events.lock.listen([this] { clear(); });
            }
        }

        void clear() {
            for (auto &track : m_tracks) {
                track = {};
            }
            m_active = false;
            bump_epoch();
        }

        bool privacy_changed(const PHLMONITOR &monitor) {
            if (!m_active || !usable_output(monitor) || !unlocked()) {
                return false;
            }
            bool revoked = false;
            for (auto &track : m_tracks) {
                if (!track.used) {
                    continue;
                }
                const auto window = track.window.lock();
                if (is_no_screen_share(window)) {
                    track = {};
                    revoked = true;
                }
            }
            if (revoked) {
                bump_privacy_epoch();
            }
            auto *output = epoch_for(monitor);
            if (!output || output->privacy_epoch == m_privacy_epoch) {
                return false;
            }
            output->privacy_epoch = m_privacy_epoch;
            return true;
        }

        HyprEnvironmentInteractions::Batch collect(const PHLMONITOR &monitor) {
            HyprEnvironmentInteractions::Batch batch{};
            if (!usable_output(monitor)) {
                return batch;
            }
            if (!unlocked()) {
                if (m_active) {
                    clear();
                }
                batch.reset = true;
                return batch;
            }

            m_active = true;
            if (++m_sample_serial == 0) {
                ++m_sample_serial;
            }
            auto *output_epoch = epoch_for(monitor);
            if (!output_epoch || output_epoch->epoch != m_epoch) {
                batch.reset = true;
                if (output_epoch) {
                    output_epoch->epoch = m_epoch;
                }
            }

            const auto output_box_native = monitor->logicalBox();
            const BodyBox output_box{
                output_box_native.x, output_box_native.y, output_box_native.w, output_box_native.h};
            const auto now = Clock::now();
            const auto &windows = Desktop::windowState()->windows();

            for (const auto &window : windows) {
                if (!window) {
                    continue;
                }
                auto *track = find(window);
                const bool no_screen_share = is_no_screen_share(window);
                if (no_screen_share) {
                    if (track) {
                        bump_privacy_epoch();
                        *track = {};
                    }
                    continue;
                }

                const auto owner = window->m_monitor.lock();
                std::optional<Snapshot> snapshot;
                if (owner) {
                    const auto presentation =
                        window->presentation().renderPresentation(Render::eSceneMode::MONITOR);
                    if (visible_for_monitor(window, owner, presentation)) {
                        const auto body = presented_body(window, presentation);
                        if (hyprimate::is_usable(body)) {
                            snapshot = Snapshot{
                                body, PHLWORKSPACEREF{window->m_workspace}, PHLMONITORREF{owner}};
                        }
                    }
                }
                if (!snapshot) {
                    if (track && !track->closed) {
                        if (track->contributed()) {
                            // A still-live client can become protected while hidden or
                            // after moving to an inactive workspace. Keep only its
                            // revocable identity, never bridge the invisible trajectory.
                            invalidate(*track);
                            track->open_pending = track->held = false;
                        } else {
                            *track = {};
                        }
                    }
                    continue;
                }

                bool held = false;
                bool resize_held = false;
                bool native_move = window->positionAnimation()->isBeingAnimated();
                bool native_resize = window->sizeAnimation()->isBeingAnimated();
                if (g_layoutManager) {
                    const auto &drag = g_layoutManager->dragController();
                    const auto target = drag ? drag->target() : nullptr;
                    if (target && target->window() == window) {
                        const auto mode = drag->mode();
                        held = mode == MBIND_MOVE || resize_mode(mode);
                        resize_held = resize_mode(mode);
                    }
                }

                if (!track) {
                    track = admit(window, false, held || native_move || native_resize);
                }
                if (!track || track->closed) {
                    continue;
                }

                const auto workspace = snapshot->workspace.lock();
                const auto prior_workspace = track->workspace.lock();
                const auto owner_monitor = snapshot->owner.lock();
                const auto prior_owner = track->owner.lock();
                const bool workspace_changed =
                    track->workspace_known && prior_workspace != workspace;
                const bool held_seam_transfer =
                    workspace_changed && held && prior_workspace && workspace &&
                    prior_workspace->visible() && workspace->visible() && prior_owner &&
                    owner_monitor && prior_owner->m_enabled && owner_monitor->m_enabled &&
                    prior_owner != owner_monitor;
                if (workspace_changed && !held_seam_transfer) {
                    invalidate(*track);
                    track->open_pending = false;
                    track->held = held;
                    track->workspace = snapshot->workspace;
                    track->owner = snapshot->owner;
                    continue;
                }
                track->workspace = snapshot->workspace;
                track->owner = snapshot->owner;
                track->workspace_known = true;
                track->window = PHLWINDOWREF{window};

                auto *history = output_for(*track, monitor);
                if (!history) {
                    continue;
                }
                const BodyBox previous =
                    history->previous_valid ? history->previous : snapshot->body;
                const bool moved = previous != snapshot->body;
                const bool resized =
                    previous.w != snapshot->body.w || previous.h != snapshot->body.h;
                const bool opening = track->open_pending && !history->open_delivered;
                const bool active_motion = held || native_move || native_resize || moved;
                track->held = held;
                if (active_motion) {
                    track->priority = true;
                    track->last_active_sample = m_sample_serial;
                }
                Event event = Event::Open;
                bool emit = false;
                if (opening) {
                    event = Event::Open;
                    emit = true;
                } else if (active_motion) {
                    event = (resize_held || native_resize || resized) ? Event::Resize : Event::Move;
                    emit = true;
                }

                if (emit && batch.count < MAX_INTERACTIONS) {
                    const BodyBox travel = history->previous_valid
                                               ? sweep_box(previous, snapshot->body)
                                               : snapshot->body;
                    if (travel.overlaps(output_box)) {
                        const auto current = normalized(snapshot->body, output_box);
                        const auto old = normalized(previous, output_box);
                        auto &record = batch.records[batch.count];
                        record[0] = current;
                        record[1] = old;
                        if (const auto seconds =
                                clamped_sample_dt(history->previous_valid, history->sampled, now)) {
                            for (std::size_t i = 0; i < 4; ++i) {
                                record[2][i] = static_cast<float>((current[i] - old[i]) / *seconds);
                            }
                        }
                        record[3] = {
                            static_cast<float>(event), 1.F, track->opaque_id, held ? 1.F : 0.F};
                        batch.windows[batch.count] = track->token;
                        history->interaction_delivered = true;
                        ++batch.count;
                        if (opening) {
                            history->open_delivered = true;
                        }
                    }
                }

                history->previous = snapshot->body;
                history->sampled = now;
                history->previous_valid = true;
            }

            emit_closes(monitor, output_box, now, batch);
            if (output_epoch && output_epoch->epoch != m_epoch) {
                batch.reset = true;
                output_epoch->epoch = m_epoch;
            }
            retire_closed_tracks();
            return batch;
        }

      private:
        Track *find(const PHLWINDOW &window) {
            for (auto &track : m_tracks) {
                if (track.used && track.window.lock() == window) {
                    return &track;
                }
            }
            return nullptr;
        }

        Track *free_track(bool priority) {
            for (auto &track : m_tracks) {
                if (!track.used) {
                    return &track;
                }
            }
            if (!priority) {
                return nullptr;
            }
            Track *candidate = nullptr;
            for (auto &track : m_tracks) {
                if (track.held || track.closed || track.contributed()) {
                    // A live contributor must stay tracked until its privacy policy
                    // can no longer revoke already-persisted simulation data.
                    continue;
                }
                if (!track.priority) {
                    candidate = &track;
                    break;
                }
                if (!candidate || track.last_active_sample < candidate->last_active_sample) {
                    candidate = &track;
                }
            }
            if (candidate) {
                *candidate = {};
            }
            return candidate;
        }

        float next_opaque_id() {
            for (std::size_t attempt = 0; attempt <= MAX_INTERACTIONS; ++attempt) {
                const auto candidate = m_next_opaque_id;
                m_next_opaque_id = candidate >= MAX_EXACT_FLOAT_ID ? 1U : candidate + 1U;
                const bool in_use = std::ranges::any_of(m_tracks, [candidate](const auto &track) {
                    return track.used && track.opaque_id == static_cast<float>(candidate);
                });
                if (!in_use) {
                    return static_cast<float>(candidate);
                }
            }
            return 0;
        }

        Track *admit(const PHLWINDOW &window, bool opened, bool priority) {
            if (!window) {
                return nullptr;
            }
            auto *track = free_track(priority);
            if (!track) {
                return nullptr;
            }
            const auto token = m_port.identity(PHLWINDOWREF{window});
            const auto opaque_id = next_opaque_id();
            if (token == 0 || opaque_id == 0) {
                return nullptr;
            }
            *track = {};
            track->used = true;
            track->window = PHLWINDOWREF{window};
            track->token = token;
            track->opaque_id = opaque_id;
            track->open_pending = opened;
            track->priority = priority || opened;
            track->last_active_sample = m_sample_serial;
            return track;
        }

        void admit_open(const PHLWINDOW &window) {
            if (is_no_screen_share(window)) {
                return;
            }
            auto *track = find(window);
            if (!track) {
                track = admit(window, true, true);
            }
            if (track) {
                track->open_pending = true;
                track->closed = false;
                track->destroyed = false;
                track->priority = true;
                track->held = false;
                track->last_active_sample = m_sample_serial;
                invalidate(*track);
                for (auto &output : track->outputs) {
                    output.open_delivered = output.close_pending = false;
                }
                track->workspace = PHLWORKSPACEREF{window->m_workspace};
                track->workspace_known = true;
                track->owner = PHLMONITORREF{window->m_monitor.lock()};
            }
        }

        void admit_close(const PHLWINDOW &window) {
            auto *track = find(window);
            if (is_no_screen_share(window)) {
                if (track) {
                    bump_privacy_epoch();
                    *track = {};
                }
                return;
            }
            if (!track) {
                track = admit(window, false, true);
            }
            if (!track) {
                return;
            }
            track->open_pending = false;
            track->closed = true;
            track->destroyed = false;
            track->close_body_valid = false;
            for (auto &history : track->outputs) {
                history.close_pending = false;
            }
            track->priority = true;
            track->held = false;
            track->last_active_sample = m_sample_serial;
            track->window = PHLWINDOWREF{window};
            const auto owner = window->m_monitor.lock();
            track->owner = PHLMONITORREF{owner};
            if (window->mapped() && !window->isHidden() && owner) {
                const auto presentation =
                    window->presentation().renderPresentation(Render::eSceneMode::MONITOR);
                if (visible_for_monitor(window, owner, presentation)) {
                    track->close_body = presented_body(window, presentation);
                    track->close_body_valid = hyprimate::is_usable(track->close_body);
                    track->workspace = PHLWORKSPACEREF{window->m_workspace};
                    track->workspace_known = true;
                    if (track->close_body_valid) {
                        for (const auto &monitor : State::monitorState()->monitors()) {
                            if (!usable_output(monitor)) {
                                continue;
                            }
                            const auto native = monitor->logicalBox();
                            const BodyBox output{native.x, native.y, native.w, native.h};
                            if (!track->close_body.overlaps(output)) {
                                continue;
                            }
                            if (auto *history = output_for(*track, monitor)) {
                                history->close_workspace = monitor->m_activeWorkspace;
                                history->close_special = monitor->m_activeSpecialWorkspace;
                                history->close_pending = true;
                            }
                        }
                    }
                }
            }
        }

        void mark_destroyed(const PHLWINDOWREF &window) {
            const auto object = window.lock();
            if (!object) {
                return;
            }
            if (auto *track = find(object); track && track->closed) {
                track->destroyed = true;
                track->window.reset();
            } else if (track) {
                *track = {};
            }
        }

        OutputHistory *find_output(Track &track, const PHLMONITOR &monitor) {
            for (auto &output : track.outputs) {
                if (output.used && output.monitor.lock() == monitor) {
                    return &output;
                }
            }
            return nullptr;
        }

        OutputHistory *output_for(Track &track, const PHLMONITOR &monitor) {
            if (auto *found = find_output(track, monitor)) {
                return found;
            }
            for (auto &output : track.outputs) {
                if (!output.used || output.monitor.expired()) {
                    output = {};
                    output.used = true;
                    output.monitor = PHLMONITORREF{monitor};
                    return &output;
                }
            }
            if (track.outputs.size() >= MAX_TRACKED_OUTPUTS) {
                return nullptr;
            }
            try {
                track.outputs.emplace_back();
            } catch (...) {
                return nullptr;
            }
            // Re-acquire after growth; no reference is held across emplace_back().
            auto &output = track.outputs.back();
            output.used = true;
            output.monitor = PHLMONITORREF{monitor};
            return &output;
        }

        OutputEpoch *epoch_for(const PHLMONITOR &monitor) {
            for (auto &output : m_outputs) {
                if (output.used && output.monitor.lock() == monitor) {
                    return &output;
                }
            }
            for (auto &output : m_outputs) {
                if (!output.used || output.monitor.expired()) {
                    output = {};
                    output.used = true;
                    output.monitor = PHLMONITORREF{monitor};
                    output.privacy_epoch = m_privacy_epoch;
                    return &output;
                }
            }
            if (m_outputs.size() >= MAX_TRACKED_OUTPUTS) {
                return nullptr;
            }
            try {
                m_outputs.emplace_back();
            } catch (...) {
                return nullptr;
            }
            // Re-acquire after growth; no reference is held across emplace_back().
            auto &output = m_outputs.back();
            output.used = true;
            output.monitor = PHLMONITORREF{monitor};
            output.privacy_epoch = m_privacy_epoch;
            return &output;
        }

        void invalidate(Track &track) {
            for (auto &output : track.outputs) {
                output.previous_valid = false;
            }
        }

        void bump_epoch() {
            if (++m_epoch == 0) {
                ++m_epoch;
            }
        }

        void bump_privacy_epoch() {
            if (++m_privacy_epoch == 0) {
                ++m_privacy_epoch;
            }
            bump_epoch();
        }

        void emit_closes(const PHLMONITOR &monitor,
            const BodyBox &output_box,
            Clock::time_point now,
            HyprEnvironmentInteractions::Batch &batch) {
            for (auto &track : m_tracks) {
                if (!track.used || !track.closed || !track.close_body_valid) {
                    continue;
                }
                if (const auto window = track.window.lock(); is_no_screen_share(window)) {
                    bump_privacy_epoch();
                    track = {};
                    continue;
                }
                auto *history = find_output(track, monitor);
                if (!history || !history->can_deliver_close(monitor) ||
                    !track.close_body.overlaps(output_box)) {
                    if (history) {
                        history->close_pending = false;
                    }
                    continue;
                }
                if (batch.count == MAX_INTERACTIONS) {
                    continue;
                }
                auto &record = batch.records[batch.count];
                const auto current = normalized(track.close_body, output_box);
                const auto previous =
                    history->previous_valid ? normalized(history->previous, output_box) : current;
                record[0] = current;
                record[1] = previous;
                if (const auto seconds =
                        clamped_sample_dt(history->previous_valid, history->sampled, now)) {
                    for (std::size_t i = 0; i < 4; ++i) {
                        record[2][i] = static_cast<float>((current[i] - previous[i]) / *seconds);
                    }
                }
                record[3] = {static_cast<float>(Event::Close), 1.F, track.opaque_id, 0.F};
                batch.windows[batch.count] = track.token;
                history->interaction_delivered = true;
                ++batch.count;
                history->close_pending = false;
                history->previous = track.close_body;
                history->sampled = now;
                history->previous_valid = true;
            }
        }

        void retire_closed_tracks() {
            for (auto &track : m_tracks) {
                if (!track.used || !track.closed || !track.destroyed) {
                    continue;
                }
                // Never carry a queued close to another workspace or a new output.
                const bool pending = std::ranges::any_of(track.outputs, [](const auto &history) {
                    const auto monitor = history.monitor.lock();
                    return history.close_pending && usable_output(monitor) &&
                           history.can_deliver_close(monitor);
                });
                if (!pending) {
                    track = {};
                }
            }
        }

        CHyprWindowPort &m_port;
        std::array<Track, MAX_INTERACTIONS> m_tracks{};
        std::deque<OutputEpoch> m_outputs{};
        std::uint64_t m_epoch = 1, m_privacy_epoch = 1;
        std::uint64_t m_sample_serial = 0;
        std::uint32_t m_next_opaque_id = 1;
        bool m_active = false;
        CHyprSignalListener m_open, m_close, m_destroy, m_layout, m_lock;
    };

    HyprEnvironmentInteractions::HyprEnvironmentInteractions(CHyprWindowPort &port)
        : m_impl(std::make_unique<Impl>(port)) {
    }

    HyprEnvironmentInteractions::~HyprEnvironmentInteractions() = default;
    HyprEnvironmentInteractions::HyprEnvironmentInteractions(
        HyprEnvironmentInteractions &&) noexcept = default;
    HyprEnvironmentInteractions &HyprEnvironmentInteractions::operator=(
        HyprEnvironmentInteractions &&) noexcept = default;

    HyprEnvironmentInteractions::Batch HyprEnvironmentInteractions::collect(
        const PHLMONITOR &monitor) {
        return m_impl->collect(monitor);
    }

    bool HyprEnvironmentInteractions::privacy_changed(const PHLMONITOR &monitor) {
        return m_impl->privacy_changed(monitor);
    }

    void HyprEnvironmentInteractions::clear() {
        m_impl->clear();
    }
}  // namespace hyprimate::shader
