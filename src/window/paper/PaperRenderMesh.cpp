#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <new>
#include <numeric>
#include <stdexcept>
#include <tuple>

#include "window/paper/PaperRenderMesh.hpp"
#include "window/paper/PaperRenderMeshMath.hpp"

namespace {
    using namespace paper_render_mesh_math;
    double segment_distance(Vec3 point, Vec3 begin, Vec3 end) {
        const auto edge = subtract(end, begin);
        const double length = dot(edge, edge);
        const double param =
            length > 1e-24 ? std::clamp(dot(subtract(point, begin), edge) / length, 0.0, 1.0) : 0;
        const auto delta = subtract(point, add(begin, scale(edge, param)));
        return dot(delta, delta);
    }
    double triangle_distance(Vec3 point, Vec3 first, Vec3 second, Vec3 third) {
        const auto edgeA = subtract(second, first), edgeB = subtract(third, first);
        const auto normal = cross(edgeA, edgeB);
        const double area = dot(normal, normal);
        if (area > 1e-24) {
            const double height = dot(subtract(point, first), normal) / area;
            const auto projected = subtract(point, scale(normal, height));
            const auto relative = subtract(projected, first);
            const double aa = dot(edgeA, edgeA), ab = dot(edgeA, edgeB), bb = dot(edgeB, edgeB);
            const double ra = dot(relative, edgeA), rb = dot(relative, edgeB);
            const double denominator = aa * bb - ab * ab;
            const double u = (bb * ra - ab * rb) / denominator,
                         v = (aa * rb - ab * ra) / denominator;
            if (u >= 0 && v >= 0 && u + v <= 1) return height * height * area;
        }
        return std::min({segment_distance(point, first, second),
            segment_distance(point, second, third),
            segment_distance(point, third, first)});
    }
    Vec3 normal(const SPaperVertex &vertex) {
        return {vertex.nx, vertex.ny, vertex.nz};
    }
    SPaperVertex midpoint(const SPaperVertex &first, const SPaperVertex &second, Vec3 point) {
        const auto normalValue = normalized(add(normal(first), normal(second)));
        return {static_cast<float>(point.x),
            static_cast<float>(point.y),
            static_cast<float>(point.z),
            (first.u + second.u) * .5F,
            (first.v + second.v) * .5F,
            static_cast<float>(normalValue.x),
            static_cast<float>(normalValue.y),
            static_cast<float>(normalValue.z)};
    }
    bool finite(Vec3 p) {
        return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
    }
    bool finite(hyprimate::Vec2 p) {
        return std::isfinite(p.x) && std::isfinite(p.y);
    }
    double transmission(
        const hyprimate::PaperSurface &surface, std::size_t edge, std::size_t other_edge) {
        const double creaseValue =
            std::clamp(static_cast<double>(std::max(surface.faces[edge / 3].crease[edge % 3],
                           surface.faces[other_edge / 3].crease[other_edge % 3])),
                0.0,
                1.0);
        return 1 - hyprimate::smoothstep(0, 1, creaseValue);
    }
}  // namespace

void CPaperRenderMesh::topology(const hyprimate::PaperSurface &surface) {
    // Invalidate before any allocating mutation: a failed rebuild must never hit
    // the previous key with partially replaced adjacency on the next frame.
    m_faces.clear();
    const auto count = surface.faces.size() * 3;
    m_neighbors.assign(count, std::array<Neighbor, 2>{});
    m_heads.assign(surface.points.size(), SIZE_MAX);
    m_next.resize(count);
    for (std::size_t face = 0; face < surface.faces.size(); ++face)
        for (std::size_t corner = 0; corner < 3; ++corner) {
            const auto index = face * 3 + corner;
            const auto vertexValue = surface.faces[face].vertex[corner];
            m_next[index] = m_heads[vertexValue];
            m_heads[vertexValue] = index;
        }
    m_edges.clear();
    m_edges.reserve(count);
    for (std::size_t f = 0; f < surface.faces.size(); ++f) {
        const auto &face_value = surface.faces[f];
        for (std::size_t e = 0; e < 3; ++e) {
            auto a = face_value.vertex[e], b = face_value.vertex[(e + 1) % 3];
            auto first = f * 3 + e, second = f * 3 + (e + 1) % 3;
            if (a > b) {
                std::swap(a, b);
                std::swap(first, second);
            }
            m_edges.push_back({a, b, first, second, f * 3 + e});
        }
    }
    std::ranges::sort(m_edges,
        [](const Edge &a, const Edge &b) { return std::tie(a.a, a.b) < std::tie(b.a, b.b); });
    for (std::size_t begin = 0; begin < m_edges.size();) {
        auto end = begin + 1;
        while (end < m_edges.size() && m_edges[end].a == m_edges[begin].a &&
               m_edges[end].b == m_edges[begin].b)
            ++end;
        // Keep the manifold fan topology independent of crease strength. Per-frame
        // transmission weights, not binary smoothing islands, control its normals.
        if (end - begin == 2) {
            const auto &first_value = m_edges[begin], &second_value = m_edges[begin + 1];
            const auto link =
                [&](std::size_t from, std::size_t to, std::size_t edge, std::size_t other) {
                    auto &neighbors = m_neighbors[from];
                    auto &slot = neighbors[0].corner == SIZE_MAX ? neighbors[0] : neighbors[1];
                    slot = {to, edge, other};
                };
            link(first_value.first, second_value.first, first_value.edge, second_value.edge);
            link(second_value.first, first_value.first, second_value.edge, first_value.edge);
            link(first_value.second, second_value.second, first_value.edge, second_value.edge);
            link(second_value.second, first_value.second, second_value.edge, first_value.edge);
        }
        begin = end;
    }
    m_faces = surface.faces;
}

