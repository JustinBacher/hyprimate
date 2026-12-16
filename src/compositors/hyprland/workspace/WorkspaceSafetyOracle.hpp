#pragma once

#include <hyprland/src/desktop/DesktopTypes.hpp>

#include "workspace/WorkspaceCapturePlan.hpp"

namespace hyprimate::workspace {

    // Fail-closed safety gates for capturing and replaying a workspace scene:
    // session lock, exclusive input, a composing input method, non-window
    // focus, protected (no-screenshare) content, invalid fadeouts, and a
    // retiring native HUD shell. The oracle is stateless and independent of
    // any mutable turn state; the single live input it cannot read itself --
    // whether the input method watcher currently sees composing UI -- is
    // supplied by the owner (see CWorkspaceAnimation::Impl) at query time.
    class WorkspaceSafetyOracle {
      public:
        struct NativeHudFacts {
            bool retiring_shell = false;
        };

        [[nodiscard]] CaptureSafetyFacts scene_facts(bool ime_composing) const;

        [[nodiscard]] bool scene_safe(bool ime_composing) const;

        [[nodiscard]] NativeHudFacts native_hud_facts(const PHLMONITOR &monitor) const;

        [[nodiscard]] bool hud_safe(const PHLMONITOR &monitor) const;

        // Combined capture/replay gate: the scene must be safe, and the native
        // HUD must be safe whenever this capture replays it.
        [[nodiscard]] bool capture_safe(
            const PHLMONITOR &monitor, bool ime_composing, bool native_hud_replayed) const;

        [[nodiscard]] bool background_fadeout(const PHLMONITOR &monitor) const;
    };

}  // namespace hyprimate::workspace