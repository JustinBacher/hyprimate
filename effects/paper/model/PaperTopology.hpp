#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "PaperSurface.hpp"

namespace hyprimate::paper {

    struct Node {
        Vec2 uv{};
        Vec3 x{}, prev{}, velocity{};
        // Where an opening found this material point; inserted points interpolate it.
        Vec3 released{};
        double inv_mass = 1;
        unsigned contact_age = 0;
        // Identity survives index compaction; newly inserted material points get fresh IDs.
        std::uint64_t id = 0;
        // Current swept witness only; unlike contact_age, no ring or hysteresis.
        bool contact = false;
    };
    struct Face {
        std::array<std::uint32_t, 3> v{};
    };
    struct Hinge {
        std::uint32_t a = 0, b = 0, c = 0, d = UINT32_MAX;
        double length = 0, rest_angle = 0, memory = 0;
    };

    // UV is the permanent rest metric, not a projection of the deformed surface.
    // Remeshing is conforming midpoint bisection and its exact topological inverse.
    // Active contact triangles are immutable until their contact protection expires.
    class Topology {
      public:
        std::vector<Node> nodes;
        std::vector<Face> faces;
        std::vector<Hinge> hinges;
        Vec2 material_size{1, 1};

        void initialize(Vec2 size, std::uint64_t seed, const PaperParams &params);
        // After editing public nodes/faces, rebuild before using adjacency or adapt.
        // Resets remeshing history and crease state; preserves total movable mass.
        // IDs must be unique; generated IDs advance past the maximum supplied ID.
        // UINT64_MAX marks ID exhaustion and disables further refinement.
        // Invalid indices, repeated vertices/IDs, and non-manifold/winding-conflicted
        // edges throw std::invalid_argument; unrepresentable counts throw
        // std::length_error. Repair and rebuild (or initialize) after rejection.
        void rebuild();
        void adapt(const PaperParams &params, std::uint64_t tick);

        // Adjacency snapshots are identified by generation. Generation changes
        // at the start of every rebuild (and initialize), so a snapshot taken
        // before a failed or reentrant rebuild never matches afterwards.
        // Rebuild before using adjacency after editing public nodes/faces/hinges.
        [[nodiscard]] std::uint64_t adjacency_generation() const noexcept {
            return m_adjacency_generation;
        }
        [[nodiscard]] bool adjacency_valid() const noexcept {
            return m_adjacency_valid && m_adjacency_nodes == nodes.size() &&
                   m_face_edges.size() == faces.size() && m_edge_faces.size() == hinges.size();
        }
        [[nodiscard]] std::span<const std::size_t> face_edges(std::size_t face) const noexcept {
            return adjacency_valid() && face < m_face_edges.size()
                       ? std::span<const std::size_t>{m_face_edges[face].data(),
                             m_face_edges[face].size()}
                       : std::span<const std::size_t>{};
        }
        [[nodiscard]] std::span<const std::size_t> face_edges(
            std::size_t face, std::uint64_t generation) const noexcept {
            return generation == m_adjacency_generation ? face_edges(face)
                                                        : std::span<const std::size_t>{};
        }
        [[nodiscard]] std::size_t face_edge(std::size_t face, unsigned side) const noexcept {
            return side >= 3 || !adjacency_valid() || face >= m_face_edges.size()
                       ? SIZE_MAX
                       : m_face_edges[face][side];
        }

        // Hinge indices in an order that gives the same result as 0..n-1 for any
        // relaxation that only reads and writes the nodes of the hinge it visits.
        // Hinges are grouped so none in a group shares a node with another; the
        // order of hinges that do share a node is unchanged. Empty when the
        // hinges were edited since the last rebuild; callers then use natural order.
        // bend_schedule() omits boundary hinges, which have no bend to relax.
        [[nodiscard]] std::span<const std::uint32_t> strain_schedule() const noexcept {
            return m_scheduled_hinges == hinges.size()
                       ? std::span<const std::uint32_t>{m_strain_schedule}
                       : std::span<const std::uint32_t>{};
        }
        [[nodiscard]] std::span<const std::uint32_t> bend_schedule() const noexcept {
            return m_scheduled_hinges == hinges.size()
                       ? std::span<const std::uint32_t>{m_bend_schedule}
                       : std::span<const std::uint32_t>{};
        }

