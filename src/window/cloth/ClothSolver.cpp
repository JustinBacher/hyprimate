#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <functional>
#include <limits>
#include <queue>
#include <tuple>
#include <utility>

#include "window/cloth/ClothHingeSimd.hpp"
#include "window/cloth/ClothSolver.hpp"

namespace hyprimate::cloth {
    namespace {
        constexpr int SUBSTEPS = 8;
        constexpr float DT = Solver::kTick / SUBSTEPS;
        constexpr float INVERSE_STEP_SQUARED = 1.0F / (DT * DT);
        constexpr float EDGE_ALPHA = 4e-6F * INVERSE_STEP_SQUARED;
        // Stretch and contact need the full 960 Hz integration rate. Curvature
        // changes more slowly: project hinges at 240 Hz, with a stiffer projection
        // to compensate for fewer passes without locking sharp folds.
        constexpr int BEND_INTERVAL = SUBSTEPS / 2;
        constexpr float BEND_ALPHA = .6F * INVERSE_STEP_SQUARED;
        constexpr float CELL = 1.F / SHEET_CELLS;
        constexpr float SEARCH_RADIUS = 1.48F * CELL;
        constexpr float CONTACT_GAP = .9F * CELL;
        constexpr float PI = 3.14159265358979323846F;
        constexpr std::size_t GRID = SHEET_CELLS + 1;

        // Divide all three coordinates at once, without replacing division with a
        // rounded reciprocal.
        Point divide(Point point, float divisor) noexcept {
            return point / divisor;
        }

        // Evaluate acos(c) as 2 asin(sqrt((1 - c) / 2)) for absolute cosine c.
        [[gnu::always_inline]] inline float angle(
            Point edge, Point left, Point right, float product) noexcept {
            const float cosine = dot(left, right) / std::sqrt(product);
            const float absCosine = std::min(std::abs(cosine), 1.0F);
            using namespace hinge_angle;
            const float s = (1 - absCosine) * .5F;
            const float series = 1 + s * (C3 + s * (C5 + s * (C7 + s * (C9 + s * C11))));
            const float magnitude = (2 * std::sqrt(s)) * series;
            const float sign = dot(cross(right, left), edge) < 0 ? -1.0F : 1.0F;
            return sign * (cosine < 0 ? PI - magnitude : magnitude);
        }

        struct Contact {
            Point normal;
            float depth{};
            float time = std::numeric_limits<float>::infinity();
        };

        bool contains(const Box &box, Point point) noexcept {
            return point.x > box.min.x && point.x < box.max.x && point.y > box.min.y &&
                   point.y < box.max.y && point.z > box.min.z && point.z < box.max.z;
        }

        // Already expanded for the vertex radius. Only return an entry on the original sweep;
        // an initially embedded point is handled by the depenetration pass.
        Contact box_entry(Point previous, Point next, const Box &box) noexcept {
            if (std::max(previous.x, next.x) <= box.min.x ||
                std::min(previous.x, next.x) >= box.max.x ||
                std::max(previous.y, next.y) <= box.min.y ||
                std::min(previous.y, next.y) >= box.max.y ||
                std::max(previous.z, next.z) <= box.min.z ||
                std::min(previous.z, next.z) >= box.max.z) {
                return {};
            }
            const std::array<float, 3> start{previous.x, previous.y, previous.z};
            const std::array<float, 3> end{next.x, next.y, next.z};
            const std::array<float, 3> minValue{box.min.x, box.min.y, box.min.z};
            const std::array<float, 3> maxValue{box.max.x, box.max.y, box.max.z};
            constexpr std::array<Point, 3> axes{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
            float enter = -std::numeric_limits<float>::infinity();
            float leave = 1;
            Contact entry;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const float change = end[axis] - start[axis];
                if (change == 0) {
                    continue;  // broad-phase already established overlap on this axis
                }
                const bool positive = change > 0;
                const float enterValue =
                    ((positive ? minValue[axis] : maxValue[axis]) - start[axis]) / change;
                const float leaveValue =
                    ((positive ? maxValue[axis] : minValue[axis]) - start[axis]) / change;
                if (enterValue > enter) {
                    enter = enterValue;
                    entry = positive
                                ? Contact{axes[axis] * -1, end[axis] - minValue[axis], enterValue}
                                : Contact{axes[axis], maxValue[axis] - end[axis], enterValue};
                }
                leave = std::min(leave, leaveValue);
            }
            return enter >= 0 && enter < leave ? entry : Contact{};
        }

