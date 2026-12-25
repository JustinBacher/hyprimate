#include <algorithm>
#include <cmath>
#include <exception>
#include <utility>

#include "WindowAnimationCore.hpp"
#include "WindowAnimationGeometry.hpp"

namespace hyprimate::animation {
    namespace {
        void mark_close_presented(WindowAnimationCore::Record &entry, Clock::time_point now) {
            auto &dying = entry.dying();
            if (dying.centered_close) dying.centered_close_presented = true;
            if (dying.awaiting_close_presentation) {
                dying.awaiting_close_presentation = false;
                entry.last_step = now;
            }
        }
    }  // namespace

    void WindowAnimationCore::Record::begin_capture(PendingCapturePhase &&capture) {
        assert(is_mapped());
        phase.emplace<PendingCapturePhase>(std::move(capture));
    }
    void WindowAnimationCore::Record::bind_owned(DyingOwnedPhase &&owned_phase) {
        assert(is_pending());
        phase.emplace<DyingOwnedPhase>(std::move(owned_phase));
    }
    void WindowAnimationCore::Record::bind_native(DyingNativePhase &&native_phase) {
        assert(is_pending());
        phase.emplace<DyingNativePhase>(std::move(native_phase));
    }
    void WindowAnimationCore::Record::rollback_capture(PendingCapturePhase &&capture) {
        assert(is_dying());
        capture.close = std::move(dying().close);
        capture.rollback_fadeout = dying().FADEOUT;
        phase.emplace<PendingCapturePhase>(std::move(capture));
    }

    WindowAnimationCore::~WindowAnimationCore() {
        assert(m_records.size() == 0);
    }

    void WindowAnimationCore::admit(Record &&entry) {
        // Every admitted record can leave one tombstone. Reserve that capacity here,
        // not while retiring, and include records hidden by in-flight teardown.
        const auto required = m_tombstones.size() + m_entry_order.size() + 1;
        if (required > m_tombstones.capacity())
            m_tombstones.reserve(std::max(required, m_tombstones.capacity() * 2));
        const auto handle = entry.IDENTITY_HANDLE;
        const auto slot = m_records.emplace(std::move(entry));
        try {
            m_entry_order.push_back({++m_next_record, handle, slot});
        } catch (...) {
            m_records.erase(slot);
            throw;
        }
    }

    const WindowAnimationCore::Record *WindowAnimationCore::record_including_ending(
        Handle handle) const {
        const auto item = std::ranges::find(m_entry_order, handle, &OrderedRecord::handle);
        return item == m_entry_order.end() ? nullptr : m_records.get(item->slot);
    }
    const WindowAnimationCore::Record *WindowAnimationCore::record(Handle handle) const {
        const auto *entry = record_including_ending(handle);
        return entry && !entry->ending ? entry : nullptr;
    }
    WindowAnimationCore::Record *WindowAnimationCore::record(Handle handle) {
        return const_cast<Record *>(std::as_const(*this).record(handle));
    }
    const WindowAnimationCore::Record *WindowAnimationCore::mapped_record(Handle handle) const {
        const auto *entry = record(handle);
        return entry && entry->is_mapped() ? entry : nullptr;
    }
    WindowAnimationCore::Record *WindowAnimationCore::mapped_record(Handle handle) {
        return const_cast<Record *>(std::as_const(*this).mapped_record(handle));
    }
    const WindowAnimationCore::Record *WindowAnimationCore::find_pending(WindowId origin) const {
        for (const auto &item : m_entry_order) {
            const auto *entry = m_records.get(item.slot);
            if (entry->ORIGIN == origin && !entry->ending && entry->is_pending()) return entry;
        }
        return nullptr;
    }
    WindowAnimationCore::Record *WindowAnimationCore::find_pending(WindowId origin) {
        return const_cast<Record *>(std::as_const(*this).find_pending(origin));
    }
    const WindowAnimationCore::Record *WindowAnimationCore::find_dying(
        std::uint64_t fadeout) const {
        if (!fadeout) return nullptr;
        for (const auto &item : m_entry_order) {
            const auto *entry = m_records.get(item.slot);
            if (!entry->ending && entry->is_dying() && entry->fadeout() == fadeout) return entry;
        }
        return nullptr;
    }

