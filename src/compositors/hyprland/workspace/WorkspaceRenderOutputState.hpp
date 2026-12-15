#pragma once

#include <algorithm>
#include <utility>
#include <vector>

#include <drm_fourcc.h>
#include <hyprland/src/output/Monitor.hpp>

#include "workspace/WorkspaceTurn.hpp"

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

        [[nodiscard]] bool ready(const PHLMONITOR &monitor) const {
            return configured(monitor) && recorded(monitor);
        }

        [[nodiscard]] bool presented(const PHLMONITOR &monitor) {
            if (!configured(monitor)) {
                return false;
            }
            std::erase_if(m_ready,
                [](const auto &item) { return item.monitor.expired() || item.output.expired(); });
            if (recorded(monitor)) {
                return true;
            }
            std::erase_if(m_ready,
                [&](const auto &item) { return item.monitor.lock() == monitor; });
            m_ready.push_back({monitor, monitor->m_output});
            return true;
        }

        [[nodiscard]] bool needs_native_prime(const PHLMONITOR &monitor, bool enabled) const {
            const bool output_configured = configured(monitor);
            return WorkspaceTurn::prime_native({.enabled = enabled,
                .output_configured = output_configured,
                .presented = output_configured && recorded(monitor)});
        }

        void inhibit_scanout(const PHLMONITOR &monitor) {
            if (!monitor || monitor->m_solitaryClient.expired()) {
                return;
            }
            if (std::ranges::none_of(
                    m_scanout_inhibited, [&](const auto &weak) { return weak.lock() == monitor; })) {
                m_scanout_inhibited.emplace_back(monitor);
            }
            monitor->m_solitaryClient.reset();
        }

        void restore_scanout(const PHLMONITOR &monitor = {}) {
            auto inhibited = std::exchange(m_scanout_inhibited, {});
            for (const auto &weak : inhibited) {
                const auto candidate = weak.lock();
                if (!candidate) {
                    continue;
                }
                if (monitor && candidate != monitor) {
                    m_scanout_inhibited.push_back(weak);
                } else {
                    candidate->recheckSolitary();
                }
            }
        }

        void remove_monitor(const PHLMONITOR &monitor) {
            std::erase_if(m_ready, [&](const auto &item) {
                return item.monitor.expired() || item.monitor.lock() == monitor;
            });
        }

        void clear_ready() {
            m_ready.clear();
        }

      private:
        struct ReadyOutput {
            PHLMONITORREF monitor;
            WP<Aquamarine::IOutput> output;
        };

        [[nodiscard]] bool recorded(const PHLMONITOR &monitor) const {
            return std::ranges::any_of(m_ready, [&](const auto &item) {
                return item.monitor.lock() == monitor &&
                       item.output.lock() == monitor->m_output;
            });
        }

        [[nodiscard]] static bool configured(const PHLMONITOR &monitor) {
            return monitor && monitor->m_enabled && monitor->m_output &&
                   monitor->m_drmFormat != DRM_FORMAT_INVALID && monitor->m_transformedSize.x > 0 &&
                   monitor->m_transformedSize.y > 0;
        }

        std::vector<ReadyOutput> m_ready;
        std::vector<PHLMONITORREF> m_scanout_inhibited;
    };

}  // namespace hyprimate::workspace
