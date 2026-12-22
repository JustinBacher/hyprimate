#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ranges>

#include "shared/Core.hpp"
#include "window/shared/SheetFrame.hpp"

namespace hyprimate {
    namespace {

        constexpr int GRID = SHEET_CELLS + 1;
        using Triangle = std::array<std::size_t, 3>;

        struct Topology {
            std::array<Triangle, SHEET_TRIANGLES> triangles{};
            std::array<Vec2, SHEET_GRID_VERTICES> uv{};
        };

        // Light direction (towards the light), normalised below.
        constexpr double LIGHT_X = -0.35, LIGHT_Y = -0.55, LIGHT_Z = 0.76;

        Vec3 operator-(Vec3 left, Vec3 right) noexcept {
            return {.x = left.x - right.x, .y = left.y - right.y, .z = left.z - right.z};
        }
        Vec3 operator*(Vec3 vector, double scale) noexcept {
            return {.x = vector.x * scale, .y = vector.y * scale, .z = vector.z * scale};
        }
        double dot(Vec3 left, Vec3 right) noexcept {
            return (left.x * right.x) + (left.y * right.y) + (left.z * right.z);
        }
        Vec3 cross(Vec3 left, Vec3 right) noexcept {
            return {
                .x = (left.y * right.z) - (left.z * right.y),
                .y = (left.z * right.x) - (left.x * right.z),
                .z = (left.x * right.y) - (left.y * right.x),
            };
        }

        std::size_t grid_index(int col, int row) noexcept {
            return (static_cast<std::size_t>(row) * GRID) + static_cast<std::size_t>(col);
        }

        // Grid corners of triangle t: two per cell, same winding as the idle sheet.
        Triangle triangle_corners(std::size_t triangle) noexcept {
            const std::size_t cell = triangle / 2;
            const int col = static_cast<int>(cell % SHEET_CELLS);
            const int row = static_cast<int>(cell / SHEET_CELLS);
            const bool second = (triangle & 1U) != 0;
            return second ? Triangle{grid_index(col + 1, row),
                                grid_index(col, row + 1),
                                grid_index(col + 1, row + 1),}
                          : Triangle{grid_index(col, row),
                                grid_index(col, row + 1),
                                grid_index(col + 1, row),};
        }

        const Topology &topology() noexcept {
            static const Topology CACHED = [] {
                Topology result{};
                std::size_t vertex = 0;
                for (auto &tex_coord : result.uv) {
                    const int col = static_cast<int>(vertex % GRID);
                    const int row = static_cast<int>(vertex / GRID);
                    tex_coord = {
                        .x = static_cast<double>(col) / SHEET_CELLS,
                        .y = static_cast<double>(row) / SHEET_CELLS,
                    };
                    ++vertex;
                }
                std::size_t tri = 0;
                std::ranges::generate(result.triangles, [&] { return triangle_corners(tri++); });
                return result;
            }();
            return CACHED;
        }

        // Back-to-front by mean world z, with non-finite depths last and the triangle index as
        // tie-breaker. This yields a total order regardless of the input permutation or invalid
        // sampled vertices.
        void sort_back_to_front(const SheetGrid &world,
            std::array<std::uint16_t, SHEET_TRIANGLES> &order,
            std::array<double, SHEET_TRIANGLES> &depths) noexcept {
            const Topology &mesh = topology();
            for (std::size_t triangle = 0; triangle < SHEET_TRIANGLES; ++triangle) {
                const auto &corners = mesh.triangles[triangle];
                depths[triangle] = (world[std::get<0>(corners)].z + world[std::get<1>(corners)].z +
                                       world[std::get<2>(corners)].z) /
                                   3.0;
            }
            std::ranges::sort(order, [&](std::uint16_t first, std::uint16_t second) {
                const double depthA = depths[first];
                const double depthB = depths[second];
                const bool finiteA = std::isfinite(depthA);
                const bool finiteB = std::isfinite(depthB);
                if (finiteA != finiteB) return finiteA;
                if (finiteA && depthA != depthB) return depthA < depthB;
                return first < second;
            });
        }

        void accumulate_normals(const SheetGrid &world, SheetGrid &normals) noexcept {
            for (const auto &corners : topology().triangles) {
                const Vec3 normal = cross(
                    world[corners[1]] - world[corners[0]], world[corners[2]] - world[corners[0]]);
                for (const std::size_t vertex : corners) {
                    Vec3 &sum = normals[vertex];
                    sum = {.x = sum.x + normal.x, .y = sum.y + normal.y, .z = sum.z + normal.z};
                }
            }
        }

        struct FoldShadow {
            float front{}, back{};
        };