    WindowAnimationCore::MappedSample WindowAnimationCore::sample_mapped(
        Record &entry, const FrameStamp &stamp) {
        if (!entry.is_mapped()) return MappedSample::Skip;
        if (entry.monitor != stamp.monitor && !entry.window_lifecycle) {
            entry.monitor = stamp.monitor;
            entry.stepped = false;
            entry.stall_count = 0;
            return MappedSample::Migrated;
        }
        if (entry.monitor == stamp.monitor && entry.stepped && entry.last_frame == stamp.frame)
            return MappedSample::Skip;
        return MappedSample::Ready;
    }

    bool WindowAnimationCore::has_retained_style(config::Style style) const {
        return std::ranges::any_of(m_entry_order, [&](const OrderedRecord &item) {
            const auto &entry = *m_records.get(item.slot);
            return !entry.ending && entry.IDENTITY_HANDLE.style == style && !entry.is_mapped();
        });
    }
    bool WindowAnimationCore::has_pinned_record() const {
        return std::ranges::any_of(m_entry_order, [&](const OrderedRecord &item) {
            const auto &entry = *m_records.get(item.slot);
            return !entry.ending && entry.preserve_on_reload;
        });
    }
    bool WindowAnimationCore::needs_frame(MonitorId monitor) const {
        return std::ranges::any_of(m_entry_order, [&](const OrderedRecord &item) {
            const auto &entry = *m_records.get(item.slot);
            return !entry.ending && entry.monitor == monitor && !entry.is_pending();
        });
    }
    std::vector<Handle> WindowAnimationCore::reconfigure_handles(
        const Policy &current, const Policy &requested) const {
        const bool selectionChanged = current.style != requested.style;
        const bool stopCapture =
            !requested.enabled || requested.inert || !requested.close_available;
        const bool stopCloses = stopCapture || !requested.closing;
        // Cleanup callbacks may change registry membership; select only the current handles.
        std::vector<Handle> ending;
        for (auto it = m_entry_order.rbegin(); it != m_entry_order.rend(); ++it) {
            const auto &entry = *m_records.get(it->slot);
            if (entry.ending) continue;
            if ((entry.is_mapped() &&
                    ((selectionChanged && !entry.preserve_on_reload) || !requested.enabled ||
                        requested.inert ||
                        (entry.mapped().mapped_motion &&
                            !requested.allows(*entry.mapped().mapped_motion)) ||
                        (entry.preserve_on_reload && !entry.mapped().mapped_motion &&
                            !requested.opening))) ||
                (!entry.is_mapped() && (entry.blank_open() ? stopCapture : stopCloses)))
                ending.push_back(entry.IDENTITY_HANDLE);
        }
        return ending;
    }

