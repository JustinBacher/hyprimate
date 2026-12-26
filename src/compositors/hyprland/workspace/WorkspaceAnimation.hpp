#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <hyprland/src/SharedDefs.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>

namespace hyprimate::workspace {
    struct WorkspaceEffectRequest;
}

class CHyprWindowPort;

class CWorkspaceAnimation {
  public:
    CWorkspaceAnimation(HANDLE handle, CHyprWindowPort &port);
    ~CWorkspaceAnimation();

    CWorkspaceAnimation(const CWorkspaceAnimation &) = delete;
    CWorkspaceAnimation &operator=(const CWorkspaceAnimation &) = delete;
    CWorkspaceAnimation(CWorkspaceAnimation &&) = delete;
    CWorkspaceAnimation &operator=(CWorkspaceAnimation &&) = delete;

    bool install(std::string &error);
    void shutdown();
    void configure(hyprimate::workspace::WorkspaceEffectRequest request, bool force);
    void on_render_pre_checks(const PHLMONITOR &monitor);
    void on_render_pre(const PHLMONITOR &monitor);
    [[nodiscard]] bool turn_active(const PHLMONITOR &monitor) const;
    void set_prepare_capture(std::function<bool(const PHLMONITOR &)> callback);
    void remove_monitor(const PHLMONITOR &monitor);
    void clear();

    class Impl;

  private:
    std::shared_ptr<Impl> m_impl;
};
