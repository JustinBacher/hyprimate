#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <ranges>
#include <span>
#include <vector>

#include "hm_math.h"
#include "window/swarm/Swarm.hpp"
#include "window/swarm/SwarmMeshData.hpp"
#include "window/swarm/SwarmSprite.hpp"

namespace hyprimate {
    namespace swarm_geometry {
        inline constexpr int FRAME_PX = 192;
        inline constexpr int GUTTER_PX = 2;
        inline constexpr int CELL_PX = FRAME_PX + (2 * GUTTER_PX);
        inline constexpr int SHAPE_CELLS = 2;
        inline constexpr double FRAME_MARGIN = 0.5 * GUTTER_PX / FRAME_PX;
        inline constexpr double LAYER_GAP = 2.0;

        inline Box layer_box(const Box &source) {
            const double leftEdge = std::floor(source.x);
            const double topEdge = std::floor(source.y);
            return Box{leftEdge,
                topEdge,
                std::ceil(source.x + source.w) - leftEdge,
                std::ceil(source.y + source.h) - topEdge};
        }

        inline Vec2 layer_size(const Box &source) {
            const Box box = layer_box(source);
            return Vec2{(2.0 * box.w) + LAYER_GAP, box.h};
        }

        template <typename Vertex>
        void push_quad(std::vector<Vertex> &out,
            const Vertex &top_left,
            const Vertex &bottom_left,
            const Vertex &top_right,
            const Vertex &bottom_right) {
            out.push_back(top_left);
            out.push_back(bottom_left);
            out.push_back(top_right);
            out.push_back(top_right);
            out.push_back(bottom_left);
            out.push_back(bottom_right);
        }

        template <typename Vertex>
        void push_rect(std::vector<Vertex> &out,
            double left,
            double top,
            double right,
            double bottom,
            double left_u,
            double top_v,
            double right_u,
            double bottom_v) {
            const auto vertex = [](double pos_x, double pos_y, double tex_u, double tex_v) {
                return Vertex{
                    .x = static_cast<float>(pos_x),
                    .y = static_cast<float>(pos_y),
                    .u = static_cast<float>(tex_u),
                    .v = static_cast<float>(tex_v),
                };
            };
            push_quad(out,
                vertex(left, top, left_u, top_v),
                vertex(left, bottom, left_u, bottom_v),
                vertex(right, top, right_u, top_v),
                vertex(right, bottom, right_u, bottom_v));
        }

        struct SMaskPoint {
            double x = 0.0, y = 0.0, u = 0.0, v = 0.0;
        };

        struct PolygonPointCount {
            std::size_t value;
        };

        // Clips a convex polygon of `count` points to an axis-aligned box, in place, carrying its
        // texture coordinates along. Returns the new count; a quad clipped to a box has at most
        // eight points.
        inline std::size_t clip_to_box(std::array<SMaskPoint, 8> &polygon,
            PolygonPointCount initial_count,
            double left,
            double top,
            double right,
            double bottom) {
            std::size_t count = initial_count.value;
            const auto pass = [&](bool along_x, double limit, bool keep_below) {
                std::array<SMaskPoint, 8> kept;
                std::size_t kept_count = 0;
                auto kept_it = std::span{kept}.begin();
                const auto value = [&](const SMaskPoint &point) {
                    return along_x ? point.x : point.y;
                };
                const auto inside = [&](const SMaskPoint &point) {
                    return keep_below ? value(point) <= limit : value(point) >= limit;
                };
                const auto points = std::span(polygon).first(count);
                for (auto point = points.begin(); point != points.end(); ++point) {
                    const SMaskPoint &start_point = *point;
                    const auto nextPoint = std::next(point);
                    const SMaskPoint &end_point =
                        nextPoint == points.end() ? points.front() : *nextPoint;
                    if (inside(start_point) && kept_count < kept.size()) {
                        *kept_it++ = start_point;
                        ++kept_count;
                    }
                    if (inside(start_point) != inside(end_point) && kept_count < kept.size()) {
                        const double fraction =
                            (limit - value(start_point)) / (value(end_point) - value(start_point));
                        *kept_it++ = {
                            .x = start_point.x + ((end_point.x - start_point.x) * fraction),
                            .y = start_point.y + ((end_point.y - start_point.y) * fraction),
                            .u = start_point.u + ((end_point.u - start_point.u) * fraction),
                            .v = start_point.v + ((end_point.v - start_point.v) * fraction),
                        };
                        ++kept_count;
                    }
                }
                polygon = kept;
                count = kept_count;
            };
            pass(true, left, false);
            pass(true, right, true);
            pass(false, top, false);
            pass(false, bottom, true);
            return count;
        }
        inline bool standing(const SwarmAgent &agent) {
            return agent.docked && agent.turn <= 0.0;
        }

