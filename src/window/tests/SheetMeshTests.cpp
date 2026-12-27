#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "Check.hpp"
#include "window/liquid/LiquidPose.hpp"
#include "window/shared/SheetMesh.hpp"

namespace {
    bool near(float first, double second) {
        return std::abs(static_cast<double>(first) - second) < 1e-6;
    }

    void check_vertex(const hyprimate::animation::MeshVertex &vertex,
        double pos_x,
        double pos_y,
        double tex_u,
        double tex_v) {
        CHECK(near(vertex.x, pos_x));
        CHECK(near(vertex.y, pos_y));
        CHECK(near(vertex.u, tex_u));
        CHECK(near(vertex.v, tex_v));
    }
}  // namespace

int main() {
    using namespace hyprimate;
    animation::MeshBuffers<animation::MeshVertex> buffers;
    const animation::MeshTarget<animation::MeshVertex> target{
        .source = {.x = 10, .y = 20, .w = 112, .h = 56},
        .output = {.x = 0, .y = 0, .w = 224, .h = 112},
        .image_origin = {.x = 0, .y = 0},
        .image_size = {.x = 224, .y = 112},
        .scale = 1,
        .buffers = &buffers};
    SheetFrame frame;
    flat_sheet(frame);
    const auto firstUnshaded = fill_sheet_mesh(frame, target, false, 1.F);
    CHECK(firstUnshaded.shade == nullptr);
    CHECK(buffers.shade.empty());
    CHECK(buffers.shade.capacity() == 0);
    std::swap(frame.order[0], frame.order[1]);
    frame.shade[1] = {-1.F, 0.F, 1.F};
    const auto sheet = fill_sheet_mesh(frame, target, true, 0.75F);
    CHECK(sheet.window == &buffers.window);
    CHECK(sheet.shade == &buffers.shade);
    CHECK(sheet.opacity == 0.75F);
    CHECK(buffers.window.size() == SHEET_VERTEX_COUNT);
    CHECK(buffers.shade.size() == SHEET_VERTEX_COUNT);
    // Triangle 1 precedes triangle 0; its corners are (1,0), (0,1), (1,1).
    check_vertex(buffers.window[0], 12.0 / 224, 20.0 / 112, 12.0 / 224, 20.0 / 112);
    check_vertex(buffers.window[1], 10.0 / 224, 21.0 / 112, 10.0 / 224, 21.0 / 112);
    check_vertex(buffers.window[2], 12.0 / 224, 21.0 / 112, 12.0 / 224, 21.0 / 112);
    check_vertex(buffers.window[3], 10.0 / 224, 20.0 / 112, 10.0 / 224, 20.0 / 112);
    CHECK(near(buffers.shade[0].u, 1.5 / 256));
    CHECK(near(buffers.shade[1].u, 128.5 / 256));
    CHECK(near(buffers.shade[2].u, 255.5 / 256));
    const auto *window_data = buffers.window.data();
    const auto *shade_data = buffers.shade.data();
    const auto shadeBefore = buffers.shade[0];
    frame.shade[1][0] = 1.F;
    const auto unshaded = fill_sheet_mesh(frame, target, false, 1.F);
    CHECK(unshaded.shade == nullptr);
    CHECK(buffers.window.data() == window_data);
    CHECK(buffers.shade.data() == shade_data);
    check_vertex(buffers.shade[0], shadeBefore.x, shadeBefore.y, shadeBefore.u, shadeBefore.v);

    SheetGrid world{};
    for (std::size_t vertex = 0; vertex < world.size(); ++vertex) {
        world[vertex].z = static_cast<double>(static_cast<int>((vertex * 17) % 11) - 5);
    }
    auto expected = frame.order;
    std::sort(expected.begin(), expected.end(), [&](auto first, auto second) {
        const auto depth = [&](auto triangle) {
            const auto &corners = sheet_triangle(triangle);
            return (world[corners[0]].z + world[corners[1]].z + world[corners[2]].z) / 3.0;
        };
        const double a = depth(first), b = depth(second);
        return a < b || (!(b < a) && first < second);
    });
    std::reverse(frame.order.begin(), frame.order.end());
    project_sheet(world, {112, 56}, 0, frame);
    CHECK(frame.order == expected);
    CHECK(!frame.lit);
    CHECK(std::all_of(frame.shade.begin(), frame.shade.end(), [](const auto &shade) {
        return shade[0] == 0 && shade[1] == 0 && shade[2] == 0;
    }));

    // A sampled non-finite vertex must not make the production triangle sort
    // comparator violate strict weak ordering. Invalid-depth triangles are last,
    // with the index providing a deterministic order inside both groups.
    {
        SheetGrid invalid_world{};
        auto invalid_expected = frame.order;
        invalid_world[0].z = std::numeric_limits<double>::quiet_NaN();
        invalid_world[2].z = 3;
        const auto depthValue = [&](std::uint16_t triangle) {
            const auto &corners = sheet_triangle(triangle);
            return (invalid_world[corners[0]].z + invalid_world[corners[1]].z +
                       invalid_world[corners[2]].z) /
                   3.0;
        };
        std::sort(invalid_expected.begin(), invalid_expected.end(), [&](auto first, auto second) {
            const double a = depthValue(first), b = depthValue(second);
            if (std::isfinite(a) != std::isfinite(b)) return std::isfinite(a);
            if (std::isfinite(a) && a != b) return a < b;
            return first < second;
        });
        project_sheet(invalid_world, {112, 56}, 0, frame);
        CHECK(frame.order == invalid_expected);
    }

    // A steep sheet far off-axis can face toward the perspective eye even
    // though its world-space normal keeps the same z sign as on the flat sheet.
    {
        SheetGrid off_axis{};
        const double focal = 3.0 * std::sqrt(112.0 * 56.0);
        for (int row = 0; row <= SHEET_CELLS; ++row) {
            for (int column = 0; column <= SHEET_CELLS; ++column) {
                const auto indexValue = static_cast<std::size_t>(row * (SHEET_CELLS + 1) + column);
                off_axis[indexValue] = {
                    10.0 * focal + column, static_cast<double>(row), -0.2 * column};
            }
        }
        project_sheet(off_axis, {112, 56}, 0.5, frame);
        const auto &corners = sheet_triangle(0);
        const auto &a = frame.position[corners[0]];
        const auto &b = frame.position[corners[1]];
        const auto &c = frame.position[corners[2]];
        const double projectedArea = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        CHECK(projectedArea > 0);
        CHECK(frame.shade[0][0] > -0.85F && frame.shade[0][0] < -0.6F);
    }
    // A ridge and a valley can have the same tangent at their center. Only
    // the valley should be occluded on the visible side; the back is reversed.
    {
        SheetGrid fold{};
        constexpr auto center = SHEET_GRID_VERTICES / 2;
        constexpr auto triangleValue = (SHEET_CELLS / 2 * SHEET_CELLS + SHEET_CELLS / 2) * 2;
        NormalizedSheet packet;
        for (const double sign : {1., -1.}) {
            for (std::size_t i = 0; i < fold.size(); ++i) {
                const auto uv = sheet_uv(i);
                fold[i] = {uv.x - .5, uv.y - .5, sign * .4 * std::abs(uv.x - .5)};
            }
            project_normalized_sheet(fold, packet);
            project_sheet(fold, {1, 1}, .7, frame, 0);
            const auto frontValue = packet.vertices[center][4];
            const auto backValue = -packet.vertices[center + SHEET_GRID_VERTICES][4];
            CHECK(sign * (frontValue - backValue) > .1);
            if (sign > 0)
                CHECK(frame.shade[triangleValue][0] < -.1F);
            else
                CHECK(near(frame.shade[triangleValue][0], 0));
        }
    }
    // One normalized packet must describe the native projection at independently
    // changing aspect ratios, including order and the perspective-facing copy.
    {
        SheetGrid canonical{};
        for (std::size_t i = 0; i < canonical.size(); ++i) {
            const auto uv = sheet_uv(i);
            canonical[i] = {uv.x - 0.5 + 0.6 * std::sin(uv.y * 8),
                uv.y - 0.5,
                1.2 * std::sin(uv.x * 9) * std::sin(uv.y * 5)};
        }
        NormalizedSheet packet;
        project_normalized_sheet(canonical, packet);
        bool front = false, back = false;
        for (const auto sizeValue : {Vec2{640, 260}, Vec2{225, 710}}) {
            const double d = std::sqrt(sizeValue.x * sizeValue.y);
            SheetGrid pixels;
            for (std::size_t i = 0; i < pixels.size(); ++i)
                pixels[i] = {
                    canonical[i].x * sizeValue.x, canonical[i].y * sizeValue.y, canonical[i].z * d};
            SheetFrame native;
            project_sheet(pixels, sizeValue, 0.7, native, 0.8);
            for (std::size_t i = 0; i < pixels.size(); ++i) {
                CHECK(near(packet.vertices[i][0], native.position[i].x));
                CHECK(near(packet.vertices[i][1], native.position[i].y));
                const auto &a = packet.vertices[i];
                const auto &b = packet.vertices[i + SHEET_GRID_VERTICES];
                const float frontLength = std::hypot(a[2], a[3], a[4]);
                const float backLength = std::hypot(b[2], b[3], b[4]);
                CHECK(frontLength >= .99999F && frontLength <= 1.32001F);
                CHECK(backLength >= .99999F && backLength <= 1.32001F);
                for (int c = 2; c < 5; ++c) CHECK(near(a[c] / frontLength, -b[c] / backLength));
            }
            for (std::size_t t = 0; t < SHEET_TRIANGLES; ++t) {
                const auto &corners = sheet_triangle(native.order[t]);
                const auto &a = native.position[corners[0]], &b = native.position[corners[1]],
                           &c = native.position[corners[2]];
                const bool reverseValue = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x) < 0;
                front |= !reverseValue;
                back |= reverseValue;
                for (std::size_t k = 0; k < 3; ++k)
                    CHECK(packet.indices[t * 3 + k] ==
                          corners[k] + (reverseValue ? SHEET_GRID_VERTICES : 0));
            }
        }
        CHECK(front && back);
    }
    const LiquidMesh liquidMesh;
    const EdgeTransition transitionValue;
    LiquidPoseGrid grid;
    const LiquidPose pose{.mesh = liquidMesh, .transition = transitionValue};
    const auto liquid = fill_liquid_mesh(pose, target, grid, std::nullopt, {}, std::nullopt);
    CHECK(liquid.window == &buffers.window);
    CHECK(liquid.under == nullptr);
    CHECK(!liquid.clip);
    CHECK(buffers.window.size() == LIQUID_RENDER_VERTEX_COUNT);
    check_vertex(buffers.window[0], 10.0 / 224, 20.0 / 112, 10.0 / 224, 20.0 / 112);
    check_vertex(buffers.window[1], 10.0 / 224, 21.75 / 112, 10.0 / 224, 21.75 / 112);
    check_vertex(buffers.window[2], 13.5 / 224, 20.0 / 112, 13.5 / 224, 20.0 / 112);
    window_data = buffers.window.data();
    fill_liquid_mesh(pose, target, grid, std::nullopt, {}, std::nullopt);
    CHECK(buffers.window.data() == window_data);
    const Box underBox{.x = 5, .y = 6, .w = 70, .h = 80};
    const Box clipValue{.x = 1, .y = 2, .w = 3, .h = 4};
    const auto withUnder = fill_liquid_mesh(
        pose, target, grid, underBox, {.r = 0.2F, .g = 0.3F, .b = 0.4F, .a = 0.5F}, clipValue);
    CHECK(withUnder.under == &buffers.under);
    CHECK(buffers.under.size() == LIQUID_MENISCUS_VERTEX_COUNT);
    CHECK(withUnder.under_output.x == 5 && withUnder.under_output.h == 80);
    CHECK(withUnder.under_color.r == 0.2F && withUnder.under_color.a == 0.5F);
    CHECK(withUnder.clip && withUnder.clip->x == 1 && withUnder.clip->h == 4);
    const auto *under_data = buffers.under.data();
    fill_liquid_mesh(pose, target, grid, underBox, {}, clipValue);
    CHECK(buffers.under.data() == under_data);

    // An indexed target must be the expanded triangle list with its duplicates folded away:
    // gathering the unique vertices through the indices reproduces the expanded mesh exactly.
    {
        const auto sameVertices = [](const auto &expanded,
                                      const auto &unique,
                                      const std::vector<std::uint16_t> &indices) {
            if (expanded.size() != indices.size()) return false;
            for (std::size_t i = 0; i < indices.size(); ++i) {
                if (indices[i] >= unique.size()) return false;
                const auto &a = expanded[i];
                const auto &b = unique[indices[i]];
                if (a.x != b.x || a.y != b.y || a.u != b.u || a.v != b.v) return false;
            }
            return true;
        };
        animation::MeshBuffers<animation::MeshVertex> flat_buffers, indexed_buffers;
        auto flat_target = target;
        flat_target.buffers = &flat_buffers;
        auto indexed_target = target;
        indexed_target.buffers = &indexed_buffers;
        indexed_target.indexed = true;

        const auto flat = fill_sheet_mesh(frame, flat_target, true, 1.F);
        const auto indexedValue = fill_sheet_mesh(frame, indexed_target, true, 1.F);
        CHECK(flat.window_indices == nullptr);
        CHECK(indexedValue.window_indices == &indexed_buffers.window_indices);
        CHECK(indexed_buffers.window.size() == SHEET_GRID_VERTICES);
        CHECK(indexed_buffers.window_indices.size() == SHEET_VERTEX_COUNT);
        CHECK(sameVertices(
            flat_buffers.window, indexed_buffers.window, indexed_buffers.window_indices));
        // The shade mesh is not shared per vertex and stays expanded in both forms.
        CHECK(indexed_buffers.shade.size() == SHEET_VERTEX_COUNT);
        for (std::size_t i = 0; i < SHEET_VERTEX_COUNT; ++i) {
            CHECK(flat_buffers.shade[i].u == indexed_buffers.shade[i].u);
        }

        animation::MeshBuffers<animation::MeshVertex> liquid_flat, liquid_indexed;
        auto liquid_flat_target = target;
        liquid_flat_target.buffers = &liquid_flat;
        auto liquid_indexed_target = target;
        liquid_indexed_target.buffers = &liquid_indexed;
        liquid_indexed_target.indexed = true;
        const auto liquidFlat =
            fill_liquid_mesh(pose, liquid_flat_target, grid, std::nullopt, {}, std::nullopt);
        const auto liquidIndexed =
            fill_liquid_mesh(pose, liquid_indexed_target, grid, std::nullopt, {}, std::nullopt);
        CHECK(liquidFlat.window_indices == nullptr);
        CHECK(liquidIndexed.window_indices == &liquid_indexed.window_indices);
        CHECK(liquid_indexed.window.size() ==
              static_cast<std::size_t>(LIQUID_POSE_SAMPLES) * LIQUID_POSE_SAMPLES);
        CHECK(
            sameVertices(liquid_flat.window, liquid_indexed.window, liquid_indexed.window_indices));
        // The lattice indices are built once and survive refills.
        const auto *index_data = liquid_indexed.window_indices.data();
        fill_liquid_mesh(pose, liquid_indexed_target, grid, std::nullopt, {}, std::nullopt);
        CHECK(liquid_indexed.window_indices.data() == index_data);

        // Reuse one buffer across representation and style changes, including retained indices.
        animation::MeshBuffers<animation::MeshVertex> reused;
        auto switching_target = target;
        switching_target.buffers = &reused;
        const auto checkSwitches = [&](auto fill, std::size_t expected_indices) {
            std::vector<animation::MeshVertex> expanded;
            for (const bool indexed : {false, true, false, true}) {
                switching_target.indexed = indexed;
                const auto mesh = fill();
                CHECK(mesh.window == &reused.window);
                if (!indexed) {
                    CHECK(mesh.window_indices == nullptr);
                    expanded = reused.window;
                } else {
                    CHECK(mesh.window_indices == &reused.window_indices);
                    CHECK(reused.window_indices.size() == expected_indices);
                    CHECK(reused.window_indices.size() % 3 == 0);
                    CHECK(std::all_of(reused.window_indices.begin(),
                        reused.window_indices.end(),
                        [&](std::uint16_t index) { return index < reused.window.size(); }));
                    CHECK(sameVertices(expanded, reused.window, reused.window_indices));
                }
            }
        };
        checkSwitches([&] { return fill_sheet_mesh(frame, switching_target, true, 1.F); },
            SHEET_VERTEX_COUNT);
        checkSwitches(
            [&] {
                return fill_liquid_mesh(
                    pose, switching_target, grid, std::nullopt, {}, std::nullopt);
            },
            LIQUID_RENDER_VERTEX_COUNT);
        checkSwitches([&] { return fill_sheet_mesh(frame, switching_target, false, 1.F); },
            SHEET_VERTEX_COUNT);
        checkSwitches(
            [&] {
                return fill_liquid_mesh(
                    pose, switching_target, grid, std::nullopt, {}, std::nullopt);
            },
            LIQUID_RENDER_VERTEX_COUNT);
    }
    return g_failures == 0 ? 0 : 1;
}
