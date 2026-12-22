#include <algorithm>
#include <cstdlib>

#include "NestedCpuAdapter.hpp"
#include "shader/Package.hpp"

namespace hyprimate::compute::fixture {
    bool cpu_requested() noexcept {
        const auto *requested = std::getenv("HYPRIMATE_COMPUTE_BENCH_CPU");
        return requested && std::string_view(requested) == "1";
    }

    Result<Workload> match_workload(const shader::Package &package) {
        const auto check = [&](std::string_view name) {
            const auto expected = shader::load_package(
                std::string(HYPRIMATE_SHADER_EXAMPLES) + "/" + std::string(name) + "/effect.json");
            if (!expected || package.parameters != expected->parameters ||
                package.passes != expected->passes ||
                package.fields.size() != expected->fields.size() || !package.textures.empty() ||
                !package.buffers.empty() || package.environment.used())
                return false;
            // Timing fixtures vary the element count, not the kernel/render ABI or code.
            return std::ranges::equal(
                package.fields, expected->fields, [](const auto &a, const auto &b) {
                    return a.name == b.name && a.type == b.type && a.ping_pong == b.ping_pong &&
                           a.lifetime == b.lifetime && a.domain.has_value() && !a.scale &&
                           a.domain->z == 1 && a.domain->x > 0 && a.domain->y > 0;
                });
        };
        if (check("compute-stencil")) return Workload::Stencil;
        if (check("compute-particles") && package.fields[0].domain == package.fields[1].domain &&
            package.fields[0].domain->y == 1 && package.meshes.size() == 1 &&
            package.meshes[0].instances == package.fields[0].domain->x)
            return Workload::Particles;
        return std::unexpected(
            "benchmark CPU adapter only accepts the checked-in stencil and particle fixtures");
    }

    NestedCpuAdapter::NestedCpuAdapter(Workload workload, Domain domain)
        : m_workload(workload), m_domain_value2(domain) {
        if (workload == Workload::Stencil) {
            const auto elements = std::size_t{domain.x} * domain.y;
            for (auto &side : m_energy) side.resize(elements);
        } else {
            for (auto &side : m_positions_value2) side.resize(domain.x);
            for (auto &side : m_velocities_value2) side.resize(domain.x);
        }
    }
    void NestedCpuAdapter::run(
        bool initialize, float seed_x, float parameter, float delta, FieldsOut outputs) {
        const unsigned write = 1 - m_read_value2;
        if (m_workload == Workload::Stencil) {
            if (initialize)
                seed_stencil(m_energy[write], m_domain_value2.x, m_domain_value2.y);
            else
                step_stencil(m_energy[m_read_value2],
                    m_energy[write],
                    m_domain_value2.x,
                    m_domain_value2.y,
                    parameter);
            m_dirty_value2[0] = outputs[0];
        } else {
            if (initialize)
                seed_particles(m_positions_value2[write], m_velocities_value2[write], seed_x);
            else
                step_particles(m_positions_value2[m_read_value2],
                    m_velocities_value2[m_read_value2],
                    m_positions_value2[write],
                    m_velocities_value2[write],
                    parameter,
                    delta);
            m_dirty_value2[0] = outputs[0];
            m_dirty_value2[1] = outputs[1];
        }
        m_read_value2 = write;
        ++m_iterations;
    }
    Result<void> NestedCpuAdapter::publish(Device &device) {
        const auto upload = [&](unsigned slot, std::span<const std::byte> data) -> Result<void> {
            if (!m_dirty_value2[slot]) return {};
            auto result = device.upload(*m_dirty_value2[slot], data);
            if (result) m_dirty_value2[slot] = nullptr;
            return result;
        };
        if (m_workload == Workload::Stencil)
            return upload(0, std::as_bytes(std::span(m_energy[m_read_value2])));
        if (auto positions = upload(0, std::as_bytes(std::span(m_positions_value2[m_read_value2])));
            !positions)
            return positions;
        return upload(1, std::as_bytes(std::span(m_velocities_value2[m_read_value2])));
    }
}  // namespace hyprimate::compute::fixture
