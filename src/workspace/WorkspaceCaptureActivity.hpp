#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace hyprimate::workspace {

    // Depth-only capture authority. Previews hold a Scope from this tracker
    // instead of a raw counter: busy() without an entry is exactly the old
    // bare-counter behaviour, but no caller can mutate the counter itself.
    // Scopes are purely counted: construction increments and destruction
    // decrements, always, with no epoch or reset. Invalidation of borrowed
    // capture state therefore never releases physical depth early; busy()
    // stays true while any scope is on the stack and clears only at unwind.
    class CaptureDepthTracker {
      public:
        class Scope {
          public:
            explicit Scope(CaptureDepthTracker &tracker) : m_tracker(&tracker) {
                ++m_tracker->m_depth;
            }
            ~Scope() {
                if (m_tracker) {
                    --m_tracker->m_depth;
                }
            }
            Scope(const Scope &) = delete;
            Scope &operator=(const Scope &) = delete;
            Scope(Scope &&other) noexcept : m_tracker(std::exchange(other.m_tracker, nullptr)) {
            }
            Scope &operator=(Scope &&other) noexcept {
                if (this != &other) {
                    if (m_tracker) {
                        --m_tracker->m_depth;
                    }
                    m_tracker = std::exchange(other.m_tracker, nullptr);
                }
                return *this;
            }

          private:
            CaptureDepthTracker *m_tracker;
        };

        [[nodiscard]] Scope scope() {
            return Scope{*this};
        }
        [[nodiscard]] bool busy() const {
            return m_depth != 0;
        }
        [[nodiscard]] int depth() const {
            return static_cast<int>(m_depth);
        }

      private:
        std::size_t m_depth = 0;
    };

    // Owner of workspace capture activity on the compositor thread (serialized
    // like WorkspaceHookLifetime). Owns the active entry borrow, its wallpaper,
    // the transient capturing frame pointer, the counted capture depth and the
    // counted view lease.
    //
    // Lifetime rules:
    // - Entry and frame borrows are non-owning and valid only while an Enter
    //   publishing them is on the stack. Callers keep them alive and re-check
    //   their existing lifetime guards before use.
    // - Queued wallpaper passes borrow per-entry flags and must drain
    //   synchronously before Enter exits (scene capturer endRender inside
    //   capture(); finish_shutdown removes queued passes before clear()).
    //   Enter never restores outcome flags; they stay readable afterwards.
    // - invalidate() bumps the borrowed-active epoch and drops the entry,
    //   wallpaper and frame borrows ONLY. Physical depth and lease counts are
    //   untouched: busy()/leased() remain held until the live scopes unwind,
    //   so a reentrant clear() cannot admit new physical work while the old
    //   pass is still running. Stale Enter destructors and mutators observe
    //   the epoch mismatch and touch nothing; stale DepthScopes and Leases
    //   still decrement their counts exactly once at unwind.
    // - Reentrant mutations go through the gated authority methods (or the
    //   Enter holder): no-ops unless an Enter is actively publishing an entry.

    template <class Entry, class Wallpaper, class Frame>
    class CaptureActivity {
      public:
        using DepthScope = CaptureDepthTracker::Scope;

        class Enter {
          public:
            Enter(CaptureActivity &owner,
                Entry &entry,
                Wallpaper wallpaper,
                Frame *frame = nullptr,
                bool publish_entry = true)
                : m_owner(&owner),
                  m_depth(owner.m_tracker.scope()),
                  m_previous_entry(owner.m_entry),
                  m_previous_wallpaper(std::move(owner.m_wallpaper)),
                  m_previous_frame(owner.m_frame),
                  m_entry(&entry),
                  m_epoch(owner.m_epoch) {
                owner.m_entry = publish_entry ? &entry : nullptr;
                owner.m_wallpaper = std::move(wallpaper);
                owner.m_frame = frame;
                entry.capture_failed = false;
                entry.wallpaper_captured = false;
                entry.floating_used = 0;
            }
            ~Enter() {
                if (!m_owner || m_epoch != m_owner->m_epoch) {
                    return;
                }
                m_owner->m_entry = m_previous_entry;
                m_owner->m_wallpaper = std::move(m_previous_wallpaper);
                m_owner->m_frame = m_previous_frame;
            }
            Enter(const Enter &) = delete;
            Enter &operator=(const Enter &) = delete;
            Enter(Enter &&) = delete;
            Enter &operator=(Enter &&) = delete;

            void fail() {
                if (!m_owner || m_epoch != m_owner->m_epoch) {
                    return;
                }
                m_entry->capture_failed = true;
            }
            void mark_wallpaper_captured() {
                if (!m_owner || m_epoch != m_owner->m_epoch) {
                    return;
                }
                m_entry->wallpaper_captured = true;
            }
            [[nodiscard]] decltype(Entry::floating_used) *floating_used() {
                if (!m_owner || m_epoch != m_owner->m_epoch) {
                    return nullptr;
                }
                return &m_entry->floating_used;
            }

          private:
            CaptureActivity *m_owner;
            DepthScope m_depth;
            Entry *m_previous_entry;
            Wallpaper m_previous_wallpaper;
            Frame *m_previous_frame;
            Entry *m_entry;
            std::uint64_t m_epoch;
        };

        class Lease {
          public:
            explicit Lease(CaptureActivity &owner) : m_owner(&owner) {
                ++m_owner->m_lease_count;
            }
            ~Lease() {
                --m_owner->m_lease_count;
            }
            Lease(const Lease &) = delete;
            Lease &operator=(const Lease &) = delete;
            Lease(Lease &&) = delete;
            Lease &operator=(Lease &&) = delete;

          private:
            CaptureActivity *m_owner;
        };

        [[nodiscard]] DepthScope preview_depth() {
            return m_tracker.scope();
        }
        [[nodiscard]] Enter enter(
            Entry &entry, Wallpaper wallpaper, Frame *frame = nullptr, bool publish_entry = true) {
            return Enter{*this, entry, std::move(wallpaper), frame, publish_entry};
        }
        [[nodiscard]] Lease lease() {
            return Lease{*this};
        }

        [[nodiscard]] bool busy() const {
            return m_tracker.busy();
        }
        [[nodiscard]] int depth() const {
            return m_tracker.depth();
        }
        [[nodiscard]] bool leased() const {
            return m_lease_count != 0;
        }
        [[nodiscard]] Entry *entry() const {
            return m_entry;
        }
        [[nodiscard]] const Wallpaper &wallpaper() const {
            return m_wallpaper;
        }
        [[nodiscard]] bool active_entry() const {
            return busy() && m_entry != nullptr;
        }
        [[nodiscard]] Frame *active_frame() {
            return active_entry() ? m_frame : nullptr;
        }
        [[nodiscard]] const Frame *active_frame() const {
            return active_entry() ? m_frame : nullptr;
        }

        bool fail_active(bool clear_wallpaper_captured = false) {
            if (!active_entry()) {
                return false;
            }
            if (clear_wallpaper_captured) {
                m_entry->wallpaper_captured = false;
            }
            m_entry->capture_failed = true;
            return true;
        }
        bool mark_wallpaper_captured_active() {
            if (!active_entry()) {
                return false;
            }
            m_entry->wallpaper_captured = true;
            return true;
        }
        [[nodiscard]] std::optional<std::size_t> take_floating_slot() {
            if (!active_entry()) {
                return std::nullopt;
            }
            return m_entry->floating_used++;
        }

        void invalidate() {
            ++m_epoch;
            m_entry = nullptr;
            m_wallpaper = Wallpaper{};
            m_frame = nullptr;
        }

      private:
        CaptureDepthTracker m_tracker;
        Entry *m_entry = nullptr;
        Wallpaper m_wallpaper{};
        Frame *m_frame = nullptr;
        std::size_t m_lease_count = 0;
        std::uint64_t m_epoch = 0;
    };
}  // namespace hyprimate::workspace