// WASI builds have no exception runtime: allocation failures trap the guest.
bool CPaperRenderMesh::build(const hyprimate::PaperSurface &surface)
#if !defined(__wasi__)
    try
#endif
{
    if (surface.faces.empty() ||
        surface.faces.size() >
            static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()) / 12)
        return false;
    for (const auto &face_value : surface.faces)
        for (const auto v : face_value.vertex)
            if (v >= surface.points.size()) return false;
    for (const auto &face_value2 : surface.faces)
        for (const auto creaseValue : face_value2.crease)
            if (!std::isfinite(creaseValue)) return false;
    for (const auto &point : surface.points)
        if (!finite(point.position) || !finite(point.uv)) return false;
    bool changed =
        m_faces.size() != surface.faces.size() || m_heads.size() != surface.points.size();
    if (!changed) {
        for (std::size_t f = 0; f < m_faces.size() && !changed; ++f) {
            changed = m_faces[f].vertex != surface.faces[f].vertex;
        }
    }
    if (changed) topology(surface);
    const auto count = surface.faces.size() * 3;
    m_normals.resize(surface.faces.size());
    if (surface.interaction_mesh) {
        m_vertices.resize(count);
    } else {
        m_weights.resize(count);
        m_visited.resize(count);
        m_corners.resize(count);
    }
    for (std::size_t face = 0; face < surface.faces.size(); ++face)
        m_normals[face] = face_normal(surface, face);
    for (std::size_t vertex = 0; vertex < m_heads.size(); ++vertex) {
        m_fan.clear();
        for (auto corner = m_heads[vertex]; corner != SIZE_MAX; corner = m_next[corner])
            m_fan.push_back(corner);
        if (surface.interaction_mesh) {
            const auto normalValue2 = area_weighted_normal(m_fan, m_normals);
            const auto &point_value = surface.points[vertex];
            for (const auto corner : m_fan)
                m_vertices[corner] = {static_cast<float>(point_value.position.x),
                    static_cast<float>(point_value.position.y),
                    static_cast<float>(point_value.position.z),
                    static_cast<float>(point_value.uv.x),
                    static_cast<float>(point_value.uv.y),
                    static_cast<float>(normalValue2.x),
                    static_cast<float>(normalValue2.y),
                    static_cast<float>(normalValue2.z)};
            continue;
        }
        for (const auto source : m_fan) {
            for (const auto corner : m_fan) {
                m_weights[corner] = 0;
                m_visited[corner] = 0;
            }
            m_weights[source] = 1;
            Vec3 accumulated{};
            // Maximum-product paths around the local manifold fan. Valence is small;
            // this avoids heap queues/allocations and gives exact smooth area normals
            // at crease=0 and independent face normals at crease=1.
            for (std::size_t step = 0; step < m_fan.size(); ++step) {
                std::size_t best = SIZE_MAX;
                double weight = 0;
                for (const auto corner : m_fan)
                    if (m_visited[corner] == 0 && m_weights[corner] > weight) {
                        best = corner;
                        weight = m_weights[corner];
                    }
                if (best == SIZE_MAX) break;
                m_visited[best] = 1;
                accumulated = add(accumulated, scale(m_normals[best / 3], weight));
                for (const auto &neighbor : m_neighbors[best]) {
                    if (neighbor.corner == SIZE_MAX) continue;
                    m_weights[neighbor.corner] = std::max(m_weights[neighbor.corner],
                        weight * transmission(surface, neighbor.edge, neighbor.other_edge));
                }
            }
            const auto normalValue2 = normalized(accumulated);
            const auto &point_value2 = surface.points[vertex];
            m_corners[source] = {static_cast<float>(point_value2.position.x),
                static_cast<float>(point_value2.position.y),
                static_cast<float>(point_value2.position.z),
                static_cast<float>(point_value2.uv.x),
                static_cast<float>(point_value2.uv.y),
                static_cast<float>(normalValue2.x),
                static_cast<float>(normalValue2.y),
                static_cast<float>(normalValue2.z)};
        }
    }
    if (!surface.interaction_mesh) reconstruct(surface);
    return true;
}
#if !defined(__wasi__)
catch (const std::bad_alloc &) {
    m_faces.clear();
    return false;
} catch (const std::length_error &) {
    m_faces.clear();
    return false;
}
#endif

