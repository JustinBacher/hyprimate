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
//   2. Bindings are either all float-family (float/vec2/vec3/vec4) or all
//      unsigned (uint/uvec2/uvec3/uvec4). A mixed float/uint plan, a signed
//      (Int) binding, and a uint parameter are declined: signed bindings need
//      32-bit integer render targets and samplers (ES 3.0 features), and a
//      uint parameter needs the lowered-uniform binding the typed path does
//      not provide. The all-uint plan takes the typed path (below).
//   3. Domains: at most 2^23 elements per field, and every divisor used for
//      index decomposition (each field's physical row width, plus each
//      output's domain.x and domain.y) is exactly 1, or at least 4, or small
//      enough that floor(a / d) stays exact in highp float for a < 2^23.
//   4. Kernel bodies pass a fail-closed token scan for their path. The float
//      path requires ESSL 1.00-clean bodies (unsigned types, ES 3.0 bit-cast
//      builtins, ES 3.0 statement and qualifier forms, literal suffixes, ...
//      all declined). The typed uint path accepts uint/uvec spellings and
//      unsigned literal suffixes (the generated ESSL 300 es source is what the
//      sidecar compiles) but declines bit-cast builtins, signed integer
//      vectors, switch/do, and the ES 3.0 qualifiers. Both paths decline
//      reserved hc_* scaffolding names other than the generated helpers and
//      any use of `id` other than bare or with an .x/.y/.z/.w swizzle.
//
//      Typed path: the all-uint plan generates an ESSL 300 es fragment per
//      pass (plain texture() sampling, byte reconstruction, uint assembly)
//      and lowers the vertex/fragment pair through the GLES 2.0 sidecar,
//      whose uint32 pair emulation is the proven ESSL 1.00 arithmetic. A
//      sidecar that cannot be loaded or that declines yields a precise plan
//      decline. The generated kernel signature takes `highp vec3 id` like
//      the float path.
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
// Typed uint encoding: every lane is one RGBA8 texel holding the uint32 as
// four little-endian bytes (R = bits 0-7 ... A = bits 24-31), so every value
// is representable and A = 3 is data, never a sentinel; the typed executor's
// readback never rejects a texel. The typed path relies on the shared exact
// check: the executor's queried 23-bit highp float floor (conversions and
// exact arithmetic) is required before any mutation.
//
// Execution model: one pass per declared output. Each pass re-executes the
// full kernel body (intra-kernel data dependencies such as a velocity update
// feeding a position update stay intact) and writes only its own output; the
// passes read inputs only, so they are independent. GLES 2.0 has no barriers:
// the GPU-resident default run_gpu() issues every pass with no synchronization
// (issuance into the nonaliased output textures is ordered by the GL command
// stream) and readback_output() is the explicit verification transfer, where
// glReadPixels is the synchronization point; run() keeps the float path's
// explicit per-pass synchronization. No glFinish is issued on the typed uint
// route.
//
// GPU-to-GPU chaining: initialize_gpu() binds caller-supplied, nonaliased
// RGBA8 textures (e.g. another executor's output_texture()) as the plan's
// inputs instead of uploading CPU-packed texels, so a second exact executor
// consumes a prior run's outputs with no raw readback/upload. Every name is
// validated before any GL state or output is touched: nonzero, a live texture
// object, and pairwise distinct. ES 2.0 has no texture-size introspection, so
// each binding declares the producer's texel grid, and it is validated
// against the planned input grid (input_layouts[i].width * lanes wide,
// input_layouts[i].height tall). The CPU codec route (initialize +
// gles2_pack_input) stays for actual CPU transfer callers; both routes share
// the planner, shaders, and dispatch.
//
// Borrowed GL state: every entry point restores what it borrows — framebuffer
// bindings, viewport, the active texture unit and the touched units' 2D
// bindings, the array-buffer binding and attrib-0 state (the caller may have
// attrib 0 disabled), the raster fixed-function flags and color mask, and the
// pack/unpack alignment. Dither is disabled for exact packed bytes and
// restored. State the ES 2.0 profile does not accept (dither, color mask,
// attrib-pointer queries) is probed and managed only where the context
// supports it.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "compute/Types.hpp"