    void WindowAnimationCore::retire(Handle handle,
        End why,
        bool warp_in_progress,
        std::function_ref<void(const Record &, End)> cleanup) {
        auto *entry = record(handle);
        if (!entry) return;
        entry->ending = true;
        if (entry->is_mapped() && warp_in_progress) {
            // The native animation manager is shared, so defer physical retirement
            // for every mapped window, not just the one currently being warped.
            entry->mapped().warp_end = why;
            return;
        }
        const auto eraseRecord = [&] {
            if (const auto retired =
                    std::ranges::find(m_entry_order, handle, &OrderedRecord::handle);
                retired != m_entry_order.end()) {
                m_records.erase(retired->slot);
                m_entry_order.erase(retired);
            }
        };
        // A throwing cleanup (port/style callback) must not strand this record
        // in the registry: erase it on both paths, then report the failure.
        // The entry pointer is not used after cleanup; erase_record re-finds.
        try {
            cleanup(*entry, why);
        } catch (...) {
            eraseRecord();
            throw;
        }
        eraseRecord();
    }
    std::optional<WindowAnimationCore::DeferredWarpEnd>
    WindowAnimationCore::take_deferred_warp_end() {
        for (const auto &item : m_entry_order) {
            auto &entry = *m_records.get(item.slot);
            if (!entry.is_mapped() || !entry.mapped().warp_end) continue;
            const DeferredWarpEnd pending{
                entry.IDENTITY_HANDLE, *entry.mapped().warp_end, entry.ORIGIN};
            entry.ending = false;
            entry.mapped().warp_end.reset();
            return pending;
        }
        return std::nullopt;
    }
    void WindowAnimationCore::for_each_reverse(
        const CallbackLifetime::Ticket &ticket, std::function_ref<void(Record &)> visit) {
        std::size_t index = m_entry_order.size();
        while (index != 0) {
            const auto [serial, handle, slot] = m_entry_order[index - 1];
            auto &entry = *m_records.get(slot);
            if (!entry.ending) {
                visit(entry);
                if (!ticket.alive()) return;
            }
            if (index <= m_entry_order.size() && m_entry_order[index - 1].serial == serial) {
                --index;
            } else {
                index = static_cast<std::size_t>(
                    std::ranges::lower_bound(m_entry_order, serial, {}, &OrderedRecord::serial) -
                    m_entry_order.begin());
            }
        }
    }

    WindowAnimationCore::DrawLease::DrawLease(WindowAnimationCore &core,
        Handle handle,
        CallbackLifetime::Ticket ticket,
        DrawCleanup cleanup,
        DrawUse use)
        : m_core(core),
          M_HANDLE(handle),
          M_TICKET(std::move(ticket)),
          M_CLEANUP(cleanup),
          M_USE(use),
          M_PREVIOUS(core.m_draws) {
        if (use == DrawUse::Mesh &&
            (!M_TICKET.valid() || !m_core.record(handle) || m_core.mesh_busy(handle)))
            return;
        m_linked = true;
        m_core.m_draws = this;
    }
    WindowAnimationCore::DrawLease::~DrawLease() {
        if (!m_linked || !M_TICKET.alive()) return;
        assert(m_core.m_draws == this);
        // Pop before cleanup: disposal can synchronously enter another draw.
        m_core.m_draws = M_PREVIOUS;
        if (m_deferred) M_CLEANUP.release(M_CLEANUP.context, M_HANDLE, *m_deferred, M_TICKET);
    }
    WindowAnimationCore::DrawLease WindowAnimationCore::borrow_draw(
        Handle handle, CallbackLifetime::Ticket ticket, DrawCleanup cleanup, DrawUse use) {
        return {*this, handle, std::move(ticket), cleanup, use};
    }
    bool WindowAnimationCore::mesh_busy(Handle handle) const {
        for (const auto *lease = m_draws; lease; lease = lease->M_PREVIOUS) {
            if (lease->M_USE == DrawUse::Mesh && lease->M_HANDLE == handle) return true;
        }
        return false;
    }
    bool WindowAnimationCore::defer_draw_retirement(Handle handle, End why) {
        DrawLease *outermost = nullptr;
        for (auto *lease = m_draws; lease; lease = lease->M_PREVIOUS) {
            if (lease->M_HANDLE == handle) outermost = lease;
        }
        if (!outermost) return false;
        outermost->m_deferred = why;
        return true;
    }