        void project(Contact contact, Point &position, Point &velocity, float friction) noexcept {
            if (!(contact.depth > 0)) {
                return;
            }
            position += contact.normal * contact.depth;
            const auto normalVelocity = contact.normal * dot(velocity, contact.normal);
            const auto tangent = velocity - normalVelocity;
            const float tangentSpeed = std::sqrt(lengthSquared(tangent));
            if (tangentSpeed > 0) {
                velocity -=
                    tangent * std::min((friction * contact.depth) / (tangentSpeed * DT), 1.F);
            }
            velocity -= normalVelocity;
        }

        void extend(Box &box, Point point) noexcept {
            box.min = {std::min(box.min.x, point.x),
                std::min(box.min.y, point.y),
                std::min(box.min.z, point.z)};
            box.max = {std::max(box.max.x, point.x),
                std::max(box.max.y, point.y),
                std::max(box.max.z, point.z)};
        }

        Box empty_bounds() noexcept {
            constexpr float inf = std::numeric_limits<float>::infinity();
            return {{inf, inf, inf}, {-inf, -inf, -inf}};
        }

        Plane contact_plane(
            Point position, std::span<const Obstacle> obstacles, Plane backing) noexcept {
            Plane plane = backing;
            float best = lengthSquared(backing.normal) > 0
                             ? backing.offset - dot(backing.normal, position)
                             : -std::numeric_limits<float>::infinity();
            for (const auto &box : obstacles) {
                const auto local = position - box.center;
                const auto half = box.half_extent;
                const Point closest{std::clamp(local.x, -half.x, half.x),
                    std::clamp(local.y, -half.y, half.y),
                    std::clamp(local.z, -half.z, half.z)};
                const auto delta = local - closest;
                const float distanceSquared = lengthSquared(delta);
                if (distanceSquared > 0) {
                    const float distance = std::sqrt(distanceSquared);
                    if (-distance > best) {
                        const auto NORMAL = delta / distance;
                        plane = {NORMAL, dot(NORMAL, closest) + dot(NORMAL, box.center)};
                        best = -distance;
                    }
                } else {
                    const auto depth =
                        half - Point{std::abs(local.x), std::abs(local.y), std::abs(local.z)};
                    const int axis = depth.x < depth.y ? (depth.z < depth.x ? 2 : 0)
                                                       : (depth.z < depth.y ? 2 : 1);
                    const float smallest = axis == 0 ? depth.x : axis == 1 ? depth.y : depth.z;
                    if (smallest > best) {
                        const Point NORMAL = axis == 0   ? Point{std::copysign(1.F, local.x), 0, 0}
                                             : axis == 1 ? Point{0, std::copysign(1.F, local.y), 0}
                                                         : Point{0, 0, std::copysign(1.F, local.z)};
                        const float halfDistance = axis == 0 ? half.x : axis == 1 ? half.y : half.z;
                        plane = {NORMAL, halfDistance + dot(NORMAL, box.center)};
                        best = smallest;
                    }
                }
            }
            return plane;
        }

        void resolve_boxes(Point previous,
            Point &position,
            Point &velocity,
            std::span<const Box> boxes,
            Plane backing,
            float friction) noexcept {
            Contact first;
            for (const auto &box : boxes) {
                const auto hit = box_entry(previous, position, box);
                if (hit.time < first.time) {
                    first = hit;
                }
            }
            // Select on the true sweep, before either projection changes its direction.
            // Projecting a box's face first cannot hide an earlier backing collision: its
            // corrected endpoint is checked against the backing plane independently.
            project(first, position, velocity, friction);
            project({backing.normal, backing.offset - dot(backing.normal, position)},
                position,
                velocity,
                friction);
            const auto embedded = [&](Point candidate) {
                return std::ranges::any_of(
                    boxes, [&](const Box &box) { return contains(box, candidate); });
            };
            if (!embedded(position)) {
                return;
            }

            // Two radius-expanded boxes may overlap. Resolve against their union rather than
            // alternately projecting inside the other box. Stable box/face order breaks ties.
            Contact closest{.normal = {}, .depth = std::numeric_limits<float>::infinity()};
            Point target = position;
            const auto consider = [&](Point face, Point normal) {
                const float depthValue = dot(face - position, normal);
                if (depthValue > 0 && depthValue < closest.depth &&
                    dot(backing.normal, face) >= backing.offset && !embedded(face)) {
                    closest = {normal, depthValue};
                    target = face;
                }
            };
            for (const auto &box : boxes) {
                consider({box.min.x, position.y, position.z}, {-1, 0, 0});
                consider({box.max.x, position.y, position.z}, {1, 0, 0});
                consider({position.x, box.min.y, position.z}, {0, -1, 0});
                consider({position.x, box.max.y, position.z}, {0, 1, 0});
                consider({position.x, position.y, box.min.z}, {0, 0, -1});
                consider({position.x, position.y, box.max.z}, {0, 0, 1});
            }
            if (std::isfinite(closest.depth)) {
                project(closest, position, velocity, friction);
                position = target;
            }
        }
    }  // namespace

