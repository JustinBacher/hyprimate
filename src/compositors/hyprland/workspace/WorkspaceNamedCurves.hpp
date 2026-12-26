#pragma once

#include <functional>
#include <string>
#include <unordered_map>

#include <hyprland/src/helpers/signal/Signal.hpp>
#include <hyprutils/animation/AnimationManager.hpp>

#include "workspace/WorkspaceTransition.hpp"

struct lua_State;

namespace hyprimate::workspace {
    class WorkspaceNamedCurves {
      public:
        using Selection = Transition::CurveSelection;

        bool install(void *handle, const char *lua_namespace, std::function<void()> changed);
        ~WorkspaceNamedCurves();
        WorkspaceNamedCurves() = default;
        WorkspaceNamedCurves(const WorkspaceNamedCurves &) = delete;
        WorkspaceNamedCurves &operator=(const WorkspaceNamedCurves &) = delete;
        WorkspaceNamedCurves(WorkspaceNamedCurves &&) = delete;
        WorkspaceNamedCurves &operator=(WorkspaceNamedCurves &&) = delete;

        [[nodiscard]] Selection resolve(const std::string &name, double seconds) const;

      private:
        static int define(lua_State *state);
        // addLuaFunction takes a plain C function, without an instance context.
        static WorkspaceNamedCurves *s_owner;
        std::unordered_map<std::string, Hyprutils::Animation::SSpringCurve> m_springs;
        std::function<void()> m_changed;
        CHyprSignalListener m_pre_reload;
    };
}  // namespace hyprimate::workspace