    std::size_t WindowAnimationCore::dying_count() const {
        // A retiring entry still reserves its close capacity until teardown ends.
        return static_cast<std::size_t>(std::ranges::count_if(m_entry_order,
            [&](const OrderedRecord &item) { return m_records.get(item.slot)->is_dying(); }));
    }
    bool WindowAnimationCore::reserves_fadeout(std::uint64_t fadeout) const {
        if (!fadeout) return false;
        return std::ranges::any_of(m_entry_order,
                   [&](const OrderedRecord &item) {
                       return m_records.get(item.slot)->fadeout() == fadeout;
                   }) ||
               std::ranges::find(m_tombstones, fadeout, &FadeoutTombstone::fadeout) !=
                   m_tombstones.end();
    }
    void WindowAnimationCore::add_tombstone(std::uint64_t fadeout, bool blank_open) {
        // admit() reserves tombstones + records + 1 before a record can retire,
        // so this push_back never allocates during retirement/teardown.
        assert(m_tombstones.size() < m_tombstones.capacity());
        m_tombstones.push_back({fadeout, blank_open});
    }
    void WindowAnimationCore::forget_tombstones(std::uint64_t fadeout) {
        std::erase_if(
            m_tombstones, [fadeout](const auto &item) { return item.fadeout == fadeout; });
    }
    void WindowAnimationCore::clear_tombstones(
        bool preserve_blank, std::function_ref<bool(std::uint64_t)> unsuppress) {
        if (!preserve_blank) {
            while (!m_tombstones.empty()) {
                const auto fadeout = m_tombstones.front().fadeout;
                m_tombstones.erase(m_tombstones.begin());
                if (!unsuppress(fadeout)) return;
            }
            return;
        }
        std::size_t index = m_tombstones.size();
        while (index > 0) {
            const auto tombstone = m_tombstones[--index];
            // A policy change must not reveal pixels never presented after a transparent Open.
            if (tombstone.blank_open) continue;
            m_tombstones.erase(m_tombstones.begin() + index);
            if (!unsuppress(tombstone.fadeout)) return;
            index = std::min(index, m_tombstones.size());
        }
    }
    bool WindowAnimationCore::suppresses(std::uint64_t fadeout) const {
        if (!fadeout) return false;
        if (std::ranges::find(m_tombstones, fadeout, &FadeoutTombstone::fadeout) !=
            m_tombstones.end())
            return true;
        return std::ranges::any_of(m_entry_order, [&](const OrderedRecord &item) {
            const auto &entry = *m_records.get(item.slot);
            return !entry.ending && entry.is_owned() && entry.fadeout() == fadeout &&
                   !entry.owned().defer_native_suppression &&
                   (!entry.dying().centered_close || entry.dying().centered_close_presented);
        });
    }
    std::optional<PendingPublicClose> WindowAnimationCore::pending_public_close(
        Handle handle) const {
        const auto *entry = record(handle);
        if (!entry || !entry->is_pending() || !entry->closing().public_close_only ||
            !entry->pending().owns())
            return std::nullopt;
        return PendingPublicClose{entry->closing().place,
            entry->source_device,
            entry->captured_scale,
            entry->window_lifecycle,
            entry->closing().recenter_close,
            entry->pending().drawn_worker_close};
    }
    bool WindowAnimationCore::close_blur_allowed(const Record &entry, const FadeoutFacts &fadeout) {
        if (entry.is_dying() && entry.dying().centered_close &&
            (fadeout.blurred || fadeout.pre_blur))
            return false;
        if (entry.closing().requires_posed_close_blur &&
            (!fadeout.alive || !fadeout.pre_blur || !fadeout.pre_blur_info ||
                fadeout.pre_blur_info->alpha <= 0))
            return false;
        return (!fadeout.blurred || entry.closing().allows_close_blur) &&
               (!fadeout.pre_blur ||
                   (entry.closing().allows_close_pre_blur &&
                       ((!entry.closing().public_close_only || !entry.window_lifecycle) ||
                           (fadeout.pre_blur_info &&
                               (!entry.is_dying() || entry.closing().native_close_blur ||
                                   entry.dying().close_blur_source) &&
                               detail::raster_safe(fadeout.pre_blur_info->box, 1) &&
                               fadeout.pre_blur_info->round.valid() &&
                               std::isfinite(fadeout.pre_blur_info->rounding_power) &&
                               fadeout.pre_blur_info->rounding_power >= 1 &&
                               std::isfinite(fadeout.pre_blur_info->alpha) &&
                               fadeout.pre_blur_info->alpha >= 0))));
    }
    std::optional<ClosePreBlur> WindowAnimationCore::close_pose_blur(
        const Record &entry, const FadeoutFacts &fadeout) {
        if (!fadeout.pre_blur || !fadeout.pre_blur_info) return std::nullopt;
        auto blur = entry.closing().native_close_blur ? fadeout.pre_blur_info
                                                      : entry.dying().close_blur_source;
        if (blur && !entry.closing().native_close_blur) blur->xray = fadeout.pre_blur_info->xray;
        return blur;
    }
    std::optional<Box> WindowAnimationCore::lifecycle_close_canvas(
        const Record &entry, const DyingView &view) {
        if (!view.staged && !view.bridge) return std::nullopt;
        const auto &pose_bounds =
            view.bridge ? view.bridge->bounds_device : view.staged->bounds_device;
        const auto visible = detail::clip_output_bounds(pose_bounds, view.image_size);
        const bool visiblePixels = is_usable(visible) &&
                                   std::round(visible.x + visible.w) > std::round(visible.x) &&
                                   std::round(visible.y + visible.h) > std::round(visible.y);
        // Only a pose following a physical commit may vanish from the capture entirely.
        if (!visiblePixels && !entry.dying().committed_close) return std::nullopt;
        const auto &bounds = view.bounds_device;
        const Box canvas{bounds.x - 1, bounds.y - 1, bounds.w + 2, bounds.h + 2};
        const auto footprint =
            detail::dying_footprint(canvas, entry.closing().place.screen, entry.captured_scale);
        if (!detail::raster_safe(bounds, 1) || !detail::raster_safe(view.render_box, 1) ||
            !detail::raster_safe(canvas, 1) ||
            !detail::raster_safe(footprint, entry.captured_scale))
            return std::nullopt;
        return canvas;
    }
    DyingView WindowAnimationCore::dying_view(const Record &entry) {
        const auto &dying = entry.dying();
        const auto &facts = dying.fadeout_info;
        const bool fixed =
            entry.window_lifecycle ? !dying.close.recenter_close : entry.fixed_close_placement;
        Box render = facts.native_box;
        if (entry.is_owned()) {
            render = entry.source_device;
            if (dying.centered_close) {
                render.x = (facts.image_size.x - render.w) / 2;
                render.y = (facts.image_size.y - render.h) / 2;
            } else if (!fixed) {
                render.x = facts.native_box.x + ((facts.native_box.w - render.w) / 2);
                render.y = facts.native_box.y + ((facts.native_box.h - render.h) / 2);
            }
        }
        const auto &bounds = entry.current.bounds;
        const Box stagedBounds{render.x + (bounds.x * facts.scale),
            render.y + (bounds.y * facts.scale),
            bounds.w * facts.scale,
            bounds.h * facts.scale};
        Box planned = stagedBounds;
        if (entry.window_lifecycle && dying.committed_close &&
            is_usable(dying.committed_close->bounds_device) && is_usable(planned)) {
            const auto &committed = dying.committed_close->bounds_device;
            const double left = std::min(planned.x, committed.x);
            const double top = std::min(planned.y, committed.y);
            const double right = std::max(planned.x + planned.w, committed.x + committed.w);
            const double bottom = std::max(planned.y + planned.h, committed.y + committed.h);
            planned = {left, top, right - left, bottom - top};
        }
        return {entry.IDENTITY_HANDLE,
            entry.monitor,
            entry.workspace,
            dying.FADEOUT,
            entry.is_owned() ? CloseStart::Owned : CloseStart::Native,
            entry.source_device,
            render,
            planned,
            facts.image_size,
            facts.scale,
            facts.window_rounding,
            facts.window_rounding_power,
            entry.is_owned() ? entry.owned().captured_alpha : facts.alpha,
            facts.workspace_bound,
            entry.no_screen_share,
            dying.close.public_close_only,
            entry.window_lifecycle && entry.current.running && !entry.current.owner_pending
                ? std::optional{ClosePoseReceipt{
                      dying.close_revision, render, stagedBounds, close_pose_blur(entry, facts)}}
                : std::nullopt,
            dying.committed_close,
            dying.close_interior_only,
            entry.current.owner_pending,
            dying.close.native_close_blur,
            entry.window_lifecycle && entry.is_owned() && entry.current.running &&
                    entry.current.owner_pending && entry.current.close_bridge_serial &&
                    entry.last_frame && is_usable(bounds) && !facts.blurred && !facts.pre_blur
                ? std::optional{CloseBridgeReceipt{
                      entry.current.close_bridge_serial, entry.last_frame, render, stagedBounds}}
                : std::nullopt,
            dying.centered_close,
            dying.centered_close_presented};
    }
    void WindowAnimationCore::for_each_dying_view(
        const CallbackLifetime::Ticket &ticket, std::function_ref<void(DyingView)> visit) const {
        const auto lastSerial = m_next_record;
        std::size_t index = 0;
        while (index < m_entry_order.size()) {
            const auto serial = m_entry_order[index].serial;
            if (serial > lastSerial) break;
            const auto &entry = *m_records.get(m_entry_order[index].slot);
            if (!entry.ending && entry.is_dying()) {
                visit(dying_view(entry));
                if (!ticket.alive()) return;
            }
            if (index < m_entry_order.size() && m_entry_order[index].serial == serial) {
                ++index;
            } else {
                index = static_cast<std::size_t>(
                    std::ranges::upper_bound(m_entry_order, serial, {}, &OrderedRecord::serial) -
                    m_entry_order.begin());
            }
        }
    }
    std::optional<DyingView> WindowAnimationCore::dying_view_for(std::uint64_t fadeout) const {
        const auto *entry = find_dying(fadeout);
        return entry ? std::optional{dying_view(*entry)} : std::nullopt;
    }