        inline bool visible_standing(const SwarmAgent &agent) {
            return agent.visible && standing(agent);
        }

        inline double silhouette_angle(const SwarmAgent &agent, double forward) {
            return hyprimate::sprite_rotation(agent.heading, forward, 1.0) -
                   hyprimate::sprite_rotation(agent.heading, agent.rest, agent.turn);
        }

        inline double piece_angle(const SwarmAgent &agent) {
            return hyprimate::sprite_rotation(agent.heading, agent.rest, agent.turn);
        }

        struct ProjectedTile {
            double left, top, right, bottom;
            Vec2 home;
        };

        inline ProjectedTile project_tile(const SwarmAgent &agent, const Box &source, Vec2 scale) {
            return {source.x + agent.tile.x * scale.x,
                source.y + agent.tile.y * scale.y,
                source.x + (agent.tile.x + agent.tile.w) * scale.x,
                source.y + (agent.tile.y + agent.tile.h) * scale.y,
                {source.x + agent.home.x * scale.x, source.y + agent.home.y * scale.y}};
        }

        inline SwarmSurfaceBody standing_body(const ProjectedTile &tile,
            const Box &layer,
            double lock,
            double core,
            double max_corner) {
            const double blend = lock * lock * (3.0 - 2.0 * lock);
            const double halfW = (tile.right - tile.left) * 0.5;
            const double halfH = (tile.bottom - tile.top) * 0.5;
            const double corner = std::min({halfW, halfH, max_corner});
            return {
                .centre_x = static_cast<float>(
                    std::lerp(tile.home.x, (tile.left + tile.right) * 0.5, blend) - layer.x),
                .centre_y = static_cast<float>(
                    std::lerp(tile.home.y, (tile.top + tile.bottom) * 0.5, blend) - layer.y),
                .half_width = static_cast<float>(std::lerp(core, halfW, blend)),
                .half_height = static_cast<float>(std::lerp(core, halfH, blend)),
                .corner_radius = static_cast<float>(std::lerp(core, corner, blend)),
            };
        }

        struct CornerCut {
            double left, top, right, bottom;
            double left_u, top_v, right_u, bottom_v;
        };

        inline CornerCut walking_corner(const ProjectedTile &tile,
            unsigned corner,
            double radius,
            int frames,
            double atlas_width) {
            const bool right = (corner & 1U) != 0;
            const bool bottom = (corner & 2U) != 0;
            const double outerX = right ? tile.right : tile.left;
            const double innerX = right ? tile.right - radius : tile.left + radius;
            const double outerY = bottom ? tile.bottom : tile.top;
            const double innerY = bottom ? tile.bottom - radius : tile.top + radius;
            const double discU = (frames + 1.5) * CELL_PX / atlas_width;
            const double radiusU = 0.5 * FRAME_PX / atlas_width;
            const double radiusV = 0.5 * FRAME_PX / CELL_PX;
            const double outerU = discU + (right ? radiusU : -radiusU);
            const double outerV = 0.5 + (bottom ? radiusV : -radiusV);
            return {std::min(outerX, innerX),
                std::min(outerY, innerY),
                std::max(outerX, innerX),
                std::max(outerY, innerY),
                right ? discU : outerU,
                bottom ? 0.5 : outerV,
                right ? outerU : discU,
                bottom ? outerV : 0.5};
        }

