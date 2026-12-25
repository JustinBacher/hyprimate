#pragma once

// Strict JSON readers shared by the package and effect configuration parsers.
// Errors go through fail(), so they carry the active PathGuard path.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

#include <nlohmann/json.hpp>

#include "PackageValidationPrivate.hpp"

namespace hyprimate::shader::package_detail {
    using Json = nlohmann::json;

    inline void require_json(bool condition, std::string_view message) {
        if (!condition) fail(std::string(message));
    }
    inline void fields(const Json &value, std::initializer_list<std::string_view> allowed) {
        require_json(value.is_object(), "expected an object");
        for (const auto &[key, unused] : value.items()) {
            (void)unused;
            if (std::find(allowed.begin(), allowed.end(), key) == allowed.end())
                fail("unsupported field: " + key);
        }
    }
    inline void array(const Json &value, std::size_t maximum) {
        require_json(
            value.is_array() && value.size() <= maximum, "invalid array or array limit exceeded");
    }
    inline std::string text(const Json &value) {
        require_json(value.is_string(), "expected a string");
        auto result = value.get<std::string>();
        require_json(
            !result.empty() && result.find('\0') == std::string::npos, "empty or invalid string");
        return result;
    }
    inline std::uint64_t natural(const Json &value, std::uint64_t minimum, std::uint64_t maximum) {
        require_json(value.is_number_integer(), "expected an integer");
        require_json(
            value.is_number_unsigned() || value.get<std::int64_t>() >= 0, "negative integer");
        const auto result = value.get<std::uint64_t>();
        require_json(result >= minimum && result <= maximum, "integer outside allowed range");
        return result;
    }
    inline float number(const Json &value) {
        require_json(value.is_number(), "expected a number");
        const auto result = value.get<double>();
        require_json(std::isfinite(result) && std::abs(result) <= std::numeric_limits<float>::max(),
            "nonfinite or overflowing number");
        return static_cast<float>(result);
    }
    inline double parameter_bound(const Json &value, ValueType type) {
        if (type != ValueType::Int) return number(value);
        require_json(value.is_number(), "expected a numeric parameter bound");
        const auto result = value.get<double>();
        require_json(std::isfinite(result), "nonfinite parameter bound");
        return result;
    }
    inline bool boolean(const Json &value) {
        require_json(value.is_boolean(), "expected a boolean");
        return value.get<bool>();
    }
    template <class T>
    T choice(const Json &value, std::initializer_list<std::pair<std::string_view, T>> choices) {
        const auto name = text(value);
        for (const auto &[key, result] : choices)
            if (key == name) return result;
        fail("unsupported value: " + name);
    }
    template <class F>
    auto field(const Json &object, std::string_view key, F &&parse_value) {
        const PathGuard guard(key);
        const auto it = object.find(key);
        require_json(it != object.end(), "missing required field");
        return parse_value(*it);
    }
    template <class F>
    auto element(const Json &array, std::size_t index, F &&parse_value) {
        const PathGuard guard(index);
        return parse_value(array.at(index));
    }
    inline Json parse(std::string_view bytes) {
        require(bytes.size() <= 65536, "JSON exceeds 64 KiB");
        std::array<std::unordered_set<std::string>, 33> keys;
        return Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json &value) {
            require(depth <= 32, "JSON nesting exceeds 32");
            if (event == Json::parse_event_t::object_start) {
                require(depth < 32, "JSON nesting exceeds 32");
                keys[depth + 1].clear();
            } else if (event == Json::parse_event_t::key) {
                require(keys[depth].insert(value.get<std::string>()).second,
                    "duplicate JSON key: " + value.get<std::string>());
            } else if (event == Json::parse_event_t::array_start) {
                require(depth < 32, "JSON nesting exceeds 32");
            }
            return true;
        });
    }
    inline std::filesystem::path expand(const std::string &path) {
        if (path == "~" || path.starts_with("~/")) {
            const char *home = std::getenv("HOME");
            require(home && *home, "HOME is unavailable");
            return std::filesystem::path(home) / (path.size() > 2 ? path.substr(2) : "");
        }
        require(!path.starts_with('~'), "only ~/ home expansion is supported");
        return path;
    }
    // The manifest location is the single trusted, user-selected input; every
    // package-relative asset must go through with_open_asset()/read_asset_text().
    inline std::string read_manifest(const std::filesystem::path &path, std::size_t maximum) {
        require(std::filesystem::is_regular_file(path), "not a regular file: " + path.string());
        std::ifstream stream(path, std::ios::binary);
        require(stream.is_open(), "cannot open: " + path.string());
        std::string result;
        std::array<char, 8192> chunk;
        while (stream) {
            stream.read(chunk.data(), chunk.size());
            const auto count = static_cast<std::size_t>(stream.gcount());
            require(count <= maximum - result.size(), "file exceeds size limit: " + path.string());
            result.append(chunk.data(), count);
        }
        require(stream.eof(), "cannot read: " + path.string());
        return result;
    }
}  // namespace hyprimate::shader::package_detail
