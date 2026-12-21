#include <array>
#include <bit>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <vector>

#include "window/cloth/ClothCommon.hpp"

namespace hyprimate::cloth {
    // Build-time only. Every vertex can gather its correction independently because
    // no two constraints of the same color touch the same vertex.
    struct TopologyAtlas {
        using Texel = std::array<std::int32_t, 4>;
        static constexpr auto vertices = SHEET_GRID_VERTICES;
        static_assert(vertices == 57 * 57);
        std::vector<Texel> data = std::vector<Texel>(20 * vertices);

        static std::int32_t bits(float f) {
            return std::bit_cast<std::int32_t>(f);
        }

        static void color(const auto &constraints, unsigned count, auto store) {
            std::array<unsigned, vertices> used{};
            for (const auto &constraint : constraints) {
                unsigned mask = 0;
                for (auto v : constraint.vertices) mask |= used[v];
                const unsigned slot = std::countr_one(mask);
                if (slot >= count) throw std::runtime_error("cloth topology exceeds shader layout");
                for (auto v : constraint.vertices) {
                    used[v] |= 1U << slot;
                    store(slot, v, constraint);
                }
            }
        }

        explicit TopologyAtlas(const Solver &solver) {
            for (unsigned layer = 0; layer < 18; ++layer)
                for (std::size_t i = 0; i < vertices; ++i)
                    data[layer * vertices + i] = {-1, 0, layer < 14 ? 0 : -1, 0};
            color(solver.m_hinges.constraints, 14, [&](unsigned layer, auto v, const auto &hinge) {
                auto [a, b, l, r] = hinge.vertices;
                data[layer * vertices + v] = {a | (b << 16), bits(hinge.restAngle), l, r};
            });
            // The stretch kernel evaluates two successive matchings in one dispatch.
            color(solver.m_edges.constraints, 8, [&](unsigned slot, auto v, const auto &edge) {
                auto [a, b] = edge.vertices;
                auto &pair = data[(14 + slot / 2) * vertices + v];
                pair[2 * (slot % 2)] = v == a ? b : a;
                pair[2 * (slot % 2) + 1] = bits(edge.restLength);
            });
            for (std::size_t i = 0; i < vertices; ++i) {
                auto p = solver.m_positions[i];
                data[18 * vertices + i] = {bits(p.x), bits(p.y), bits(p.z), 0};
                data[19 * vertices + i][0] = bits(solver.m_inverseMasses[i]);
            }
            for (const auto &a : solver.m_attachments) {
                data[18 * vertices + a.vertex][3] = bits(a.range);
                data[19 * vertices + a.vertex][1] = bits(static_cast<float>(a.pin));
            }
        }
    };
}  // namespace hyprimate::cloth

int main(int argc, char **argv) {
    using namespace hyprimate;
    if (argc != 2) return 1;
    const auto &rest = cloth_detail::rest_grid();
    const cloth::Solver solver(rest, rest, SheetGrid{}, cloth_detail::row_inverse_mass());
    const cloth::TopologyAtlas atlas(solver);
    static_assert(std::endian::native == std::endian::little);
    std::ofstream out(argv[1], std::ios::binary);
    out.write(reinterpret_cast<const char *>(atlas.data.data()),
        atlas.data.size() * sizeof(cloth::TopologyAtlas::Texel));
    out.close();
    return out ? 0 : 1;
}
