#pragma once

#include <cstddef>
#include <span>

#include "shared/Core.hpp"
#include "window/paper/PaperSurface.hpp"

// Thin wrappers over the shared hyprimate::vec_* arithmetic in Core.hpp; kept under their
// existing names because PaperMaterial/PaperRenderMesh call them qualified by this namespace.
namespace paper_render_mesh_math {
    using hyprimate::Vec3;
    inline Vec3 subtract(Vec3 a, Vec3 b) {
        return hyprimate::vec_subtract(a, b);
    }
    inline Vec3 cross(Vec3 a, Vec3 b) {
        return hyprimate::vec_cross(a, b);
    }
    inline Vec3 add(Vec3 lhs, Vec3 rhs) {
        return hyprimate::vec_add(lhs, rhs);
    }
    inline Vec3 scale(Vec3 point, double factor) {
        return hyprimate::vec_scale(point, factor);
    }
    inline double dot(Vec3 lhs, Vec3 rhs) {
        return hyprimate::vec_dot(lhs, rhs);
    }
    inline Vec3 normalized(Vec3 point) {
        const double length = std::sqrt(hyprimate::vec_length_squared(point));
        return length > 1e-15 ? hyprimate::vec_scale(point, 1 / length) : Vec3{0, 0, 1};
    }
    inline Vec3 face_normal(const hyprimate::PaperSurface &surface, std::size_t face) {
        const auto &vertices = surface.faces[face].vertex;
        return cross(
            subtract(surface.points[vertices[1]].position, surface.points[vertices[0]].position),
            subtract(surface.points[vertices[2]].position, surface.points[vertices[0]].position));
    }
    // Corners must be in the native adjacency traversal order, including repeats.
    inline Vec3 area_weighted_normal(
        std::span<const std::size_t> corners, std::span<const Vec3> face_normals) {
        Vec3 accumulated{};
        for (const auto corner : corners) accumulated = add(accumulated, face_normals[corner / 3]);
        return normalized(accumulated);
    }
}  // namespace paper_render_mesh_math