    void WindowAnimationCore::confirm_public_close_presented(Handle handle,
        Clock::time_point now,
        bool submitted,
        std::function_ref<void(Handle)> interrupt) {
        auto *entry = record(handle);
        if (!entry || !entry->is_owned() || entry->window_lifecycle ||
            !entry->dying().awaiting_close_presentation || now < entry->last_step)
            return;
        if (!submitted) {
            interrupt(handle);
            return;
        }
        mark_close_presented(*entry, now);
    }
    WindowAnimationCore::Record *WindowAnimationCore::suppress_for_receipt(
        Record &entry, SuppressNative suppress_native) {
        if (!entry.owned().defer_native_suppression) return &entry;
        const auto handle = entry.IDENTITY_HANDLE;
        const auto fadeout = entry.fadeout();
        suppress_native(fadeout, true);
        auto *current = record(handle);
        if (!current || !current->is_owned() || current->fadeout() != fadeout) return nullptr;
        current->owned().defer_native_suppression = false;
        return current;
    }
    bool WindowAnimationCore::confirm_close_bridge_presented(
        Handle handle, std::uint64_t fadeout, FrameId frame, SuppressNative suppress_native) {
        auto *entry = record(handle);
        if (!entry || !entry->is_owned() || entry->fadeout() != fadeout ||
            entry->owned().close_bridge_presented_frame == frame)
            return false;
        auto *current = suppress_for_receipt(*entry, suppress_native);
        if (!current) return false;
        current->owned().close_bridge_presented_frame = frame;
        return true;
    }
    bool WindowAnimationCore::confirm_lifecycle_close_presented(Handle handle,
        std::uint64_t fadeout,
        std::uint64_t revision,
        Clock::time_point now,
        const ClosePresentationHooks &hooks) {
        auto *entry = record(handle);
        if (!entry || !entry->window_lifecycle || !entry->is_owned() ||
            entry->fadeout() != fadeout || !revision || revision != entry->dying().close_revision ||
            now < entry->last_step || hooks.revoked(*entry))
            return false;
        auto view = dying_view(*entry);
        if (!view.staged || view.staged->revision != revision) return false;
        entry = suppress_for_receipt(*entry, hooks.suppress_native);
        if (!entry) return false;
        if (!entry->dying().committed_close) hooks.release_bridge(handle);
        entry->dying().committed_close = std::move(view.staged);
        mark_close_presented(*entry, now);
        return true;
    }