std::size_t CPaperRenderMesh::build_bounds(
    const hyprimate::PaperSurface &surface, std::size_t first, std::size_t count) {
    const auto index = m_bounds.size();
    const double inf = std::numeric_limits<double>::infinity();
    Bounds bounds{{inf, inf, inf}, {-inf, -inf, -inf}, first, count, 0, 0};
    for (std::size_t item = first; item < first + count; ++item)
        for (const auto vertex : surface.faces[m_order[item]].vertex) {
            const auto point = surface.points[vertex].position;
            bounds.low.x = std::min(bounds.low.x, point.x);
            bounds.low.y = std::min(bounds.low.y, point.y);
            bounds.low.z = std::min(bounds.low.z, point.z);
            bounds.high.x = std::max(bounds.high.x, point.x);
            bounds.high.y = std::max(bounds.high.y, point.y);
            bounds.high.z = std::max(bounds.high.z, point.z);
        }
    m_bounds.push_back(bounds);
    if (count > 8) {
        const auto span = subtract(bounds.high, bounds.low);
        const int axis = span.x >= span.y && span.x >= span.z ? 0 : (span.y >= span.z ? 1 : 2);
        // Face normals are no longer needed after corners are built; their storage
        // holds the identical centroid sums throughout hierarchy construction.
        const auto coordinate = [&](std::size_t face) {
            const auto centroid = m_normals[face];
            return axis == 0 ? centroid.x : (axis == 1 ? centroid.y : centroid.z);
        };
        const auto half = count / 2;
        std::nth_element(m_order.begin() + static_cast<std::ptrdiff_t>(first),
            m_order.begin() + static_cast<std::ptrdiff_t>(first + half),
            m_order.begin() + static_cast<std::ptrdiff_t>(first + count),
            [&](std::size_t lhs, std::size_t rhs) { return coordinate(lhs) < coordinate(rhs); });
        const auto leftValue = build_bounds(surface, first, half);
        const auto rightValue = build_bounds(surface, first + half, count - half);
        m_bounds[index].left = leftValue;
        m_bounds[index].right = rightValue;
        m_bounds[index].count = 0;
    }
    return index;
}

double CPaperRenderMesh::clearance(const hyprimate::PaperSurface &surface,
    Vec3 point,
    std::uint32_t endpoint_a,
    std::uint32_t endpoint_b,
    double limit,
    std::size_t branch) const {
    const auto &box = m_bounds[branch];
    const Vec3 nearest{std::clamp(point.x, box.low.x, box.high.x),
        std::clamp(point.y, box.low.y, box.high.y),
        std::clamp(point.z, box.low.z, box.high.z)};
    const auto delta = subtract(point, nearest);
    if (dot(delta, delta) >= limit) return limit;
    if (box.count == 0) {
        limit = clearance(surface, point, endpoint_a, endpoint_b, limit, box.left);
        return clearance(surface, point, endpoint_a, endpoint_b, limit, box.right);
    }
    for (std::size_t item = box.first; item < box.first + box.count; ++item) {
        const auto &face = surface.faces[m_order[item]];
        if (std::ranges::find(face.vertex, endpoint_a) != face.vertex.end() ||
            std::ranges::find(face.vertex, endpoint_b) != face.vertex.end())
            continue;
        limit = std::min(limit,
            triangle_distance(point,
                surface.points[face.vertex[0]].position,
                surface.points[face.vertex[1]].position,
                surface.points[face.vertex[2]].position));
    }
    return limit;
}