    Solver::Solver(const SheetGrid &rest,
        std::span<const Point> initialPositions,
        std::span<const Point> initialVelocities,
        std::span<const float> inverseMasses) {
        assert(initialPositions.size() == SHEET_GRID_VERTICES &&
               initialVelocities.size() == SHEET_GRID_VERTICES &&
               inverseMasses.size() == SHEET_GRID_VERTICES);
        static_assert(SHEET_GRID_VERTICES < std::numeric_limits<Index>::max());
        std::ranges::copy(initialPositions, m_positions.begin());
        std::ranges::copy(initialVelocities, m_velocities.begin());
        std::ranges::copy(inverseMasses, m_inverseMasses.begin());
        build_constraints(rest);
    }

    Solver::Solver(const SheetGrid &rest,
        const SheetGrid &initialPositions,
        const SheetGrid &initialVelocities,
        const RowInverseMass &rowInverseMass) {
        static_assert(SHEET_GRID_VERTICES < std::numeric_limits<Index>::max());
        for (std::size_t vertex = 0; vertex < SHEET_GRID_VERTICES; ++vertex) {
            m_inverseMasses[vertex] = rowInverseMass[vertex / GRID];
            m_positions[vertex] = {static_cast<float>(initialPositions[vertex].x),
                static_cast<float>(initialPositions[vertex].y),
                static_cast<float>(initialPositions[vertex].z)};
            m_velocities[vertex] = {static_cast<float>(initialVelocities[vertex].x),
                static_cast<float>(initialVelocities[vertex].y),
                static_cast<float>(initialVelocities[vertex].z)};
        }
        build_constraints(rest);
    }

    Solver::Solver(const SheetGrid &rest,
        const SheetGrid &initialPositions,
        const SheetGrid &initialVelocities,
        std::span<const float> freeInverseMass,
        MutablePins) {
        static_assert(SHEET_GRID_VERTICES < std::numeric_limits<Index>::max());
        assert(freeInverseMass.size() == SHEET_GRID_VERTICES);
        assert(std::ranges::all_of(freeInverseMass, [](float v) { return v > 0; }));
        m_mutablePins = true;
        std::ranges::copy(freeInverseMass, m_freeInverseMasses.begin());
        std::ranges::copy(freeInverseMass, m_inverseMasses.begin());
        for (std::size_t vertex = 0; vertex < SHEET_GRID_VERTICES; ++vertex) {
            m_positions[vertex] = {static_cast<float>(initialPositions[vertex].x),
                static_cast<float>(initialPositions[vertex].y),
                static_cast<float>(initialPositions[vertex].z)};
            m_velocities[vertex] = {static_cast<float>(initialVelocities[vertex].x),
                static_cast<float>(initialVelocities[vertex].y),
                static_cast<float>(initialVelocities[vertex].z)};
        }
        build_constraints(rest);
    }

