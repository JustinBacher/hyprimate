#include <algorithm>
#include <cmath>
#include <limits>

#if defined(__wasm_simd128__)
#include <wasm_simd128.h>
#endif

#include "window/paper/PaperContact.hpp"
#include "window/paper/PaperTopology.hpp"

#ifdef HYPRIMATE_PAPER_CONTACT_METER
#include "window/paper/tests/PaperContactMeter.hpp"
// Observation is passive/non-interfering; the limiter honors an explicitly
// configured diagnostic ceiling at the cutpoint. The synthetic guest arms
// it deliberately and never resumes the slice.
#define PAPER_METER(category, amount)                                         \
    do {                                                                      \
        if (!contact_meter::limit(contact_meter::category, (amount))) return; \
        contact_meter::observe(contact_meter::category, (amount));            \
    } while (false)
#define PAPER_METER_BOOL(category, amount)                                          \
    do {                                                                            \
        if (!contact_meter::limit(contact_meter::category, (amount))) return false; \
        contact_meter::observe(contact_meter::category, (amount));                  \
    } while (false)
#define PAPER_METER_CUT()                       \
    do {                                        \
        if (contact_meter::receipt.cut) return; \
    } while (false)
#else
#define PAPER_METER(category, amount) \
    do {                              \
    } while (false)
#define PAPER_METER_BOOL(category, amount) \
    do {                                   \
    } while (false)
#define PAPER_METER_CUT() \
    do {                  \
    } while (false)
#endif

namespace hyprimate::paper {
    namespace {
        Vec3 add(Vec3 a, Vec3 b) {
            return hyprimate::vec_add(a, b);
        }

        Vec3 sub(Vec3 a, Vec3 b) {
            return hyprimate::vec_subtract(a, b);
        }

        Vec3 mul(Vec3 a, double s) {
            return hyprimate::vec_scale(a, s);
        }

        double dot(Vec3 a, Vec3 b) {
            return hyprimate::vec_dot(a, b);
        }

        Vec3 cross(Vec3 a, Vec3 b) {
            return hyprimate::vec_cross(a, b);
        }

        double length(Vec3 a) {
            return std::sqrt(hyprimate::vec_dot(a, a));
        }

        struct Witness {
            std::array<double, 4> weight{};
            Vec3 delta{}, fallback{};
        };

        // Closest points of finite segments, including zero-length and parallel edges.
        Witness edges(const std::array<Vec3, 4> &x) {
            const Vec3 u = hyprimate::vec_subtract(x[1], x[0]),
                       v = hyprimate::vec_subtract(x[3], x[2]),
                       r = hyprimate::vec_subtract(x[0], x[2]);
            const double a = hyprimate::vec_dot(u, u), b = hyprimate::vec_dot(u, v),
                         c = hyprimate::vec_dot(v, v);
            const double d = hyprimate::vec_dot(u, r), e = hyprimate::vec_dot(v, r);
            double s = 0, t = 0;
            if (a > 1e-28 && c > 1e-28) {
                // The Gram determinant a*c-b*b loses the small angle to
                // cancellation for long, nearly parallel segments.
                const Vec3 perpendicular = hyprimate::vec_cross(u, v);
                const double determinant = hyprimate::vec_dot(perpendicular, perpendicular);
                if (determinant > 0)
                    s = std::clamp(
                        hyprimate::vec_dot(hyprimate::vec_cross(v, r), perpendicular) / determinant,
                        0.0,
                        1.0);
                t = (b * s + e) / c;
                if (t < 0) {
                    t = 0;
                    s = std::clamp(-d / a, 0.0, 1.0);
                } else if (t > 1) {
                    t = 1;
                    s = std::clamp((b - d) / a, 0.0, 1.0);
                }
            } else if (a > 1e-28) {
                s = std::clamp(-d / a, 0.0, 1.0);
            } else if (c > 1e-28) {
                t = std::clamp(e / c, 0.0, 1.0);
            }
            return {{1 - s, s, t - 1, -t},
                hyprimate::vec_subtract(hyprimate::vec_add(x[0], hyprimate::vec_scale(u, s)),
                    hyprimate::vec_add(x[2], hyprimate::vec_scale(v, t))),
                hyprimate::vec_cross(u, v)};
        }