        // Sample the local horizon along the warp and weft, in sheet units. The
        // crease term stays valid if a resize packet is drawn at a new aspect ratio.
        FoldShadow fold_shadow(
            const SheetGrid &world, std::size_t i, Vec3 normal, Vec3 inverse_scale) noexcept {
            const auto horizon = [&](std::size_t j) {
                auto delta = world[j] - world[i];
                delta.x *= inverse_scale.x;
                delta.y *= inverse_scale.y;
                delta.z *= inverse_scale.z;
                return static_cast<float>(dot(normal, delta)) /
                       std::sqrt(static_cast<float>(dot(delta, delta)) + 1e-10F);
            };
            FoldShadow shadow;
            const int xValue = static_cast<int>(i % GRID), yValue = static_cast<int>(i / GRID);
            const auto sample = [&](int stride, int available) {
                if (available == 0) return;
                const auto at = [&](int offset) {
                    return horizon(static_cast<std::size_t>(
                        static_cast<int>(i) + std::min(offset, available) * stride));
                };
                const float near = at(2);
                const float slope = available > 2 ? .6F * near + .4F * at(6) : near;
                shadow.front += std::max(0.F, slope);
                shadow.back += std::max(0.F, -slope);
            };
            sample(1, SHEET_CELLS - xValue);
            sample(-1, xValue);
            sample(GRID, SHEET_CELLS - yValue);
            sample(-GRID, yValue);
            return {std::min(.32F, .26F * shadow.front), std::min(.32F, .26F * shadow.back)};
        }