    void Solver::pin(std::size_t vertex) noexcept {
        assert(m_mutablePins);
        if (m_inverseMasses[vertex] == 0) return;
        m_inverseMasses[vertex] = 0;
    }
    void Solver::free(std::size_t vertex) noexcept {
        assert(m_mutablePins);
        if (m_inverseMasses[vertex] != 0) return;
        m_inverseMasses[vertex] = m_freeInverseMasses[vertex];
    }
    void Solver::build_constraints(const SheetGrid &rest) {
        m_broad_bounds = empty_bounds();
        // Seed contact admission from the material bounds. Inherited folds first advance
        // into contact at the same point in the tick sequence as the reference solver.
        for (const auto &point : rest) {
            extend(m_broad_bounds,
                {static_cast<float>(point.x),
                    static_cast<float>(point.y),
                    static_cast<float>(point.z)});
        }
        struct HalfEdge {
            Index low, high, tip;
        };
        std::vector<HalfEdge> halfEdges;
        halfEdges.reserve(SHEET_TRIANGLES * 3);
        for (std::size_t i = 0; i < SHEET_TRIANGLES; ++i) {
            const auto &corners = sheet_triangle(i);
            for (std::size_t j = 0; j < 3; ++j) {
                const auto a = static_cast<Index>(corners[j]);
                const auto b = static_cast<Index>(corners[(j + 1) % 3]);
                halfEdges.push_back(
                    {std::min(a, b), std::max(a, b), static_cast<Index>(corners[(j + 2) % 3])});
            }
        }
        std::ranges::sort(
            halfEdges, {}, [](const HalfEdge &edge) { return std::tuple{edge.low, edge.high}; });
        std::vector<Edge> edges;
        std::vector<Hinge> hinges;
        constexpr std::size_t cells = SHEET_CELLS;
        constexpr auto boundaryEdges = cells * 4;
        constexpr auto meshEdges = ((SHEET_TRIANGLES * 3) + boundaryEdges) / 2;
        constexpr auto stride = cells + 1;
        edges.reserve(meshEdges + (cells * cells));
        hinges.reserve(meshEdges - boundaryEdges);
        const auto restPoint = [&](Index index) {
            const auto &point = rest[index];
            return Point{static_cast<float>(point.x),
                static_cast<float>(point.y),
                static_cast<float>(point.z)};
        };
        const auto addEdge = [&](Index first, Index second, float length) {
            if (m_inverseMasses[first] > 0 || m_inverseMasses[second] > 0) {
                edges.push_back({{first, second}, length});
            }
        };
        for (std::size_t i = 0; i < halfEdges.size();) {
            const auto firstValue = halfEdges[i++];
            const auto origin = restPoint(firstValue.low);
            const auto edgeValue = restPoint(firstValue.high) - origin;
            const float LENGTH = std::sqrt(lengthSquared(edgeValue));
            addEdge(firstValue.low, firstValue.high, LENGTH);
            if (i == halfEdges.size() || halfEdges[i].low != firstValue.low ||
                halfEdges[i].high != firstValue.high) {
                continue;
            }
            const auto secondValue = halfEdges[i++];
            const auto delta = static_cast<std::size_t>(firstValue.high - firstValue.low);
            // Orient the hinge by vertex index, independent of the half-edge sort's ties.
            const auto leftTip = std::min(firstValue.tip, secondValue.tip);
            const auto rightTip = std::max(firstValue.tip, secondValue.tip);
            if (delta == stride - 1) {
                addEdge(leftTip,
                    rightTip,
                    std::sqrt(lengthSquared(restPoint(leftTip) - restPoint(rightTip))));
            }
            if (m_inverseMasses[leftTip] > 0 || m_inverseMasses[rightTip] > 0) {
                const auto leftVector = restPoint(leftTip) - origin;
                const auto rightVector = restPoint(rightTip) - origin;
                const auto leftNormal = cross(leftVector, leftVector - edgeValue);
                const auto rightNormal = cross(rightVector - edgeValue, rightVector);
                const float product = lengthSquared(leftNormal) * lengthSquared(rightNormal);
                hinges.push_back({{firstValue.low, firstValue.high, leftTip, rightTip},
                    product > 0 ? angle(edgeValue, leftNormal, rightNormal, product) : 0});
            }
        }
        // Multi-source shortest paths over the fabric rather than through the volumes
        // folded by it. The constraint only limits extension from the nearest pin.
        m_attachments.reserve(SHEET_GRID_VERTICES);
        // Bounded setup scratch: the fabric adjacency, its pin data and the Dijkstra
        // frontier live in heap sessions here, not on the setup stack.
        struct Neighbors {
            std::array<Index, 8> items;
            std::array<float, 8> lengths;
            std::size_t count{};
        };
        std::vector<Neighbors> graph(SHEET_GRID_VERTICES);
        for (const auto &edge : edges) {
            const auto [A, B] = edge.vertices;
            // A grid vertex has at most eight fabric neighbors; keep the bound explicit.
            assert(graph[A].count < graph[A].items.size());
            graph[A].items[graph[A].count] = B;
            graph[A].lengths[graph[A].count] = edge.restLength;
            graph[A].count++;
            assert(graph[B].count < graph[B].items.size());
            graph[B].items[graph[B].count] = A;
            graph[B].lengths[graph[B].count] = edge.restLength;
            graph[B].count++;
        }
        std::vector<Index> pin(SHEET_GRID_VERTICES);
        std::vector<float> distance(SHEET_GRID_VERTICES, std::numeric_limits<float>::infinity());
        using Item = std::pair<float, Index>;
        std::priority_queue<Item, std::vector<Item>, std::greater<>> todo;
        for (std::size_t i = 0; i < SHEET_GRID_VERTICES; ++i) {
            if (m_inverseMasses[i] == 0) {
                pin[i] = static_cast<Index>(i);
                distance[i] = 0;
                todo.emplace(0, static_cast<Index>(i));
            }
        }
        if (!todo.empty()) {
            while (!todo.empty()) {
                const auto [DISTANCE, VERTEX] = todo.top();
                todo.pop();
                if (DISTANCE != distance[VERTEX]) {
                    continue;
                }
                const auto &neighbors = graph[VERTEX];
                for (std::size_t slot = 0; slot < neighbors.count; ++slot) {
                    const Index neighbor = neighbors.items[slot];
                    const float LENGTH = neighbors.lengths[slot];
                    const float through = DISTANCE + LENGTH;
                    if (through < distance[neighbor]) {
                        distance[neighbor] = through;
                        pin[neighbor] = pin[VERTEX];
                        todo.emplace(through, neighbor);
                    }
                }
            }
            for (std::size_t i = 0; i < SHEET_GRID_VERTICES; ++i) {
                if (m_inverseMasses[i] != 0 && std::isfinite(distance[i])) {
                    m_attachments.push_back({pin[i], static_cast<Index>(i), distance[i]});
                }
            }
        }
        // Define the serial order before leveling: the second diagonal follows its cell.
        std::ranges::sort(edges, {}, [](const Edge &edge) {
            const auto [LOW, HIGH] = edge.vertices;
            const bool otherDiagonal = static_cast<std::size_t>(HIGH - LOW) == GRID + 1;
            return std::tuple{
                LOW, LOW + (otherDiagonal ? 1 : 0), HIGH - (otherDiagonal ? 1 : 0), !otherDiagonal};
        });
        std::ranges::sort(hinges, {}, [](const Hinge &hinge) {
            return std::tuple{
                *std::ranges::min_element(hinge.vertices), hinge.vertices[0], hinge.vertices[1]};
        });
        std::vector<std::size_t> levels;
        m_edges = make_batches(std::move(edges), levels);
        m_hinges = make_batches(std::move(hinges), levels);
    }

