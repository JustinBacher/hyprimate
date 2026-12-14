#pragma once

// Lightweight named-parameter values for shader packages.
// Independent of config/style/generated-settings headers: consume with an
// already-loaded shader::Package plus explicit effect_parameters JSON.
// Undeclared names/type mismatches ignored (default stands); int/float
// coerce with existing guards/clamping; explicit keys win even at default;
// malformed explicit JSON rejected. No serialization/loading/cache here.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <expected>
#include <limits>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "shader/Package.hpp"

namespace hyprimate::backend {
    using NamedValue = std::pair<std::string_view, shader::Value>;
    using NamedValues = std::vector<NamedValue>;

    [[nodiscard]] inline shader::Value real_value(double value) {
        shader::Value result;
        result.type = shader::ValueType::Float;
        result.numbers[0] = static_cast<float>(value);
        return result;
    }
    [[nodiscard]] inline shader::Value int_value(int value) {
        shader::Value result;
        result.type = shader::ValueType::Int;
        result.integer = value;
        return result;
    }
    [[nodiscard]] inline shader::Value bool_value(bool value) {
        shader::Value result;
        result.type = shader::ValueType::Bool;
        result.integer = value ? 1 : 0;
        return result;
    }
    [[nodiscard]] inline shader::Value vec4_value(const std::array<float, 4> &components) {
        shader::Value result;
        result.type = shader::ValueType::Vec4;
        result.numbers = components;
        return result;
    }
    [[nodiscard]] inline shader::Value vec3_value(const std::array<float, 3> &components) {
        shader::Value result;
        result.type = shader::ValueType::Vec3;
        result.numbers = {components[0], components[1], components[2], 0.F};
        return result;
    }
    [[nodiscard]] inline shader::Value color_value(std::uint32_t color) {
        constexpr float scale = 1.F / 255.F;
        return vec4_value({static_cast<float>((color >> 16) & 0xffU) * scale,
            static_cast<float>((color >> 8) & 0xffU) * scale,
            static_cast<float>(color & 0xffU) * scale,
            static_cast<float>((color >> 24) & 0xffU) * scale});
    }
    [[nodiscard]] inline shader::Value enum_value(auto value) {
        return int_value(static_cast<int>(value));
    }

    inline bool apply_named_parameter(const shader::Package &package,
        shader::Values &values,
        std::string_view name,
        shader::Value value) {
        for (std::size_t i = 0; i < package.parameters.size(); ++i) {
            if (package.parameters[i].name != name) continue;
            if (i >= values.size()) return false;
            const auto declared = package.parameters[i].initial.type;
            const auto clamp = [&](shader::Value candidate) {
                const auto &parameter = package.parameters[i];
                if (candidate.type == shader::ValueType::Float) {
                    auto &number = candidate.numbers[0];
                    if (number < parameter.minimum) number = static_cast<float>(parameter.minimum);
                    if (number > parameter.maximum) number = static_cast<float>(parameter.maximum);
                } else if (candidate.type == shader::ValueType::Int) {
                    const auto lo = std::max(
                        parameter.minimum, static_cast<double>(std::numeric_limits<int>::min()));
                    const auto hi = std::min(
                        parameter.maximum, static_cast<double>(std::numeric_limits<int>::max()));
                    if (candidate.integer < lo) candidate.integer = static_cast<int>(lo);
                    if (candidate.integer > hi) candidate.integer = static_cast<int>(hi);
                }
                return candidate;
            };
            if (declared == value.type) {
                values[i] = clamp(value);
                return true;
            }
            if (declared == shader::ValueType::Float && value.type == shader::ValueType::Int) {
                values[i] = clamp(real_value(static_cast<double>(value.integer)));
                return true;
            }
            if (declared == shader::ValueType::Int && value.type == shader::ValueType::Float) {
                const auto number = static_cast<double>(value.numbers[0]);
                if (!std::isfinite(number) || std::trunc(number) != number ||
                    number < static_cast<double>(std::numeric_limits<int>::min()) ||
                    number > static_cast<double>(std::numeric_limits<int>::max()))
                    return false;
                values[i] = clamp(int_value(static_cast<int>(number)));
                return true;
            }
            return false;
        }
        return false;
    }

    // Defaults, then explicit JSON (wins per-key), then mapped span values
    // for non-explicit names. Package must already be loaded.
    inline std::expected<shader::Values, std::string> mapped_parameter_values(
        const shader::Package &package,
        std::span<const NamedValue> mapped,
        std::string_view explicit_json) {
        auto parsed = shader::parameter_values_with_explicit_keys(package, explicit_json);
        if (!parsed) return std::unexpected(std::move(parsed.error()));
        for (const auto &[name, value] : mapped) {
            if (!std::ranges::contains(parsed->explicit_keys, name))
                apply_named_parameter(package, parsed->values, name, value);
        }
        return std::move(parsed->values);
    }
    namespace detail {
        inline void put(NamedValues &out, std::string_view name, shader::Value value) {
            for (float &component : value.numbers) {
                if (!std::isfinite(component)) component = 0.F;
            }
            out.emplace_back(name, value);
        }
    }  // namespace detail
}  // namespace hyprimate::backend
