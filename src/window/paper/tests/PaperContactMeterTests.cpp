#include "Check.hpp"

#include "window/paper/PaperContact.hpp"
#include "window/paper/PaperTopology.hpp"
#include "window/paper/tests/PaperContactMeter.hpp"

using namespace hyprimate;
using namespace hyprimate::paper;

namespace {
    Topology layers(double travel) {
        Topology mesh;
        const Vec3 base[] = {
            {-2, -2, 0}, {2, -2, 0}, {0, 2, 0}, {-0.2, -0.2, 0.1}, {0.2, -0.2, 0.1}, {0, 0.2, 0.1}};
        for (unsigned i = 0; i < 6; ++i) {
            Node node{};
            node.uv = {static_cast<double>(i), static_cast<double>(i % 2)};
            node.prev = base[i];
            node.x = base[i];
            node.inv_mass = i < 3 ? 0 : 1;
            if (i >= 3) node.x.z += travel;
            mesh.nodes.push_back(node);
        }
        mesh.faces = {{{0, 1, 2}}, {{3, 4, 5}}};
        return mesh;
    }

    void solve_with(bool enabled, std::uint64_t limit, Topology &mesh) {
        auto &r = contact_meter::receipt;
        r = {};
        r.enabled = enabled;
        r.limit = limit;
        ContactSolver solver;
        solver.solve(mesh, 0.01, 0);
    }

    bool same(const Topology &a, const Topology &b) {
        if (a.nodes.size() != b.nodes.size()) return false;
        for (std::size_t i = 0; i < a.nodes.size(); ++i) {
            if (a.nodes[i].x.x != b.nodes[i].x.x || a.nodes[i].x.y != b.nodes[i].x.y ||
                a.nodes[i].x.z != b.nodes[i].x.z || a.nodes[i].contact != b.nodes[i].contact ||
                a.nodes[i].contact_age != b.nodes[i].contact_age)
                return false;
        }
        return true;
    }
}  // namespace

int main() {
    // Passive observation (enabled, no armed limit) is bit-identical to the
    // unmetered solve and still records work.
    auto observed = layers(-0.4);
    solve_with(true, 0, observed);
    CHECK(!contact_meter::receipt.cut);
    CHECK(contact_meter::receipt.total > 0);
    CHECK(contact_meter::receipt.units[contact_meter::Bounds] > 0);

    auto plain = layers(-0.4);
    solve_with(false, 0, plain);
    CHECK(same(observed, plain));
    for (unsigned i = 3; i < 6; ++i)
        CHECK(observed.nodes[i].x.z >= 0.00999);

    // An explicitly armed tiny limit remains the intentional cut contract:
    // the slice stops at the cutpoint and records the rejected stage.
    auto limited = layers(-0.4);
    solve_with(true, 1, limited);
    CHECK(contact_meter::receipt.cut);
    CHECK(contact_meter::receipt.stage != 0);
    CHECK(contact_meter::receipt.rejected != 0);
    return g_failures == 0 ? 0 : 1;
}
