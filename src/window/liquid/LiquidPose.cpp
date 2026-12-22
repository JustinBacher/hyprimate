#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <mdspan>
#include <optional>
#include <span>

#include "shared/Core.hpp"
#include "window/liquid/EdgeTransition.hpp"
#include "window/liquid/LiquidPose.hpp"

namespace hyprimate {

    namespace {

        using PoseExtents = std::extents<std::size_t, LIQUID_POSE_SAMPLES, LIQUID_POSE_SAMPLES>;
        using PoseView = std::mdspan<Vec2, PoseExtents, std::layout_left>;
        using ConstPoseView = std::mdspan<const Vec2, PoseExtents, std::layout_left>;

        // Half-plane extent in logical px; far larger than any monitor.
        constexpr double HUGE_SPAN = 1.0e6;
        // Grid sizes differing by less than this are the same sampling: device/scale round trips
        // move the size by ulps.
        constexpr double SIZE_TOLERANCE = 1.0e-9;

        // Gain-search constants: a rung is kept while every triangle keeps this much of its gain-0
        // area.
        constexpr double MIN_AREA_FRACTION = 0.2;
        constexpr int GAIN_HALVINGS = 8;

        double triangle_area(Vec2 first, Vec2 second, Vec2 third) {
            return 0.5 * (((second.x - first.x) * (third.y - first.y)) -
                             ((second.y - first.y) * (third.x - first.x)));
        }

        // Window sample offset from the box centre, in logical px, for a sample at rest offset
        // `base` with movement flow `flow` at `gain`. `map` holds the constants for the pose's
        // scaled size and is unused by a box pose. A box-driven open leaves only the movement
        // field: the real window box already is the pop-out. Otherwise (a retained closing
        // snapshot) the pop-out maps the rest box and open_offset shifts it.
        Vec2 sample_offset(const LiquidPose &pose,
            const EdgeTransition::RestMap &map,
            Vec2 base,
            Vec2 flow,
            double gain) {
            if (pose.box_pose) {
                return {.x = base.x + (gain * flow.x), .y = base.y + (gain * flow.y)};
            }
            const Vec2 compensationValue = pose.compensation;
            const Vec2 mapped = map.map({
                .x = (base.x + (gain * flow.x)) * compensationValue.x,
                .y = (base.y + (gain * flow.y)) * compensationValue.y,
            });
            return {.x = mapped.x + pose.open_offset.x, .y = mapped.y + pose.open_offset.y};
        }

        struct VisibleAxis {
            double edge;
            double inward;
        };

        struct VisibleSpan {
            double lo;
            double hi;
        };

        // Span along one axis of the visible half-plane: the screen side of the edge line.
        VisibleSpan visible_span(VisibleAxis axis) noexcept {
            if (axis.inward > 0.0) {
                return {.lo = axis.edge, .hi = axis.edge + HUGE_SPAN};
            }
            if (axis.inward < 0.0) {
                return {.lo = axis.edge - HUGE_SPAN, .hi = axis.edge};
            }
            return {.lo = axis.edge - HUGE_SPAN, .hi = axis.edge + HUGE_SPAN};
        }

    }  // namespace

    Vec2 liquid_edge_point(const LiquidPose &pose, double tangent, double n) {
        const Vec2 position = edge_point(pose.transition.get().frame(), tangent, n);
        return {.x = position.x + pose.open_offset.x, .y = position.y + pose.open_offset.y};
    }

