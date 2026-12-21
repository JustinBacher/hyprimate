#pragma once

#include "Types.hpp"

namespace hyprimate::compute::detail {
    // Internal functions assume a previously validated descriptor.
    [[nodiscard]] std::string kernel_source(
        const KernelDesc &, Backend, bool validation_only = false);
    // ES 3.10 single-workgroup program running all `loop` iterations of a validated
    // descriptor, with `local_size` invocations sharing the elements of each iteration.
    [[nodiscard]] std::string fused_source(const KernelDesc &, unsigned local_size);
    // Generated uniform names for a sampled Field alias: the sampler is
    // hc_tex_<alias> and the logical-size uniform is hc_size_<alias>.
    inline constexpr std::string_view SAMPLER_PREFIX = "hc_tex_";
    inline constexpr std::string_view SIZE_PREFIX = "hc_size_";
    [[nodiscard]] std::string sampler_name(std::string_view alias);
    [[nodiscard]] std::string size_name(std::string_view alias);
    [[nodiscard]] std::string_view slibs_vertex_source() noexcept;
}  // namespace hyprimate::compute::detail
