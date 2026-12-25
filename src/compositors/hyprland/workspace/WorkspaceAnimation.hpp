#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <hyprland/src/SharedDefs.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>

#include "shader/Package.hpp"

namespace hyprimate::config {
    struct SWorkspaceSettings;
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
    void configure(const hyprimate::config::SWorkspaceSettings &settings, bool force);
    // Uses this package instead of loading one until changed; call before a forced configure. The
    // settings either name path as their effect, or leave it empty to run the package with their
    // style's capture and timing.
    void set_effect(std::string path,
        std::shared_ptr<const hyprimate::shader::Package> package,
        hyprimate::shader::Values values);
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