    bool WindowAnimationCore::screen_frame_seen(MonitorId monitor, FrameId frame) {
        const auto item = std::ranges::find(m_screen_frames, monitor, &ScreenFrame::monitor);
        if (item != m_screen_frames.end()) {
            if (item->frame == frame) return true;
            item->frame = frame;
            return false;
        }
        m_screen_frames.push_back({monitor, frame});
        return false;
    }
    std::size_t WindowAnimationCore::screen_frame_count() const {
        return m_screen_frames.size();
    }
    MonitorId WindowAnimationCore::screen_monitor_at(std::size_t index) const {
        return m_screen_frames[index].monitor;
    }
    bool WindowAnimationCore::screen_active(std::function_ref<bool(MonitorId)> needs_frame) const {
        return std::ranges::any_of(
            m_screen_frames, [&](const ScreenFrame &item) { return needs_frame(item.monitor); });
    }
    void WindowAnimationCore::clear_screen_frame(MonitorId monitor) {
        std::erase_if(m_screen_frames,
            [monitor](const ScreenFrame &item) { return item.monitor == monitor; });
    }
    void WindowAnimationCore::clear_screen_frames() {
        m_screen_frames.clear();
    }
    void WindowAnimationCore::frame(
        CallbackLifetime::Ticket ticket, const FramePort &port, const FrameBackend &backend) {
        // A render callback reached from a native geometry update must not
        // drive another window while the native animation manager is in use.
        if (port.warp_active()) return;
        backend.tick_screens();
        if (!ticket.valid()) return;
        backend.step_mapped(ticket);
        if (!ticket.valid()) return;
        for_each_reverse(ticket, backend.step_dying);
        while (ticket.valid()) {
            const auto expired = port.take_expired();
            if (!expired) break;
            port.forget(*expired);
        }
    }

