#include <algorithm>

#include <hyprland/src/managers/input/InputManager.hpp>

#include "compositors/hyprland/workspace/WorkspaceInputMethodWatcher.hpp"
#include "workspace/WorkspaceCapturePlan.hpp"

namespace hyprimate::workspace {

    bool WorkspaceInputMethodWatcher::composing() {
        watch_relay_ime();
        const auto IME = relay_ime();
        return hyprimate::workspace::input_method_composing(
            {.preedit_active = IME != nullptr && !IME->m_current.preeditString.string.empty(),
                .popup_mapped = popup_mapped()});
    }

    void WorkspaceInputMethodWatcher::install() {
        if (m_installed) {
            return;
        }
        m_installed = PROTO::ime != nullptr;
        if (PROTO::ime != nullptr) {
            m_new_ime = PROTO::ime->m_events.newIME.listen(
                [this](const SP<CInputMethodV2> &ime) { watch_ime(ime); });
        }
        watch_relay_ime();
    }

    void WorkspaceInputMethodWatcher::clear() {
        m_new_ime.reset();
        m_watched_imes.clear();
        m_popups.clear();
        m_installed = false;
    }

    SP<CInputMethodV2> WorkspaceInputMethodWatcher::relay_ime() {
        return g_pInputManager != nullptr ? g_pInputManager->m_relay.m_inputMethod.lock() : nullptr;
    }

    // An IME that connected before the plugin was installed never fires newIME; the
    // relay still holds the active one. This tracks popups created from now on:
    // CInputMethodV2::m_popups is private and no public surface registry exists, so
    // a popup already mapped when the watch attaches stays invisible for its whole
    // lifetime. Only hot reload/reinstall reaches that state — at normal startup the
    // plugin loads before any client connects, so newIME always fires first.
    void WorkspaceInputMethodWatcher::watch_relay_ime() {
        prune_watched_imes();
        const auto IME = relay_ime();
        if (IME != nullptr) {
            watch_ime(IME);
        }
    }

    void WorkspaceInputMethodWatcher::prune_watched_imes() {
        std::erase_if(
            m_watched_imes, [](const WatchedIme &watched) { return watched.ime.expired(); });
    }

    void WorkspaceInputMethodWatcher::watch_ime(const SP<CInputMethodV2> &ime) {
        prune_watched_imes();
        if (std::ranges::any_of(
                m_watched_imes, [&](const WatchedIme &watched) { return watched.ime == ime; })) {
            return;
        }
        m_watched_imes.push_back({
            .ime = ime,
            .new_popup = ime->m_events.newPopup.listen(
                [this](const SP<CInputMethodPopupV2> &popup) { m_popups.push_back(popup); }),
        });
    }

    bool WorkspaceInputMethodWatcher::popup_mapped() {
        std::erase_if(
            m_popups, [](const WP<CInputMethodPopupV2> &popup) { return popup.expired(); });
        return std::ranges::any_of(m_popups, [](const WP<CInputMethodPopupV2> &popup) {
            const auto LOCKED = popup.lock();
            return LOCKED != nullptr && LOCKED->m_mapped;
        });
    }

}  // namespace hyprimate::workspace