      private:
        struct EdgeRecord {
            std::uint32_t a = 0, b = 0, opposite = 0;
            std::size_t face = 0;
            unsigned side = 0;
            bool forward = false;
        };
        // Canonical compact-endpoint crease state of one hinge edge.
        struct CreaseState {
            std::uint32_t a = 0, b = 0;
            double rest = 0, memory = 0;
        };
        // Sorted canonical snapshot plus at most two caller overrides; overrides
        // win the crease lookup exactly like the old last-write-wins states.
        struct CreaseStream {
            std::span<const CreaseState> states;
            std::span<const CreaseState> overrides;
        };
        struct Split {
            std::uint64_t a = 0, b = 0, midpoint = 0, tick = 0;
            std::vector<std::array<std::uint64_t, 3>> parents, children;
        };
        std::vector<Split> m_splits;
        std::uint64_t m_next_id = 1;
        double m_base_length = 0;
        bool m_adjacency_valid = true;
        std::uint64_t m_adjacency_generation = 0;
        std::vector<std::pair<std::uint64_t, std::uint32_t>> m_ids;
        std::vector<std::size_t> m_face_offsets, m_hinge_offsets, m_vertex_faces, m_vertex_hinges;
        std::vector<std::size_t> m_incidence_cursor;
        // Canonical (a,b,face) incidence of the last published topology. Internal
        // edits compact survivors in place and merge regenerated records into it.
        std::vector<EdgeRecord> m_edge_scratch;
        std::vector<CreaseState> m_crease_scratch;
        std::vector<double> m_area_scratch;
        std::vector<std::array<std::size_t, 2>> m_edge_faces;
        std::vector<std::array<std::size_t, 3>> m_face_edges;
        std::size_t m_adjacency_nodes = 0;
        struct Candidate {
            double score = 0;
            std::size_t target = 0, order = 0;
        };
        std::vector<std::uint32_t> m_strain_schedule, m_bend_schedule, m_schedule_level,
            m_schedule_node_level, m_schedule_start;
        std::size_t m_scheduled_hinges = SIZE_MAX;
        void schedule_hinges();
        std::vector<unsigned> m_distance_scratch;
        std::vector<double> m_strain_scratch;
        std::vector<double> m_angle_scratch, m_angle_input_scratch;
        std::vector<Candidate> m_candidate_scratch;

        [[nodiscard]] std::uint32_t node_index(std::uint64_t id) const;
        [[nodiscard]] std::span<const std::size_t> incident_faces(std::uint32_t vertex) const {
            return {m_vertex_faces.data() + m_face_offsets[vertex],
                m_face_offsets[vertex + 1] - m_face_offsets[vertex]};
        }
        [[nodiscard]] std::span<const std::size_t> incident_hinges(std::uint32_t vertex) const {
            return {m_vertex_hinges.data() + m_hinge_offsets[vertex],
                m_hinge_offsets[vertex + 1] - m_hinge_offsets[vertex]};
        }
        [[nodiscard]] double rest_length(std::uint32_t a, std::uint32_t b) const;
        void rebuild(double total_mass);
        void check_storage_limits() const;
        // Phase 1, full: validate faces and collect every face edge into the
        // canonical (a,b,face) cache. Public rebuild always collects from all faces.
        void collect_edges();
        // Phase 2 preparation: storage limits, areas and vertex-face CSR; the
        // identity index is rebuilt only for public rebuilds (rebuild_ids).
        void prepare_publish(bool rebuild_ids);
        // Phase 2: hinges, hinge CSR, mass and schedule from the canonical cache.
        // The crease stream supplies rest angles and memories; a public rebuild
        // passes an empty range, resetting all creases.
        void publish_edges(
            double total_mass, std::uint64_t generation, const CreaseStream &creases);
        // Snapshot prior hinge creases in canonical compact order, remapped
        // around removed (UINT32_MAX drops nothing and maps nothing).
        void snapshot_creases(std::uint32_t removed);
        // Phase 2 entry for internal edits: incidence and m_ids are already
        // canonical and maintained, and creases stream from the snapshot.
        void publish_cached_edges(
            double total_mass, std::uint64_t generation, const CreaseStream &creases);
        [[nodiscard]] static bool edge_record_before(
            const EdgeRecord &left, const EdgeRecord &right);
        static void append_face_edge_records(
            const Face &face, std::size_t index, EdgeRecord *records);
        // Backward merge of two (a,b,face)-sorted runs into the resized cache.
        void merge_edge_records(
            std::size_t survivors, const EdgeRecord *records, std::size_t count);
        // Phase 1, split: faces/nodes are final, cache still holds pre-split
        // incidence; only incident-face records regenerate, appended children
        // included.
        void update_split_edges(const std::vector<std::size_t> &incident);
        // Phase 1, collapse: faces/nodes are final, cache still holds pre-collapse
        // incidence; survivors remap monotonically, only parent records regenerate.
        void update_collapse_edges(
            const std::vector<std::size_t> &children, std::uint32_t removed, std::size_t parents);
        [[nodiscard]] std::size_t refinement_edge(std::size_t index, unsigned depth = 0) const;
        [[nodiscard]] bool split_edge(std::size_t index, std::uint64_t tick);
        [[nodiscard]] bool collapse_split(std::size_t index);
    };

}  // namespace hyprimate::paper