        bool back_facing(const std::array<Vec2, SHEET_GRID_VERTICES> &position,
            const Triangle &corners) noexcept {
            const auto &a = position[corners[0]];
            const auto &b = position[corners[1]];
            const auto &c = position[corners[2]];
            return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x) < 0.0;
        }

    }  // namespace

    SheetFrame::SheetFrame() noexcept {
        std::uint16_t triangle = 0;
        std::ranges::generate(order, [&] { return triangle++; });
    }

    const std::array<std::size_t, 3> &sheet_triangle(std::size_t triangle) noexcept {
        return topology().triangles[triangle];
    }

    Vec2 sheet_uv(std::size_t vertex) noexcept {
        return topology().uv[vertex];
    }

    void flat_sheet(SheetFrame &out) noexcept {
        const Topology &mesh = topology();
        std::ranges::transform(mesh.uv, out.position.begin(), [](Vec2 tex_coord) {
            return Vec2{.x = tex_coord.x - 0.5, .y = tex_coord.y - 0.5};
        });
        out.min_position = {-0.5, -0.5};
        out.max_position = {0.5, 0.5};
        std::uint16_t triangle = 0;
        for (auto &&[order, shade] : std::views::zip(out.order, out.shade)) {
            order = triangle++;
            shade = {0.0F, 0.0F, 0.0F};
        }
        out.lit = false;
    }

    void project_sheet(
        const SheetGrid &world, Vec2 size, double shading, SheetFrame &out, double shine) noexcept {
        const Topology &mesh = topology();
        const double width = std::isfinite(size.x) && size.x > 0.0 ? size.x : 1.0;
        const double height = std::isfinite(size.y) && size.y > 0.0 ? size.y : 1.0;
        const double focalLength = 3.0 * std::sqrt(width * height);
        constexpr double inf = std::numeric_limits<double>::infinity();
        Vec2 minimum{inf, inf}, maximum{-inf, -inf};

        std::ranges::transform(world, out.position.begin(), [&](const Vec3 &world_point) {
            const double denom = std::max(0.25 * focalLength, focalLength - world_point.z);
            const Vec2 point{
                .x = world_point.x * focalLength / denom / width,
                .y = world_point.y * focalLength / denom / height,
            };
            minimum.x = std::min(minimum.x, point.x);
            minimum.y = std::min(minimum.y, point.y);
            maximum.x = std::max(maximum.x, point.x);
            maximum.y = std::max(maximum.y, point.y);
            return point;
        });
        out.min_position = minimum;
        out.max_position = maximum;

        sort_back_to_front(world, out.order, out.scratch.depths);

        out.lit = shading > 0.0;
        if (!out.lit) {
            for (auto &shade : out.shade) {
                shade = {0.0F, 0.0F, 0.0F};
            }
            return;
        }

        // Two-sided, area-weighted vertex normals for fabric lighting.
        const double lightDirX = LIGHT_X;
        const double lightDirY = LIGHT_Y;
        const double lightDirZ = LIGHT_Z;
        const double lLen =
            std::sqrt((lightDirX * lightDirX) + (lightDirY * lightDirY) + (lightDirZ * lightDirZ));
        const Vec3 lightDir{
            .x = lightDirX / lLen,
            .y = lightDirY / lLen,
            .z = lightDirZ / lLen,
        };

        SheetGrid &vertex_normal = out.scratch.normals;
        vertex_normal = {};
        accumulate_normals(world, vertex_normal);
        // Match cloth.vert. The sheet ramp applies up to 60% shadow or 45% white.
        const auto shadeOf = [&](float tilt, float rim, float occlusion) {
            const float diffuse = (tilt > 0 ? .36F : .43F) * tilt;
            const float light =
                (diffuse + .065F * rim * rim - occlusion) * static_cast<float>(shading) / .7F;
            if (light <= 0) return std::max(-1.F, light / .60F);
            return std::min(1.F, light / .105F) * static_cast<float>(std::clamp(shine, 0., 1.));
        };
        auto &vertex_shade_front = out.scratch.shade_front;
        auto &vertex_shade_back = out.scratch.shade_back;
        const double depth = focalLength / 3;
        const Vec3 inverseScale{1 / width, 1 / height, 1 / depth};
        for (std::size_t i = 0; i < world.size(); ++i) {
            const auto n = vertex_normal[i];
            const double length = std::sqrt(dot(n, n));
            if (length < 1e-12) {
                vertex_shade_front[i] = vertex_shade_back[i] = 0;
                continue;
            }
            const Vec3 sheetNormal{n.x * width, n.y * height, n.z * depth};
            const auto shadow = fold_shadow(world,
                i,
                sheetNormal * (1 / std::sqrt(dot(sheetNormal, sheetNormal))),
                inverseScale);
            const float incidence = static_cast<float>(dot(n, lightDir) / length);
            const float rimValue = 1.F - std::min(1.F, static_cast<float>(std::abs(n.z) / length));
            vertex_shade_front[i] =
                shadeOf(incidence - static_cast<float>(lightDir.z), rimValue, shadow.front);
            vertex_shade_back[i] =
                shadeOf(-incidence - static_cast<float>(lightDir.z), rimValue, shadow.back);
        }

        // Perspective can reverse which side faces the eye even when the world normal's z sign does
        // not.
        for (std::size_t triangle = 0; triangle < SHEET_TRIANGLES; ++triangle) {
            const auto &corners = mesh.triangles[triangle];
            const bool back = back_facing(out.position, corners);
            auto &shade = out.shade[triangle];
            std::ranges::transform(corners, shade.begin(), [&](std::size_t vertex) {
                return static_cast<float>(
                    back ? vertex_shade_back[vertex] : vertex_shade_front[vertex]);
            });
        }
    }

    void project_normalized_sheet(const SheetGrid &world, NormalizedSheet &out) noexcept {
        constexpr double inf = std::numeric_limits<double>::infinity();
        out.min_position = {inf, inf};
        out.max_position = {-inf, -inf};
        SheetGrid &normals = out.scratch.normals;
        normals = {};
        accumulate_normals(world, normals);
        auto &projected = out.scratch.projected;
        for (std::size_t i = 0; i < world.size(); ++i) {
            const auto &p = world[i];
            const double denom = std::max(0.75, 3.0 - p.z);
            auto &q = projected[i];
            q = {p.x * 3.0 / denom, p.y * 3.0 / denom};
            const auto x = static_cast<float>(q.x), y = static_cast<float>(q.y);
            const double length = std::sqrt(dot(normals[i], normals[i]));
            const auto normal = length > 0 ? normals[i] * (1 / length) : Vec3{};
            const auto shadow = fold_shadow(world, i, normal, {1, 1, 1});
            // The shader needs only normal direction. Store each facing's crease
            // term in its length instead of increasing the worker packet size.
            const auto store = [&](std::size_t id, float scale) {
                out.vertices[id] = {x,
                    y,
                    static_cast<float>(normal.x * scale),
                    static_cast<float>(normal.y * scale),
                    static_cast<float>(normal.z * scale)};
            };
            store(i, 1.F + shadow.front);
            store(i + SHEET_GRID_VERTICES, -(1.F + shadow.back));
            out.min_position.x = std::min(out.min_position.x, double(x));
            out.min_position.y = std::min(out.min_position.y, double(y));
            out.max_position.x = std::max(out.max_position.x, double(x));
            out.max_position.y = std::max(out.max_position.y, double(y));
        }
        auto &order = out.scratch.order;
        std::uint16_t triangle = 0;
        std::ranges::generate(order, [&] { return triangle++; });
        sort_back_to_front(world, order, out.scratch.depths);
        std::size_t index = 0;
        for (const auto id : order) {
            const auto &corners = sheet_triangle(id);
            const auto offset = back_facing(projected, corners) ? SHEET_GRID_VERTICES : 0;
            for (const auto vertex : corners)
                out.indices[index++] = static_cast<std::uint16_t>(vertex + offset);
        }
    }

}  // namespace hyprimate