    template <typename Constraint>
    Solver::Batches<Constraint> Solver::make_batches(
        std::vector<Constraint> constraints, std::vector<std::size_t> &levels) {
        Batches<Constraint> result;
        result.constraints.resize(constraints.size());
        levels.clear();
        levels.reserve(constraints.size());

        // An ordered level must follow every earlier constraint sharing any of its vertices.
        // Heap session, so the setup stack never carries a per-vertex array.
        std::vector<std::size_t> next_level(SHEET_GRID_VERTICES, 0);
        for (const auto &constraint : constraints) {
            std::size_t level = 0;
            for (auto vertex : constraint.vertices) {
                level = std::max(level, next_level[vertex]);
            }
            for (auto vertex : constraint.vertices) {
                next_level[vertex] = level + 1;
            }
            if (level == result.ends.size()) {
                result.ends.push_back(1);
            } else {
                ++result.ends[level];
            }
            levels.push_back(level);
        }

        // Reuse the counts as write cursors. Input-order placement preserves level ties
        // (and thus SIMD lane packing) and leaves each cursor at its exclusive end.
        std::size_t offset = 0;
        for (auto &cursor : result.ends) {
            offset += std::exchange(cursor, offset);
        }
        for (std::size_t i = 0; i < constraints.size(); ++i) {
            result.constraints[result.ends[levels[i]]++] = constraints[i];
        }
        return result;
    }

    void Solver::solve_rod(const Rod &rod) noexcept {
        if (rod.order.empty()) return;
        float bound = -std::numeric_limits<float>::infinity();
        for (const auto vertex : rod.order) {
            if (m_inverseMasses[vertex] != 0) {
                auto &position = m_positions[vertex];
                position.y = rod.y;
                position.z = std::clamp(position.z, rod.zMin, rod.zMax);
                position.x =
                    m_previous[vertex].x + (position.x - m_previous[vertex].x) * (1 - rod.friction);
                if (rod.direction * position.x < bound) {
                    position.x = bound / rod.direction;
                }
            }
            bound = rod.direction * m_positions[vertex].x + rod.gap;
        }
    }
    void Solver::solve_edges() noexcept {
        std::size_t index = 0;
        for (const auto end : m_edges.ends) {
            // Edges in one level share no vertices. Never pack across levels.
            for (; end - index >= 4; index += 4) {
                simd::solve_edges4(m_positions,
                    m_inverseMasses,
                    std::span<const Edge, 4>{m_edges.constraints.data() + index, 4},
                    EDGE_ALPHA);
            }
            for (; index < end; ++index) {
                const auto &edge = m_edges.constraints[index];
                const auto [LOW, HIGH] = edge.vertices;
                const auto delta = m_positions[HIGH] - m_positions[LOW];
                const float length = std::sqrt(lengthSquared(delta));
                const float invLow = m_inverseMasses[LOW];
                const float invHigh = m_inverseMasses[HIGH];
                const float denominator = length * (invLow + invHigh + EDGE_ALPHA);
                if (denominator >= 1e-12F) {
                    const auto correction = divide(delta * (length - edge.restLength), denominator);
                    m_positions[LOW] += correction * invLow;
                    m_positions[HIGH] -= correction * invHigh;
                }
            }
        }
    }

