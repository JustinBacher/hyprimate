// One shared contract for the packed-field uniform names the GLES 2.0 raster
// path reflects and serves. The generated names are owned by the compute
// kernel source generator, so the program-side match, the runtime-side match,
// the package collision guard and the generated helpers cannot drift.
#pragma once

#include <string>
#include <string_view>

#include "../compute/KernelSource.hpp"

namespace hyprimate::shader {
    [[nodiscard]] inline std::string packed_field_sampler_name(std::string_view alias) {
        return compute::detail::sampler_name(alias);
    }
    [[nodiscard]] inline std::string packed_field_size_name(std::string_view alias) {
        return compute::detail::size_name(alias);
    }
}  // namespace hyprimate::shader