        Witness vertex_face(const std::array<Vec3, 4> &x) {
            const Vec3 p = x[0], a = x[1], b = x[2], c = x[3];
            const Vec3 ab = hyprimate::vec_subtract(b, a), ac = hyprimate::vec_subtract(c, a),
                       ap = hyprimate::vec_subtract(p, a);
            const Vec3 normal = hyprimate::vec_cross(ab, ac);
            const double d1 = hyprimate::vec_dot(ab, ap), d2 = hyprimate::vec_dot(ac, ap);
            double u = 1, v = 0, w = 0;
            if (hyprimate::vec_dot(normal, normal) <
                1e-24 * std::max(1e-28, hyprimate::vec_dot(ab, ab) * hyprimate::vec_dot(ac, ac))) {
                // Collapsed triangles still have collidable boundary segments.
                Witness best{};
                double distance = std::numeric_limits<double>::infinity();
                for (unsigned edge = 0; edge < 3; ++edge) {
                    const unsigned j = 1 + edge, k = 1 + (edge + 1) % 3;
                    const auto closest = edges({p, p, x[j], x[k]});
                    if (hyprimate::vec_dot(closest.delta, closest.delta) < distance) {
                        distance = hyprimate::vec_dot(closest.delta, closest.delta);
                        best.weight = {1, 0, 0, 0};
                        best.weight[j] = closest.weight[2];
                        best.weight[k] = closest.weight[3];
                        best.delta = closest.delta;
                    }
                }
                return best;
            }
            if (d1 <= 0 && d2 <= 0) {
                // Vertex a.
            } else {
                const Vec3 bp = hyprimate::vec_subtract(p, b);
                const double d3 = hyprimate::vec_dot(ab, bp), d4 = hyprimate::vec_dot(ac, bp);
                const double vc = d1 * d4 - d3 * d2;
                if (d3 >= 0 && d4 <= d3) {
                    u = 0;
                    v = 1;
                } else if (vc <= 0 && d1 >= 0 && d3 <= 0) {
                    v = d1 / (d1 - d3);
                    u = 1 - v;
                } else {
                    const Vec3 cp = hyprimate::vec_subtract(p, c);
                    const double d5 = hyprimate::vec_dot(ab, cp), d6 = hyprimate::vec_dot(ac, cp);
                    const double vb = d5 * d2 - d1 * d6;
                    const double va = d3 * d6 - d5 * d4;
                    if (d6 >= 0 && d5 <= d6) {
                        u = 0;
                        w = 1;
                    } else if (vb <= 0 && d2 >= 0 && d6 <= 0) {
                        w = d2 / (d2 - d6);
                        u = 1 - w;
                    } else if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0) {
                        w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
                        v = 1 - w;
                        u = 0;
                    } else {
                        const double inverse = 1 / (va + vb + vc);
                        v = vb * inverse;
                        w = vc * inverse;
                        u = 1 - v - w;
                    }
                }
            }
            return {{1, -u, -v, -w},
                hyprimate::vec_subtract(p,
                    hyprimate::vec_add(
                        hyprimate::vec_add(hyprimate::vec_scale(a, u), hyprimate::vec_scale(b, v)),
                        hyprimate::vec_scale(c, w))),
                normal};
        }

        // A witness-local exemption cannot discard a whole swept feature: another,
        // nonlocal material point may collide later. Exempt only features whose entire
        // convex material envelopes are intrinsically within one sheet thickness.
        bool intrinsically_local(const Topology &mesh,
            const std::array<std::uint32_t, 4> &index,
            bool vf,
            double thickness) {
            const unsigned aCount = vf ? 1U : 2U, bBegin = vf ? 1U : 2U;
            for (unsigned a = 0; a < aCount; ++a) {
                for (unsigned b = bBegin; b < 4; ++b) {
                    const auto u = mesh.nodes[index[a]].uv, v = mesh.nodes[index[b]].uv;
                    const double x = (u.x - v.x) * mesh.material_size.x;
                    const double y = (u.y - v.y) * mesh.material_size.y;
                    if (x * x + y * y > thickness * thickness) return false;
                }
            }
            return true;
        }

