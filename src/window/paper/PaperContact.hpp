#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "window/paper/PaperSurface.hpp"

namespace hyprimate::paper {
    class Topology;

    // Self-contact for a linearly predicted substep. prev is never modified.
    // Cached edges are reused only while every face index remains identical.
    class ContactSolver {
      public:
        enum class Quality { Standard, Compact };

        // Optional elastic projection is interleaved between changed contact
        // passes. It may modify x only: no remeshing, prev or mass changes.
        // Fresh swept discovery always follows it; final projection is contact.
        void solve(Topology &mesh,
            double thickness,
            double friction,
            void (*elasticity)(void *) = nullptr,
            void *context = nullptr,
            Quality quality = Quality::Standard);
        void reset();

      private:
        struct Bounds {
            Vec3 lo{}, hi{};
            std::uint32_t face = 0;
        };
        // Six fixed diagonal separating axes supplement the XYZ sweep boxes.
        struct DiagonalBounds {
            std::array<double, 6> lo{}, hi{};
        };
        struct Constraint {
            std::array<std::uint32_t, 4> node{};
            std::array<double, 4> weight{};
            Vec3 normal{}, tangent{};
            double impulse = 0;
            // Relative material position at TOI; pre-impact free slip is excluded.
            Vec3 previous{};
            double inverse_mass = 0;
        };
        std::vector<Bounds> m_bounds;
        std::vector<Bounds> m_node_bounds;
        std::vector<DiagonalBounds> m_node_diagonal, m_face_diagonal, m_edge_diagonal;
        // Direct VF and unique-edge sweeps emit each physical feature once.
        std::vector<std::array<std::uint32_t, 5>> m_features;
        std::vector<std::array<std::uint32_t, 2>> m_edges;
        std::vector<std::array<std::uint32_t, 3>> m_edge_faces;
        bool edge_faces_valid = false;
        // Sweep order keys and the live interval list stay compact; sorting
        // moves 24 bytes per box instead of the full 56-byte record.
        struct SweepKey {
            double lo, hi;
            std::uint32_t face, source;
        };
        // Interval that may still overlap later boxes: its end along the sweep axis,
        // its extent across the other two axes, and its box id.
        struct ActiveBox {
            double hi, across_lo[2], across_hi[2];
            std::uint32_t face;
        };
        std::vector<SweepKey> sweep_keys;
        std::vector<Bounds> sweep_sorted;
        // Vertex-face sweeps pair boxes of opposite kinds only, so faces and vertices
        // keep separate lists (m_active holds faces, or every edge in an edge sweep).
        std::vector<ActiveBox> m_active, active_vertices;
        std::vector<Constraint> m_contacts;
        std::vector<unsigned char> m_protected;
        // Per-solve impact zones; retain capacity, never reuse node identities.
        std::vector<Vec3> m_impact_goal, m_impact_transport;
        std::vector<std::uint32_t> m_impact_parent;
        std::vector<double> m_impact_fraction, m_impact_mass;
        std::vector<unsigned char> m_impact_fixed;

        void broadphase(const Topology &mesh, double thickness);
        void narrowphase(const Topology &mesh, double thickness);
        void resolve_impacts(Topology &mesh, double thickness);
    };
}  // namespace hyprimate::paper
