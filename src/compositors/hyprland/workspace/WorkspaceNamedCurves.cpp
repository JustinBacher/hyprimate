#include <cmath>
#include <string_view>
#include <utility>

#include <hyprland/src/animation/AnimationManager.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <lua.hpp>

#include "compositors/hyprland/workspace/WorkspaceNamedCurves.hpp"
#include "compositors/hyprland/workspace/WorkspaceSpring.hpp"

namespace hyprimate::workspace {
    WorkspaceNamedCurves *WorkspaceNamedCurves::s_owner = nullptr;

    bool WorkspaceNamedCurves::install(
        void *handle, const char *lua_namespace, std::function<void()> changed) {
        if (!HyprlandAPI::addLuaFunction(handle, lua_namespace, "curve", &define)) {
            return false;
        }
        s_owner = this;
        m_changed = std::move(changed);
        m_pre_reload =
            Event::bus()->m_events.config.preReload.listen([this] { m_springs.clear(); });
        return true;
    }

    WorkspaceNamedCurves::~WorkspaceNamedCurves() {
        if (s_owner == this) {
            s_owner = nullptr;
        }
    }

    int WorkspaceNamedCurves::define(lua_State *state) {
        if (s_owner == nullptr) {
            return luaL_error(state, "workspace curve registry is not loaded");
        }
        std::size_t name_length = 0;
        const char *name = luaL_checklstring(state, 1, &name_length);
        const std::string_view nameValue(name, name_length);
        luaL_argcheck(state, !nameValue.empty(), 1, "empty curve name");
        luaL_argcheck(
            state, nameValue.find('\0') == std::string_view::npos, 1, "invalid curve name");
        luaL_checktype(state, 2, LUA_TTABLE);
        lua_getfield(state, 2, "type");
        std::size_t type_length = 0;
        const char *type = luaL_checklstring(state, -1, &type_length);
        luaL_argcheck(
            state, std::string_view(type, type_length) == "spring", 2, "expected type = 'spring'");
        lua_pop(state, 1);
        const auto number = [state](const char *field, float fallback, bool allow_zero) {
            lua_getfield(state, 2, field);
            const auto value = static_cast<float>(luaL_optnumber(state, -1, fallback));
            lua_pop(state, 1);
            if (!std::isfinite(value) || (allow_zero ? value < 0 : value <= 0)) {
                luaL_error(state, "invalid spring parameter: %s", field);
            }
            return value;
        };
        Hyprutils::Animation::SSpringCurve spring;
        spring.mass = number("mass", spring.mass, false);
        spring.stiffness = number("stiffness", spring.stiffness, false);
        spring.damping = number("damping", spring.damping, true);
        s_owner->m_springs.insert_or_assign(std::string(nameValue), spring);
        s_owner->m_changed();
        return 0;
    }

    WorkspaceNamedCurves::Selection WorkspaceNamedCurves::resolve(
        const std::string &name, double seconds) const {
        constexpr std::string_view prefix = "spring:";
        const bool explicitValue = name.starts_with(prefix);
        const std::string suffix = explicitValue ? name.substr(prefix.size()) : std::string{};
        const auto &key = explicitValue ? suffix : name;
        if (!explicitValue) {
            if (const auto local = m_springs.find(name); local != m_springs.end()) {
                auto curve = spring_curve(local->second, seconds);
                if (curve) {
                    return {Selection::Kind::Spring, std::move(curve)};
                }
                auto &manager = Animation::mgr();
                return manager && manager->bezierExists(name)
                           ? Selection{Selection::Kind::Bezier, {}}
                           : Selection{};
            }
        }
        auto &manager = Animation::mgr();
        if (!manager) {
            return {};
        }
        if (!explicitValue && manager->bezierExists(name)) {
            return {Selection::Kind::Bezier, {}};
        }
        if (!manager->springExists(key)) {
            return {};
        }
        auto curve = spring_curve(*manager->getSpring(key), seconds);
        return curve ? Selection{Selection::Kind::Spring, std::move(curve)} : Selection{};
    }
}  // namespace hyprimate::workspace