        // Advance only while a separating plane proves the features remain apart;
        // unlike temporal sampling this cannot skip a thin contact interval.
        // The vertex-pair loops are fixed by the feature kind, so each kind compiles
        // to straight-line code: a vertex against a face's three vertices, or an
        // edge's two against the other edge's two.
        template <bool VF>
        bool swept_kind(const Topology &mesh,
            const std::array<std::uint32_t, 4> &index,
            double thickness,
            Witness &witness,
            Vec3 &normal,
            double &impact) {
            constexpr unsigned pairs = VF ? 3U : 4U;
            constexpr std::array<unsigned, 4> first =
                VF ? std::array<unsigned, 4>{0, 0, 0, 0} : std::array<unsigned, 4>{0, 0, 1, 1};
            constexpr std::array<unsigned, 4> second =
                VF ? std::array<unsigned, 4>{1, 2, 3, 3} : std::array<unsigned, 4>{2, 3, 2, 3};
            std::array<Vec3, 4> x{}, movement{}, start{};
            for (unsigned i = 0; i < 4; ++i) {
                start[i] = mesh.nodes[index[i]].prev;
                movement[i] = sub(mesh.nodes[index[i]].x, start[i]);
            }
            const double tolerance = std::max(1e-10, thickness * 1e-5);
            // Relative motion of each vertex pair is fixed for the whole sweep.
            std::array<Vec3, pairs> relative_motion{}, motion_span{};
            for (unsigned k = 0; k < pairs; ++k) {
                const auto &ma = movement[first[k]];
                const auto &mb = movement[second[k]];
                relative_motion[k] = sub(ma, mb);
                motion_span[k] = {std::abs(ma.x) + std::abs(mb.x),
                    std::abs(ma.y) + std::abs(mb.y),
                    std::abs(ma.z) + std::abs(mb.z)};
            }
            double t = 0;
            for (unsigned iteration = 0; iteration < 160; ++iteration) {
                PAPER_METER_BOOL(Ccd, 1);
                for (unsigned i = 0; i < 4; ++i) x[i] = add(start[i], mul(movement[i], t));
                witness = VF ? vertex_face(x) : edges(x);
                const double distance = length(witness.delta);
                const Vec3 axis = distance > 0 ? mul(witness.delta, 1 / distance) : Vec3{};
                // Reaching contact needs neither bound; only a surviving feature does.
                bool reached = distance <= thickness + tolerance || iteration == 159;
                if (!reached) {
                    const Vec3 axisAbs{std::abs(axis.x), std::abs(axis.y), std::abs(axis.z)};
                    std::array<double, pairs> along{};
                    double lower_bound = std::numeric_limits<double>::infinity();
                    double projection_error = 0;
                    for (unsigned k = 0; k < pairs; ++k) {
                        const auto &xa = x[first[k]];
                        const auto &xb = x[second[k]];
                        along[k] = dot(sub(xa, xb), axis);
                        lower_bound = std::min(lower_bound, along[k]);
                        projection_error = std::max(projection_error,
                            (std::abs(xa.x) + std::abs(xb.x)) * axisAbs.x +
                                (std::abs(xa.y) + std::abs(xb.y)) * axisAbs.y +
                                (std::abs(xa.z) + std::abs(xb.z)) * axisAbs.z);
                    }
                    projection_error *= 16 * std::numeric_limits<double>::epsilon();
                    lower_bound -= projection_error;
                    reached = lower_bound <= thickness;
                    if (!reached) {
                        // A witness distance is an upper bound unless its axis separates
                        // both entire features. Endpoint projections provide the lower
                        // bound needed for rejection, including near-parallel edges.
                        // Projected vertex-pair gaps evolve linearly, giving a safe
                        // advance even as the features rotate.
                        double advance = std::numeric_limits<double>::infinity();
                        for (unsigned k = 0; k < pairs; ++k) {
                            const double closingError =
                                16 * std::numeric_limits<double>::epsilon() *
                                (motion_span[k].x * axisAbs.x + motion_span[k].y * axisAbs.y +
                                    motion_span[k].z * axisAbs.z);
                            const double closing = -dot(relative_motion[k], axis) + closingError;
                            if (closing <= 0) continue;
                            const double gap = along[k] - projection_error;
                            advance = std::min(advance, std::max(0.0, gap - thickness) / closing);
                        }
                        if (advance > 1 - t) return false;
                        t += 0.9 * advance;
                        continue;
                    }
                }
                // Exhausted advancement remains conservative: retain the last safe
                // witness rather than silently accept a possible grazing crossing.
                if (distance > 1e-14)
                    normal = mul(witness.delta, 1 / distance);
                else {
                    Vec3 motion{};
                    for (unsigned i = 0; i < 4; ++i)
                        motion = add(motion, mul(movement[i], witness.weight[i]));
                    normal = witness.fallback;
                    if (length(normal) < 1e-14) normal = mul(motion, -1);
                    if (length(normal) < 1e-14) normal = {0, 0, 1};
                    normal = mul(normal, 1 / length(normal));
                    if (dot(normal, motion) > 0) normal = mul(normal, -1);
                }
                impact = t;
                return true;
            }
            return false;
        }

        bool swept(const Topology &mesh,
            const std::array<std::uint32_t, 4> &index,
            bool vf,
            double thickness,
            Witness &witness,
            Vec3 &normal,
            double &impact) {
            return vf ? swept_kind<true>(mesh, index, thickness, witness, normal, impact)
                      : swept_kind<false>(mesh, index, thickness, witness, normal, impact);
        }