    void Solver::solve_hinges() noexcept {
        std::size_t index = 0;
        for (const auto end : m_hinges.ends) {
            // Hinges in one level share no vertices. Never pack across levels.
            for (; end - index >= 4; index += 4) {
                simd::solve_hinges4(m_positions,
                    m_inverseMasses,
                    std::span<const Hinge, 4>{m_hinges.constraints.data() + index, 4},
                    BEND_ALPHA,
                    PI);
            }
            for (; index < end; ++index) {
                const auto &hinge = m_hinges.constraints[index];
                const auto [LOW, HIGH, LEFT, RIGHT] = hinge.vertices;
                const auto edge = m_positions[HIGH] - m_positions[LOW];
                const auto leftTip = m_positions[LEFT] - m_positions[HIGH];
                const auto rightTip = m_positions[RIGHT] - m_positions[HIGH];
                auto left_normal = cross(m_positions[LEFT] - m_positions[LOW], leftTip);
                auto right_normal = cross(rightTip, m_positions[RIGHT] - m_positions[LOW]);
                const float leftArea = lengthSquared(left_normal);
                const float rightArea = lengthSquared(right_normal);
                const float areaProduct = leftArea * rightArea;
                const float length = std::sqrt(lengthSquared(edge));
                if (length < 1e-6F || areaProduct < 1e-24F) {
                    continue;
                }
                float bend = angle(edge, left_normal, right_normal, areaProduct) - hinge.restAngle;
                if (bend > PI) {
                    bend -= 2 * PI;
                } else if (bend < -PI) {
                    bend += 2 * PI;
                }
                if (bend == 0) {
                    continue;
                }
                left_normal = divide(left_normal, leftArea);
                right_normal = divide(right_normal, rightArea);
                const auto leftGrad = left_normal * length;
                const auto rightGrad = right_normal * length;
                const auto lowGrad = divide(
                    left_normal * dot(leftTip, edge) + right_normal * dot(rightTip, edge), length);
                const auto highGrad = Point{} - lowGrad - leftGrad - rightGrad;
                const float invLow = m_inverseMasses[LOW];
                const float invHigh = m_inverseMasses[HIGH];
                const float invLeft = m_inverseMasses[LEFT];
                const float invRight = m_inverseMasses[RIGHT];
                // One XPBD projection per substep: the multiplier always starts at zero.
                const float scale = -bend / ((invLow * lengthSquared(lowGrad)) +
                                                (invHigh * lengthSquared(highGrad)) +
                                                (invLeft * lengthSquared(leftGrad)) +
                                                (invRight * lengthSquared(rightGrad)) + BEND_ALPHA);
                m_positions[LOW] += lowGrad * (scale * invLow);
                m_positions[HIGH] += highGrad * (scale * invHigh);
                m_positions[LEFT] += leftGrad * (scale * invLeft);
                m_positions[RIGHT] += rightGrad * (scale * invRight);
            }
        }
    }

    void Solver::solve_attachments() noexcept {
        for (const auto &constraint : m_attachments) {
            const auto anchor = m_positions[constraint.pin];
            auto &position = m_positions[constraint.vertex];
            const auto delta = position - anchor;
            const float squared = lengthSquared(delta);
            if (squared > constraint.range * constraint.range) {
                position = anchor + divide(delta * constraint.range, std::sqrt(squared));
            }
        }
    }

    int Solver::self_contact_interval() const noexcept {
        // Rigid translation does not require more searches. Fast relative motion
        // can cross the margin between the search radius and the contact gap.
        const Point center = m_velocities[SHEET_GRID_VERTICES / 2];
        float peak = 0;
        for (const auto &velocity : m_velocities) {
            peak = std::max(peak, lengthSquared(velocity - center));
        }
        if (peak > 3.8F * 3.8F) return SUBSTEPS / 4;
        if (peak > 3.F * 3.F) return SUBSTEPS / 2;
        return SUBSTEPS;
    }

    bool Solver::panel_is_spread() const noexcept {
        // Bound the separation along the dominant grid axis: each forward
        // step gains at least the minimum edge component, and a perpendicular
        // step loses at most the largest drift. Non-neighbors are >=2 steps apart.
        float min_x = CELL, min_y = CELL, drift_x = 0, drift_y = 0;
        for (std::size_t i = 0; i < SHEET_GRID_VERTICES; ++i) {
            if (i % GRID != 0) {
                const auto EDGE = m_positions[i] - m_positions[i - 1];
                min_x = std::min(min_x, EDGE.x);
                drift_y = std::max(drift_y, std::abs(EDGE.y));
            }
            if (i >= GRID) {
                const auto EDGE = m_positions[i] - m_positions[i - GRID];
                min_y = std::min(min_y, -EDGE.y);
                drift_x = std::max(drift_x, std::abs(EDGE.x));
            }
        }
        return 2 * std::min(min_x - drift_x, min_y - drift_y) > SEARCH_RADIUS;
    }