namespace hyprimate::compute {
    // Fixed-point grid of the RGBA8 encoding: v is stored as round(v * 2^16).
    inline constexpr double GLES2_FIXED_SCALE = 65536.0;
    // Exclusive magnitude bound; 2^23 keeps every intermediate below 2^24.
    inline constexpr double GLES2_FIXED_LIMIT = 8388608.0;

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

    // One GPU-resident input binding for initialize_gpu: the caller's texture
    // name plus the producer's texel grid (width * lanes wide, height tall,
    // exactly as the producer plan stores it). ES 2.0 has no texture-size
    // introspection, so initialize_gpu validates the declared grid against
    // the planned input geometry and lane count instead of querying the
    // texture; the name must still be live and nonaliased; repeated read-only inputs are legal.
    struct Gles2ComputeGpuBinding {
        std::uint32_t texture = 0;
        unsigned width = 0, height = 0;
        Domain domain{};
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

        // GPU-to-GPU route: the same plan, programs, and dispatch, with the
        // inputs bound from caller-supplied texture names instead of CPU
        // uploads. Every name is validated (nonzero, a live texture object,
        // pairwise distinct) and each binding's declared producer grid is
        // validated against the planned input geometry and lane count before
        // any GL state or output is touched; the supplied textures are
        // borrowed, never owned or deleted. Use it to chain a second exact executor onto
        // run_gpu's outputs without a raw readback/upload round-trip.
        [[nodiscard]] Result<void> initialize_gpu(
            const Gles2ComputePlan &plan, std::span<const Gles2ComputeGpuBinding> bindings);

        // Prepares reusable programs for public Device dispatch. Inputs and
        // outputs are borrowed per dispatch; this path owns no field texture.
        [[nodiscard]] Result<void> prepare_gpu(const Gles2ComputePlan &plan,
            unsigned max_width = MAX_EXTENT,
            unsigned max_height = MAX_EXTENT);
        [[nodiscard]] Result<void> dispatch_gpu(std::span<const Gles2ComputeGpuBinding> inputs,
            std::span<const std::uint32_t> outputs,
            std::span<const ParameterValue> parameters,
            Domain domain,
            unsigned width,
            unsigned height);

        // Releases objects on a live context, or forgets them after loss.
        void release() noexcept;
        void abandon() noexcept;

        // Runs every pass in order with explicit synchronization and returns
        // each output's decoded logical bytes in desc.outputs order. The
        // float plan keeps its per-pass glFinish; the typed uint plan issues
        // all passes first and decodes each output with the explicit
        // readback below (glReadPixels is the synchronization point).
        [[nodiscard]] Result<std::vector<std::vector<std::byte>>> run(
            std::span<const ParameterValue> parameters);

        // GPU-resident default: issues every pass with no synchronization and
        // no readback. Outputs stay in their textures; the command stream
        // orders issuance into the nonaliased output targets.
        [[nodiscard]] Result<void> run_gpu(std::span<const ParameterValue> parameters);

        // Explicit verification transfer of one pass output: glReadPixels
        // (the synchronization point) plus decode to logical bytes. The
        // typed uint decode never rejects a texel (A = 3 is data).
        [[nodiscard]] Result<std::vector<std::byte>> readback_output(std::size_t pass);

        // Resident output of one pass: the GL texture name holding it (0 when
        // the executor is uninitialized or the index is out of range), so a
        // caller can consume run_gpu's outputs without readback. Geometry is
        // the planned pass (texel_width * texel_height RGBA8).
        [[nodiscard]] std::uint32_t output_texture(std::size_t pass) const;

      private:
        struct State;
        Result<void> issue_pass(std::size_t pass, std::span<const ParameterValue> parameters);
        Result<void> build_targets(const Gles2ComputePlan &plan, bool own_outputs = true);
        Result<std::vector<std::byte>> readback_texels(std::size_t pass);
        std::shared_ptr<State> m_state;
    };
}  // namespace hyprimate::compute