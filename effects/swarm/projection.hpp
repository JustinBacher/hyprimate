#pragma once

#include "window/swarm/SwarmGeometry.hpp"

namespace swarm_projection {
    using namespace hyprimate;
    using namespace hyprimate::swarm_geometry;

    struct Vertex {
        float x, y, u, v;
    };
    // Tile rectangle, home-relative tile, fit/cover/frame radii, angle/lock/centre, atlas mapping.
    struct Sprite {
        float rect[4], relative[4], sizing[4], orientation[4], atlas[4];
    };
    struct Rect {
        float rect[4], uv[4];
    };
    // Home-relative tile, normalized destination pivot and angle, layer UV rectangle.
    struct Piece {
        float relative[4], pivot[4], uv[4];
    };
    static_assert(
        sizeof(Vertex) == 16 && sizeof(Sprite) == 80 && sizeof(Rect) == 32 && sizeof(Piece) == 48);

    struct Projection {
        std::vector<Sprite> mask, creatures;
        std::vector<Rect> walking_cut;
        std::vector<Vertex> content;
        std::vector<Piece> pieces;
        std::vector<SwarmSurfaceBody> bodies;
        double standing_at = 0.0, smoothing_radius = 0.0, corner_radius = 0.0;
    };

    void fill(const Swarm &swarm,
        std::span<const SpriteFrame> frames,
        double forward,
        double stride,
        double core_share,
        const hyprimate::Box &source,
        const hyprimate::Box &output,
        Vec2 texture_origin,
        Vec2 texture_size,
        Projection &p) {
        p.mask.clear();
        p.creatures.clear();
        p.walking_cut.clear();
        p.content.clear();
        p.pieces.clear();
        p.bodies.clear();
        p.standing_at = p.smoothing_radius = p.corner_radius = 0.0;
        const auto agents = swarm.agents();
        const Vec2 size = swarm.size();
        const int frameCount = static_cast<int>(frames.size());
        if (agents.empty() || frameCount == 0 || !(size.x > 0.0) || !(size.y > 0.0) ||
            source.empty() || output.empty())
            return;
        const LayerFrame frame =
            layer_frame(source, size, output, frameCount, texture_origin, texture_size);
        const hyprimate::Box box = frame.box;
        const double sx = frame.scale_x, sy = frame.scale_y;
        const double unit = frame.unit, width = frame.width;
        const double standingAt = frame.standing_at;
        const double atlasW = frame.atlas_width;
        const double solidU = frame.solid_u;
        p.standing_at = standingAt;
        const auto lx = [&](double x, bool stands) { return frame.layer_x(x, stands); };
        const auto ly = [&](double y) { return frame.layer_y(y); };
        const auto ox = [&](double x) { return frame.output_x(x); };
        const auto oy = [&](double y) { return frame.output_y(y); };
        const double leftU = frame.left_u;
        const double rightU = frame.right_u;
        const double topV = frame.top_v;
        const double bottomV = frame.bottom_v;
        push_rect(p.content, 0.0, 0.0, box.w / width, 1.0, leftU, topV, rightU, bottomV);
        push_rect(p.content, standingAt / width, 0.0, 1.0, 1.0, leftU, topV, rightU, bottomV);
        const bool hasStanding = std::ranges::any_of(agents, visible_standing);
        if (hasStanding && swarm.rounding() > 0.0) {
            const auto smallest = std::ranges::min_element(agents, {}, &SwarmAgent::fit);
            p.smoothing_radius = std::min(20.0, 0.4 * smallest->fit * unit);
            p.corner_radius = K_SWARM_SURFACE_CORNER_SCALE * p.smoothing_radius * swarm.rounding();
            p.bodies.reserve(agents.size());
        }
        if (hasStanding) {
            p.pieces.push_back({{0.0F, 0.0F, static_cast<float>(box.w), static_cast<float>(box.h)},
                {static_cast<float>(ox(box.x)), static_cast<float>(oy(box.y)), 0.0F, 0.0F},
                {static_cast<float>(standingAt / width), 0.0F, 1.0F, 1.0F}});
        }
        for (const SwarmAgent &a : agents) {
            const auto tile = project_tile(a, source, {sx, sy});
            const auto &[left, top, right, bottom, home] = tile;
            const auto [homeX, homeY] = home;
            const bool stands = standing(a);
            if (!a.visible) continue;
            Sprite sprite{};
            sprite.rect[0] = lx(left, stands);
            sprite.rect[1] = ly(top);
            sprite.rect[2] = lx(right, stands);
            sprite.rect[3] = ly(bottom);
            if (a.lock >= 1.0) {
                sprite.orientation[1] = 1.0F;
                sprite.atlas[0] = solidU;
                p.mask.push_back(sprite);
            } else {
                const int index = walk_frame(a.walk, stride * 2.0 * a.fit, frameCount);
                const auto &frame = frames[static_cast<std::size_t>(index)];
                const double fit = a.fit * unit;
                if (std::isfinite(fit) && fit > 0.0 && std::isfinite(frame.reach) &&
                    frame.reach > 0.0 && std::isfinite(frame.core) && frame.core > 0.0) {
                    sprite.relative[0] = left - homeX;
                    sprite.relative[1] = top - homeY;
                    sprite.relative[2] = right - left;
                    sprite.relative[3] = bottom - top;
                    sprite.sizing[0] = fit;
                    sprite.sizing[1] = a.reach * std::max(sx, sy);
                    sprite.sizing[2] = frame.reach;
                    sprite.sizing[3] = frame.core;
                    sprite.orientation[0] = silhouette_angle(a, forward);
                    sprite.orientation[1] = stands ? 0.0 : a.lock;
                    sprite.orientation[2] = frame.centre.x;
                    sprite.orientation[3] = frame.centre.y;
                    sprite.atlas[0] = (index * CELL_PX + GUTTER_PX) / atlasW;
                    sprite.atlas[1] = FRAME_PX / atlasW;
                    sprite.atlas[2] = static_cast<double>(GUTTER_PX) / CELL_PX;
                    sprite.atlas[3] = static_cast<double>(FRAME_PX) / CELL_PX;
                    (stands ? p.creatures : p.mask).push_back(sprite);
                }
            }
            if (stands) {
                if (a.lock > 0.0 && p.smoothing_radius > 0.0) {
                    p.bodies.push_back(standing_body(
                        tile, box, a.lock, core_share * a.fit * unit, p.corner_radius));
                }
                continue;
            }
            if (a.lock > 0.0) {
                const double radius = a.fit * unit;
                for (unsigned corner = 0; corner < 4; ++corner) {
                    const auto cut = walking_corner(tile, corner, radius, frameCount, atlasW);
                    p.walking_cut.push_back({{static_cast<float>(lx(cut.left, false)),
                                                 static_cast<float>(ly(cut.top)),
                                                 static_cast<float>(lx(cut.right, false)),
                                                 static_cast<float>(ly(cut.bottom))},
                        {static_cast<float>(cut.left_u),
                            static_cast<float>(cut.top_v),
                            static_cast<float>(cut.right_u),
                            static_cast<float>(cut.bottom_v)}});
                }
            }
            const double shiftX = (a.position.x - a.home.x) * sx,
                         shiftY = (a.position.y - a.home.y) * sy;
            p.pieces.push_back({{static_cast<float>(left - homeX),
                                    static_cast<float>(top - homeY),
                                    static_cast<float>(right - homeX),
                                    static_cast<float>(bottom - homeY)},
                {static_cast<float>(ox(homeX + shiftX)),
                    static_cast<float>(oy(homeY + shiftY)),
                    static_cast<float>(piece_angle(a)),
                    0.0F},
                {static_cast<float>(lx(left, false)),
                    static_cast<float>(ly(top)),
                    static_cast<float>(lx(right, false)),
                    static_cast<float>(ly(bottom))}});
        }
    }
}  // namespace swarm_projection