    void Solver::find_self_contacts() noexcept {
        m_pairCount = 0;
        if (panel_is_spread()) return;
        constexpr Index empty = std::numeric_limits<Index>::max();
        constexpr std::size_t mask = BIN_STRIDE * BIN_STRIDE - 1;
        static_assert(SHEET_GRID_VERTICES < empty && mask < empty);
        m_heads.fill(empty);
        for (std::size_t i = 0; i < SHEET_GRID_VERTICES; ++i) {
            const auto p = m_positions[i];
            // Out-of-range motion must never reach a trapping WASM float-to-int conversion.
            if (!(std::abs(p.x) < 1e7F && std::abs(p.y) < 1e7F)) return;
            const auto xValue = static_cast<int>(std::floor(p.x / SEARCH_RADIUS));
            const auto yValue = static_cast<int>(std::floor(p.y / SEARCH_RADIUS));
            const auto BIN =
                (static_cast<std::size_t>(xValue) + BIN_STRIDE * static_cast<std::size_t>(yValue)) &
                mask;
            m_bins[i] = static_cast<Index>(BIN);
            m_links[i] = std::exchange(m_heads[BIN], static_cast<Index>(i));
        }
        // Half-stencil plus the remainder of our own chain visits each pair once.
        // Bound visits as well as output for an edge-on or fully crumpled panel.
        std::size_t budget = 24 * SHEET_GRID_VERTICES;
        for (std::size_t i = 0; i < SHEET_GRID_VERTICES; ++i) {
            const auto BIN = m_bins[i];
            for (auto j : {m_links[i],
                     m_heads[(BIN + 1) & mask],
                     m_heads[(BIN + BIN_STRIDE - 1) & mask],
                     m_heads[(BIN + BIN_STRIDE) & mask],
                     m_heads[(BIN + BIN_STRIDE + 1) & mask]}) {
                for (; j != empty; j = m_links[j]) {
                    if (budget-- == 0) return;
                    if (lengthSquared(m_positions[i] - m_positions[j]) >=
                        SEARCH_RADIUS * SEARCH_RADIUS)
                        continue;
                    if (m_inverseMasses[i] + m_inverseMasses[j] == 0) continue;
                    // Structural edges and both shear diagonals already constrain these pairs.
                    const auto dx = static_cast<int>(i % GRID) - static_cast<int>(j % GRID);
                    const auto dy = static_cast<int>(i / GRID) - static_cast<int>(j / GRID);
                    if (std::abs(dx) <= 1 && std::abs(dy) <= 1) continue;
                    m_pairs[m_pairCount++] = {static_cast<Index>(i), j};
                    if (m_pairCount == m_pairs.size()) return;
                }
            }
        }
    }

    void Solver::solve_self_contacts(float maxCorrection) noexcept {
        for (const auto &[a, b] : std::span(m_pairs).first(m_pairCount)) {
            auto normal = m_positions[a] - m_positions[b];
            const float squared = lengthSquared(normal);
            if (squared >= CONTACT_GAP * CONTACT_GAP) continue;
            const float distance = std::sqrt(squared);
            if (distance < 1e-7F) {
                normal = m_previous[a] - m_previous[b];
                const float old = std::sqrt(lengthSquared(normal));
                normal = old > 1e-7F ? normal / old : Point{0, 0, 1};
            } else {
                normal = normal / distance;
            }
            // Unilateral, compliant separation. Limit the impulse when starting
            // from a deeply gathered curtain; velocity is reconstructed below.
            const float inverseMass = m_inverseMasses[a] + m_inverseMasses[b];
            const auto correction =
                normal * (std::min(CONTACT_GAP - distance, maxCorrection) / (inverseMass + .2F));
            m_positions[a] += correction * m_inverseMasses[a];
            m_positions[b] -= correction * m_inverseMasses[b];
        }
    }