        bool residual_impact(const Topology &mesh,
            const std::array<std::uint32_t, 4> &index,
            bool vf,
            double thickness,
            Witness &witness,
            Vec3 &normal,
            double &radius,
            double &impact) {
            if (intrinsically_local(mesh, index, vf, thickness)) return false;
            std::array<Vec3, 4> before{};
            for (unsigned i = 0; i < 4; ++i) before[i] = mesh.nodes[index[i]].prev;
            const Witness initial = vf ? vertex_face(before) : edges(before);
            const double distance = length(initial.delta);
            Vec3 axis = distance > 1e-14 ? mul(initial.delta, 1 / distance) : initial.fallback;
            const double axisLength = length(axis);
            if (axisLength > 1e-14) {
                // This fixed plane separates the entire features for the
                // whole substep, including already-close separating contacts.
                axis = mul(axis, 1 / axisLength);
                double minimum_start = std::numeric_limits<double>::infinity();
                double minimum_end = minimum_start;
                const unsigned aCount = vf ? 1U : 2U, bBegin = vf ? 1U : 2U;
                for (unsigned a = 0; a < aCount; ++a) {
                    for (unsigned b = bBegin; b < 4; ++b) {
                        minimum_start =
                            std::min(minimum_start, dot(sub(before[a], before[b]), axis));
                        minimum_end = std::min(minimum_end,
                            dot(sub(mesh.nodes[index[a]].x, mesh.nodes[index[b]].x), axis));
                    }
                }
                if (minimum_start >= 0 && minimum_end > 0) return false;
            }
            // Start strictly outside the guard even for a valid narrow gap.
            radius = std::max(1e-14, std::min(thickness * 0.001, distance * 0.25));
            return swept(mesh, index, vf, radius, witness, normal, impact);
        }
    }  // namespace

    void ContactSolver::reset() {
        m_bounds.clear();
        m_node_bounds.clear();
        m_features.clear();
        m_active.clear();
        active_vertices.clear();
        m_edges.clear();
        m_edge_faces.clear();
        edge_faces_valid = false;
        m_contacts.clear();
        m_protected.clear();
        m_node_diagonal.clear();
        m_face_diagonal.clear();
        m_edge_diagonal.clear();
        m_impact_goal.clear();
        m_impact_transport.clear();
        m_impact_parent.clear();
        m_impact_fraction.clear();
        m_impact_mass.clear();
        m_impact_fixed.clear();
    }

    void ContactSolver::broadphase(const Topology &mesh, double thickness) {
        PAPER_METER(Bounds,
            mesh.nodes.size() + mesh.faces.size() + m_edges.size() + mesh.nodes.size() +
                mesh.faces.size());
        m_bounds.clear();
        m_features.clear();
        m_node_bounds.resize(mesh.nodes.size());
        m_node_diagonal.resize(mesh.nodes.size());
        m_face_diagonal.resize(mesh.faces.size());
        m_edge_diagonal.resize(m_edges.size());
        for (std::size_t i = 0; i < mesh.nodes.size(); ++i) {
            const auto &node = mesh.nodes[i];
            const double padding = thickness * 0.5;
            m_node_bounds[i].lo = {std::min(node.prev.x, node.x.x) - padding,
                std::min(node.prev.y, node.x.y) - padding,
                std::min(node.prev.z, node.x.z) - padding};
            m_node_bounds[i].hi = {std::max(node.prev.x, node.x.x) + padding,
                std::max(node.prev.y, node.x.y) + padding,
                std::max(node.prev.z, node.x.z) + padding};
            const auto project = [](Vec3 p) {
                return std::array<double, 6>{
                    p.x + p.y, p.x - p.y, p.x + p.z, p.x - p.z, p.y + p.z, p.y - p.z};
            };
            const auto before = project(node.prev), after = project(node.x);
            // Each feature receives half the separation radius along length-sqrt2
            // axes. Padding is outward, including roundoff at normalized scales.
            const double diagonalPadding = thickness * 0.7071067811865476 + 1e-12;
            for (unsigned axis = 0; axis < 6; ++axis) {
                m_node_diagonal[i].lo[axis] = std::min(before[axis], after[axis]) - diagonalPadding;
                m_node_diagonal[i].hi[axis] = std::max(before[axis], after[axis]) + diagonalPadding;
            }
        }
        const auto extend = [](Bounds &box, const Bounds &other) {
            box.lo = {std::min(box.lo.x, other.lo.x),
                std::min(box.lo.y, other.lo.y),
                std::min(box.lo.z, other.lo.z)};
            box.hi = {std::max(box.hi.x, other.hi.x),
                std::max(box.hi.y, other.hi.y),
                std::max(box.hi.z, other.hi.z)};
        };
        const auto extendDiagonal = [](DiagonalBounds &box, const DiagonalBounds &other) {
            for (unsigned axis = 0; axis < 6; ++axis) {
                box.lo[axis] = std::min(box.lo[axis], other.lo[axis]);
                box.hi[axis] = std::max(box.hi[axis], other.hi[axis]);
            }
        };
        constexpr std::uint32_t vertexBit = 1U << 31U;
        for (std::uint32_t f = 0; f < mesh.faces.size(); ++f) {
            const auto &face = mesh.faces[f].v;
            auto box = m_node_bounds[face[0]];
            extend(box, m_node_bounds[face[1]]);
            extend(box, m_node_bounds[face[2]]);
            box.face = f;
            m_bounds.push_back(box);
            auto diagonal = m_node_diagonal[face[0]];
            extendDiagonal(diagonal, m_node_diagonal[face[1]]);
            extendDiagonal(diagonal, m_node_diagonal[face[2]]);
            m_face_diagonal[f] = diagonal;
        }
        for (std::uint32_t i = 0; i < m_node_bounds.size(); ++i) {
            auto box = m_node_bounds[i];
            box.face = i | vertexBit;
            m_bounds.push_back(box);
        }
        // Sweep actual features, not face pairs expanded into 15 redundant tests.
        // Each VF and each unordered EE candidate is emitted exactly once.
        const auto sweep = [&]<bool VF>() {
#ifdef HYPRIMATE_PAPER_CONTACT_METER
            if (contact_meter::receipt.active && !contact_meter::receipt.cut) {
                contact_meter::receipt.sweep = VF ? 1 : 2;
                if (VF)
                    ++contact_meter::receipt.vf_sweeps;
                else
                    ++contact_meter::receipt.ee_sweeps;
            }
#endif
            PAPER_METER(Bounds, m_bounds.size());
            PAPER_METER(Sort, contact_meter::sort_charge(m_bounds.size()));
            if (m_bounds.empty()) return;
            Vec3 span{}, lo = m_bounds[0].lo, hi = m_bounds[0].hi;
            for (const auto &box : m_bounds) {
                span = add(span, sub(box.hi, box.lo));
                lo = {std::min(lo.x, box.lo.x), std::min(lo.y, box.lo.y), std::min(lo.z, box.lo.z)};
                hi = {std::max(hi.x, box.hi.x), std::max(hi.y, box.hi.y), std::max(hi.z, box.hi.z)};
            }
            const Vec3 extent = sub(hi, lo);
            const Vec3 score{extent.x / std::max(span.x, 1e-30),
                extent.y / std::max(span.y, 1e-30),
                extent.z / std::max(span.z, 1e-30)};
            const unsigned axis =
                score.z > score.x && score.z > score.y ? 2U : (score.y > score.x ? 1U : 0U);
            const auto coordinate = [axis](Vec3 p) {
                return axis == 0 ? p.x : (axis == 1 ? p.y : p.z);
            };
            sweep_keys.resize(m_bounds.size());
            for (std::uint32_t i = 0; i < m_bounds.size(); ++i)
                sweep_keys[i] = {
                    coordinate(m_bounds[i].lo), coordinate(m_bounds[i].hi), m_bounds[i].face, i};
            std::sort(
                sweep_keys.begin(), sweep_keys.end(), [&](const SweepKey &a, const SweepKey &b) {
#ifdef HYPRIMATE_PAPER_CONTACT_METER
                    if (contact_meter::receipt.active) ++contact_meter::receipt.comparisons;
#endif
                    return a.lo == b.lo ? a.face < b.face : a.lo < b.lo;
                });
            // Visit the full boxes through their sorted keys; do not copy them.
            m_active.clear();
            active_vertices.clear();
            // The two axes the sweep does not order by; the sweep axis itself is already
            // settled by membership of the active list (earlier start, later end).
            const unsigned across[2] = {(axis + 1) % 3, (axis + 2) % 3};
            const auto component = [](const Vec3 &p, unsigned k) {
                return k == 0 ? p.x : (k == 1 ? p.y : p.z);
            };
            const auto diagonalFor = [&](std::uint32_t id) -> const DiagonalBounds & {
                if constexpr (!VF)
                    return m_edge_diagonal[id];
                else
                    return (id & vertexBit) ? m_node_diagonal[id & ~vertexBit]
                                            : m_face_diagonal[id];
            };
            for (const auto &key : sweep_keys) {
                const auto &a = m_bounds[key.source];
                const double start = key.lo;
                const double aLo[2] = {component(a.lo, across[0]), component(a.lo, across[1])};
                const double aHi[2] = {component(a.hi, across[0]), component(a.hi, across[1])};
#if defined(__wasm_simd128__)
                const auto across_lo = wasm_v128_load(aLo);
                const auto across_hi = wasm_v128_load(aHi);
#endif
                // A box scans the list of the opposite kind in a vertex-face sweep.
                const bool vertex = VF && (a.face & vertexBit) != 0;
                auto &own = vertex ? active_vertices : m_active;
                auto &scan = VF && !vertex ? active_vertices : m_active;
#ifdef HYPRIMATE_PAPER_CONTACT_METER
                PAPER_METER(Prune, scan.size());
                PAPER_METER(Candidate, scan.size());
#endif
                const auto &ad = diagonalFor(a.face);
                std::size_t ended = 0;
                for (const auto &entry : scan) {
                    // An interval that has ended is rejected here rather than erased before
                    // every box; the list is compacted once enough of them have ended.
                    const bool over = entry.hi < start;
                    ended += over;
#if defined(__wasm_simd128__)
                    // Compare both unsorted axes without changing the scalar overlap predicate.
                    const bool separated_across = wasm_v128_any_true(
                        wasm_v128_or(wasm_f64x2_gt(across_lo, wasm_v128_load(entry.across_hi)),
                            wasm_f64x2_gt(wasm_v128_load(entry.across_lo), across_hi)));
                    if (over | separated_across) continue;
#else
                    if (over | (aLo[0] > entry.across_hi[0]) | (entry.across_lo[0] > aHi[0]) |
                        (aLo[1] > entry.across_hi[1]) | (entry.across_lo[1] > aHi[1]))
                        continue;
#endif
                    // Neighbouring features share a vertex or an edge node and are never
                    // emitted. Most boxes that touch are neighbours, so reject them before
                    // the costlier diagonal-axis test.
                    std::array<std::uint32_t, 4> feature{};
                    if constexpr (VF) {
                        const auto node = vertex ? a.face & ~vertexBit : entry.face & ~vertexBit;
                        const auto face = mesh.faces[vertex ? entry.face : a.face].v;
                        if (node == face[0] || node == face[1] || node == face[2]) continue;
                        feature = {node, face[0], face[1], face[2]};
                    } else {
                        const auto &u = m_edges[a.face];
                        const auto &v = m_edges[entry.face];
                        if (u[0] == v[0] || u[0] == v[1] || u[1] == v[0] || u[1] == v[1]) continue;
                        feature = {u[0], u[1], v[0], v[1]};
                    }
                    const auto &bd = diagonalFor(entry.face);
                    bool separated = false;
                    for (unsigned diagonal = 0; diagonal < 6; ++diagonal) {
                        if (ad.lo[diagonal] > bd.hi[diagonal] ||
                            bd.lo[diagonal] > ad.hi[diagonal]) {
                            separated = true;
                            break;
                        }
                    }
                    if (separated) continue;
                    m_features.push_back(
                        {VF ? 0U : 1U, feature[0], feature[1], feature[2], feature[3]});
                }
                if (ended >= 8)
                    std::erase_if(scan, [start](const ActiveBox &box) { return box.hi < start; });
                own.push_back({key.hi, {aLo[0], aLo[1]}, {aHi[0], aHi[1]}, a.face});
            }
        };
        sweep.template operator()<true>();
        PAPER_METER_CUT();
        m_bounds.clear();
        for (std::uint32_t e = 0; e < m_edges.size(); ++e) {
            auto box = m_node_bounds[m_edges[e][0]];
            extend(box, m_node_bounds[m_edges[e][1]]);
            box.face = e;
            m_bounds.push_back(box);
            auto diagonal = m_node_diagonal[m_edges[e][0]];
            extendDiagonal(diagonal, m_node_diagonal[m_edges[e][1]]);
            m_edge_diagonal[e] = diagonal;
        }
        sweep.template operator()<false>();
    }

    void ContactSolver::narrowphase(const Topology &mesh, double thickness) {
        m_contacts.clear();
        for (const auto &feature : m_features) {
            const std::array<std::uint32_t, 4> index{
                feature[1], feature[2], feature[3], feature[4]};
            if (intrinsically_local(mesh, index, feature[0] == 0, thickness)) continue;
            Witness witness;
            Vec3 normal;
            double impact = 0;
            if (!swept(mesh, index, feature[0] == 0, thickness, witness, normal, impact)) continue;
            Vec3 previous{};
            double mass = 0;
            for (unsigned i = 0; i < 4; ++i) {
                const auto &node = mesh.nodes[index[i]];
                const Vec3 atImpact = add(node.prev, mul(sub(node.x, node.prev), impact));
                previous = add(previous, mul(atImpact, witness.weight[i]));
                mass += node.inv_mass * witness.weight[i] * witness.weight[i];
            }
            if (mass > 1e-24)
                m_contacts.push_back({index, witness.weight, normal, {}, 0, previous, 1 / mass});
            for (const auto i : index) m_protected[i] = 1;
        }
    }

    void ContactSolver::resolve_impacts(Topology &mesh, double thickness) {
#ifdef HYPRIMATE_PAPER_CONTACT_METER
        const contact_meter::Scope meterScope(mesh.nodes.size(), mesh.faces.size(), m_edges.size());
#endif
        const double core = thickness * 0.001;
        // Resolve newly discovered hard-core impacts by removing only closing
        // normal motion. Tangential and separating wing motion remains free.
        for (unsigned refinement = 0; refinement < 8; ++refinement) {
#ifdef HYPRIMATE_PAPER_CONTACT_METER
            if (!contact_meter::receipt.cut) {
                contact_meter::receipt.phase = 1;
                contact_meter::receipt.iteration = refinement;
                contact_meter::receipt.sweep = 0;
            }
#endif
            broadphase(mesh, core);
            PAPER_METER_CUT();
            bool found = false, corrected = false;
            for (const auto &feature : m_features) {
#ifdef HYPRIMATE_PAPER_CONTACT_METER
                contact_meter::receipt.sweep = 0;
#endif
                PAPER_METER(Residual, 1);
                const std::array<std::uint32_t, 4> index{
                    feature[1], feature[2], feature[3], feature[4]};
                Witness witness;
                Vec3 normal;
                double radius = 0, impact = 1;
                const bool impactFound = residual_impact(
                    mesh, index, feature[0] == 0, thickness, witness, normal, radius, impact);
                PAPER_METER_CUT();
                if (!impactFound) continue;
                found = true;
                Vec3 relative{};
                double mass = 0;
                for (unsigned i = 0; i < 4; ++i) {
                    const auto &node = mesh.nodes[index[i]];
                    relative = add(relative, mul(node.x, witness.weight[i]));
                    mass += node.inv_mass * witness.weight[i] * witness.weight[i];
                    m_protected[index[i]] = 1;
                }
                if (mass <= 1e-24) continue;
                const double target = radius + std::max(1e-10, radius * 1e-5);
                const double impulse = (target - dot(relative, normal)) / mass;
                if (impulse <= 0) continue;
                for (unsigned i = 0; i < 4; ++i) {
                    auto &node = mesh.nodes[index[i]];
                    node.x = add(node.x, mul(normal, impulse * node.inv_mass * witness.weight[i]));
                }
                corrected = true;
            }
            if (!found) return;
            if (!corrected) break;
        }

        // Bounded normal refinement can leave mutually blocking impacts.
        // Limit only their connected material zones, not the entire sheet.
        const std::size_t count = mesh.nodes.size();
        auto &goal = m_impact_goal;
        auto &transport = m_impact_transport;
        auto &parent = m_impact_parent;
        auto &fraction = m_impact_fraction;
        auto &mass = m_impact_mass;
        auto &fixed = m_impact_fixed;
        goal.resize(count);
        PAPER_METER(Update, count * 6);
        transport.resize(count);
        parent.resize(count);
        fraction.assign(count, 1);
        mass.resize(count);
        fixed.assign(count, 0);
        for (std::uint32_t i = 0; i < count; ++i) {
            parent[i] = i;
            goal[i] = mesh.nodes[i].x;
        }
        const auto root = [&](std::uint32_t i) {
#ifdef HYPRIMATE_PAPER_CONTACT_METER
            if (!contact_meter::limit(contact_meter::Root)) return i;
            contact_meter::observe(contact_meter::Root);
#endif
            while (parent[i] != i) {
#ifdef HYPRIMATE_PAPER_CONTACT_METER
                if (!contact_meter::limit(contact_meter::Root)) return i;
                contact_meter::observe(contact_meter::Root);
#endif
                parent[i] = parent[parent[i]];
                i = parent[i];
            }
            return i;
        };
        // Redetection after every update catches impacts introduced at the zone
        // boundary. Conflicting prescriptions may remain unresolved, so keep the
        // iteration bound even after a component has reached zero fraction.
        for (std::size_t iteration = 0; iteration <= count * 2; ++iteration) {
#ifdef HYPRIMATE_PAPER_CONTACT_METER
            if (!contact_meter::receipt.cut) {
                contact_meter::receipt.phase = 2;
                contact_meter::receipt.iteration = static_cast<std::uint32_t>(iteration);
                contact_meter::receipt.sweep = 0;
            }
#endif
            broadphase(mesh, core);
            PAPER_METER_CUT();
            bool changed = false;
            for (const auto &feature : m_features) {
#ifdef HYPRIMATE_PAPER_CONTACT_METER
                contact_meter::receipt.sweep = 0;
#endif
                const std::array<std::uint32_t, 4> index{
                    feature[1], feature[2], feature[3], feature[4]};
                const auto first = root(index[0]);
                PAPER_METER_CUT();
                bool internal = fraction[first] == 0 && fixed[first] != 2;
                for (const auto i : index) {
                    internal = internal && root(i) == first;
                    PAPER_METER_CUT();
                }
                // A rigidly translated feature pair has exactly its initial
                // relative trajectory; it cannot introduce an intersection.
                if (internal) continue;
                PAPER_METER(Residual, 1);
                Witness witness;
                Vec3 normal;
                double radius = 0, impact = 1;
                const bool impactFound = residual_impact(
                    mesh, index, feature[0] == 0, thickness, witness, normal, radius, impact);
                PAPER_METER_CUT();
                if (!impactFound) continue;
                auto merged = first;
                bool previously_limited = false, joining = false;
                for (const auto i : index) {
                    const auto component = root(i);
                    PAPER_METER_CUT();
                    merged = std::min(merged, component);
                    joining = joining || component != first;
                    previously_limited = previously_limited || fraction[component] < 1;
                }
                const double nextFraction = previously_limited ? 0 : impact * 0.9999;
                for (const auto i : index) m_protected[i] = 1;
                if (!joining && fraction[merged] == nextFraction) continue;
                for (const auto i : index) {
                    const auto component = root(i);
                    PAPER_METER_CUT();
                    parent[component] = merged;
                }
                fraction[merged] = nextFraction;
                // The merged component's prescribed frame is not known until
                // it is recomputed below; do not treat it as rigid in this pass.
                fixed[merged] = 2;
                changed = true;
            }
            if (!changed) return;
            PAPER_METER(Update, count * 6);
            std::fill(transport.begin(), transport.end(), Vec3{});
            std::fill(mass.begin(), mass.end(), 0);
            std::fill(fixed.begin(), fixed.end(), 0);
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto component = root(i);
                PAPER_METER_CUT();
                if (fraction[component] == 1) continue;
                const auto movement = sub(goal[i], mesh.nodes[i].prev);
                if (mesh.nodes[i].inv_mass <= 0) {
                    // A shared prescription fixes the frame; conflicting
                    // prescriptions have no common rigid transport.
                    if (!fixed[component]) {
                        transport[component] = movement;
                        fixed[component] = 1;
                    } else if (fixed[component] == 1 && (transport[component].x != movement.x ||
                                                            transport[component].y != movement.y ||
                                                            transport[component].z != movement.z)) {
                        transport[component] = {};
                        fixed[component] = 2;
                    }
                } else if (!fixed[component]) {
                    const double weight = 1 / mesh.nodes[i].inv_mass;
                    transport[component] = add(transport[component], mul(movement, weight));
                    mass[component] += weight;
                }
            }
            for (std::uint32_t i = 0; i < count; ++i) {
                if (parent[i] == i && fraction[i] < 1 && !fixed[i] && mass[i] > 0)
                    transport[i] = mul(transport[i], 1 / mass[i]);
            }
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto component = root(i);
                PAPER_METER_CUT();
                const auto common = transport[component];
                // Prescribed trajectories are immutable, even when the group
                // cannot be made rigid. Only movable nodes are limited.
                mesh.nodes[i].x = fraction[component] == 1 || mesh.nodes[i].inv_mass <= 0
                                      ? goal[i]
                                      : add(mesh.nodes[i].prev,
                                            add(common,
                                                mul(sub(sub(goal[i], mesh.nodes[i].prev), common),
                                                    fraction[component])));
            }
        }
    }

    void ContactSolver::solve(Topology &mesh,
        double thickness,
        double friction,
        void (*elasticity)(void *),
        void *context,
        Quality quality) {
        if (!(thickness > 0) || !std::isfinite(thickness)) {
            for (auto &node : mesh.nodes) node.contact = false;
            return;
        }
        friction = std::isfinite(friction) ? std::max(0.0, friction) : 0;
        // Faces are public and can be replaced without changing their count or
        // storage, so compare the complete index sequence rather than an identity
        // or a hash. Elasticity callbacks cannot remesh during a solve.
        const bool sameFaces =
            edge_faces_valid && m_edge_faces.size() == mesh.faces.size() &&
            std::equal(m_edge_faces.begin(),
                m_edge_faces.end(),
                mesh.faces.begin(),
                [](const auto &cached, const auto &face) { return cached == face.v; });
        if (!sameFaces) {
            // A failed allocation must not leave a partially rebuilt cache valid.
            edge_faces_valid = false;
            m_edges.clear();
            m_edge_faces.clear();
            m_edge_faces.reserve(mesh.faces.size());
            for (const auto &face : mesh.faces) {
                m_edge_faces.push_back(face.v);
                for (unsigned i = 0; i < 3; ++i) {
                    const auto a = face.v[i], b = face.v[(i + 1) % 3];
                    m_edges.push_back({std::min(a, b), std::max(a, b)});
                }
            }
            std::sort(m_edges.begin(), m_edges.end());
            m_edges.erase(std::unique(m_edges.begin(), m_edges.end()), m_edges.end());
            edge_faces_valid = true;
        }
        m_protected.assign(mesh.nodes.size(), 0);
        // Refresh acceleration after projection too: corrections can introduce a
        // contact outside the original swept boxes. No all-pairs solver sweep.
        const bool compact = quality == Quality::Compact;
        const unsigned passes = compact ? 2U : (elasticity ? 5U : 3U);
        const unsigned iterations = compact ? 8U : 16U;
        bool saw_contacts = false;
        for (unsigned pass = 0; pass < passes; ++pass) {
            broadphase(mesh, thickness);
            narrowphase(mesh, thickness);
            saw_contacts = saw_contacts || !m_contacts.empty();
            if (m_contacts.empty()) break;
            bool changed = false;
            const double toleranceSquared = thickness * thickness * 1e-6;
            for (unsigned iteration = 0; iteration < iterations; ++iteration) {
                double largest = 0;
                for (auto &contact : m_contacts) {
                    Vec3 relative{};
                    for (unsigned i = 0; i < 4; ++i) {
                        const auto &node = mesh.nodes[contact.node[i]];
                        const double w = contact.weight[i];
                        relative = add(relative, mul(node.x, w));
                    }
                    const Vec3 displacement = sub(relative, contact.previous);
                    const double next = std::max(0.0,
                        contact.impulse +
                            (thickness - dot(relative, contact.normal)) * contact.inverse_mass);
                    Vec3 correction = mul(contact.normal, next - contact.impulse);
                    contact.impulse = next;
                    const Vec3 tangent =
                        sub(displacement, mul(contact.normal, dot(displacement, contact.normal)));
                    Vec3 target = sub(contact.tangent, mul(tangent, contact.inverse_mass));
                    const double limit = friction * next;
                    const double magnitude = length(target);
                    if (magnitude > limit) target = mul(target, limit / magnitude);
                    correction = add(correction, sub(target, contact.tangent));
                    contact.tangent = target;
                    for (unsigned i = 0; i < 4; ++i) {
                        auto &node = mesh.nodes[contact.node[i]];
                        const Vec3 delta = mul(correction, node.inv_mass * contact.weight[i]);
                        largest = std::max(largest, dot(delta, delta));
                        node.x = add(node.x, delta);
                    }
                }
                changed = changed || largest > toleranceSquared;
                if (largest <= toleranceSquared) break;
            }
            if (!changed) break;
            if (elasticity && pass < (compact ? 1U : 2U)) elasticity(context);
        }
        // A converged nearest tip can hide a later swing of the other
        // vertices. Guard every discovered contact, not only large corrections.
        if (saw_contacts) resolve_impacts(mesh, thickness);
        PAPER_METER_CUT();
        // Unique edge witnesses do not carry an incident face's third vertex.
        // Recover the entire contacting patch before protecting its neighbors.
        for (const auto &face : mesh.faces) {
            if ((m_protected[face.v[0]] & 1U) || (m_protected[face.v[1]] & 1U) ||
                (m_protected[face.v[2]] & 1U))
                for (const auto i : face.v) m_protected[i] |= 2U;
        }
        // Snapshot flags first: propagation is exactly one ring, not an accidental
        // flood through all faces. Topology vetoes edits touching these witnesses.
        for (std::size_t i = 0; i < mesh.nodes.size(); ++i) {
            mesh.nodes[i].contact = (m_protected[i] & 1U) != 0;
            if (m_protected[i]) mesh.nodes[i].contact_age = std::max(mesh.nodes[i].contact_age, 4U);
        }
        for (const auto &face : mesh.faces) {
            if (m_protected[face.v[0]] || m_protected[face.v[1]] || m_protected[face.v[2]]) {
                for (const auto i : face.v)
                    mesh.nodes[i].contact_age = std::max(mesh.nodes[i].contact_age, 4U);
            }
        }
        // Retain scratch capacities; cached edges are checked against faces on reuse.
        m_contacts.clear();
        m_features.clear();
        m_active.clear();
        active_vertices.clear();
        m_bounds.clear();
    }
}  // namespace hyprimate::paper