    void refresh_liquid_pose_grid(const LiquidPose &pose, Vec2 size, LiquidPoseGrid &grid) {
        if (!grid.stale && std::abs(grid.size.x - size.x) <= SIZE_TOLERANCE &&
            std::abs(grid.size.y - size.y) <= SIZE_TOLERANCE) {
            return;
        }

        const Vec2 compensationValue = pose.compensation;
        const EdgeTransition::RestMap map = pose.transition.get().rest_map(
            {.x = size.x * compensationValue.x, .y = size.y * compensationValue.y});
        for (int j = 0; j < LIQUID_POSE_SAMPLES; ++j) {
            const auto row = std::span{grid.offsets}.subspan(
                static_cast<std::size_t>(j) * LIQUID_POSE_SAMPLES, LIQUID_POSE_SAMPLES);
            auto sample = row.begin();
            for (int i = 0; i < LIQUID_POSE_SAMPLES; ++i) {
                const double texU = static_cast<double>(i) / LIQUID_RENDER_CELLS;
                const double texV = static_cast<double>(j) / LIQUID_RENDER_CELLS;
                const Vec2 base{.x = (texU - 0.5) * size.x, .y = (texV - 0.5) * size.y};
                *sample++ = sample_offset(pose,
                    map,
                    base,
                    pose.mesh.get().sample_displacement(texU, texV),
                    pose.displacement_gain);
            }
        }
        grid.size = size;
        grid.stale = false;
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): Preserve gain ladder and FP order
    // without moving the large scratch arrays.
    double fit_liquid_pose_gain(const LiquidPose &pose, Vec2 rest_size, LiquidPoseGrid *grid) {
        // Only an accepted field reaches the grid; any other outcome leaves the grid to be rebuilt
        // lazily.
        const auto settle = [grid](double gain) {
            if (grid) {
                grid->invalidate();
            }
            return gain;
        };
        const EdgeTransition &transition = pose.transition.get();
        if (!transition.active() || pose.mesh.get().settled()) {
            return settle(1.0);
        }
        const Vec2 compensationValue = pose.compensation;
        if (!std::isfinite(rest_size.x) || !std::isfinite(rest_size.y) ||
            !std::isfinite(compensationValue.x) || !std::isfinite(compensationValue.y) ||
            rest_size.x <= 0.0 || rest_size.y <= 0.0 || compensationValue.x <= 0.0 ||
            compensationValue.y <= 0.0) {
            return settle(0.0);
        }

        // Same composition as the renderer: the displayed sample is map(((u-0.5)*S + g*d) * c,
        // S*c).
        const EdgeTransition::RestMap map = transition.rest_map(
            {.x = rest_size.x * compensationValue.x, .y = rest_size.y * compensationValue.y});
        constexpr int kSide = LIQUID_POSE_SAMPLES;
        constexpr int kVertices = kSide * kSide;
        std::array<Vec2, kVertices> base{};
        std::array<Vec2, kVertices> flow{};
        std::array<Vec2, kVertices> map_only{};
        std::array<Vec2, kVertices> moved{};
        const PoseView baseGrid{base.data()};
        const PoseView flowGrid{flow.data()};
        const PoseView mapOnlyGrid{map_only.data()};
        const ConstPoseView baseValues{base.data()};
        const ConstPoseView flowValues{flow.data()};
        for (int j = 0; j < kSide; ++j) {
            for (int i = 0; i < kSide; ++i) {
                const double texU = static_cast<double>(i) / LIQUID_RENDER_CELLS;
                const double texV = static_cast<double>(j) / LIQUID_RENDER_CELLS;
                baseGrid[i, j] = {
                    .x = (texU - 0.5) * rest_size.x,
                    .y = (texV - 0.5) * rest_size.y,
                };
                flowGrid[i, j] = pose.mesh.get().sample_displacement(texU, texV);
                mapOnlyGrid[i, j] =
                    sample_offset(pose, map, baseValues[i, j], flowValues[i, j], 0.0);
            }
        }

        // Every triangle keeps MIN_AREA_FRACTION of its gain-0 area.
        const auto keepsArea = [&](const std::array<Vec2, kVertices> &field) {
            for (int j = 0; j + 1 < kSide; ++j) {
                for (int i = 0; i + 1 < kSide; ++i) {
                    const int p00 = (j * kSide) + i;
                    const int p10 = p00 + 1;
                    const int p01 = p00 + kSide;
                    const int p11 = p01 + 1;
                    const std::array tris{std::array{p00, p10, p01}, std::array{p10, p11, p01}};
                    for (const auto &tri_indices : tris) {
                        const double before = triangle_area(map_only[std::get<0>(tri_indices)],
                            map_only[std::get<1>(tri_indices)],
                            map_only[std::get<2>(tri_indices)]);
                        if (!(before > 0.0)) {
                            continue;  // degenerate at rest: nothing to keep
                        }
                        const double after = triangle_area(field[std::get<0>(tri_indices)],
                            field[std::get<1>(tri_indices)],
                            field[std::get<2>(tri_indices)]);
                        if (!(after >= MIN_AREA_FRACTION * before)) {
                            return false;
                        }
                    }
                }
            }
            return true;
        };
        // The grid's offsets are exactly this field at `gain`.
        const auto publish = [grid, &rest_size](
                                 const std::array<Vec2, kVertices> &field, double gain) {
            if (grid) {
                grid->offsets = field;
                grid->size = rest_size;
                grid->stale = false;
            }
            return gain;
        };
        for (int halving = 0; halving <= GAIN_HALVINGS; ++halving) {
            const double gainValue = std::ldexp(1.0, -halving);
            const auto *base_sample = base.data();
            const auto *flow_sample = flow.data();
            for (auto &sample : moved) {
                sample = sample_offset(pose, map, *base_sample++, *flow_sample++, gainValue);
            }
            if (keepsArea(moved)) {
                return publish(moved, gainValue);
            }
        }
        return publish(map_only, 0.0);
    }