        struct LayerFrame {
            Box box;
            Box output;
            double scale_x;
            double scale_y;
            double unit;
            double width;
            double standing_at;
            double atlas_width;
            double solid_u;
            double left_u;
            double right_u;
            double top_v;
            double bottom_v;

            double layer_x(double pos_x, bool standing) const {
                return (pos_x - box.x + (standing ? standing_at : 0.0)) / width;
            }
            double layer_y(double pos_y) const {
                return (pos_y - box.y) / box.h;
            }
            double output_x(double pos_x) const {
                return (pos_x - output.x) / output.w;
            }
            double output_y(double pos_y) const {
                return (pos_y - output.y) / output.h;
            }
        };

        inline LayerFrame layer_frame(const Box &source,
            Vec2 size,
            const Box &output,
            int frames,
            Vec2 texture_origin,
            Vec2 texture_size) {
            const Box box = layer_box(source);
            const double scaleX = source.w / size.x;
            const double scaleY = source.h / size.y;
            const double atlasWidth = (frames + SHAPE_CELLS) * CELL_PX;
            return {
                .box = box,
                .output = output,
                .scale_x = scaleX,
                .scale_y = scaleY,
                .unit = std::min(scaleX, scaleY),
                .width = (2.0 * box.w) + LAYER_GAP,
                .standing_at = box.w + LAYER_GAP,
                .atlas_width = atlasWidth,
                .solid_u = (frames + 0.5) * CELL_PX / atlasWidth,
                .left_u = (box.x - texture_origin.x) / texture_size.x,
                .right_u = (box.x + box.w - texture_origin.x) / texture_size.x,
                .top_v = (box.y - texture_origin.y) / texture_size.y,
                .bottom_v = (box.y + box.h - texture_origin.y) / texture_size.y,
            };
        }

        enum class RotationKind { Silhouette, Piece };
        struct Rotation {
            double cosine, sine;
        };
        struct NativeRotation {
            Rotation operator()(const SwarmAgent &agent, RotationKind kind, double forward) const {
                const double angle = kind == RotationKind::Silhouette
                                         ? silhouette_angle(agent, forward)
                                         : piece_angle(agent);
                const double cosine = hm_cos(angle);
                const double sine = hm_sin(angle);
                return {cosine, sine};
            }
        };

