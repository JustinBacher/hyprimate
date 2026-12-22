#include <algorithm>
#include <utility>

#include <drm_fourcc.h>
#include <hyprland/src/output/Monitor.hpp>

#include "compositors/hyprland/workspace/WorkspaceRenderOutputState.hpp"
#include "workspace/WorkspaceTurn.hpp"

namespace hyprimate::workspace {

    bool WorkspaceRenderOutputState::ready(const PHLMONITOR &monitor) const {
        return configured(monitor) && recorded(monitor);
    }

    bool WorkspaceRenderOutputState::presented(const PHLMONITOR &monitor) {
        if (!configured(monitor)) {
            return false;
        }
        std::erase_if(m_ready,
            [](const auto &item) { return item.monitor.expired() || item.output.expired(); });
        if (recorded(monitor)) {
            return true;
        }
        std::erase_if(m_ready, [&](const auto &item) { return item.monitor.lock() == monitor; });
        m_ready.push_back({monitor, monitor->m_output});
        return true;
    }

    bool WorkspaceRenderOutputState::needs_native_prime(
        const PHLMONITOR &monitor, bool enabled) const {
        const bool outputConfigured = configured(monitor);
        return WorkspaceTurn::prime_native({.enabled = enabled,
            .output_configured = outputConfigured,
            .presented = outputConfigured && recorded(monitor)});
    }

    void WorkspaceRenderOutputState::inhibit_scanout(const PHLMONITOR &monitor) {
        if (!monitor || monitor->m_solitaryClient.expired()) {
            return;
        }
        if (std::ranges::none_of(
                m_scanout_inhibited, [&](const auto &weak) { return weak.lock() == monitor; })) {
            m_scanout_inhibited.emplace_back(monitor);
        }
        monitor->m_solitaryClient.reset();
    }

    void WorkspaceRenderOutputState::restore_scanout(const PHLMONITOR &monitor) {
        const auto inhibited = std::exchange(m_scanout_inhibited, {});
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

    void WorkspaceRenderOutputState::remove_monitor(const PHLMONITOR &monitor) {
        std::erase_if(m_ready, [&](const auto &item) {
            return item.monitor.expired() || item.monitor.lock() == monitor;
        });
    }

    void WorkspaceRenderOutputState::clear_ready() {
        m_ready.clear();
    }

    bool WorkspaceRenderOutputState::recorded(const PHLMONITOR &monitor) const {
        return std::ranges::any_of(m_ready, [&](const auto &item) {
            return item.monitor.lock() == monitor && item.output.lock() == monitor->m_output;
        });
    }

    bool WorkspaceRenderOutputState::configured(const PHLMONITOR &monitor) {
        return monitor && monitor->m_enabled && monitor->m_output &&
               monitor->m_drmFormat != DRM_FORMAT_INVALID && monitor->m_transformedSize.x > 0 &&
               monitor->m_transformedSize.y > 0;
    }

}  // namespace hyprimate::workspace