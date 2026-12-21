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
            const std::size_t CELL = triangle / 2;
            const int COL = static_cast<int>(CELL % SHEET_CELLS);
            const int ROW = static_cast<int>(CELL / SHEET_CELLS);
            const bool SECOND = (triangle & 1U) != 0;
            return SECOND ? Triangle{grid_index(COL + 1, ROW),
                                grid_index(COL, ROW + 1),
                                grid_index(COL + 1, ROW + 1),}
                          : Triangle{grid_index(COL, ROW),
                                grid_index(COL, ROW + 1),
                                grid_index(COL + 1, ROW),};
        }

        const Topology &topology() noexcept {
            static const Topology CACHED = [] {
                Topology result{};
                std::size_t vertex = 0;
                for (auto &tex_coord : result.uv) {
                    const int COL = static_cast<int>(vertex % GRID);
                    const int ROW = static_cast<int>(vertex / GRID);
                    tex_coord = {
                        .x = static_cast<double>(COL) / SHEET_CELLS,
                        .y = static_cast<double>(ROW) / SHEET_CELLS,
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
                const double DEPTH_A = depths[first];
                const double DEPTH_B = depths[second];
                const bool FINITE_A = std::isfinite(DEPTH_A);
                const bool FINITE_B = std::isfinite(DEPTH_B);
                if (FINITE_A != FINITE_B) return FINITE_A;
                if (FINITE_A && DEPTH_A != DEPTH_B) return DEPTH_A < DEPTH_B;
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
            const SheetGrid &world, std::size_t i, Vec3 normal, Vec3 inverseScale) noexcept {
            const auto HORIZON = [&](std::size_t j) {
                auto delta = world[j] - world[i];
                delta.x *= inverseScale.x;
                delta.y *= inverseScale.y;
                delta.z *= inverseScale.z;
                return static_cast<float>(dot(normal, delta)) /
                       std::sqrt(static_cast<float>(dot(delta, delta)) + 1e-10F);
            };
            FoldShadow shadow;
            const int X = static_cast<int>(i % GRID), Y = static_cast<int>(i / GRID);
            const auto SAMPLE = [&](int stride, int available) {
                if (available == 0) return;
                const auto AT = [&](int offset) {
                    return HORIZON(static_cast<std::size_t>(
                        static_cast<int>(i) + std::min(offset, available) * stride));
                };
                const float NEAR = AT(2);
                const float SLOPE = available > 2 ? .6F * NEAR + .4F * AT(6) : NEAR;
                shadow.front += std::max(0.F, SLOPE);
                shadow.back += std::max(0.F, -SLOPE);
            };
            SAMPLE(1, SHEET_CELLS - X);
            SAMPLE(-1, X);
            SAMPLE(GRID, SHEET_CELLS - Y);
            SAMPLE(-GRID, Y);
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
        const double WIDTH = std::isfinite(size.x) && size.x > 0.0 ? size.x : 1.0;
        const double HEIGHT = std::isfinite(size.y) && size.y > 0.0 ? size.y : 1.0;
        const double FOCAL_LENGTH = 3.0 * std::sqrt(WIDTH * HEIGHT);
        constexpr double INF = std::numeric_limits<double>::infinity();
        Vec2 minimum{INF, INF}, maximum{-INF, -INF};

        std::ranges::transform(world, out.position.begin(), [&](const Vec3 &world_point) {
            const double DENOM = std::max(0.25 * FOCAL_LENGTH, FOCAL_LENGTH - world_point.z);
            const Vec2 POINT{
                .x = world_point.x * FOCAL_LENGTH / DENOM / WIDTH,
                .y = world_point.y * FOCAL_LENGTH / DENOM / HEIGHT,
            };
            minimum.x = std::min(minimum.x, POINT.x);
            minimum.y = std::min(minimum.y, POINT.y);
            maximum.x = std::max(maximum.x, POINT.x);
            maximum.y = std::max(maximum.y, POINT.y);
            return POINT;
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
        const double LIGHT_DIR_X = LIGHT_X;
        const double LIGHT_DIR_Y = LIGHT_Y;
        const double LIGHT_DIR_Z = LIGHT_Z;
        const double L_LEN = std::sqrt((LIGHT_DIR_X * LIGHT_DIR_X) + (LIGHT_DIR_Y * LIGHT_DIR_Y) +
                                       (LIGHT_DIR_Z * LIGHT_DIR_Z));
        const Vec3 LIGHT_DIR{
            .x = LIGHT_DIR_X / L_LEN,
            .y = LIGHT_DIR_Y / L_LEN,
            .z = LIGHT_DIR_Z / L_LEN,
        };

        SheetGrid &vertex_normal = out.scratch.normals;
        vertex_normal = {};
        accumulate_normals(world, vertex_normal);
        // Match cloth.vert. The sheet ramp applies up to 60% shadow or 45% white.
        const auto SHADE_OF = [&](float tilt, float rim, float occlusion) {
            const float DIFFUSE = (tilt > 0 ? .36F : .43F) * tilt;
            const float LIGHT =
                (DIFFUSE + .065F * rim * rim - occlusion) * static_cast<float>(shading) / .7F;
            if (LIGHT <= 0) return std::max(-1.F, LIGHT / .60F);
            return std::min(1.F, LIGHT / .105F) * static_cast<float>(std::clamp(shine, 0., 1.));
        };
        auto &vertex_shade_front = out.scratch.shade_front;
        auto &vertex_shade_back = out.scratch.shade_back;
        const double DEPTH = FOCAL_LENGTH / 3;
        const Vec3 INVERSE_SCALE{1 / WIDTH, 1 / HEIGHT, 1 / DEPTH};
        for (std::size_t i = 0; i < world.size(); ++i) {
            const auto N = vertex_normal[i];
            const double LENGTH = std::sqrt(dot(N, N));
            if (LENGTH < 1e-12) {
                vertex_shade_front[i] = vertex_shade_back[i] = 0;
                continue;
            }
            const Vec3 SHEET_NORMAL{N.x * WIDTH, N.y * HEIGHT, N.z * DEPTH};
            const auto SHADOW = fold_shadow(world,
                i,
                SHEET_NORMAL * (1 / std::sqrt(dot(SHEET_NORMAL, SHEET_NORMAL))),
                INVERSE_SCALE);
            const float INCIDENCE = static_cast<float>(dot(N, LIGHT_DIR) / LENGTH);
            const float RIM = 1.F - std::min(1.F, static_cast<float>(std::abs(N.z) / LENGTH));
            vertex_shade_front[i] =
                SHADE_OF(INCIDENCE - static_cast<float>(LIGHT_DIR.z), RIM, SHADOW.front);
            vertex_shade_back[i] =
                SHADE_OF(-INCIDENCE - static_cast<float>(LIGHT_DIR.z), RIM, SHADOW.back);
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
        constexpr double INF = std::numeric_limits<double>::infinity();
        out.min_position = {INF, INF};
        out.max_position = {-INF, -INF};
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
            const double LENGTH = std::sqrt(dot(normals[i], normals[i]));
            const auto NORMAL = LENGTH > 0 ? normals[i] * (1 / LENGTH) : Vec3{};
            const auto SHADOW = fold_shadow(world, i, NORMAL, {1, 1, 1});
            // The shader needs only normal direction. Store each facing's crease
            // term in its length instead of increasing the worker packet size.
            const auto STORE = [&](std::size_t id, float scale) {
                out.vertices[id] = {x,
                    y,
                    static_cast<float>(NORMAL.x * scale),
                    static_cast<float>(NORMAL.y * scale),
                    static_cast<float>(NORMAL.z * scale)};
            };
            STORE(i, 1.F + SHADOW.front);
            STORE(i + SHEET_GRID_VERTICES, -(1.F + SHADOW.back));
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