        // NOLINTNEXTLINE(readability-function-cognitive-complexity): Preserve hot geometry
        // traversal, clipping and FP order.
        template <typename Vertex, typename RotationProvider = NativeRotation>
        void fill(const Swarm &swarm,
            std::span<const SpriteFrame> frames,
            double forward,
            double stride,
            double core_share,
            const Box &source,
            const Box &output,
            Vec2 texture_origin,
            Vec2 texture_size,
            SwarmMeshes<Vertex> &meshes,
            RotationProvider &&rotations = RotationProvider{}) {
            meshes.mask.clear();
            meshes.creatures.clear();
            meshes.walking_cut.clear();
            meshes.content.clear();
            meshes.pieces.clear();
            meshes.bodies.clear();
            meshes.standing_at = 0.0;
            meshes.smoothing_radius = 0.0;
            meshes.corner_radius = 0.0;

            const auto agentsValue = swarm.agents();
            const Vec2 sizeValue = swarm.size();
            const int framesValue = static_cast<int>(frames.size());
            if (agentsValue.empty() || framesValue == 0 || !(sizeValue.x > 0.0) ||
                !(sizeValue.y > 0.0) || source.empty() || output.empty()) {
                return;
            }

            const LayerFrame frameValue =
                layer_frame(source, sizeValue, output, framesValue, texture_origin, texture_size);
            const Box boxValue = frameValue.box;
            const double scaleX = frameValue.scale_x;
            const double scaleY = frameValue.scale_y;
            const double unitValue = frameValue.unit;
            // The layer: walking creatures in its left half, everything standing in the window in
            // its right.
            const double widthValue = frameValue.width;
            const double standingAt = frameValue.standing_at;
            const double atlasW = frameValue.atlas_width;
            const double solidU = frameValue.solid_u;
            meshes.standing_at = standingAt;

            // Layer and output coordinates of a device-px point.
            const auto layerX = [&](double pos_x, bool standing) {
                return frameValue.layer_x(pos_x, standing);
            };
            const auto layerY = [&](double pos_y) { return frameValue.layer_y(pos_y); };
            const auto outputX = [&](double pos_x) { return frameValue.output_x(pos_x); };
            const auto outputY = [&](double pos_y) { return frameValue.output_y(pos_y); };

            // The window, once under each half.
            push_rect(meshes.content,
                0.0,
                0.0,
                boxValue.w / widthValue,
                1.0,
                frameValue.left_u,
                frameValue.top_v,
                frameValue.right_u,
                frameValue.bottom_v);
            push_rect(meshes.content,
                standingAt / widthValue,
                0.0,
                1.0,
                1.0,
                frameValue.left_u,
                frameValue.top_v,
                frameValue.right_u,
                frameValue.bottom_v);

            // An agent stands in the window once it is home and has swung round; until then it is a
            // walking piece.
            const bool hasStanding = std::ranges::any_of(agentsValue, visible_standing);
            if (hasStanding && swarm.rounding() > 0.0) {
                const auto smallest =
                    std::ranges::min_element(agentsValue, {}, &hyprimate::SwarmAgent::fit);
                // Keep joins smooth from the first detachment. Only the outer rounding relaxes;
                // shrinking the union length would briefly cut square holes around departing
                // agents.
                meshes.smoothing_radius = std::min(20.0, 0.4 * smallest->fit * unitValue);
                meshes.corner_radius = hyprimate::K_SWARM_SURFACE_CORNER_SCALE *
                                       meshes.smoothing_radius * swarm.rounding();
                meshes.bodies.reserve(agentsValue.size());
            }
            // What stands in the window is drawn first and in one piece, so it has no seams; the
            // walkers go over it.
            if (hasStanding) {
                push_rect(meshes.pieces,
                    outputX(boxValue.x),
                    outputY(boxValue.y),
                    outputX(boxValue.x + boxValue.w),
                    outputY(boxValue.y + boxValue.h),
                    standingAt / widthValue,
                    0.0,
                    1.0,
                    1.0);
            }

            for (const hyprimate::SwarmAgent &creature_agent : agentsValue) {
                const auto tile = project_tile(creature_agent, source, {scaleX, scaleY});
                const auto &[tileLeft, tileTop, tileRight, tileBottom, homeValue] = tile;
                const auto [homeX, homeY] = homeValue;
                const bool stands = standing(creature_agent);

                if (!creature_agent.visible) {
                    continue;
                }

                // The silhouette keeps its travel heading while the carried tile straightens
                // beneath it. Counter-rotate the mask by the piece transform, including throughout
                // docking.
                const auto silhouette = [&](std::vector<Vertex> &out, double lock) {
                    const int frameIndex = hyprimate::walk_frame(
                        creature_agent.walk, stride * 2.0 * creature_agent.fit, framesValue);
                    const auto &frame = frames[static_cast<std::size_t>(frameIndex)];
                    const double side = sprite_size(frame,
                        hyprimate::SpriteFit{creature_agent.fit * unitValue},
                        hyprimate::SpriteCover{creature_agent.reach * std::max(scaleX, scaleY)},
                        hyprimate::SpriteLock{lock});
                    const auto [facing_cos, facing_sin] =
                        rotations(creature_agent, RotationKind::Silhouette, forward);
                    // Where a point of the frame lands: the creature's body on the tile's home,
                    // turned about it.
                    const auto framePoint = [&](double frame_x, double frame_y) {
                        const double offsetX = (frame_x - frame.centre.x) * side;
                        const double offsetY = (frame_y - frame.centre.y) * side;
                        return SMaskPoint{
                            .x = homeX + (offsetX * facing_cos) - (offsetY * facing_sin),
                            .y = homeY + (offsetX * facing_sin) + (offsetY * facing_cos),
                            .u = ((frameIndex * CELL_PX) + GUTTER_PX + (frame_x * FRAME_PX)) /
                                 atlasW,
                            .v = (GUTTER_PX + (frame_y * FRAME_PX)) / CELL_PX,
                        };
                    };
                    const double low = -FRAME_MARGIN;
                    const double high = 1.0 + FRAME_MARGIN;
                    std::array<SMaskPoint, 8> polygon{
                        framePoint(low, low),
                        framePoint(high, low),
                        framePoint(high, high),
                        framePoint(low, high),
                    };
                    const std::size_t points = side > 0.0 ? clip_to_box(polygon,
                                                                PolygonPointCount{4},
                                                                tileLeft,
                                                                tileTop,
                                                                tileRight,
                                                                tileBottom)
                                                          : 0;
                    const auto vertex = [&](const SMaskPoint &point) {
                        return Vertex{
                            .x = static_cast<float>(layerX(point.x, stands)),
                            .y = static_cast<float>(layerY(point.y)),
                            .u = static_cast<float>(point.u),
                            .v = static_cast<float>(point.v),
                        };
                    };
                    auto point = std::span{polygon}.begin();
                    for (std::size_t i = 1; i + 1 < points; ++i) {
                        ++point;
                        out.push_back(vertex(polygon.front()));
                        out.push_back(vertex(*point));
                        out.push_back(vertex(*std::next(point)));
                    }
                };
                if (creature_agent.lock >= 1.0) {
                    push_rect(meshes.mask,
                        layerX(tileLeft, stands),
                        layerY(tileTop),
                        layerX(tileRight, stands),
                        layerY(tileBottom),
                        solidU,
                        0.5,
                        solidU,
                        0.5);
                } else if (stands) {
                    silhouette(meshes.creatures, 0.0);
                } else {
                    silhouette(meshes.mask, creature_agent.lock);
                }

                if (stands) {
                    if (creature_agent.lock > 0.0 && meshes.smoothing_radius > 0.0) {
                        // Grow a stable body, not the sprite's raster outline. Gait frames stay on
                        // top until engulfed, without changing the mass's contour as their limbs
                        // move.
                        meshes.bodies.push_back(standing_body(tile,
                            boxValue,
                            creature_agent.lock,
                            core_share * creature_agent.fit * unitValue,
                            meshes.corner_radius));
                    }
                    continue;
                }

                // Detached pieces are rounded on their own; only the standing mass uses union
                // smoothing. This keeps a closing tile from briefly becoming a sharp rectangle
                // before its sprite shrinks away from the tile's boundaries.
                if (creature_agent.lock > 0.0) {
                    const double radius = creature_agent.fit * unitValue;
                    for (unsigned corner = 0; corner < 4; ++corner) {
                        const auto cut = walking_corner(tile, corner, radius, framesValue, atlasW);
                        push_rect(meshes.walking_cut,
                            layerX(cut.left, false),
                            layerY(cut.top),
                            layerX(cut.right, false),
                            layerY(cut.bottom),
                            cut.left_u,
                            cut.top_v,
                            cut.right_u,
                            cut.bottom_v);
                    }
                }

                // Piece: the tile, carried to where its agent is and turned about its home.
                const double shiftX = (creature_agent.position.x - creature_agent.home.x) * scaleX;
                const double shiftY = (creature_agent.position.y - creature_agent.home.y) * scaleY;
                const auto [angle_cos, angle_sin] =
                    rotations(creature_agent, RotationKind::Piece, forward);
                const auto piece = [&](double pos_x, double pos_y) {
                    return Vertex{
                        .x = static_cast<float>(
                            outputX(homeX + shiftX + ((pos_x - homeX) * angle_cos) -
                                    ((pos_y - homeY) * angle_sin))),
                        .y = static_cast<float>(
                            outputY(homeY + shiftY + ((pos_x - homeX) * angle_sin) +
                                    ((pos_y - homeY) * angle_cos))),
                        .u = static_cast<float>(layerX(pos_x, false)),
                        .v = static_cast<float>(layerY(pos_y)),
                    };
                };
                push_quad(meshes.pieces,
                    piece(tileLeft, tileTop),
                    piece(tileLeft, tileBottom),
                    piece(tileRight, tileTop),
                    piece(tileRight, tileBottom));
            }
        }
    }  // namespace swarm_geometry
}  // namespace hyprimate
