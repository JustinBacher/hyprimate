#include <array>
#include <bit>
#include <cstdint>
#include <fstream>
#include <vector>

#include "window/cloth/ClothCommon.hpp"

namespace hyprimate::cloth {
    // Build-time only. Layer 0 stores rest xyz and attachment leash range; layer 1
    // stores inverse mass and nearest pin column. Hinge and edge topology on the
    // regular 57x57 grid is evaluated analytically in relax.glsl.
    struct TopologyAtlas {
        using Texel = std::array<std::int32_t, 4>;
        static constexpr auto VERTICES = SHEET_GRID_VERTICES;
        static_assert(VERTICES == 57 * 57);
        std::vector<Texel> data = std::vector<Texel>(2 * VERTICES);

        static std::int32_t bits(float f) {
            return std::bit_cast<std::int32_t>(f);
        }

        explicit TopologyAtlas(const Solver &solver) {
            for (std::size_t i = 0; i < VERTICES; ++i) {
                auto p = solver.m_positions[i];
                data[i] = {bits(p.x), bits(p.y), bits(p.z), 0};
                data[VERTICES + i][0] = bits(solver.m_inverse_masses[i]);
            }
            for (const auto &a : solver.m_attachments) {
                data[a.vertex][3] = bits(a.range);
                data[VERTICES + a.vertex][1] = bits(static_cast<float>(a.pin));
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
