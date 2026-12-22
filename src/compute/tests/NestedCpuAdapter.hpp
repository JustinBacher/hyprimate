#pragma once

#include "FixtureOracle.hpp"
#include "compute/Compute.hpp"

namespace hyprimate::shader {
    struct Package;
}

namespace hyprimate::compute::fixture {
    enum class Workload { Stencil, Particles };
    [[nodiscard]] bool cpu_requested() noexcept;
    [[nodiscard]] Result<Workload> match_workload(const shader::Package &);

    class NestedCpuAdapter {
      public:
        NestedCpuAdapter(Workload workload, Domain domain);
        void run(bool initialize, float seed_x, float parameter, float delta, FieldsOut outputs);
        [[nodiscard]] Result<void> publish(Device &);
        [[nodiscard]] std::uint64_t iterations() const noexcept {
            return m_iterations;
        }

      private:
        Workload m_workload;
        Domain m_domain_value2;
        unsigned m_read_value2{};
        std::uint64_t m_iterations{};
        std::array<std::vector<float>, 2> m_energy;
        std::array<std::vector<Vec2>, 2> m_positions_value2, m_velocities_value2;
        std::array<Field *, 2> m_dirty_value2{};
    };
}  // namespace hyprimate::compute::fixture