void CPaperRenderMesh::reconstruct(const hyprimate::PaperSurface &surface) {
    // Most interaction patches are nearly planar. Build the clearance hierarchy only
    // when a genuinely curved edge needs it, not for every flat frame.
    bool bounds_ready = false;
    m_midpoints.resize(surface.faces.size() * 3);
    for (std::size_t begin = 0; begin < m_edges.size();) {
        auto end = begin + 1;
        while (end < m_edges.size() && m_edges[end].a == m_edges[begin].a &&
               m_edges[end].b == m_edges[begin].b)
            ++end;
        const auto &edge_value = m_edges[begin];
        const auto firstValue = surface.points[edge_value.a].position;
        const auto secondValue = surface.points[edge_value.b].position;
        const auto vector = subtract(secondValue, firstValue);
        const double length = std::sqrt(dot(vector, vector));
        const auto middle = scale(add(firstValue, secondValue), .5);
        bool constrained = end - begin > 2;
        double smooth = 1;
        Vec3 normal_a{}, normal_b{};
        double radius = std::min(hyprimate::PAPER_PATCH_BULGE, length * .08);
        for (std::size_t item = begin; item < end; ++item) {
            const auto &record = m_edges[item];
            smooth = std::min(smooth, transmission(surface, record.edge, record.edge));
            normal_a = add(normal_a, normal(m_corners[record.first]));
            normal_b = add(normal_b, normal(m_corners[record.second]));
            const auto faceIndex = record.first / 3;
            const auto &face_value = surface.faces[faceIndex];
            for (const auto vertex : face_value.vertex)
                constrained = constrained || surface.points[vertex].contact;
            Vec3 third = firstValue;
            for (const auto vertex : face_value.vertex)
                if (vertex != edge_value.a && vertex != edge_value.b)
                    third = surface.points[vertex].position;
            // Sliver-safe: a curved edge cannot move far enough to invert a subtriangle.
            const auto area = cross(vector, subtract(third, firstValue));
            if (length > 1e-15)
                radius = std::min(radius, .08 * std::sqrt(dot(area, area)) / length);
        }
        radius *= smooth;
        Vec3 reconstructed = middle;
        if (!constrained && radius > 1e-12) {
            const auto normalA = normalized(normal_a);
            const auto normalB = normalized(normal_b);
            // Cubic PN edge at t=.5. Both incident patches borrow this one position,
            // while a ridge retains independent normals on its two sides.
            auto offset = scale(subtract(scale(normalB, dot(vector, normalB)),
                                    scale(normalA, dot(vector, normalA))),
                .125);
            const double displacement = std::sqrt(dot(offset, offset));
            if (displacement > 1e-12) {
                if (!bounds_ready) {
                    for (std::size_t face = 0; face < surface.faces.size(); ++face) {
                        Vec3 centroid{};
                        for (const auto vertex : surface.faces[face].vertex)
                            centroid = add(centroid, surface.points[vertex].position);
                        m_normals[face] = centroid;
                    }
                    m_order.resize(surface.faces.size());
                    std::iota(m_order.begin(), m_order.end(), std::size_t{0});
                    m_bounds.clear();
                    m_bounds.reserve(surface.faces.size() * 2);
                    (void)build_bounds(surface, 0, surface.faces.size());
                    bounds_ready = true;
                }
                radius = std::min(radius, displacement);
                const double gapSquared =
                    clearance(surface, middle, edge_value.a, edge_value.b, radius * radius * 25);
                radius = std::min(radius, .2 * std::sqrt(gapSquared));
                offset = scale(offset, radius / displacement);
                reconstructed = add(middle, offset);
            }
        }
        for (std::size_t item = begin; item < end; ++item) {
            const auto &record_value = m_edges[item];
            const auto faceValue = record_value.first / 3;
            const auto cornerA = record_value.first % 3;
            const auto cornerB = record_value.second % 3;
            const auto edgeCorner = (cornerA + 1) % 3 == cornerB ? cornerA : cornerB;
            m_midpoints[faceValue * 3 + edgeCorner] = midpoint(
                m_corners[record_value.first], m_corners[record_value.second], reconstructed);
        }
        begin = end;
    }
    m_vertices.resize(surface.faces.size() * 12);
    for (std::size_t face = 0; face < surface.faces.size(); ++face) {
        const auto *corners = m_corners.data() + face * 3;
        const auto *midpoints = m_midpoints.data() + face * 3;
        const std::array patch{corners[0],
            midpoints[0],
            midpoints[2],
            midpoints[0],
            corners[1],
            midpoints[1],
            midpoints[2],
            midpoints[1],
            corners[2],
            midpoints[0],
            midpoints[1],
            midpoints[2]};
        std::copy(patch.begin(),
            patch.end(),
            m_vertices.begin() + static_cast<std::ptrdiff_t>(face * 12));
    }
}