    void advance_liquid_pose(LiquidMesh &mesh,
        EdgeTransition &transition,
        LiquidPoseGrid &grid,
        double elapsed,
        Vec2 size,
        LiquidStrength strength,
        LiquidDrive drive) {
        grid.invalidate();
        transition.advance(elapsed);
        // Drained every frame so travel never accumulates while drive is 0.
        const Vec2 travel = transition.take_travel();
        const double share = std::isfinite(drive.value) ? std::clamp(drive.value, 0.0, 1.0) : 0.0;
        if (share > 0.0 && (travel.x != 0.0 || travel.y != 0.0)) {
            mesh.record_translation(
                {.x = travel.x * share, .y = travel.y * share}, size, strength.value);
        }
        mesh.advance(elapsed, size);
    }

    std::optional<Box> liquid_visible_box(const LiquidPose &pose, const Box &logical_box) {
        if (!pose.transition.get().active()) {
            return std::nullopt;
        }

        const auto &frame = pose.transition.get().frame();
        const Vec2 inwardValue = inward_normal(frame.edge);
        const Vec2 edgeValue = liquid_edge_point(pose, 0.0, 0.0);
        const double edgeX = logical_box.x + (0.5 * logical_box.w) + edgeValue.x;
        const double edgeY = logical_box.y + (0.5 * logical_box.h) + edgeValue.y;

        const VisibleSpan xSpan = visible_span({.edge = edgeX, .inward = inwardValue.x});
        const VisibleSpan ySpan = visible_span({.edge = edgeY, .inward = inwardValue.y});
        return Box{
            .x = xSpan.lo,
            .y = ySpan.lo,
            .w = xSpan.hi - xSpan.lo,
            .h = ySpan.hi - ySpan.lo,
        };
    }

    std::optional<Box> liquid_meniscus_extents(const LiquidPose &pose, const Box &logical_box) {
        const double low = pose.transition.get().meniscus_low();
        const double high = pose.transition.get().meniscus_high();
        const double peak = pose.transition.get().meniscus_peak();
        if (!(peak > 0.0) || !(high > low)) {
            return std::nullopt;
        }

        const double centreX = logical_box.x + (0.5 * logical_box.w);
        const double centreY = logical_box.y + (0.5 * logical_box.h);
        double min_x = std::numeric_limits<double>::max();
        double min_y = std::numeric_limits<double>::max();
        double max_x = std::numeric_limits<double>::lowest();
        double max_y = std::numeric_limits<double>::lowest();
        for (const double tangent : {low, high}) {
            for (const double normal : {-LIQUID_BEHIND_EDGE, peak}) {
                const Vec2 position = liquid_edge_point(pose, tangent, normal);
                min_x = std::min(min_x, centreX + position.x);
                min_y = std::min(min_y, centreY + position.y);
                max_x = std::max(max_x, centreX + position.x);
                max_y = std::max(max_y, centreY + position.y);
            }
        }
        return Box{.x = min_x, .y = min_y, .w = max_x - min_x, .h = max_y - min_y};
    }