    void Solver::step(const StepSettings &settings) noexcept {
        const float dampingValue = std::max(0.0F, 1 - settings.damping * DT);
        const float gravityValue = settings.gravity * DT;
        const Point padding{settings.radius, settings.radius, settings.radius};
        const Point minValue = m_broad_bounds.min - padding;
        const Point maxValue = m_broad_bounds.max + padding;
        std::size_t count = 0;
        const auto obstacles = settings.boxes.first(std::min(settings.boxes.size(), kMaxBoxes));
        for (std::size_t i = 0; i < obstacles.size(); ++i) {
            const auto &box = obstacles[i];
            const auto low = box.center - box.half_extent;
            const auto high = box.center + box.half_extent;
            m_expanded[i] = {low - padding, high + padding};
            if (minValue.x <= high.x && minValue.y <= high.y && minValue.z <= high.z &&
                maxValue.x >= low.x && maxValue.y >= low.y && maxValue.z >= low.z) {
                m_active[count++] = box;
            }
        }
        const auto normalValue = settings.backing.normal;
        const bool hasBacking = lengthSquared(normalValue) > 0;
        const Point backCorner{normalValue.x >= 0 ? minValue.x : maxValue.x,
            normalValue.y >= 0 ? minValue.y : maxValue.y,
            normalValue.z >= 0 ? minValue.z : maxValue.z};
        const bool backingValue =
            hasBacking && dot(normalValue, backCorner) <= settings.backing.offset;
        const Plane selectedBacking = backingValue ? settings.backing : Plane{};
        const bool contacts = backingValue || count != 0;
        if (contacts) {
            const auto active = std::span(m_active).first(count);
            for (std::size_t i = 0; i < m_positions.size(); ++i) {
                m_planes[i] = contact_plane(m_positions[i], active, selectedBacking);
            }
        }
        const int interval = self_contact_interval();
        const float maxCorrection = (interval == SUBSTEPS ? .08F : .10F) * CELL;
        for (int iteration = 0; iteration < SUBSTEPS; ++iteration) {
            if (iteration % interval == 0) find_self_contacts();
            for (std::size_t i = 0; i < m_positions.size(); ++i) {
                auto &velocity = m_velocities[i];
                if (m_inverseMasses[i] > 0) {
                    velocity.y += gravityValue;
                    velocity *= dampingValue;
                }
                m_previous[i] = m_positions[i];
                m_positions[i] += velocity * DT;
            }
            if (iteration % BEND_INTERVAL == 0) solve_hinges();
            solve_edges();
            solve_attachments();
            solve_self_contacts(maxCorrection);
            solve_rod(settings.rod);
            for (std::size_t i = 0; i < m_positions.size(); ++i) {
                if (m_inverseMasses[i] == 0) {
                    continue;
                }
                auto &position = m_positions[i];
                auto &velocity = m_velocities[i];
                velocity = divide(position - m_previous[i], DT);
                if (contacts) {
                    const auto plane = m_planes[i];
                    const float depth =
                        settings.radius - (dot(plane.normal, position) - plane.offset);
                    project({plane.normal, depth}, position, velocity, settings.friction);
                }
                if (count > 1) {
                    // Resolve seams where a face projection can push into an adjoining box.
                    const Plane expandedBacking =
                        backingValue ? Plane{normalValue, settings.backing.offset + settings.radius}
                                     : Plane{};
                    resolve_boxes(m_previous[i],
                        position,
                        velocity,
                        std::span(m_expanded).first(obstacles.size()),
                        expandedBacking,
                        settings.friction);
                } else if (!obstacles.empty()) {
                    // Catch a complete crossing even if it spans adjacent substeps. Ordinary
                    // shallow entries retain the contact plane selected for this tick.
                    Contact first;
                    for (const auto &box : std::span(m_expanded).first(obstacles.size())) {
                        const auto hit = box_entry(m_previous[i], position, box);
                        if (!(hit.time < first.time)) {
                            continue;
                        }
                        const float thickness = std::abs(dot(hit.normal, box.max - box.min));
                        const float travel = -dot(hit.normal, velocity) * kTick;
                        if (!contains(box, position) || travel >= thickness) {
                            first = hit;
                        }
                    }
                    project(first, position, velocity, settings.friction);
                }
            }
        }
        if (settings.speedCap > 0) {
            const float capSquared = settings.speedCap * settings.speedCap;
            for (std::size_t i = 0; i < m_velocities.size(); ++i) {
                if (m_inverseMasses[i] > 0) {
                    const float speedSquared = lengthSquared(m_velocities[i]);
                    if (speedSquared > capSquared) {
                        m_velocities[i] *= std::sqrt(capSquared / speedSquared);
                    }
                }
            }
        }
        if (hasBacking || !obstacles.empty()) {
            m_broad_bounds = empty_bounds();
            const Point fall{0, (36 * (DT * DT)) * settings.gravity, 0};
            for (std::size_t i = 0; i < m_positions.size(); ++i) {
                extend(m_broad_bounds, m_positions[i]);
                extend(m_broad_bounds, m_positions[i] + m_velocities[i] * kTick + fall);
            }
        }
    }
}  // namespace hyprimate::cloth