    void WindowAnimationCore::reset(bool preserve_pinned,
        CallbackLifetime &lifetime,
        const ResetPort &port,
        const ResetBackend &backend) {
        const bool hasPinned = preserve_pinned && has_pinned_record();
        if (!hasPinned) {
            lifetime.invalidate();
        }
        const auto ticket = lifetime.ticket();
        // Attempt every monitor/record/clear step below even if an earlier
        // port/style step throws; the first failure is rethrown at the end.
        // (A dead ticket means this owner is being destroyed mid-callback:
        // touching members after that would be unsafe, so those checks stay.)
        std::exception_ptr first_failure;
        const auto attempt = [&](auto &&operation) {
            try {
                operation();
            } catch (...) {
                if (!first_failure) first_failure = std::current_exception();
            }
        };
        for (std::size_t index = 0; index < screen_frame_count(); ++index) {
            if (index >= screen_frame_count()) break;
            const auto monitor = screen_monitor_at(index);
            if (!backend.needs_frame(monitor)) continue;
            attempt([&] {
                if (const auto facts = port.monitor_facts(monitor)) {
                    if (!ticket.alive()) return;
                    port.damage(facts->screen);
                }
                if (!ticket.alive()) return;
                port.schedule(monitor);
            });
            if (!ticket.alive()) return;
        }
        // Lifecycle diagnostics stay with the facade retire hook.
        for_each_reverse(ticket, [&](Record &entry) {
            if (!preserve_pinned || !entry.preserve_on_reload) {
                attempt([&] { backend.retire(entry); });
            }
        });
        if (!ticket.alive()) return;
        // Completed owned closes still hide the native fade. A config reload
        // cannot resurrect one; only native completion or an explicit stop can.
        if (!preserve_pinned) {
            attempt([&] {
                clear_tombstones(false, [&](std::uint64_t fadeout) {
                    port.suppress_native(fadeout, false);
                    return ticket.alive();
                });
            });
            if (!ticket.alive()) return;
        }
        for (const auto clearScreen : backend.clear_screens) {
            attempt([&] { clearScreen(); });
        }
        clear_screen_frames();
        if (first_failure) std::rethrow_exception(first_failure);
    }

