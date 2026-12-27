#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "window/shared/SheetFrame.hpp"

namespace hyprimate::cloth {
    struct Point {
        float x{}, y{}, z{};

        constexpr Point &operator+=(Point other) noexcept {
            x += other.x;
            y += other.y;
            z += other.z;
            return *this;
        }
        constexpr Point &operator-=(Point other) noexcept {
            x -= other.x;
            y -= other.y;
            z -= other.z;
            return *this;
        }
        constexpr Point &operator*=(float scale) noexcept {
            x *= scale;
            y *= scale;
            z *= scale;
            return *this;
        }
        friend constexpr Point operator+(Point left, Point right) noexcept {
            return left += right;
        }
        friend constexpr Point operator-(Point left, Point right) noexcept {
            return left -= right;
        }
        friend constexpr Point operator*(Point point, float scale) noexcept {
            return point *= scale;
        }
        friend constexpr Point operator*(float scale, Point point) noexcept {
            return point *= scale;
        }
        friend constexpr Point operator/(Point point, float scale) noexcept {
            return {point.x / scale, point.y / scale, point.z / scale};
        }
    };

    constexpr float dot(Point left, Point right) noexcept {
        return (left.x * right.x) + (left.y * right.y) + (left.z * right.z);
    }
    constexpr Point cross(Point left, Point right) noexcept {
        return {
            (left.y * right.z) - (left.z * right.y),
            (left.z * right.x) - (left.x * right.z),
            (left.x * right.y) - (left.y * right.x),
        };
    }
    constexpr float length_squared(Point point) noexcept {
        return dot(point, point);
    }

    // All contact geometry and lengths use normalized sheet space, the same as the pose.
    struct Box {
        Point min, max;
    };

    struct Obstacle {
        Point center, half_extent;
    };

    struct Plane {
        Point normal{};  // unit normal towards the legal half space; zero disables
        float offset{};  // legal centers satisfy dot(normal, p) >= offset + radius
    };

    // Curtain rod for ring vertices that slide along the top edge (an open drawn in from the side).
    // After every substep's constraint pass, each ring is projected onto y = `y`, its z is clamped
    // to [z_min, z_max], and `friction` of its x displacement during that substep is removed. Rings
    // keep their order along the rod: walking `order`, each ring stays at least `gap` further along
    // `direction` (+1: increasing x, -1: decreasing x) than the one before it. Pinned entries of
    // `order` still bound the rings after them but are never moved. An empty `order` disables it.
    struct Rod {
        std::span<const std::uint16_t> order{};
        float y{}, z_min{}, z_max{}, friction{}, gap{}, direction{1};
    };

    struct StepSettings {
        float gravity{};  // signed on Y; the rest sheet extends along negative Y
        float damping{};  // linear velocity damping per second
        float speed_cap{};  // dynamic vertex speed limit; zero disables
        std::span<const Obstacle> boxes{};  // first K_MAX_BOXES, in stable obstacle order
        Plane backing{};
        float radius{};
        float friction{};  // combined cloth/obstacle coefficient
        Rod rod{};
    };

    // Selects the Solver constructor whose pin set can change during the run.
    struct MutablePins {};

    class Solver {
      public:
        static constexpr float K_TICK = 1.0F / 120.0F;
        static constexpr std::size_t K_MAX_BOXES = 32;

        // Inverse masses by sheet row, in SheetGrid order; row 0 is pinned at zero mass.
        using RowInverseMass = std::array<float, SHEET_CELLS + 1>;

        // Builds the solver from per-vertex spans in SheetGrid order. Each span must
        // contain SHEET_GRID_VERTICES entries, with inverse masses in the same order.
        Solver(const SheetGrid &rest,
            std::span<const Point> initial_positions,
            std::span<const Point> initial_velocities,
            std::span<const float> inverse_masses);

        // Builds the solver directly from the source grids in SheetGrid order, without
        // duplicating inputs on the call stack. Row-0 pins always carry zero inverse mass;
        // the remaining rows receive their entry from `rowInverseMass`. Zero-mass pins
        // advance with their assigned velocity, unaffected by damping, constraints,
        // collisions and the speed cap.
        Solver(const SheetGrid &rest,
            const SheetGrid &initial_positions,
            const SheetGrid &initial_velocities,
            const RowInverseMass &row_inverse_mass);

