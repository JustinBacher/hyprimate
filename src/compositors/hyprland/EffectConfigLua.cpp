#include <functional>
#include <stdexcept>
#include <string_view>

#include <lua.hpp>

#include "compositors/hyprland/EffectConfigLua.hpp"

namespace hyprimate::config {
    namespace {
        using shader::EffectChoice;
        using shader::OptionValue;
        using shader::OptionValues;
        // Also stops a table that contains itself.
        constexpr int MAX_DEPTH = 8;
        constexpr lua_Unsigned MAX_VECTOR = 4;

        [[noreturn]] void fail(const std::string &path, const std::string &message) {
            throw std::runtime_error((path.empty() ? "configure" : path) + ' ' + message);
        }
        std::string join(const std::string &path, const std::string &key) {
            return path.empty() ? key : path + '.' + key;
        }
        std::string text(lua_State *state, int index) {
            std::size_t size = 0;
            const char *data = lua_tolstring(state, index, &size);
            return {data, size};
        }
        void require_table(lua_State *state, const std::string &path) {
            if (!lua_istable(state, -1)) fail(path, "must be a table");
            if (!lua_checkstack(state, 4)) fail(path, "is nested too deeply");
        }
        // Calls visit(key) with each value on top of the stack. The table is on top before
        // and after; an exception leaves the stack to the caller.
        void each_field(lua_State *state,
            const std::string &path,
            const std::function<void(const std::string &)> &visit) {
            require_table(state, path);
            lua_pushnil(state);
            while (lua_next(state, -2)) {
                // Converting another key type in place would break the iteration.
                if (lua_type(state, -2) != LUA_TSTRING) fail(path, "must use names as keys");
                visit(text(state, -2));
                lua_pop(state, 1);
            }
        }
        bool boolean(lua_State *state, const std::string &path) {
            if (!lua_isboolean(state, -1)) fail(path, "must be true or false");
            return lua_toboolean(state, -1) != 0;
        }
        std::string string(lua_State *state, const std::string &path) {
            if (lua_type(state, -1) != LUA_TSTRING) fail(path, "must be a string");
            return text(state, -1);
        }
        std::vector<double> vector(lua_State *state, const std::string &path) {
            const auto size = lua_rawlen(state, -1);
            if (size > MAX_VECTOR) fail(path, "has too many numbers");
            std::vector<double> result;
            for (lua_Unsigned i = 1; i <= size; ++i) {
                lua_rawgeti(state, -1, static_cast<lua_Integer>(i));
                if (lua_type(state, -1) != LUA_TNUMBER) fail(path, "must contain only numbers");
                result.push_back(lua_tonumber(state, -1));
                lua_pop(state, 1);
            }
            lua_Unsigned fields = 0;
            lua_pushnil(state);
            while (lua_next(state, -2)) {
                ++fields;
                lua_pop(state, 1);
            }
            if (fields != size) fail(path, "mixes a list with named values");
            return result;
        }
        // Nested tables become dotted option names; a list is one vector value.
        void options(lua_State *state,
            const std::string &path,
            const std::string &prefix,
            int depth,
            OptionValues &result) {
            if (depth > MAX_DEPTH) fail(path, "is nested too deeply");
            each_field(state, path, [&](const std::string &key) {
                const auto option_path = join(path, key);
                const auto name = join(prefix, key);
                switch (lua_type(state, -1)) {
                    case LUA_TBOOLEAN:
                        result.emplace_back(name, OptionValue{lua_toboolean(state, -1) != 0});
                        return;
                    case LUA_TNUMBER:
                        if (lua_isinteger(state, -1))
                            result.emplace_back(name,
                                OptionValue{static_cast<std::int64_t>(lua_tointeger(state, -1))});
                        else
                            result.emplace_back(
                                name, OptionValue{static_cast<double>(lua_tonumber(state, -1))});
                        return;
                    case LUA_TSTRING:
                        result.emplace_back(name, OptionValue{text(state, -1)});
                        return;
                    case LUA_TTABLE:
                        if (lua_rawlen(state, -1) > 0)
                            result.emplace_back(name, OptionValue{vector(state, option_path)});
                        else
                            options(state, option_path, name, depth + 1, result);
                        return;
                    default:
                        fail(option_path, "must be a number, boolean, string or table");
                }
            });
        }
        // Reads the settings every level shares; returns false for any other key.
        bool shared_field(lua_State *state,
            const std::string &path,
            const std::string &key,
            EffectChoice &choice) {
            const auto field_path = join(path, key);
            if (key == "enabled")
                choice.enabled = boolean(state, field_path);
            else if (key == "effect")
                choice.effect = string(state, field_path);
            else if (key == "options")
                each_field(state, field_path, [&](const std::string &effect) {
                    OptionValues values;
                    options(state, join(field_path, effect), {}, 0, values);
                    choice.options.emplace_back(effect, std::move(values));
                });
            else
                return false;
            return true;
        }
        void window(lua_State *state, shader::EffectConfig &config) {
            each_field(state, "window", [&](const std::string &key) {
                const auto path = join("window", key);
                if (shared_field(state, "window", key, config.window)) return;
                if (key == "during_workspace_switch") {
                    config.during_workspace_switch = boolean(state, path);
                    return;
                }
                for (std::size_t i = 0; i < config.events.size(); ++i) {
                    const auto event = static_cast<shader::Event>(i);
                    if (key != shader::effect_event_name(event)) continue;
                    each_field(state, path, [&](const std::string &field) {
                        if (shared_field(state, path, field, config.events[i])) return;
                        if (event == shader::Event::Move && field == "workspace_movement")
                            config.workspace_movement = boolean(state, join(path, field));
                        else
                            fail(join(path, field), "is not a setting");
                    });
                    return;
                }
                fail(path, "is not a setting");
            });
        }
    }  // namespace

    std::expected<shader::EffectConfig, std::string> read_effect_config(lua_State *state) {
        const int top = lua_gettop(state);
        try {
            shader::EffectConfig config;
            if (top != 1) fail({}, "takes one table");
            each_field(state, {}, [&](const std::string &key) {
                if (key == "window")
                    window(state, config);
                else if (key == "workspace")
                    each_field(state, key, [&](const std::string &field) {
                        if (!shared_field(state, key, field, config.workspace))
                            fail(join(key, field), "is not a setting");
                    });
                else
                    fail(key, "is not a setting; expected window or workspace");
            });
            return config;
        } catch (const std::exception &error) {
            lua_settop(state, top);
            return std::unexpected(error.what());
        }
    }
}  // namespace hyprimate::config