    const Policy &WindowAnimationCore::policy() const noexcept {
        return m_policy;
    }

    std::uint64_t WindowAnimationCore::configure_revision() const noexcept {
        return m_configure_revision;
    }

    void WindowAnimationCore::configure(
        Policy policy, const ConfigurePort &port, const ConfigureBackend &backend) {
        const auto revision = ++m_configure_revision;

        // Snapshot each screen's active monitors before port callbacks can mutate the frame list.
        const bool stopScreens = !policy.enabled || policy.inert ||
                                 !(policy.opening || policy.movement || policy.closing);
        const bool stopCapture = !policy.enabled || policy.inert || !policy.close_available;
        const bool stopCloses = stopCapture || !policy.closing;

        std::vector<std::pair<std::size_t, MonitorId>> screen_receipts;
        if (stopScreens) {
            for (std::size_t screen_index = 0; screen_index < backend.screens.size();
                ++screen_index) {
                const auto &screen = backend.screens[screen_index];
                for (std::size_t index = 0; index < screen_frame_count(); ++index) {
                    const auto monitor = screen_monitor_at(index);
                    if (screen.needs_frame(monitor)) {
                        screen_receipts.emplace_back(screen_index, monitor);
                    }
                }
            }
        }

        const auto ending = reconfigure_handles(m_policy, policy);
        m_policy = policy;

        for (const auto endingHandle : ending) {
            backend.retire(endingHandle);
        }
        if (m_configure_revision != revision) return;

        if (stopCloses) {
            clear_tombstones(true, [&](std::uint64_t fadeout) {
                port.suppress_native(fadeout, false);
                return m_configure_revision == revision;
            });
            if (m_configure_revision != revision) return;
        }

        // Screens are provided in style order.
        for (std::size_t screen_index = 0; screen_index < backend.screens.size(); ++screen_index) {
            const auto &screen = backend.screens[screen_index];
            if (m_configure_revision != revision) return;

            const bool retained = has_retained_style(screen.kind);
            const bool screenActive = screen_active(screen.needs_frame);

            ScreenFacts facts{};
            facts.enabled = policy.enabled && !policy.inert &&
                            (policy.opening || policy.movement || policy.closing) &&
                            (policy.style == screen.kind || retained || screenActive);

            if (!facts.enabled) {
                for (const auto &[idx, monitorValue] : screen_receipts) {
                    if (idx != screen_index) continue;
                    const auto factsOpt = port.monitor_facts(monitorValue);
                    if (m_configure_revision != revision) return;
                    if (factsOpt) {
                        port.damage(factsOpt->screen);
                        if (m_configure_revision != revision) return;
                    }
                    port.schedule(monitorValue);
                    if (m_configure_revision != revision) return;
                }
            }

            screen.tick(facts);

            if (!facts.enabled) {
                // Reconcile every cleared output even if scanout reconfigures.
                for (const auto &[idx, monitorValue] : screen_receipts) {
                    if (idx != screen_index) continue;
                    port.recheck_scanout(monitorValue);
                }
            }
        }
    }

}  // namespace hyprimate::animation