        // Builds every edge, hinge and contact for all vertices, so any vertex may later be pinned
        // or freed. Every vertex starts free with its `freeInverseMass` entry (each must be > 0);
        // call pin() for the vertices that start hooked. MutablePins solvers have no long-range
        // attachments.
        Solver(const SheetGrid &rest,
            const SheetGrid &initial_positions,
            const SheetGrid &initial_velocities,
            std::span<const float> free_inverse_mass,
            MutablePins);

        // Hooks a vertex: zero inverse mass, so it advances with its assigned velocity like a
        // constructor pin. Freeing restores its free inverse mass. Both are no-ops when the vertex
        // is already in that state, and only valid on a MutablePins solver. MutablePins solvers
        // have no long-range attachments.
        void pin(std::size_t vertex) noexcept;
        void free(std::size_t vertex) noexcept;
        [[nodiscard]] bool pinned(std::size_t vertex) const noexcept {
            return m_inverse_masses[vertex] == 0;
        }

        [[nodiscard]] std::span<Point> positions() noexcept {
            return m_positions;
        }
        [[nodiscard]] std::span<const Point> positions() const noexcept {
            return m_positions;
        }
        [[nodiscard]] std::span<Point> velocities() noexcept {
            return m_velocities;
        }
        [[nodiscard]] std::span<const Point> velocities() const noexcept {
            return m_velocities;
        }

        void step(const StepSettings &settings) noexcept;

      private:
        friend struct TopologyAtlas;  // Build-time export of the same constraint graph.
        using Index = std::uint16_t;

        struct Edge {
            std::array<Index, 2> vertices;
            float rest_length;
        };
        struct Hinge {
            std::array<Index, 4> vertices;  // oriented shared edge, then the two tip vertices
            float rest_angle;
        };
        struct Attachment {
            Index pin, vertex;
            float range;
        };
        template <typename Constraint>
        struct Batches {
            std::vector<Constraint> constraints;
            std::vector<std::size_t> ends;  // exclusive end of each conflict-free level
        };

        template <typename Constraint>
        static Batches<Constraint> make_batches(
            std::vector<Constraint> constraints, std::vector<std::size_t> &levels);
        void build_constraints(const SheetGrid &rest);
        void solve_rod(const Rod &rod) noexcept;
        void solve_hinges() noexcept;
        void solve_edges() noexcept;
        void solve_attachments() noexcept;
        [[nodiscard]] int self_contact_interval() const noexcept;
        [[nodiscard]] bool panel_is_spread() const noexcept;
        void find_self_contacts() noexcept;
        void solve_self_contacts(float max_correction) noexcept;

        std::array<Point, SHEET_GRID_VERTICES> m_positions, m_velocities, m_previous;
        std::array<float, SHEET_GRID_VERTICES> m_inverse_masses;
        Batches<Edge> m_edges;
        Batches<Hinge> m_hinges;
        // One conflict-free batch: every attachment writes a distinct dynamic vertex and
        // reads only that vertex and a pin that stays immutable throughout the batch.
        std::vector<Attachment> m_attachments;
        std::array<float, SHEET_GRID_VERTICES> m_free_inverse_masses;
        bool m_mutable_pins{};
        // Fixed contact scratch: the per-vertex contact planes and the broad-phase boxes
        // live in the solver instead of on the step's stack, so a tick allocates nothing.
        // Periodic XY bins only select candidates. Full 3D separation is solved
        // every substep. Keep scratch local to this solver, including in the guest.
        static constexpr std::size_t BIN_STRIDE = 64;
        struct ContactPair {
            Index first, second;
        };
        std::array<Index, BIN_STRIDE * BIN_STRIDE> m_heads;
        std::array<Index, SHEET_GRID_VERTICES> m_bins, m_links;
        std::array<ContactPair, 4 * SHEET_GRID_VERTICES> m_pairs;
        std::size_t m_pair_count{};
        std::array<Plane, SHEET_GRID_VERTICES> m_planes;
        std::array<Obstacle, K_MAX_BOXES> m_active;
        std::array<Box, K_MAX_BOXES> m_expanded;
        Box m_broad_bounds;
    };
}  // namespace hyprimate::cloth
