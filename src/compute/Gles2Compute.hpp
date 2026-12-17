#pragma once

// GLES 2.0 multi-pass lowering of portable compute kernels (roadmap unit D1).
//
// A KernelDesc validated for the ES 3.0 portable-compute contract is re-planned
// here as a sequence of ESSL 1.00 fragment passes over RGBA8 textures, so the
// same kernel source runs on GLES 2.0 hardware that has neither compute
// shaders, integer render targets, integer samplers, nor texture barriers.
//
// Supported subset (anything outside it is declined with a precise reason):
//   1. validate_kernel(desc) succeeds.
//   2. Every input, output and parameter binding is float-family
//      (float/vec2/vec3/vec4). Integer and unsigned bindings need 32-bit
//      integer render targets and samplers (ES 3.0 features); the Phase B
//      paired-representation lowering is reserved for a later unit.
//   3. Domains: at most 2^23 elements per field, and every divisor used for
//      index decomposition (each field's physical row width, plus each
//      output's domain.x and domain.y) is exactly 1, or at least 4, or small
//      enough that floor(a / d) stays exact in highp float for a < 2^23.
//   4. Kernel bodies are ESSL 1.00-clean: a fail-closed token scan rejects
//      unsigned types, ES 3.0 bit-cast builtins, ES 3.0 statement and
//      qualifier forms (switch, do, flat, smooth, ...), literal suffixes,
//      reserved hc_* scaffolding names other than the generated helpers, and
//      any use of `id` other than bare or with an .x/.y/.z/.w swizzle.
//      Type-level ESSL 1.00 rules (no implicit conversions) are enforced by
//      the ES 2.0 compiler when the executor builds the program.
//   5. hc_read_<alias> may be called with an integer or float expression or a
//      vec3-typed expression; the generated scaffolding provides matching
//      int/float/vec3 overloads (ESSL 1.00 allows overloading and requires an
//      exact signature match).
//
// Value encoding (RGBA8, one scalar per texel, little-endian digits in R, G, B;
// sign in A): a float v is stored as the signed integer s = v * 2^16 when that
// product is an exact integer with |s| < 2^23. A = 0 for s >= 0, A = 1 for
// s < 0; the executor clears each pass target to A = 3, so a texel the kernel
// discarded (value off the 2^-16 grid or out of range) is detected on the CPU
// and reported instead of silently accepted. All arithmetic stays below 2^24,
// where highp float with IEEE 754 single-precision semantics is exact; the
// executor requires a queried highp float precision of at least 23 bits, with
// an exponent range covering -23 through 24. Kernel-local ints and index conversions
// use highp signed 32-bit ints, matching the GLES 3.x kernel preamble.
//
// Execution model: one pass per declared output. Each pass re-executes the
// full kernel body (intra-kernel data dependencies such as a velocity update
// feeding a position update stay intact) and writes only its own output; the
// passes read inputs only, so they are independent. GLES 2.0 has no barriers:
// the executor issues glFinish after every pass and before every readback.

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "compute/Types.hpp"

namespace hyprimate::compute {
    // Fixed-point grid of the RGBA8 encoding: v is stored as round(v * 2^16).
    inline constexpr double kGles2FixedScale = 65536.0;
    // Exclusive magnitude bound; 2^23 keeps every intermediate below 2^24.
    inline constexpr double kGles2FixedLimit = 8388608.0;

    struct Gles2ComputePass {
        std::string source;  // complete ESSL 1.00 fragment shader for one output
        FieldDesc output;  // logical descriptor written by this pass
        Layout layout;  // logical layout; width is the per-lane row width
        unsigned lanes;  // output lanes (texels per element per row)
        unsigned texel_width;
        unsigned texel_height;
    };

    struct Gles2ComputePlan {
        std::vector<Gles2ComputePass> passes;  // one per desc.outputs, in order
        Domain domain;  // uniform domain applied to every field
        std::vector<Slot> inputs;  // in desc.inputs order (binding name + type)
        std::vector<Layout> input_layouts;  // logical layouts of the inputs
        std::vector<Slot> parameters;  // in desc.parameters order
    };

    // One input texture upload: width * height RGBA8 texels, row-major, packed
    // by gles2_pack_input.
    struct Gles2ComputeBinding {
        unsigned width = 0, height = 0;
        std::vector<std::byte> texels;
    };

    // Plans `desc` for GLES 2.0 execution over a uniform `domain`. `width`/`height` bound the
    // physical field extents exactly as the compute device does (defaults: MAX_EXTENT).
    [[nodiscard]] Result<Gles2ComputePlan> gles2_compute_plan(const KernelDesc &desc,
        Domain domain,
        unsigned width = MAX_EXTENT,
        unsigned height = MAX_EXTENT);

    // Packs Device-convention logical bytes (elements * lanes * 4, x-fastest,
    // IEEE 754 little-endian floats) into the RGBA8 fixed-point texel grid
    // (layout.width * lanes texels per row). Declines values whose 2^-16
    // scaled integer is not exact or out of range.
    [[nodiscard]] Result<std::vector<std::byte>> gles2_pack_input(
        const FieldDesc &desc, const Layout &layout, std::span<const std::byte> logical);

    // Inverse of gles2_pack_input for one pass output: decodes the
    // (layout.width * lanes)-wide texel grid back into Device-convention
    // logical bytes. Declines on sentinel texels (the kernel discarded them).
    [[nodiscard]] Result<std::vector<std::byte>> gles2_unpack_output(
        const FieldDesc &desc, const Layout &layout, std::span<const std::byte> texels);

    // Owns the GL objects of one planned execution. Every call requires a
    // current GLES 2.0 context meeting the precision floor above; the destructor
    // deletes its objects and must run while that context is still current.
    class Gles2ComputeExecutor {
      public:
        Gles2ComputeExecutor() noexcept = default;
        ~Gles2ComputeExecutor();
        Gles2ComputeExecutor(const Gles2ComputeExecutor &) = delete;
        Gles2ComputeExecutor &operator=(const Gles2ComputeExecutor &) = delete;
        Gles2ComputeExecutor(Gles2ComputeExecutor &&) = delete;
        Gles2ComputeExecutor &operator=(Gles2ComputeExecutor &&) = delete;

        // Builds one RGBA8 input texture per binding (order = plan.inputs) and
        // one fragment program per pass. Binding dimensions must match the
        // plan's input layouts scaled by the binding lane counts.
        [[nodiscard]] Result<void> initialize(
            const Gles2ComputePlan &plan, std::span<const Gles2ComputeBinding> bindings);

        // Runs every pass in order with explicit synchronization and returns
        // each output's decoded logical bytes in desc.outputs order.
        [[nodiscard]] Result<std::vector<std::vector<std::byte>>> run(
            std::span<const ParameterValue> parameters);

      private:
        struct State;
        std::shared_ptr<State> state_;
    };
}  // namespace hyprimate::compute