    Box liquid_render_extents(
        const LiquidPose &pose, const Box &logical_box, LiquidPoseGrid &grid) {
        return liquid_render_extents(
            pose, logical_box, grid, liquid_mesh_geometry(pose, logical_box), nullptr);
    }

    Box liquid_render_extents(const LiquidPose &pose,
        const Box &logical_box,
        LiquidPoseGrid &grid,
        const LiquidMeshGeometry &geometry,
        Box *surface) {
        const Vec2 size{.x = logical_box.w, .y = logical_box.h};
        refresh_liquid_pose_grid(pose, size, grid);

        const double centreX = logical_box.x + (0.5 * logical_box.w);
        const double centreY = logical_box.y + (0.5 * logical_box.h);

        // Only displayed samples and the meniscus contribute; the undeformed box is not part of the
        // canvas.
        double min_x = std::numeric_limits<double>::max();
        double min_y = std::numeric_limits<double>::max();
        double max_x = std::numeric_limits<double>::lowest();
        double max_y = std::numeric_limits<double>::lowest();
        for (const Vec2 offset : grid.offsets) {
            min_x = std::min(min_x, centreX + offset.x);
            min_y = std::min(min_y, centreY + offset.y);
            max_x = std::max(max_x, centreX + offset.x);
            max_y = std::max(max_y, centreY + offset.y);
        }

        if (surface) {
            *surface = {.x = min_x, .y = min_y, .w = max_x - min_x, .h = max_y - min_y};
        }
        if (const auto &meniscus_value = geometry.meniscus) {
            min_x = std::min(min_x, meniscus_value->x);
            min_y = std::min(min_y, meniscus_value->y);
            max_x = std::max(max_x, meniscus_value->x + meniscus_value->w);
            max_y = std::max(max_y, meniscus_value->y + meniscus_value->h);
        }

        Box extents{.x = min_x, .y = min_y, .w = max_x - min_x, .h = max_y - min_y};
        if (const auto &visible_value = geometry.visible) {
            extents = intersect_boxes(extents, *visible_value);
            if (empty_box(extents)) {
                // Nothing visible yet: a 1 px sliver on the screen side of the edge keeps the
                // damage path valid.
                const Vec2 inward = inward_normal(pose.transition.get().frame().edge);
                const Vec2 edgeValue = liquid_edge_point(pose, 0.0, 0.0);
                extents = Box{
                    .x = centreX + edgeValue.x + inward.x,
                    .y = centreY + edgeValue.y + inward.y,
                    .w = 1.0,
                    .h = 1.0,
                };
            }
        }
        return extents;
    }

    namespace {

        // CBox semantics: a result that is empty on either axis keeps its origin but has both sizes
        // zeroed.
        Box normalise_empty(Box box) noexcept {
            if (box.w <= 0.0 || box.h <= 0.0) {
                box.w = 0.0;
                box.h = 0.0;
            }
            return box;
        }

    }  // namespace

    Box intersect_boxes(const Box &first, const Box &second) noexcept {
        const double minX = std::max(first.x, second.x);
        const double minY = std::max(first.y, second.y);
        return normalise_empty(Box{
            .x = minX,
            .y = minY,
            .w = std::min(first.x + first.w, second.x + second.w) - minX,
            .h = std::min(first.y + first.h, second.y + second.h) - minY,
        });
    }

    void expand_box(Box &box, double padding) noexcept {
        box.x -= padding;
        box.y -= padding;
        box.w += 2.0 * padding;
        box.h += 2.0 * padding;
        box = normalise_empty(box);
    }

    bool empty_box(const Box &box) noexcept {
        return box.w <= 0.0 || box.h <= 0.0;
    }

}  // namespace hyprimate
