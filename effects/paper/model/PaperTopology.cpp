#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <utility>

#include "PaperMath.hpp"
#include "PaperTopology.hpp"

namespace hyprimate::paper {
    namespace {
        template <typename Error>
        [[noreturn]] void topology_error(const char *message) {
#if defined(__cpp_exceptions)
            throw Error(message);
#else
            (void)message;
            __builtin_trap();
#endif
        }

        double norm(Vec3 a) {
            return std::sqrt(hyprimate::vec_dot(a, a));
        }
        Vec3 midpoint(Vec3 a, Vec3 b) {
            return hyprimate::vec_scale(hyprimate::vec_add(a, b), 0.5);
        }
        using Key = std::pair<std::uint64_t, std::uint64_t>;
        Key key(std::uint64_t a, std::uint64_t b) {
            return std::minmax(a, b);
        }
        double mass(const std::vector<Node> &nodes) {
            double result = 0;
            for (const auto &n : nodes)
                if (n.inv_mass > 0) result += 1 / n.inv_mass;
            return result;
        }
        Vec3 angular_momentum(
            const std::vector<Node> &nodes, const std::vector<std::uint32_t> &patch) {
            Vec3 result{};
            for (const auto index : patch) {
                const auto &node = nodes[index];
                const auto spin = hyprimate::vec_cross(node.x, node.velocity);
                result.x += spin.x / node.inv_mass;
                result.y += spin.y / node.inv_mass;
                result.z += spin.z / node.inv_mass;
            }
            return result;
        }
        Vec3 patch_momentum(
            const std::vector<Node> &nodes, const std::vector<std::uint32_t> &patch) {
            Vec3 result{};
            for (const auto index : patch) {
                const auto &node = nodes[index];
                result.x += node.velocity.x / node.inv_mass;
                result.y += node.velocity.y / node.inv_mass;
                result.z += node.velocity.z / node.inv_mass;
            }
            return result;
        }
        void conserve_momentum(std::vector<Node> &nodes,
            const std::vector<std::uint32_t> &patch,
            Vec3 linear,
            Vec3 angular) {
            double total = 0;
            Vec3 centre{};
            for (const auto indexValue : patch) {
                const auto &node = nodes[indexValue];
                const double weight = 1 / node.inv_mass;
                total += weight;
                centre.x += node.x.x * weight;
                centre.y += node.x.y * weight;
                centre.z += node.x.z * weight;
            }
            centre.x /= total;
            centre.y /= total;
            centre.z /= total;
            const Vec3 impulse = hyprimate::vec_subtract(linear, patch_momentum(nodes, patch));
            const Vec3 torque = hyprimate::vec_subtract(
                hyprimate::vec_subtract(angular, angular_momentum(nodes, patch)),
                hyprimate::vec_cross(centre, impulse));
            double matrix[3][4]{};
            for (const auto indexValue : patch) {
                const auto &node = nodes[indexValue];
                const auto r = hyprimate::vec_subtract(node.x, centre);
                const double coordinate[3]{r.x, r.y, r.z};
                const double rr = hyprimate::vec_dot(r, r), weightValue = 1 / node.inv_mass;
                for (unsigned row = 0; row < 3; ++row)
                    for (unsigned col = 0; col < 3; ++col)
                        matrix[row][col] += weightValue * ((row == col ? rr : 0) -
                                                              coordinate[row] * coordinate[col]);
            }
            matrix[0][3] = torque.x;
            matrix[1][3] = torque.y;
            matrix[2][3] = torque.z;
            // Pivoted local inertia solve. Null rotational axes of a collapsed line cannot
            // carry angular momentum; leave only those unobservable components at zero.
            double largest = 0;
            for (unsigned row = 0; row < 3; ++row)
                largest = std::max(largest, std::abs(matrix[row][row]));
            std::array<bool, 3> solved{};
            for (unsigned col = 0; col < 3; ++col) {
                unsigned pivot = col;
                for (unsigned row = col + 1; row < 3; ++row)
                    if (std::abs(matrix[row][col]) > std::abs(matrix[pivot][col])) pivot = row;
                if (std::abs(matrix[pivot][col]) <= largest * 1e-12) continue;
                solved[col] = true;
                for (unsigned j = 0; j < 4; ++j) std::swap(matrix[col][j], matrix[pivot][j]);
                const double divisor = matrix[col][col];
                for (unsigned j = col; j < 4; ++j) matrix[col][j] /= divisor;
                for (unsigned row = 0; row < 3; ++row)
                    if (row != col) {
                        const double factor = matrix[row][col];
                        for (unsigned j = col; j < 4; ++j)
                            matrix[row][j] -= factor * matrix[col][j];
                    }
            }
            const Vec3 omega{solved[0] ? matrix[0][3] : 0,
                solved[1] ? matrix[1][3] : 0,
                solved[2] ? matrix[2][3] : 0};
            for (const auto indexValue : patch) {
                auto &node = nodes[indexValue];
                const auto rotation =
                    hyprimate::vec_cross(omega, hyprimate::vec_subtract(node.x, centre));
                node.velocity.x += impulse.x / total + rotation.x;
                node.velocity.y += impulse.y / total + rotation.y;
                node.velocity.z += impulse.z / total + rotation.z;
            }
        }
        double triangle_quality(Vec2 a, Vec2 b, Vec2 c) {
            const double ab = math::hypot(a.x - b.x, a.y - b.y),
                         ac = math::hypot(a.x - c.x, a.y - c.y),
                         bc = math::hypot(b.x - c.x, b.y - c.y);
            return std::abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) /
                   std::max({ab * ac, ab * bc, ac * bc, 1e-20});
        }
        std::size_t capacity(PaperQuality quality) {
            switch (quality) {
                case PaperQuality::Low:
                    return 180;
                case PaperQuality::High:
                    return 520;
                default:
                    return 320;
            }
        }
        struct AngleInput {
            double y = 0, x = 1;
            bool valid = false;
        };
        AngleInput angle_input(const Hinge &h, const std::vector<Node> &nodes) {
            if (h.d == UINT32_MAX) return {};
            const auto e = hyprimate::vec_subtract(nodes[h.b].x, nodes[h.a].x);
            const auto n1 =
                hyprimate::vec_cross(e, hyprimate::vec_subtract(nodes[h.c].x, nodes[h.a].x));
            const auto n2 =
                hyprimate::vec_cross(hyprimate::vec_subtract(nodes[h.a].x, nodes[h.b].x),
                    hyprimate::vec_subtract(nodes[h.d].x, nodes[h.b].x));
            const double length = norm(e);
            if (length < 1e-12 || norm(n1) * norm(n2) < 1e-18) return {};
            return {hyprimate::vec_dot(e, hyprimate::vec_cross(n1, n2)) / length,
                hyprimate::vec_dot(n1, n2),
                true};
        }
        double angle(const Hinge &h, const std::vector<Node> &nodes) {
            const auto input = angle_input(h, nodes);
            return input.valid ? math::atan2(input.y, input.x) : 0;
        }
        bool contains(const Face &f, std::uint32_t n) {
            return f.v[0] == n || f.v[1] == n || f.v[2] == n;
        }
        double compression(const Face &f, const std::vector<Node> &nodes, Vec2 size) {
            const auto &a = nodes[f.v[0]], &b = nodes[f.v[1]], &c = nodes[f.v[2]];
            const double ux = (b.uv.x - a.uv.x) * size.x, uy = (b.uv.y - a.uv.y) * size.y;
            const double vx = (c.uv.x - a.uv.x) * size.x, vy = (c.uv.y - a.uv.y) * size.y;
            const double determinant = ux * vy - uy * vx;
            if (std::abs(determinant) < 1e-18) return 1;
            const auto e = hyprimate::vec_subtract(b.x, a.x), g = hyprimate::vec_subtract(c.x, a.x);
            const Vec3 dx{(e.x * vy - g.x * uy) / determinant,
                (e.y * vy - g.y * uy) / determinant,
                (e.z * vy - g.z * uy) / determinant};
            const Vec3 dy{(g.x * ux - e.x * vx) / determinant,
                (g.y * ux - e.y * vx) / determinant,
                (g.z * ux - e.z * vx) / determinant};
            const double xx = hyprimate::vec_dot(dx, dx), yy = hyprimate::vec_dot(dy, dy),
                         xy = hyprimate::vec_dot(dx, dy);
            const double eigenvalue = 0.5 * (xx + yy - math::hypot(xx - yy, 2 * xy));
            return std::max(0.0, 1 - std::sqrt(std::max(0.0, eigenvalue)));
        }
    }  // namespace

    double Topology::rest_length(std::uint32_t a, std::uint32_t b) const {
        const auto &u = nodes[a].uv;
        const auto &v = nodes[b].uv;
        return math::hypot((u.x - v.x) * material_size.x, (u.y - v.y) * material_size.y);
    }

    void Topology::initialize(Vec2 size, std::uint64_t seed, const PaperParams &params) {
        (void)seed;  // Event entropy belongs in forcing, never in material tessellation.
        ++m_adjacency_generation;
        m_adjacency_valid = false;
        m_scheduled_hinges = SIZE_MAX;
        nodes.clear();
        faces.clear();
        hinges.clear();
        m_splits.clear();
        m_next_id = 1;
        if (!std::isfinite(size.x) || !std::isfinite(size.y) || size.x <= 0 || size.y <= 0)
            size = {1, 1};
        const double aspect = std::clamp(size.x / size.y, 1.0 / 16384, 16384.0);
        material_size = {std::sqrt(aspect), 1 / std::sqrt(aspect)};
        const unsigned cells = params.simulation_quality == PaperQuality::Low    ? 32
                               : params.simulation_quality == PaperQuality::High ? 128
                                                                                 : 72;
        const unsigned nx =
            std::clamp(static_cast<unsigned>(std::lround(std::sqrt(cells * aspect))), 1U, 128U);
        const unsigned ny =
            std::clamp(static_cast<unsigned>(std::lround(std::sqrt(cells / aspect))), 1U, 128U);
        m_base_length = std::max(material_size.x / nx, material_size.y / ny);
        nodes.reserve(static_cast<std::size_t>(nx + 1) * (ny + 1));
        faces.reserve(static_cast<std::size_t>(2) * nx * ny);
        for (unsigned y = 0; y <= ny; ++y)
            for (unsigned x = 0; x <= nx; ++x) {
                Node n;
                n.uv = {static_cast<double>(x) / nx, static_cast<double>(y) / ny};
                n.x = {(n.uv.x - 0.5) * material_size.x, (n.uv.y - 0.5) * material_size.y, 0};
                n.prev = n.x;
                n.id = m_next_id++;
                nodes.push_back(n);
            }
        for (unsigned y = 0; y < ny; ++y)
            for (unsigned x = 0; x < nx; ++x) {
                const auto a = y * (nx + 1) + x, b = a + 1, c = a + nx + 1, d = c + 1;
                if ((x + y) % 2 == 0) {
                    faces.push_back({{a, b, d}});
                    faces.push_back({{a, d, c}});
                } else {
                    faces.push_back({{a, b, c}});
                    faces.push_back({{b, d, c}});
                }
            }
        rebuild(1);
    }

    std::uint32_t Topology::node_index(std::uint64_t id) const {
        const auto found = std::lower_bound(
            m_ids.begin(), m_ids.end(), id, [](const auto &entry, std::uint64_t value) {
                return entry.first < value;
            });
        return found != m_ids.end() && found->first == id ? found->second : UINT32_MAX;
    }

    void Topology::rebuild() {
        rebuild(mass(nodes));
        m_splits.clear();
        // UINT64_MAX marks exhausted generated identities; do not wrap to zero.
        const auto maximumId = m_ids.empty() ? 0 : m_ids.back().first;
        m_next_id = maximumId == UINT64_MAX ? UINT64_MAX : maximumId + 1;
    }

    void Topology::check_storage_limits() const {
        // Check the destinations before multiplying incidence counts or narrowing
        // a node index. UINT32_MAX is reserved for an absent hinge opposite.
        if (nodes.size() > UINT32_MAX || nodes.size() >= m_face_offsets.max_size() ||
            nodes.size() >= m_hinge_offsets.max_size() || nodes.size() > m_ids.max_size() ||
            nodes.size() > m_area_scratch.max_size() ||
            faces.size() > m_edge_scratch.max_size() / 3 ||
            faces.size() > m_vertex_faces.max_size() / 3 || faces.size() > m_face_edges.max_size())
            topology_error<std::length_error>("Paper topology incidence count exceeds storage");
    }

    bool Topology::edge_record_before(const EdgeRecord &left, const EdgeRecord &right) {
        if (left.a != right.a) return left.a < right.a;
        if (left.b != right.b) return left.b < right.b;
        return left.face < right.face;
    }

    void Topology::append_face_edge_records(
        const Face &face, std::size_t index, EdgeRecord *records) {
        for (unsigned side = 0; side < 3; ++side) {
            const auto aidx = face.v[side], bidx = face.v[(side + 1) % 3];
            const auto endpoints = std::minmax(aidx, bidx);
            records[side] = {endpoints.first,
                endpoints.second,
                face.v[(side + 2) % 3],
                index,
                side,
                aidx < bidx};
        }
    }

    void Topology::merge_edge_records(
        std::size_t survivors, const EdgeRecord *records, std::size_t count) {
        // Backward merge: m_edge_scratch[0, survivors) is the (a,b,face)-sorted
        // survivor prefix and records[0, count) the sorted new run. Filling
        // from the back of the resized scratch never overwrites unconsumed data.
        m_edge_scratch.resize(survivors + count);
        std::size_t kept = survivors;
        std::size_t added = count;
        std::size_t out = survivors + count;
        while (added > 0) {
            if (kept > 0 && edge_record_before(records[added - 1], m_edge_scratch[kept - 1]))
                m_edge_scratch[--out] = m_edge_scratch[--kept];
            else
                m_edge_scratch[--out] = records[--added];
        }
    }

    void Topology::update_split_edges(const std::vector<std::size_t> &incident) {
        // Faces and nodes are final; m_edge_scratch still holds pre-split
        // incidence. Incident faces keep their indices and every child appends
        // in incident order. Drop every record of an incident face, regenerate
        // the replaced faces plus their children, sort the bounded patch (at
        // most two incident faces, so twelve records) and merge. Survivor
        // order is unchanged because no survivor moved.
        const std::size_t firstChild = faces.size() - incident.size();
        auto &records = m_edge_scratch;
        const std::size_t previous = records.size();
        std::size_t kept = 0;
        for (std::size_t i = 0; i < previous; ++i) {
            const auto &record = records[i];
            if (std::binary_search(incident.begin(), incident.end(), record.face)) continue;
            records[kept++] = record;
        }
        std::array<EdgeRecord, 12> patch{};
        std::size_t count = 0;
        for (std::size_t k = 0; k < incident.size(); ++k) {
            append_face_edge_records(faces[incident[k]], incident[k], patch.data() + count);
            count += 3;
            const auto child = firstChild + k;
            append_face_edge_records(faces[child], child, patch.data() + count);
            count += 3;
        }
        std::sort(patch.begin(), patch.begin() + count, edge_record_before);
        merge_edge_records(kept, patch.data(), count);
    }

    void Topology::update_collapse_edges(
        const std::vector<std::size_t> &children, std::uint32_t removed, std::size_t parents) {
        // Faces and nodes are final; m_edge_scratch still holds pre-collapse
        // incidence. Drop every record of a child face, remap each surviving
        // face and endpoint by the monotone removal, append regenerated parent
        // records, sort the bounded patch (parents only, at most six records)
        // and merge. Survivor order is preserved: both maps are monotone.
        const auto removedChild = [&](const EdgeRecord &record) {
            return std::binary_search(children.begin(), children.end(), record.face);
        };
        auto &records = m_edge_scratch;
        const std::size_t previous = records.size();
        std::size_t kept = 0;
        for (std::size_t i = 0; i < previous; ++i) {
            auto &record = records[i];
            if (removedChild(record)) continue;
            record.face -=
                std::lower_bound(children.begin(), children.end(), record.face) - children.begin();
            const auto mapNode = [removed](std::uint32_t v) { return v > removed ? v - 1 : v; };
            record.a = mapNode(record.a);
            record.b = mapNode(record.b);
            record.opposite = mapNode(record.opposite);
            records[kept++] = record;
        }
        std::array<EdgeRecord, 6> patch{};
        std::size_t count = 0;
        for (std::size_t i = 0; i < parents; ++i) {
            const auto index = faces.size() - parents + i;
            append_face_edge_records(faces[index], index, patch.data() + count);
            count += 3;
        }
        std::sort(patch.begin(), patch.begin() + count, edge_record_before);
        merge_edge_records(kept, patch.data(), count);
    }

    void Topology::collect_edges() {
        for (const auto &face : faces) {
            const auto [a, bValue, c] = face.v;
            if (a >= nodes.size() || bValue >= nodes.size() || c >= nodes.size() || a == bValue ||
                bValue == c || c == a)
                topology_error<std::invalid_argument>("Paper topology has an invalid face");
        }
        // Reuse the unpublished hinge offsets as half-edge bucket counts and cursors.
        m_hinge_offsets.assign(nodes.size() + 1, 0);
        const auto edgeCount = faces.size() * 3;
        if (m_edge_scratch.capacity() < edgeCount) {
            m_edge_scratch.clear();
            m_edge_scratch.reserve(std::max(edgeCount, m_edge_scratch.capacity() * 2));
        }
        for (const auto &f : faces) {
            for (unsigned side = 0; side < 3; ++side)
                ++m_hinge_offsets[std::min(f.v[side], f.v[(side + 1) % 3]) + 1];
        }
        std::partial_sum(m_hinge_offsets.begin(), m_hinge_offsets.end(), m_hinge_offsets.begin());
        m_edge_scratch.resize(edgeCount);
        for (std::size_t i = 0; i < faces.size(); ++i) {
            const auto &f = faces[i];
            for (unsigned side = 0; side < 3; ++side) {
                const auto aidx = f.v[side], bidx = f.v[(side + 1) % 3];
                const auto endpoints = std::minmax(aidx, bidx);
                m_edge_scratch[m_hinge_offsets[endpoints.first]++] = {
                    endpoints.first, endpoints.second, f.v[(side + 2) % 3], i, side, aidx < bidx};
            }
        }
        // The scatter advanced each bucket start to its end. Sort within each
        // lower-endpoint bucket to recover the exact (a, b, face) order.
        std::size_t bucket_begin = 0;
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            const auto bucketEnd = m_hinge_offsets[i];
            if (bucketEnd - bucket_begin > 1)
                std::sort(m_edge_scratch.begin() + bucket_begin,
                    m_edge_scratch.begin() + bucketEnd,
                    [](const EdgeRecord &left, const EdgeRecord &right) {
                        if (left.b != right.b) return left.b < right.b;
                        return left.face < right.face;
                    });
            bucket_begin = bucketEnd;
        }
    }

    void Topology::snapshot_creases(std::uint32_t removed) {
        // Hinges are published in compact (a,b) order, so the snapshot stays
        // sorted by canonical compact endpoints; remapping around a removal is
        // monotone and preserves that order.
        m_crease_scratch.clear();
        if (m_crease_scratch.capacity() < hinges.size())
            m_crease_scratch.reserve(std::max(hinges.size(), m_crease_scratch.capacity() * 2));
        for (const auto &h : hinges) {
            const auto endpoints = std::minmax(h.a, h.b);
            if (endpoints.first == removed || endpoints.second == removed) continue;
            const auto mapNode = [removed](std::uint32_t v) { return v > removed ? v - 1 : v; };
            m_crease_scratch.push_back(
                {mapNode(endpoints.first), mapNode(endpoints.second), h.rest_angle, h.memory});
        }
    }

    void Topology::prepare_publish(bool rebuild_ids) {
        check_storage_limits();
        auto &areas = m_area_scratch;
        if (areas.capacity() < nodes.size())
            areas.reserve(std::max(nodes.size(), areas.capacity() * 2));
        areas.assign(nodes.size(), 0);
        if (rebuild_ids) {
            m_ids.clear();
            if (m_ids.capacity() < nodes.size())
                m_ids.reserve(std::max(nodes.size(), m_ids.capacity() * 2));
            for (std::uint32_t i = 0; i < nodes.size(); ++i) m_ids.emplace_back(nodes[i].id, i);
            std::sort(m_ids.begin(), m_ids.end());
            for (std::size_t i = 1; i < m_ids.size(); ++i)
                if (m_ids[i - 1].first == m_ids[i].first)
                    topology_error<std::invalid_argument>(
                        "Paper topology has duplicate node identities");
        }
        m_face_offsets.assign(nodes.size() + 1, 0);
        for (const auto &f : faces) {
            const auto &a = nodes[f.v[0]].uv, &b = nodes[f.v[1]].uv, &c = nodes[f.v[2]].uv;
            const double area = std::abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) / 6;
            for (const auto vertex : f.v) {
                areas[vertex] += area;
                ++m_face_offsets[vertex + 1];
            }
        }
        std::partial_sum(m_face_offsets.begin(), m_face_offsets.end(), m_face_offsets.begin());
        m_vertex_faces.resize(faces.size() * 3);
        m_incidence_cursor.assign(m_face_offsets.begin(), m_face_offsets.end() - 1);
        for (std::size_t i = 0; i < faces.size(); ++i)
            for (const auto vertexValue3 : faces[i].v)
                m_vertex_faces[m_incidence_cursor[vertexValue3]++] = i;
    }

    void Topology::publish_edges(
        double total_mass, std::uint64_t generation, const CreaseStream &creases) {
        // Check all groups before replacing hinges or exposing adjacency:
        // later invalid edge must not leave a prefix.
        std::size_t hinge_count = 0, hinge_incidence = 0;
        for (std::size_t first = 0; first < m_edge_scratch.size();) {
            const auto &edge = m_edge_scratch[first];
            std::size_t last = first + 1;
            while (last < m_edge_scratch.size() && m_edge_scratch[last].a == edge.a &&
                   m_edge_scratch[last].b == edge.b)
                ++last;
            if (last - first > 2 ||
                (last - first == 2 && (edge.forward == m_edge_scratch[first + 1].forward ||
                                          edge.opposite == m_edge_scratch[first + 1].opposite)))
                topology_error<std::invalid_argument>("Paper topology has a non-manifold edge");
            const std::size_t incidence = last - first == 2 ? 4 : 3;
            if (hinge_count == hinges.max_size() || hinge_count == m_edge_faces.max_size() ||
                incidence > m_vertex_hinges.max_size() - hinge_incidence)
                topology_error<std::length_error>("Paper topology hinge incidence exceeds storage");
            ++hinge_count;
            hinge_incidence += incidence;
            first = last;
        }
        hinges.clear();
        m_edge_faces.clear();
        m_face_edges.assign(faces.size(), {SIZE_MAX, SIZE_MAX, SIZE_MAX});
        std::size_t crease_cursor = 0, override_cursor = 0;
        for (std::size_t first = 0; first < m_edge_scratch.size();) {
            const auto &edge = m_edge_scratch[first];
            Hinge hinge{edge.a, edge.b, UINT32_MAX, UINT32_MAX};
            std::array<std::size_t, 2> adjacent{SIZE_MAX, SIZE_MAX};
            unsigned side = 0;
            std::size_t last = first;
            for (; last < m_edge_scratch.size() && m_edge_scratch[last].a == edge.a &&
                   m_edge_scratch[last].b == edge.b;
                ++last) {
                const auto &record = m_edge_scratch[last];
                if (record.forward)
                    hinge.c = record.opposite;
                else
                    hinge.d = record.opposite;
                adjacent[side++] = record.face;
                m_face_edges[record.face][record.side] = hinges.size();
            }
            // Boundaries expose their sole opposite vertex through c.
            if (hinge.c == UINT32_MAX) {
                std::swap(hinge.a, hinge.b);
                std::swap(hinge.c, hinge.d);
            }
            hinge.length = rest_length(hinge.a, hinge.b);
            // Both streams are sorted by canonical compact endpoints, and
            // published hinges visit that order monotonically (a boundary swap
            // only flips the two already-ordered endpoints), so cursors advance
            // once per hinge and each key is unique.
            const auto before = [](const CreaseState &state, std::uint32_t a, std::uint32_t b) {
                return state.a != a ? state.a < a : state.b < b;
            };
            const auto equal = [](const CreaseState &state, std::uint32_t a, std::uint32_t b) {
                return state.a == a && state.b == b;
            };
            // Overrides are the bounded caller-supplied edges and win the
            // lookup, reproducing the old last-write-wins state rule.
            while (override_cursor < creases.overrides.size() &&
                   before(creases.overrides[override_cursor], edge.a, edge.b))
                ++override_cursor;
            if (override_cursor < creases.overrides.size() &&
                equal(creases.overrides[override_cursor], edge.a, edge.b)) {
                hinge.rest_angle = creases.overrides[override_cursor].rest;
                hinge.memory = creases.overrides[override_cursor].memory;
            } else {
                while (crease_cursor < creases.states.size() &&
                       before(creases.states[crease_cursor], edge.a, edge.b))
                    ++crease_cursor;
                if (crease_cursor < creases.states.size() &&
                    equal(creases.states[crease_cursor], edge.a, edge.b)) {
                    hinge.rest_angle = creases.states[crease_cursor].rest;
                    hinge.memory = creases.states[crease_cursor].memory;
                    ++crease_cursor;
                }
            }
            hinges.push_back(hinge);
            m_edge_faces.push_back(adjacent);
            first = last;
        }
        m_hinge_offsets.assign(nodes.size() + 1, 0);
        for (const auto &hinge : hinges)
            for (const auto vertexValue3 : {hinge.a, hinge.b, hinge.c, hinge.d})
                if (vertexValue3 != UINT32_MAX) ++m_hinge_offsets[vertexValue3 + 1];
        std::partial_sum(m_hinge_offsets.begin(), m_hinge_offsets.end(), m_hinge_offsets.begin());
        m_vertex_hinges.resize(m_hinge_offsets.back());
        m_incidence_cursor.assign(m_hinge_offsets.begin(), m_hinge_offsets.end() - 1);
        for (std::size_t i = 0; i < hinges.size(); ++i) {
            const auto &hinge = hinges[i];
            for (const auto vertexValue : {hinge.a, hinge.b, hinge.c, hinge.d})
                if (vertexValue != UINT32_MAX)
                    m_vertex_hinges[m_incidence_cursor[vertexValue]++] = i;
        }
        double area = 0;
        for (std::size_t i = 0; i < m_area_scratch.size(); ++i)
            if (nodes[i].inv_mass > 0) area += m_area_scratch[i];
        const double density = total_mass / std::max(area, 1e-18);
        for (std::size_t i = 0; i < nodes.size(); ++i)
            if (nodes[i].inv_mass > 0)
                nodes[i].inv_mass = 1 / std::max(m_area_scratch[i] * density, 1e-18);
        m_adjacency_nodes = nodes.size();
        schedule_hinges();
        // A failed or reentrant rebuild leaves adjacency invalid; the generation
        // bump at entry also keeps pre-rebuild snapshots from matching again.
        if (m_adjacency_generation == generation) m_adjacency_valid = true;
    }

    void Topology::publish_cached_edges(
        double total_mass, std::uint64_t generation, const CreaseStream &creases) {
        prepare_publish(false);
        publish_edges(total_mass, generation, creases);
    }

    void Topology::rebuild(double total_mass) {
        const std::uint64_t generation = ++m_adjacency_generation;
        m_adjacency_valid = false;
        m_scheduled_hinges = SIZE_MAX;
        check_storage_limits();
        collect_edges();
        prepare_publish(true);
        // A public rebuild resets all crease state: an empty stream leaves
        // every hinge at the default zero rest angle and memory.
        publish_edges(total_mass, generation, CreaseStream{});
    }

    void Topology::schedule_hinges() {
        m_scheduled_hinges = SIZE_MAX;
        const auto build = [&](std::vector<std::uint32_t> &order, bool bends) {
            const std::size_t count = hinges.size();
            m_schedule_level.assign(count, 0);
            m_schedule_node_level.assign(nodes.size(), 0);
            std::uint32_t depth = 0;
            for (std::size_t i = 0; i < count; ++i) {
                const auto &h = hinges[i];
                if (bends && h.d == UINT32_MAX) continue;
                std::uint32_t level =
                    std::max(m_schedule_node_level[h.a], m_schedule_node_level[h.b]);
                if (bends)
                    level =
                        std::max({level, m_schedule_node_level[h.c], m_schedule_node_level[h.d]});
                ++level;
                m_schedule_level[i] = level;
                m_schedule_node_level[h.a] = m_schedule_node_level[h.b] = level;
                if (bends) m_schedule_node_level[h.c] = m_schedule_node_level[h.d] = level;
                depth = std::max(depth, level);
            }
            // Stable counting sort by level: equal levels keep their natural order.
            auto &start = m_schedule_start;
            start.assign(static_cast<std::size_t>(depth) + 2, 0);
            for (std::size_t i = 0; i < count; ++i)
                if (m_schedule_level[i]) ++start[m_schedule_level[i] + 1];
            std::partial_sum(start.begin(), start.end(), start.begin());
            order.assign(start.back(), 0);
            for (std::size_t i = 0; i < count; ++i)
                if (m_schedule_level[i])
                    order[start[m_schedule_level[i]]++] = static_cast<std::uint32_t>(i);
        };
        build(m_strain_schedule, false);
        build(m_bend_schedule, true);
        m_scheduled_hinges = hinges.size();
    }

    std::size_t Topology::refinement_edge(std::size_t index, unsigned depth) const {
        if (depth > 8) return SIZE_MAX;
        const auto &hinge = hinges[index];
        for (const auto face : m_edge_faces[index]) {
            if (face == SIZE_MAX) continue;
            for (const auto vertexValue : faces[face].v)
                if (nodes[vertexValue].contact_age || nodes[vertexValue].inv_mass == 0)
                    return SIZE_MAX;
            const auto opposite = *std::find_if(faces[face].v.begin(),
                faces[face].v.end(),
                [&](auto vertex) { return vertex != hinge.a && vertex != hinge.b; });
            const auto material = [&](std::uint32_t vertex) {
                return Vec2{
                    nodes[vertex].uv.x * material_size.x, nodes[vertex].uv.y * material_size.y};
            };
            const auto aValue = material(hinge.a), bValue = material(hinge.b),
                       c = material(opposite);
            const Vec2 mid{(aValue.x + bValue.x) / 2, (aValue.y + bValue.y) / 2};
            if (std::min(triangle_quality(aValue, mid, c), triangle_quality(mid, bValue, c)) >=
                0.22)
                continue;
            const auto longest = *std::max_element(m_face_edges[face].begin(),
                m_face_edges[face].end(),
                [&](auto left, auto right) { return hinges[left].length < hinges[right].length; });
            if (longest == index) return SIZE_MAX;
            return refinement_edge(longest, depth + 1);
        }
        return index;
    }

    bool Topology::split_edge(std::size_t index, std::uint64_t tick) {
        if (m_next_id == UINT64_MAX) return false;
        const Hinge edge = hinges[index];
        std::vector<std::size_t> incident;
        for (const auto iValue : m_edge_faces[index]) {
            if (iValue == SIZE_MAX) continue;
            for (const auto vertexValue2 : faces[iValue].v)
                if (nodes[vertexValue2].contact_age || nodes[vertexValue2].inv_mass == 0)
                    return false;
            incident.push_back(iValue);
        }
        if (incident.empty()) return false;
        if (nodes.size() >= UINT32_MAX || nodes.size() == nodes.max_size() ||
            incident.size() > faces.max_size() - faces.size() ||
            faces.size() > m_edge_scratch.max_size() / 3 - incident.size() ||
            faces.size() > m_vertex_faces.max_size() / 3 - incident.size() ||
            incident.size() > m_face_edges.max_size() - faces.size())
            return false;
        snapshot_creases(UINT32_MAX);
        const double totalMass = mass(nodes);
        std::vector<std::uint32_t> patch;
        for (const auto face : incident)
            for (const auto vertexValue3 : faces[face].v) patch.push_back(vertexValue3);
        std::sort(patch.begin(), patch.end());
        patch.erase(std::unique(patch.begin(), patch.end()), patch.end());
        const Vec3 oldLinear = patch_momentum(nodes, patch),
                   oldAngular = angular_momentum(nodes, patch);
        const auto &a = nodes[edge.a], &b = nodes[edge.b];
        Node n;
        n.uv = {(a.uv.x + b.uv.x) * 0.5, (a.uv.y + b.uv.y) * 0.5};
        n.x = midpoint(a.x, b.x);
        n.prev = midpoint(a.prev, b.prev);
        n.velocity = midpoint(a.velocity, b.velocity);
        n.released = midpoint(a.released, b.released);
        n.id = m_next_id++;
        const auto mid = static_cast<std::uint32_t>(nodes.size());
        Split record;
        record.a = a.id;
        record.b = b.id;
        record.midpoint = n.id;
        record.tick = tick;
        nodes.push_back(n);
        for (const auto iValue : incident) {
            const Face original = faces[iValue];
            record.parents.push_back(
                {nodes[original.v[0]].id, nodes[original.v[1]].id, nodes[original.v[2]].id});
            for (unsigned j = 0; j < 3; ++j) {
                const auto u = original.v[j], vValue = original.v[(j + 1) % 3],
                           w = original.v[(j + 2) % 3];
                if (key(u, vValue) != key(edge.a, edge.b)) continue;
                const Face first{{u, mid, w}}, second{{mid, vValue, w}};
                faces[iValue] = first;
                faces.push_back(second);
                for (const auto &f : {first, second})
                    record.children.push_back(
                        {nodes[f.v[0]].id, nodes[f.v[1]].id, nodes[f.v[2]].id});
                break;
            }
        }
        m_splits.push_back(std::move(record));
        const std::uint64_t generation = ++m_adjacency_generation;
        m_adjacency_valid = false;
        m_scheduled_hinges = SIZE_MAX;
        check_storage_limits();
        // The fresh identity is the largest; appending keeps m_ids sorted.
        m_ids.push_back({n.id, mid});
        update_split_edges(incident);
        // The two child edges inherit the split hinge's crease; overrides win
        // the lookup exactly like the old appended states.
        const std::array<CreaseState, 2> overrides{
            {{std::min(edge.a, edge.b), mid, edge.rest_angle, edge.memory},
                {std::max(edge.a, edge.b), mid, edge.rest_angle, edge.memory}}};
        publish_cached_edges(totalMass, generation, CreaseStream{m_crease_scratch, overrides});
        patch.push_back(mid);
        conserve_momentum(nodes, patch, oldLinear, oldAngular);
        return true;
    }

    bool Topology::collapse_split(std::size_t index) {
        const auto &record = m_splits[index];
        const auto aValue = node_index(record.a), bValue = node_index(record.b),
                   m = node_index(record.midpoint);
        if (aValue == UINT32_MAX || bValue == UINT32_MAX || m == UINT32_MAX) return false;
        const std::uint64_t midpointId = record.midpoint;
        for (const auto &parent : record.parents)
            for (const auto idValue : parent)
                if (node_index(idValue) == UINT32_MAX) return false;
        const double scale = rest_length(aValue, bValue);
        const auto &mid = nodes[m];
        // Bound removed velocity detail to 0.05 edge lengths per simulation time
        // unit (<0.0003 edge lengths per 1/180 step), allowing spin transfer.
        if (norm(hyprimate::vec_subtract(mid.x, midpoint(nodes[aValue].x, nodes[bValue].x))) >
                scale * 1e-6 ||
            norm(hyprimate::vec_subtract(
                mid.prev, midpoint(nodes[aValue].prev, nodes[bValue].prev))) > scale * 1e-6 ||
            norm(hyprimate::vec_subtract(mid.velocity,
                midpoint(nodes[aValue].velocity, nodes[bValue].velocity))) > scale * 0.05)
            return false;
        std::vector<std::size_t> children;
        for (const auto i : incident_faces(m)) {
            const auto &f = faces[i];
            const std::array<std::uint64_t, 3> stable{
                nodes[f.v[0]].id, nodes[f.v[1]].id, nodes[f.v[2]].id};
            if (std::find(record.children.begin(), record.children.end(), stable) ==
                record.children.end())
                return false;
            for (const auto vValue : f.v)
                if (nodes[vValue].contact_age || nodes[vValue].inv_mass == 0) return false;
            if (compression(f, nodes, material_size) > 0.03) return false;
            children.push_back(i);
        }
        if (children.size() != record.children.size()) return false;
        // Protect high-memory creases and reject bending/compression, with lower thresholds
        // than refinement. Even a removable midpoint cannot erase an active physical fold.
        double rest = 0, memory = 0, weight = 0;
        double first_rest = 0, first_memory = 0;
        for (const auto hingeIndex : incident_hinges(m)) {
            const auto &h = hinges[hingeIndex];
            if (std::abs(h.memory) > 0.04 || std::abs(angle(h, nodes) - h.rest_angle) > 0.06 ||
                norm(hyprimate::vec_subtract(nodes[h.a].x, nodes[h.b].x)) < h.length * 0.97)
                return false;
            if ((h.a == m && (h.b == aValue || h.b == bValue)) ||
                (h.b == m && (h.a == aValue || h.a == bValue))) {
                if (weight > 0 && (std::abs(h.rest_angle - first_rest) > 1e-8 ||
                                      std::abs(h.memory - first_memory) > 1e-8))
                    return false;
                first_rest = h.rest_angle;
                first_memory = h.memory;
                rest += h.rest_angle * h.length;
                memory += h.memory * h.length;
                weight += h.length;
            } else if ((h.a == m || h.b == m) &&
                       (std::abs(h.memory) > 1e-8 || std::abs(h.rest_angle) > 1e-8)) {
                // A removed spoke has no parent hinge to receive its plastic state.
                return false;
            }
        }
        snapshot_creases(m);
        const double totalMass = mass(nodes);
        std::vector<std::uint32_t> patch;
        for (const auto face : children)
            for (const auto vertexValue : faces[face].v) patch.push_back(vertexValue);
        std::sort(patch.begin(), patch.end());
        patch.erase(std::unique(patch.begin(), patch.end()), patch.end());
        const Vec3 oldLinear = patch_momentum(nodes, patch),
                   oldAngular = angular_momentum(nodes, patch);
        std::vector<Face> retained;
        retained.reserve(faces.size() - children.size() + record.parents.size());
        for (const auto &f : faces)
            if (!contains(f, m)) retained.push_back(f);
        for (const auto &f : record.parents)
            retained.push_back({{node_index(f[0]), node_index(f[1]), node_index(f[2])}});
        faces = std::move(retained);
        nodes.erase(nodes.begin() + m);
        for (auto &f : faces)
            for (auto &v : f.v)
                if (v > m) --v;
        const std::size_t parentsValue = record.parents.size();
        m_splits.erase(m_splits.begin() + static_cast<std::ptrdiff_t>(index));
        const std::uint64_t generation = ++m_adjacency_generation;
        m_adjacency_valid = false;
        m_scheduled_hinges = SIZE_MAX;
        check_storage_limits();
        // Remove the midpoint identity and compact higher indices in place.
        {
            const auto entry = std::lower_bound(
                m_ids.begin(), m_ids.end(), midpointId, [](const auto &item, std::uint64_t value) {
                    return item.first < value;
                });
            m_ids.erase(entry);
            for (auto &item : m_ids)
                if (item.second > m) --item.second;
        }
        update_collapse_edges(children, m, parentsValue);
        // The recreated parent edge receives the length-weighted aggregate; the
        // override wins the lookup exactly like the old appended state.
        const auto mappedA = aValue > m ? aValue - 1 : aValue;
        const auto mappedB = bValue > m ? bValue - 1 : bValue;
        const std::array<CreaseState, 1> overrides{{{std::min(mappedA, mappedB),
            std::max(mappedA, mappedB),
            weight > 0 ? rest / weight : 0,
            weight > 0 ? memory / weight : 0}}};
        publish_cached_edges(totalMass, generation, CreaseStream{m_crease_scratch, overrides});
        patch.erase(std::remove(patch.begin(), patch.end(), m), patch.end());
        for (auto &vertex : patch)
            if (vertex > m) --vertex;
        conserve_momentum(nodes, patch, oldLinear, oldAngular);
        return true;
    }

    void Topology::adapt(const PaperParams &params, std::uint64_t tick) {
        if (!m_adjacency_valid || m_adjacency_nodes != nodes.size() ||
            m_face_edges.size() != faces.size() || m_edge_faces.size() != hinges.size())
            topology_error<std::invalid_argument>(
                "Paper topology requires rebuild before adaptation");
        if (nodes.empty() || tick % 4 != 0) return;
        // Recently split patches must remain quiet for 32 ticks before inverse coarsening.
        unsigned collapsed = 0;
        for (std::size_t i = m_splits.size(); i > 0 && collapsed < 2; --i)
            if (tick >= m_splits[i - 1].tick && tick - m_splits[i - 1].tick >= 32 &&
                collapse_split(i - 1))
                ++collapsed;
        for (unsigned budget = 0; budget < 4 && nodes.size() < capacity(params.simulation_quality);
            ++budget) {
            auto &distance = m_distance_scratch;
            auto &strain = m_strain_scratch;
            if (distance.capacity() < nodes.size())
                distance.reserve(std::max(nodes.size(), distance.capacity() * 2));
            if (strain.capacity() < nodes.size())
                strain.reserve(std::max(nodes.size(), strain.capacity() * 2));
            distance.assign(nodes.size(), 3);
            strain.assign(nodes.size(), 0);
            for (const auto &face : faces) {
                const double value = compression(face, nodes, material_size);
                for (const auto vertex : face.v) strain[vertex] = std::max(strain[vertex], value);
            }
            for (std::size_t i = 0; i < nodes.size(); ++i)
                if (nodes[i].contact_age) distance[i] = 0;
            for (unsigned ring = 0; ring < 2; ++ring)
                for (const auto &h : hinges) {
                    if (distance[h.a] == ring) distance[h.b] = std::min(distance[h.b], ring + 1);
                    if (distance[h.b] == ring) distance[h.a] = std::min(distance[h.a], ring + 1);
                }
            // Hinge angles are read-only during scoring, so batch them (identical
            // per-element atan2; invalid/boundary placeholders atan2(0,1)=0 match
            // angle()).
            m_angle_input_scratch.assign(hinges.size() * 2, 0);
            for (std::size_t i = 0; i < hinges.size(); ++i) {
                const auto input = angle_input(hinges[i], nodes);
                m_angle_input_scratch[2 * i] = input.valid ? input.y : 0;
                m_angle_input_scratch[2 * i + 1] = input.valid ? input.x : 1;
            }
            m_angle_scratch.assign(hinges.size(), 0);
            math::atan2_batch(m_angle_input_scratch, m_angle_scratch);
            auto &candidates = m_candidate_scratch;
            candidates.clear();
            if (candidates.capacity() < hinges.size())
                candidates.reserve(std::max(hinges.size(), candidates.capacity() * 2));
            for (std::size_t i = 0; i < hinges.size(); ++i) {
                const auto &h = hinges[i];
                if (h.length < m_base_length * 0.24) continue;
                const double compressiveStrain = std::max(strain[h.a], strain[h.b]);
                const double bend =
                    std::max(std::abs(m_angle_scratch[i] - h.rest_angle), std::abs(h.memory));
                const double contact =
                    std::min(distance[h.a], distance[h.b]) <= 2 && h.length > m_base_length * 0.55
                        ? 1.1
                        : 0;
                // Physical strain and curvature, not animation progress, drive resolution.
                const double scoreValue = std::max({compressiveStrain / 0.12, bend / 0.3, contact});
                if (scoreValue > 1) {
                    const auto targetValue = refinement_edge(i);
                    if (targetValue != SIZE_MAX) {
                        candidates.push_back({scoreValue, targetValue, i});
                    }
                }
            }
            // Source hinge order reproduces stable_sort ties even when distinct
            // physical features promote the same prerequisite quality edge.
            std::sort(
                candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) {
                    return a.score != b.score ? a.score > b.score : a.order < b.order;
                });
            bool changed = false;
            for (const auto &candidate : candidates) {
                if (split_edge(candidate.target, tick)) {
                    changed = true;
                    break;
                }
            }
            if (!changed) break;
        }
    }

}  // namespace hyprimate::paper
