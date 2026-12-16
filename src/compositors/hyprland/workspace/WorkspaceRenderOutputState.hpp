#pragma once

#include <vector>

#include <hyprland/src/desktop/DesktopTypes.hpp>

namespace Aquamarine {
    class IOutput;
}

namespace hyprimate::workspace {

    // Owns the ready-output evidence and inhibited-scanout weak refs for its
    // one `Impl`. `Impl` retains turn/session policy and decides when to
    // present, inhibit, restore, remove, or clear. No other state is stored
    // here.
    class WorkspaceRenderOutputState {
      public:
        WorkspaceRenderOutputState() = default;
        WorkspaceRenderOutputState(const WorkspaceRenderOutputState &) = delete;
        WorkspaceRenderOutputState &operator=(const WorkspaceRenderOutputState &) = delete;
        WorkspaceRenderOutputState(WorkspaceRenderOutputState &&) = delete;
        WorkspaceRenderOutputState &operator=(WorkspaceRenderOutputState &&) = delete;

        [[nodiscard]] bool ready(const PHLMONITOR &monitor) const;

        [[nodiscard]] bool presented(const PHLMONITOR &monitor);

        [[nodiscard]] bool needs_native_prime(const PHLMONITOR &monitor, bool enabled) const;

        void inhibit_scanout(const PHLMONITOR &monitor);

        void restore_scanout(const PHLMONITOR &monitor = {});

        void remove_monitor(const PHLMONITOR &monitor);

        void clear_ready();

      private:
        struct ReadyOutput {
            PHLMONITORREF monitor;
            WP<Aquamarine::IOutput> output;
        };

        [[nodiscard]] bool recorded(const PHLMONITOR &monitor) const;

        [[nodiscard]] static bool configured(const PHLMONITOR &monitor);

        std::vector<ReadyOutput> m_ready;
        std::vector<PHLMONITORREF> m_scanout_inhibited;
    };

}  // namespace hyprimate::workspace