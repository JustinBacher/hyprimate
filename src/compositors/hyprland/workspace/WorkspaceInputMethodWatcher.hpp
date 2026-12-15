#pragma once

#include <vector>

#include <hyprland/src/helpers/signal/Signal.hpp>
#include <hyprland/src/protocols/InputMethodV2.hpp>
#include <hyprutils/memory/SharedPtr.hpp>
#include <hyprutils/memory/UniquePtr.hpp>
#include <hyprutils/memory/WeakPtr.hpp>

namespace hyprimate::workspace {

    // An input method only collides with a captured-and-replayed scene while it shows
    // on-screen UI: a live preedit or a mapped popup. A connected idle IME (e.g. a
    // passthrough engine) exposes no surfaces. Popups are tracked by weak reference and
    // their public m_mapped is read at check time, so destroyed popups self-heal.
    //
    // Owns the live signal subscriptions behind composing(): the new-IME
    // listener and one new-popup listener per watched IME, each capturing
    // `this`. The watcher must therefore never be copied or moved after
    // install() — a copy would leave the original's subscriptions firing
    // into the wrong object — so the special members are deleted and
    // clear() is the single teardown path. Extracted verbatim from
    // CWorkspaceAnimation::Impl; subscription and composition behavior is
    // unchanged.
    class WorkspaceInputMethodWatcher {
      public:
        WorkspaceInputMethodWatcher() = default;
        WorkspaceInputMethodWatcher(const WorkspaceInputMethodWatcher &) = delete;
        WorkspaceInputMethodWatcher &operator=(const WorkspaceInputMethodWatcher &) = delete;
        WorkspaceInputMethodWatcher(WorkspaceInputMethodWatcher &&) = delete;
        WorkspaceInputMethodWatcher &operator=(WorkspaceInputMethodWatcher &&) = delete;

        bool composing();
        void install();
        void clear();

      private:
        struct WatchedIme {
            WP<CInputMethodV2> ime;
            CHyprSignalListener new_popup;
        };

        static SP<CInputMethodV2> relay_ime();
        void watch_relay_ime();
        void prune_watched_imes();
        void watch_ime(const SP<CInputMethodV2> &ime);
        bool popup_mapped();

        CHyprSignalListener m_new_ime;
        std::vector<WatchedIme> m_watched_imes;
        std::vector<WP<CInputMethodPopupV2>> m_popups;
        bool m_installed = false;
    };

}  // namespace hyprimate::workspace
