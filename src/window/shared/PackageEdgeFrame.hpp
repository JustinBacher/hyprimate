#pragma once

#include "shader/Package.hpp"
#include "window/shared/EdgeFrame.hpp"

namespace hyprimate {
    inline Edge package_edge(shader::WindowEdge edge) noexcept {
        switch (edge) {
            case shader::WindowEdge::Top:
                return Edge::Top;
            case shader::WindowEdge::Bottom:
                return Edge::Bottom;
            case shader::WindowEdge::Left:
                return Edge::Left;
            case shader::WindowEdge::Right:
                return Edge::Right;
        }
        return Edge::Bottom;
    }

    inline CloseSide package_close_side(shader::WindowCloseSide side) noexcept {
        switch (side) {
            case shader::WindowCloseSide::Auto:
                return CloseSide::Auto;
            case shader::WindowCloseSide::Nearest:
                return CloseSide::Nearest;
            case shader::WindowCloseSide::Origin:
                return CloseSide::Origin;
            case shader::WindowCloseSide::Top:
                return CloseSide::Top;
            case shader::WindowCloseSide::Bottom:
                return CloseSide::Bottom;
            case shader::WindowCloseSide::Left:
                return CloseSide::Left;
            case shader::WindowCloseSide::Right:
                return CloseSide::Right;
        }
        return CloseSide::Auto;
    }

    // The parameter ranges are validated when the package is loaded.
    inline std::optional<EdgeFrame> resolve_package_edge_frame(const shader::WindowEdgeFrame &rule,
        const shader::Values &values,
        const EdgeInput &input,
        bool open) noexcept {
        if (!rule.fallback_parameter && !rule.fallback) {
            return std::nullopt;
        }
        const auto bounds = rule.bounds_parameter ? static_cast<shader::WindowEdgeBounds>(
                                                        values[*rule.bounds_parameter].integer)
                                                  : rule.bounds;
        const auto fallback =
            rule.fallback_parameter
                ? static_cast<shader::WindowEdge>(values[*rule.fallback_parameter].integer)
                : *rule.fallback;
        const auto side = rule.side_parameter ? static_cast<shader::WindowCloseSide>(
                                                    values[*rule.side_parameter].integer)
                                              : rule.side;
        const auto &box =
            bounds == shader::WindowEdgeBounds::Screen ? input.screen : input.work_area;
        return open ? resolve_edge_frame(input.body,
                          input.capture,
                          box,
                          input.neighbours,
                          package_edge(fallback),
                          input.last_window)
                    : resolve_close_edge_frame(input.body,
                          input.capture,
                          box,
                          input.neighbours,
                          package_edge(fallback),
                          package_close_side(side),
                          input.origin,
                          input.last_window);
    }
}  // namespace hyprimate
