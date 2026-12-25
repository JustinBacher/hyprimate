#pragma once

// Typed values for package parameters, and setting one by name on a loaded package.
// Undeclared names and type mismatches are ignored; int and float convert when exact,
// and numbers are clamped to the declared range.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string_view>

#include "shader/Package.hpp"

namespace hyprimate::backend {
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

    [[nodiscard]] inline shader::Value color_value(std::uint32_t color) {
        constexpr float scale = 1.F / 255.F;
        return vec4_value({static_cast<float>((color >> 16) & 0xffU) * scale,
            static_cast<float>((color >> 8) & 0xffU) * scale,
            static_cast<float>(color & 0xffU) * scale,
            static_cast<float>((color >> 24) & 0xffU) * scale});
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

}  // namespace hyprimate::backend
