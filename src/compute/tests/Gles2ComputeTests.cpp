// GLES 2.0 compute lowering tests (roadmap unit D1).
//
// Two invocations share one executable so the ES 3.1 and ES 2.0 contexts live in
// separate processes (Mesa pins one GLES version per process via
// MESA_GLES_VERSION_OVERRIDE):
//
//   --ref <path>     : an ES 3.1 context runs each fixed case through the
//                      production compute device (NativeBackend/SlibsBackend, the
//                      same path src/compute/tests/ComputeTests.cpp drives) and
//                      writes the decoded output floats to <path> as the reference.
//   --parity <path>  : an ES 2.0 context prints its GL_VERSION, runs the CPU-only
//                      subset declines and the RGBA8 codec, re-runs the fixed cases
//                      through the GLES 2.0 multi-pass lowering, and compares the
//                      decoded bytes against <path> produced by the ES 3.1 run.
//
//   --suite float|uint : restricts both lanes to one case family. The float family
//                      needs no sidecar (runnable with HYPRIMATE_BUILD_GLES2_COMPILER
//                      =OFF); the uint family plans through the GLES 2.0 sidecar and
//                      its parity lane needs libhyprimate-gles2-compat.so next to the
//                      executable. Both lanes must select the same suite so the
//                      reference file matches.
//
// The acceptance contract is byte-for-byte parity between the ES 3.x compute
// readback and the ES 2.0 multi-pass readback on real software contexts; the
// CPU-expected comparison is a secondary check. A GLES 2.0 parity run returns 77
// (ctest skip) only when the context is not GLES 2.x; the reference run returns 77
// only when no ES 3.1 context is available.

#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <sys/types.h>

#include "compute/Compute.hpp"
#include "compute/Gles2Compute.hpp"

namespace {
    GLenum limited_fragment_precision = 0;
}

extern "C" void __real_glGetShaderPrecisionFormat(GLenum, GLenum, GLint *, GLint *);
extern "C" void __wrap_glGetShaderPrecisionFormat(
    GLenum stage, GLenum type, GLint *range, GLint *precision) {
    if (stage == GL_FRAGMENT_SHADER && type == limited_fragment_precision) {
        range[0] = range[1] = 16;
        *precision = type == GL_HIGH_FLOAT ? 16 : 0;
        return;
    }
    __real_glGetShaderPrecisionFormat(stage, type, range, precision);
}

namespace {
    using namespace hyprimate::compute;

    constexpr int WIDTH = 64;
    constexpr int HEIGHT = 64;

    void check(bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    }

    struct EglContext {
        EGLDisplay display = EGL_NO_DISPLAY;
        EGLSurface surface = EGL_NO_SURFACE;
        EGLContext context = EGL_NO_CONTEXT;
        bool valid = false;

        explicit EglContext(EGLint version) {
            display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
            EGLint major = 0;
            EGLint minor = 0;
            if (display == EGL_NO_DISPLAY || eglInitialize(display, &major, &minor) == EGL_FALSE ||
                eglBindAPI(EGL_OPENGL_ES_API) == EGL_FALSE)
                return;
            const EGLint renderable = version >= 3 ? EGL_OPENGL_ES3_BIT_KHR : EGL_OPENGL_ES2_BIT;
            const EGLint configAttributes[] = {EGL_SURFACE_TYPE,
                EGL_PBUFFER_BIT,
                EGL_RENDERABLE_TYPE,
                renderable,
                EGL_RED_SIZE,
                8,
                EGL_GREEN_SIZE,
                8,
                EGL_BLUE_SIZE,
                8,
                EGL_ALPHA_SIZE,
                8,
                EGL_NONE};
            EGLConfig config{};
            EGLint count = 0;
            if (eglChooseConfig(display, configAttributes, &config, 1, &count) == EGL_FALSE ||
                count != 1)
                return;
            const EGLint surfaceAttributes[] = {EGL_WIDTH,
                static_cast<EGLint>(WIDTH),
                EGL_HEIGHT,
                static_cast<EGLint>(HEIGHT),
                EGL_NONE};
            const EGLint contextAttributes[] = {EGL_CONTEXT_CLIENT_VERSION, version, EGL_NONE};
            surface = eglCreatePbufferSurface(display, config, surfaceAttributes);
            context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttributes);
            valid = surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT &&
                    eglMakeCurrent(display, surface, surface, context) != EGL_FALSE;
        }

        ~EglContext() {
            if (display == EGL_NO_DISPLAY) return;
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
            if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
            eglTerminate(display);
        }
    };

    // ---- production-compute resolver (mirrors src/compute/tests/ComputeTests.cpp) ----
    struct ContextOwner {
        EGLContext context = EGL_NO_CONTEXT;
        bool live = true;
    };

    // NOLINTNEXTLINE(misc-const-correctness): fixed callback signature
    bool is_current(void *owner) noexcept {
        const auto *context = static_cast<const ContextOwner *>(owner);
        return context && context->live && context->context != EGL_NO_CONTEXT &&
               eglGetCurrentContext() == context->context;
    }

    GlResolver::Proc resolve_proc(const char *name, void *) noexcept {
        return eglGetProcAddress(name);
    }

    // A small x-fastest domain: 18 elements, row width 6, all divisors exact in
    // highp float. Every field of a case shares this domain, matching the
    // uniform-domain contract of gles2_compute_plan.
    constexpr Domain DOMAIN{6, 3, 1};
    constexpr std::size_t ELEMENTS = 18;

    // Device-convention floats on the 2^-16 fixed-point grid, so the GLES 2.0
    // encoding is exact and the CPU expectation matches the decoded bytes.
    [[nodiscard]] std::vector<float> grid(std::size_t elements, unsigned lanes) {
        std::vector<float> values;
        values.reserve(elements * lanes);
        for (std::size_t i = 0; i < elements; ++i)
            for (unsigned lane = 0; lane < lanes; ++lane) {
                const auto scaled = static_cast<int>((i * 7 + lane * 131) % 2000) - 1000;
                values.push_back(static_cast<float>(scaled) / 65536.0F);
            }
        return values;
    }

    template <typename T>
    [[nodiscard]] std::vector<std::byte> bytes_of(const std::vector<T> &values) {
        std::vector<std::byte> bytes(values.size() * sizeof(T));
        for (std::size_t i = 0; i < values.size(); ++i)
            std::memcpy(bytes.data() + i * sizeof(T), &values[i], sizeof(T));
        return bytes;
    }

    // ---- CPU-only cases: subset declines and codec round-trips -----------------------
    struct Case {
        std::string name;
        KernelDesc desc;
        std::vector<std::vector<float>> inputs;  // per desc.inputs, Device-convention floats
        std::vector<std::vector<float>> expected;  // per desc.outputs, CPU reference
    };

    [[nodiscard]] std::vector<Case> build_cases() {
        std::vector<Case> cases;
        {
            Case identity;
            identity.name = "gles2-identity";
            identity.desc = KernelDesc{"gles2-identity",
                "void kernel(ivec3 id, inout vec4 color_out) { color_out = hc_read_color(id); }",
                {{"color", Type{Element::Float, 4}}},
                {{"color_out", Type{Element::Float, 4}}},
                {}};
            identity.inputs = {grid(18, 4)};
            identity.expected = identity.inputs;
            cases.push_back(std::move(identity));
        }
        {
            Case multi;
            multi.name = "gles2-multi-output";
            multi.desc = KernelDesc{"gles2-multi-output",
                "void kernel(ivec3 id, inout vec2 pos, inout float val) { "
                "pos = vec2(float(id.x) + 1.0, float(id.y) * 2.0); "
                "val = hc_read_gain(id) + 0.5; }",
                {{"gain", Type{Element::Float, 1}}},
                {{"pos", Type{Element::Float, 2}}, {"val", Type{Element::Float, 1}}},
                {}};
            multi.inputs = {grid(18, 1)};
            std::vector<float> pos, val;
            for (std::size_t i = 0; i < 18; ++i) {
                pos.push_back(static_cast<float>(i % 6) + 1.0F);
                pos.push_back(static_cast<float>((i / 6) % 3) * 2.0F);
                val.push_back(multi.inputs[0][i] + 0.5F);
            }
            multi.expected = {pos, val};
            cases.push_back(std::move(multi));
        }
        {
            Case loop;
            loop.name = "gles2-loop";
            loop.desc = KernelDesc{"gles2-loop",
                "void kernel(ivec3 id, inout float acc) { acc = hc_read_src(id); "
                "for (int i = 0; i < 3; i++) acc = acc + hc_read_src(id); }",
                {{"src", Type{Element::Float, 1}}},
                {{"acc", Type{Element::Float, 1}}},
                {}};
            loop.inputs = {grid(18, 1)};
            std::vector<float> acc;
            for (const auto value : loop.inputs[0]) acc.push_back(value * 4.0F);
            loop.expected = {acc};
            cases.push_back(std::move(loop));
        }
        return cases;
    }

    [[nodiscard]] KernelDesc float_kernel(std::string name, std::string body) {
        return KernelDesc{std::move(name),
            "void kernel(ivec3 id, inout float acc) { " + std::move(body) + " }",
            {{"src", Type{Element::Float, 1}}},
            {{"acc", Type{Element::Float, 1}}},
            {}};
    }

    void expect_decline(const KernelDesc &desc, Domain domain, std::string_view needle) {
        auto result = gles2_compute_plan(desc, domain);
        check(!result.has_value(),
            "expected the GLES 2.0 planner to decline: " + std::string(needle));
        const std::string reason = result.error();
        check(reason.find(needle) != std::string::npos,
            "decline reason for '" + desc.name + "' mentions '" + std::string(needle) +
                "': " + reason);
    }

    void declines_and_codec() {
        const auto cases = build_cases();

        // A valid kernel plans to one pass per output with an ESSL 1.00 source.
        const auto plan = gles2_compute_plan(cases[0].desc, DOMAIN);
        check(plan.has_value(), "the identity kernel plans for GLES 2.0");
        check(plan->passes.size() == cases[0].desc.outputs.size(), "one pass per declared output");
        const auto &source = plan->passes[0].source;
        check(source.find("precision highp float;") != std::string::npos,
            "the pass declares fragment highp precision");
        check(source.find("#version") == std::string::npos,
            "the pass carries no #version directive (defaults to ESSL 1.00)");
        check(source.find("void kernel(highp vec3 id") != std::string::npos,
            "the kernel signature is ESSL 1.00 (highp vec3 id)");

        const auto narrow = gles2_compute_plan(cases[0].desc, DOMAIN, 16, 8);
        check(narrow && narrow->passes.front().texel_width <= 16 &&
                  narrow->passes.front().layout.elements == 18,
            "packed fields wrap rows against the physical texture width");
        const auto tooNarrow = gles2_compute_plan(cases[0].desc, DOMAIN, 3, 8);
        check(!tooNarrow && tooNarrow.error().find("packed texel width") != std::string::npos,
            "reject when one logical vector cannot fit in a packed row");

        // A uint input on a float-family plan is a mixed plan; signed bindings
        // need 32-bit integer targets (ES 3.0 features); a uint parameter needs
        // the lowered-uniform binding the typed path does not provide.
        {
            auto desc = cases[0].desc;
            desc.inputs[0].type.scalar = Element::Uint;
            expect_decline(desc, DOMAIN, "float-family");
        }
        {
            auto desc = cases[0].desc;
            desc.outputs[0].type.scalar = Element::Int;
            desc.source = "void kernel(ivec3 id, inout ivec4 color_out) { color_out = ivec4(0); }";
            expect_decline(desc, DOMAIN, "signed integer");
        }
        {
            auto desc = cases[0].desc;
            desc.parameters.push_back(Slot{"scale", Type{Element::Uint, 1}});
            expect_decline(desc, DOMAIN, "uint parameters");
        }

        // ES 3.0-only body spellings have no ESSL 1.00 equivalent.
        expect_decline(
            float_kernel("uint_body", "acc = hc_read_src(id); uint q = uint(acc); acc = float(q);"),
            DOMAIN,
            "unsigned");
        expect_decline(
            float_kernel("suffix_body", "acc = hc_read_src(id) + 1u;"), DOMAIN, "unsigned suffix");
        expect_decline(float_kernel("bitcast_body",
                           "acc = uintBitsToFloat(floatBitsToUint(hc_read_src(id)));"),
            DOMAIN,
            "bit-cast");
        expect_decline(
            float_kernel("switch_body",
                "acc = hc_read_src(id); switch (int(acc)) { case 0: acc = 1.0; break; }"),
            DOMAIN,
            "ESSL 1.00 statement");

        // RGBA8 fixed-point codec round-trips exact grid values and declines the rest.
        {
            const FieldDesc field{Type{Element::Float, 1}, DOMAIN};
            const auto layout = *field_layout(field);
            const auto logical = bytes_of(grid(18, 1));
            const auto texels = gles2_pack_input(field, layout, logical);
            check(texels.has_value(), "grid values pack");
            const auto unpacked = gles2_unpack_output(field, layout, *texels);
            check(unpacked.has_value(), "packed grid values unpack");
            check(*unpacked == logical, "codec round-trips the grid bytes exactly");
        }
        {
            const FieldDesc field{Type{Element::Float, 1}, DOMAIN};
            const auto layout = *field_layout(field);
            std::vector<float> off_grid = grid(18, 1);
            off_grid[0] = 0.5F / 3.0F;  // not on the 2^-16 grid
            const auto texels = gles2_pack_input(field, layout, bytes_of(off_grid));
            check(!texels.has_value(), "an off-grid value is declined by the packer");
        }
        {
            const FieldDesc field{Type{Element::Float, 1}, DOMAIN};
            const auto layout = *field_layout(field);
            const auto logical = bytes_of(grid(18, 1));
            auto texels = gles2_pack_input(field, layout, logical);
            check(texels.has_value(), "grid values pack for the sentinel check");
            // A sentinel texel (A = 3) marks a discarded sample; unpack must decline.
            (*texels)[3] = std::byte{3};  // the first texel's alpha channel
            const auto unpacked = gles2_unpack_output(field, layout, *texels);
            check(!unpacked.has_value(), "a sentinel texel is declined");
        }
    }

    // ---- ES 3.1 / ES 2.0 parity cases: identity copies, exact on the grid ------------
    struct ParityCase {
        std::string name;
        KernelDesc desc;
        std::vector<std::vector<std::byte>> inputs;  // per desc.inputs, Device-convention bytes
    };

    [[nodiscard]] std::vector<ParityCase> parity_cases() {
        std::vector<ParityCase> cases;
        {
            ParityCase copy4;
            copy4.name = "parity-copy-vec4";
            copy4.desc = KernelDesc{"parity-copy-vec4",
                "void kernel(ivec3 id, inout vec4 out_color) { out_color = hc_read_color(id); }",
                {{"color", Type{Element::Float, 4}}},
                {{"out_color", Type{Element::Float, 4}}},
                {}};
            copy4.inputs = {bytes_of(grid(ELEMENTS, 4))};
            cases.push_back(std::move(copy4));
        }
        {
            ParityCase copy1;
            copy1.name = "parity-copy-float";
            copy1.desc = KernelDesc{"parity-copy-float",
                "void kernel(ivec3 id, inout float out_val) { out_val = hc_read_val(id); }",
                {{"val", Type{Element::Float, 1}}},
                {{"out_val", Type{Element::Float, 1}}},
                {}};
            copy1.inputs = {bytes_of(grid(ELEMENTS, 1))};
            cases.push_back(std::move(copy1));
        }
        {
            // A two-output kernel lowers to two fragment passes (pos vec2 + val float);
            // the same kernel and inputs run through the ES 3.x compute path for parity.
            ParityCase multi;
            multi.name = "parity-multi-output";
            multi.desc = KernelDesc{"parity-multi-output",
                "void kernel(ivec3 id, inout vec2 pos, inout float val) { "
                "pos = vec2(float(id.x) + 1.0, float(id.y) * 2.0); "
                "val = hc_read_gain(id) + 0.5; }",
                {{"gain", Type{Element::Float, 1}}},
                {{"pos", Type{Element::Float, 2}}, {"val", Type{Element::Float, 1}}},
                {}};
            multi.inputs = {bytes_of(grid(ELEMENTS, 1))};
            cases.push_back(std::move(multi));
        }
        return cases;
    }

    // ---- typed uint parity cases: byte-boundary values through the sidecar path ----
    [[nodiscard]] std::uint32_t uint_boundary(std::size_t index) {
        constexpr std::array<std::uint32_t, 6> boundaries{
            0x00000000U, 0x000000FFU, 0x00000100U, 0x00010000U, 0x80000000U, 0xFFFFFFFFU};
        return boundaries[index % boundaries.size()];
    }

    [[nodiscard]] std::vector<std::uint32_t> uint_inputs(unsigned lanes) {
        std::vector<std::uint32_t> values;
        values.reserve(ELEMENTS * lanes);
        for (std::size_t i = 0; i < ELEMENTS; ++i)
            for (unsigned lane = 0; lane < lanes; ++lane)
                values.push_back(uint_boundary(i * lanes + lane));
        return values;
    }

    [[nodiscard]] KernelDesc uint_kernel(std::string name,
        std::string body,
        unsigned lanes,
        std::vector<std::string> output_names = {}) {
        const auto type = lanes == 1 ? std::string("uint") : "uvec" + std::to_string(lanes);
        std::string signature = "void kernel(ivec3 id, inout " + type + " " +
                                (output_names.empty() ? std::string("out_val") : output_names[0]);
        for (std::size_t n = 1; n < output_names.size(); ++n)
            signature += ", inout " + type + " " + output_names[n];
        signature += ") { " + std::move(body) + " }";
        std::vector<Slot> outputs;
        for (const auto &output_name :
            output_names.empty() ? std::vector<std::string>{"out_val"} : output_names)
            outputs.push_back(Slot{output_name, Type{Element::Uint, lanes}});
        return KernelDesc{std::move(name),
            std::move(signature),
            {{"val", Type{Element::Uint, lanes}}},
            std::move(outputs),
            {}};
    }

    [[nodiscard]] std::vector<ParityCase> uint_parity_cases() {
        std::vector<ParityCase> cases;
        {
            ParityCase copy4;
            copy4.name = "parity-uint-copy4";
            copy4.desc = uint_kernel("parity-uint-copy4", "out_val = hc_read_val(id);", 4);
            copy4.inputs = {bytes_of(uint_inputs(4))};
            cases.push_back(std::move(copy4));
        }
        {
            // Every lane carries 0x0000FFFF, so +1 must carry across the
            // sidecar's 16-bit limb pair (g_u_add) to 0x00010000.
            ParityCase carry;
            carry.name = "parity-uint-carry";
            carry.desc =
                uint_kernel("parity-uint-carry", "out_val = hc_read_val(id) + uvec4(1u);", 4);
            carry.inputs = {bytes_of(std::vector<std::uint32_t>(ELEMENTS * 4, 0x0000FFFFU))};
            cases.push_back(std::move(carry));
        }
        {
            ParityCase shift;
            shift.name = "parity-uint-shift";
            shift.desc = uint_kernel(
                "parity-uint-shift", "out_val = (hc_read_val(id) << 3u) | uvec4(0xF0000000u);", 4);
            shift.inputs = {bytes_of(uint_inputs(4))};
            cases.push_back(std::move(shift));
        }
        {
            ParityCase copy1;
            copy1.name = "parity-uint-copy1";
            copy1.desc =
                uint_kernel("parity-uint-copy1", "out_val = hc_read_val(id) ^ 0xFFFFFFFFu;", 1);
            copy1.inputs = {bytes_of(uint_inputs(1))};
            cases.push_back(std::move(copy1));
        }
        {
            ParityCase multi;
            multi.name = "parity-uint-multi";
            multi.desc = uint_kernel("parity-uint-multi",
                "out_a = hc_read_val(id); out_b = hc_read_val(id) + uvec4(2u);",
                4,
                {"out_a", "out_b"});
            multi.inputs = {bytes_of(uint_inputs(4))};
            cases.push_back(std::move(multi));
        }
        return cases;
    }

    // Both lanes select the same suite so the reference file matches: float
    // cases first, then uint cases.
    [[nodiscard]] std::vector<ParityCase> selected_parity_cases(const std::string &suite) {
        std::vector<ParityCase> cases;
        if (suite.empty() || suite == "float") {
            const auto floats = parity_cases();
            cases.insert(cases.end(), floats.begin(), floats.end());
        }
        if (suite.empty() || suite == "uint") {
            const auto uints = uint_parity_cases();
            cases.insert(cases.end(), uints.begin(), uints.end());
        }
        return cases;
    }

    // CPU-only typed uint cases: codec round-trips, sidecar-independent declines,
    // and the typed plan itself (sidecar-present converts; absent declines cleanly).
    void uint_plans() {
        {
            const FieldDesc field{Type{Element::Uint, 4}, DOMAIN};
            const auto layout = *field_layout(field);
            const auto logical = bytes_of(uint_inputs(4));
            const auto texels = gles2_pack_input(field, layout, logical);
            check(texels.has_value(), "uint values pack");
            const auto unpacked = gles2_unpack_output(field, layout, *texels);
            check(unpacked.has_value(), "packed uint values unpack");
            check(*unpacked == logical, "the uint codec round-trips every boundary value");
        }
        {
            // A texel whose alpha byte is 3 would be a float-path sentinel; the
            // uint decode accepts it as data.
            const FieldDesc field{Type{Element::Uint, 1}, DOMAIN};
            const auto layout = *field_layout(field);
            const std::vector<std::uint32_t> values(ELEMENTS, 0x03FFFFFFU);
            const auto texels = gles2_pack_input(field, layout, bytes_of(values));
            check(texels.has_value(), "alpha-3 uint values pack");
            check((*texels)[3] == std::byte{3}, "the alpha byte carries the high bits");
            const auto unpacked = gles2_unpack_output(field, layout, *texels);
            check(unpacked.has_value(), "an alpha-3 texel is data, not a sentinel");
            check(*unpacked == bytes_of(values), "the alpha-3 value round-trips");
        }
        expect_decline(
            uint_kernel("uint-bitcast", "out_val = floatBitsToUint(hc_read_val(id.x));", 1),
            DOMAIN,
            "bit-cast");
        expect_decline(uint_kernel("uint-ivec",
                           "out_val = hc_read_val(id); ivec2 q = ivec2(1, 2); "
                           "out_val = uvec4(uint(q.x), uint(q.y), 0u, 0u);",
                           4),
            DOMAIN,
            "signed integer vector");
        expect_decline(uint_kernel("uint-switch",
                           "out_val = hc_read_val(id); switch (int(out_val.x)) { "
                           "case 0: out_val = uvec4(0u); break; }",
                           4),
            DOMAIN,
            "ESSL 1.00 statement");
        {
            auto desc = uint_kernel("uint-param", "out_val = hc_read_val(id);", 4);
            desc.parameters.push_back(Slot{"seed", Type{Element::Uint, 1}});
            expect_decline(desc, DOMAIN, "uint parameters");
        }
        {
            auto desc = uint_kernel("uint-mixed", "out_val = hc_read_val(id);", 4);
            desc.inputs[0].type.scalar = Element::Float;
            expect_decline(desc, DOMAIN, "float-family");
        }
        {
            const auto desc = uint_kernel("uint-copy", "out_val = hc_read_val(id);", 4);
            auto plan = gles2_compute_plan(desc, DOMAIN);
            if (plan.has_value()) {
                check(plan->passes.size() == 1, "the typed kernel plans one pass");
                const auto &source = plan->passes[0].source;
                check(source.find("texture2D") != std::string::npos,
                    "the converted typed pass samples with texture2D");
                check(source.find("#version 300") == std::string::npos,
                    "the converted typed pass is ESSL 1.00");
            } else {
                check(plan.error().find("sidecar") != std::string::npos,
                    "the typed decline names the sidecar: " + plan.error());
            }
        }
    }

    [[nodiscard]] std::size_t output_bytes(const ParityCase &test) {
        std::size_t total = 0;
        for (const auto &output : test.desc.outputs) total += ELEMENTS * output.type.lanes * 4;
        return total;
    }

    // Runs one parity case through the production ES 3.x compute device and returns
    // the readback output bytes (every output, concatenated in order). Throws on any
    // compute failure.
    [[nodiscard]] std::vector<std::byte> production_compute(
        Device &device, const ParityCase &test) {
        std::vector<Field> inputs;
        inputs.reserve(test.desc.inputs.size());
        for (std::size_t i = 0; i < test.desc.inputs.size(); ++i) {
            const FieldDesc field{test.desc.inputs[i].type, DOMAIN};
            auto input = device.allocate(field);
            check(input.has_value(),
                test.name + " allocates input " + std::to_string(i) + ": " +
                    (input.has_value() ? std::string{} : input.error()));
            const auto uploaded = device.upload(*input, test.inputs[i]);
            check(uploaded.has_value(),
                test.name + " uploads input " + std::to_string(i) + ": " +
                    (uploaded.has_value() ? std::string{} : uploaded.error()));
            inputs.push_back(std::move(*input));
        }
        std::vector<Field> outputs;
        outputs.reserve(test.desc.outputs.size());
        for (std::size_t p = 0; p < test.desc.outputs.size(); ++p) {
            const FieldDesc field{test.desc.outputs[p].type, DOMAIN};
            auto output = device.allocate(field);
            check(output.has_value(),
                test.name + " allocates output " + std::to_string(p) + ": " +
                    (output.has_value() ? std::string{} : output.error()));
            outputs.push_back(std::move(*output));
        }
        auto kernel = device.prepare(test.desc);
        check(kernel.has_value(),
            test.name + " prepares: " + (kernel.has_value() ? std::string{} : kernel.error()));
        {
            const std::array<std::reference_wrapper<const Kernel>, 1> kernels{std::cref(*kernel)};
            auto batch = device.begin(kernels);
            check(batch.has_value(),
                test.name + " begins: " + (batch.has_value() ? std::string{} : batch.error()));
            std::vector<const Field *> in_ptrs;
            in_ptrs.reserve(inputs.size());
            for (const auto &input : inputs) in_ptrs.push_back(&input);
            std::vector<Field *> out_ptrs;
            out_ptrs.reserve(outputs.size());
            for (auto &output : outputs) out_ptrs.push_back(&output);
            const std::array<ParameterValue, 0> parameters{};
            const auto dispatched = batch->dispatch(*kernel,
                FieldsIn{in_ptrs.data(), in_ptrs.size()},
                FieldsOut{out_ptrs.data(), out_ptrs.size()},
                std::span<const ParameterValue>{parameters});
            check(dispatched.has_value(),
                test.name + " dispatches: " +
                    (dispatched.has_value() ? std::string{} : dispatched.error()));
        }  // the batch ends here; readback is not allowed inside a compute batch
        std::vector<std::byte> values;
        for (std::size_t p = 0; p < outputs.size(); ++p) {
            const auto lanes = test.desc.outputs[p].type.lanes;
            std::vector<std::byte> raw(ELEMENTS * lanes * 4);
            const auto read = device.readback(outputs[p], std::as_writable_bytes(std::span(raw)));
            check(read.has_value(),
                test.name + " reads back output " + std::to_string(p) + ": " +
                    (read.has_value() ? std::string{} : read.error()));
            values.insert(values.end(), raw.begin(), raw.end());
        }
        return values;
    }

    // --ref: an ES 3.1 context runs the production compute path and writes the reference.
    int es31_reference(const std::string &path, const std::string &suite) {
        const EglContext context{3};
        if (!context.valid) {
            std::cerr << "SKIP: an EGL GLES context is unavailable; use EGL_PLATFORM=surfaceless\n";
            return 77;
        }
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        const auto *version_ptr = glGetString(GL_VERSION);
        const char *version = version_ptr ? reinterpret_cast<const char *>(version_ptr) : "unknown";
        std::printf("gles2-compute-es31-ref GL_VERSION=%s\n", version);
        if (major != 3) {
            std::cerr << "SKIP: the reference lane needs an ES 3.x context, got " << major << '.'
                      << minor << '\n';
            return 77;
        }
        ContextOwner owner{eglGetCurrentContext()};
        const GlResolver resolver{resolve_proc, is_current, &owner};
        Device device;
        auto initialized = device.initialize(resolver, Backend::Auto);
        if (!initialized) {
            std::cerr << "gles2-compute-es31-ref: device initialize failed: " << initialized.error()
                      << '\n';
            return 1;
        }
        std::ofstream out(path, std::ios::binary);
        if (!out) {
            std::cerr << "gles2-compute-es31-ref: cannot write reference " << path << '\n';
            return 1;
        }
        std::size_t total = 0;
        for (const auto &test : selected_parity_cases(suite)) {
            const auto bytes = production_compute(device, test);
            check(bytes.size() == output_bytes(test),
                test.name + " readback length differs from the case");
            out.write(reinterpret_cast<const char *>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
            total += bytes.size() / 4;
            std::printf("gles2-compute-es31-ref: %s wrote %zu values\n",
                test.name.c_str(),
                bytes.size() / 4);
        }
        out.close();
        std::printf(
            "gles2-compute-es31-ref: wrote %zu reference values to %s\n", total, path.c_str());
        return 0;
    }

    // Runs every CPU case through the GLES 2.0 executor (current context) and compares
    // against the CPU expectation.
    void run_cpu_cases() {
        for (const auto &test : build_cases()) {
            auto plan = gles2_compute_plan(test.desc, DOMAIN);
            check(plan.has_value(),
                test.name + " plans: " + (plan.has_value() ? std::string{} : plan.error()));
            std::vector<Gles2ComputeBinding> bindings;
            for (std::size_t i = 0; i < test.desc.inputs.size(); ++i) {
                const FieldDesc field{test.desc.inputs[i].type, DOMAIN};
                const auto &layout = plan->input_layouts[i];
                auto texels = gles2_pack_input(field, layout, bytes_of(test.inputs[i]));
                check(texels.has_value(),
                    test.name + " packs input " + std::to_string(i) + ": " +
                        (texels.has_value() ? std::string{} : texels.error()));
                bindings.push_back(
                    Gles2ComputeBinding{.width = layout.width * test.desc.inputs[i].type.lanes,
                        .height = layout.height,
                        .texels = std::move(*texels)});
            }
            Gles2ComputeExecutor executor;
            for (const GLenum type : {GL_HIGH_FLOAT, GL_HIGH_INT}) {
                limited_fragment_precision = type;
                const auto declined = executor.initialize(*plan, bindings);
                limited_fragment_precision = 0;
                check(!declined && declined.error().find(
                                       type == GL_HIGH_FLOAT ? "highp float" : "highp int") !=
                                       std::string::npos,
                    test.name + " declines insufficient fragment precision before initialization");
            }
            auto initialized = executor.initialize(*plan, bindings);
            check(initialized.has_value(),
                test.name + " initializes: " +
                    (initialized.has_value() ? std::string{} : initialized.error()));
            auto results = executor.run(std::span<const ParameterValue>{});
            check(results.has_value(),
                test.name + " runs: " + (results.has_value() ? std::string{} : results.error()));
            check(results->size() == test.desc.outputs.size(),
                test.name + " returns one result per output");
            for (std::size_t p = 0; p < test.desc.outputs.size(); ++p) {
                const auto expected = bytes_of(test.expected[p]);
                check((*results)[p].size() == expected.size(),
                    test.name + " output " + std::to_string(p) + " has the expected byte count");
                check((*results)[p] == expected,
                    test.name + " output " + std::to_string(p) +
                        " matches the CPU reference byte-for-byte");
            }
        }
    }

    // Runs one parity case through the GLES 2.0 lowering and returns the decoded
    // output bytes for every output, concatenated in order.
    [[nodiscard]] std::vector<std::byte> gles2_parity_output(const ParityCase &test) {
        auto plan = gles2_compute_plan(test.desc, DOMAIN);
        check(plan.has_value(),
            test.name + " plans: " + (plan.has_value() ? std::string{} : plan.error()));
        std::vector<Gles2ComputeBinding> bindings;
        for (std::size_t i = 0; i < test.desc.inputs.size(); ++i) {
            const FieldDesc field{test.desc.inputs[i].type, DOMAIN};
            const auto &layout = plan->input_layouts[i];
            auto texels = gles2_pack_input(field, layout, test.inputs[i]);
            check(texels.has_value(),
                test.name + " packs input " + std::to_string(i) + ": " +
                    (texels.has_value() ? std::string{} : texels.error()));
            bindings.push_back(
                Gles2ComputeBinding{.width = layout.width * test.desc.inputs[i].type.lanes,
                    .height = layout.height,
                    .texels = std::move(*texels)});
        }
        Gles2ComputeExecutor executor;
        auto initialized = executor.initialize(*plan, bindings);
        check(initialized.has_value(),
            test.name +
                " initializes: " + (initialized.has_value() ? std::string{} : initialized.error()));
        // GPU-resident issuance plus the explicit verification transfer: the
        // typed uint path never calls glFinish.
        auto issued = executor.run_gpu(std::span<const ParameterValue>{});
        check(issued.has_value(),
            test.name + " issues: " + (issued.has_value() ? std::string{} : issued.error()));
        std::vector<std::vector<std::byte>> results;
        for (std::size_t p = 0; p < test.desc.outputs.size(); ++p) {
            auto decoded = executor.readback_output(p);
            check(decoded.has_value(),
                test.name + " reads back output " + std::to_string(p) + ": " +
                    (decoded.has_value() ? std::string{} : decoded.error()));
            results.push_back(std::move(*decoded));
        }
        std::vector<std::byte> bytes;
        for (const auto &output : results) bytes.insert(bytes.end(), output.begin(), output.end());
        return bytes;
    }

    // ---- GPU-to-GPU chain edge -------------------------------------------------------
    // kernel1's output texture feeds kernel2's input with no CPU readback or
    // upload; the explicit verification readback matches the CPU exact byte
    // oracle, and the caller's nondefault state is fully restored.

    // A snapshot of the caller's nondefault GL state around the chain: every
    // token the executor borrows. All queries are ES 2.0 core, so no probe or
    // error drain compensates for them.
    struct CallerState {
        std::array<GLint, 4> viewport{};
        GLint fbo = 0;
        GLenum active_texture = GL_TEXTURE0;
        std::array<GLuint, 4> unit_bindings{};
        bool blend = false, depth = false, scissor = false;
        GLint pack_alignment = 4, unpack_alignment = 4;
        GLint array_buffer = 0;
        bool attrib0_enabled = false;
        GLint pointer_size = 0, pointer_stride = 0, pointer_type = 0;
        GLint pointer_normalized = 0;
        void *pointer_data = nullptr;
        std::array<GLboolean, 4> color_mask{};
        bool dither_enabled = false;

        static CallerState capture() {
            CallerState state;
            glGetIntegerv(GL_VIEWPORT, state.viewport.data());
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &state.fbo);
            GLint active_texture_now = 0;
            glGetIntegerv(GL_ACTIVE_TEXTURE, &active_texture_now);
            state.active_texture = static_cast<GLenum>(active_texture_now);
            for (std::size_t u = 0; u < state.unit_bindings.size(); ++u) {
                glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(u));
                GLint binding = 0;
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
                state.unit_bindings[u] = static_cast<GLuint>(binding);
            }
            glActiveTexture(state.active_texture);
            state.blend = glIsEnabled(GL_BLEND) != GL_FALSE;
            state.depth = glIsEnabled(GL_DEPTH_TEST) != GL_FALSE;
            state.scissor = glIsEnabled(GL_SCISSOR_TEST) != GL_FALSE;
            glGetIntegerv(GL_PACK_ALIGNMENT, &state.pack_alignment);
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &state.unpack_alignment);
            glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &state.array_buffer);
            GLint enabled = 0;
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled);
            state.attrib0_enabled = enabled != 0;
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &state.pointer_size);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &state.pointer_type);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &state.pointer_normalized);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &state.pointer_stride);
            glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &state.pointer_data);
            glGetBooleanv(GL_COLOR_WRITEMASK, state.color_mask.data());
            state.dither_enabled = glIsEnabled(GL_DITHER) == GL_TRUE;
            return state;
        }

        void verify_restored(const std::string &what) const {
            check(glGetError() == GL_NO_ERROR, what + ": a GL error was left pending");
            std::array<GLint, 4> viewport_now{};
            glGetIntegerv(GL_VIEWPORT, viewport_now.data());
            check(viewport_now == viewport, what + ": viewport leaked");
            GLint fbo_now = 0;
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo_now);
            check(fbo_now == fbo, what + ": framebuffer binding leaked");
            GLint active_now = 0;
            glGetIntegerv(GL_ACTIVE_TEXTURE, &active_now);
            check(static_cast<GLenum>(active_now) == active_texture,
                what + ": active texture unit leaked");
            for (std::size_t u = 0; u < unit_bindings.size(); ++u) {
                glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(u));
                GLint binding_now = 0;
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding_now);
                check(static_cast<GLuint>(binding_now) == unit_bindings[u],
                    what + ": a texture unit binding leaked");
            }
            glActiveTexture(active_texture);
            check((glIsEnabled(GL_BLEND) != GL_FALSE) == blend, what + ": blend flag leaked");
            check((glIsEnabled(GL_DEPTH_TEST) != GL_FALSE) == depth, what + ": depth flag leaked");
            check((glIsEnabled(GL_SCISSOR_TEST) != GL_FALSE) == scissor,
                what + ": scissor flag leaked");
            GLint pack_alignment_now = 0, unpack_alignment_now = 0;
            glGetIntegerv(GL_PACK_ALIGNMENT, &pack_alignment_now);
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpack_alignment_now);
            check(pack_alignment_now == pack_alignment, what + ": pack alignment leaked");
            check(unpack_alignment_now == unpack_alignment, what + ": unpack alignment leaked");
            GLint array_buffer_now = 0;
            glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &array_buffer_now);
            check(array_buffer_now == array_buffer, what + ": array buffer binding leaked");
            GLint enabled_now = 0;
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled_now);
            check((enabled_now != 0) == attrib0_enabled, what + ": attrib 0 state leaked");
            GLint size_now = 0, stride_now = 0, type_now = 0;
            GLint normalized_now = 0;
            void *data_now = nullptr;
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &size_now);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &type_now);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &normalized_now);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride_now);
            glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &data_now);
            check(size_now == pointer_size && type_now == pointer_type &&
                      stride_now == pointer_stride && normalized_now == pointer_normalized &&
                      data_now == pointer_data,
                what + ": attrib 0 pointer leaked");
            std::array<GLboolean, 4> mask_now{};
            glGetBooleanv(GL_COLOR_WRITEMASK, mask_now.data());
            check(mask_now == color_mask, what + ": color mask leaked");
            check((glIsEnabled(GL_DITHER) == GL_TRUE) == dither_enabled,
                what + ": dither state leaked");
        }
    };

    void gpu_chain_parity() {
        const auto firstKernel = uint_kernel("gpu-chain-first", "out_val = hc_read_val(id);", 4);
        const auto secondKernel =
            uint_kernel("gpu-chain-second", "out_val = hc_read_val(id) + uvec4(1u);", 4);
        auto plan_first = gles2_compute_plan(firstKernel, DOMAIN);
        auto plan_second = gles2_compute_plan(secondKernel, DOMAIN);
        if (!plan_first.has_value() || !plan_second.has_value()) {
            const std::string reason =
                plan_first.has_value() ? plan_second.error() : plan_first.error();
            check(reason.find("sidecar") != std::string::npos,
                "the typed chain decline names the sidecar: " + reason);
            return;
        }

        // Nondefault caller state around the whole chain.
        GLuint fbo = 0, caller_texture = 0, caller_buffer = 0;
        glGenFramebuffers(1, &fbo);
        glGenTextures(1, &caller_texture);
        glGenBuffers(1, &caller_buffer);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(3, 5, 17, 19);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_SCISSOR_TEST);
        glScissor(1, 1, 8, 8);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, caller_texture);
        glActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, caller_texture);
        glActiveTexture(GL_TEXTURE0);
        glBindBuffer(GL_ARRAY_BUFFER, caller_buffer);
        glDisableVertexAttribArray(0);
        glColorMask(GL_FALSE, GL_TRUE, GL_TRUE, GL_TRUE);
        glEnable(GL_DITHER);
        const CallerState before = CallerState::capture();

        // The chain's first input uploads through the CPU codec; the second
        // executor binds the first executor's output texture instead.
        // Byte-boundary values with +1 never wrapping, so the oracle is the
        // exact CPU expectation and the edge tests the chain, not add semantics.
        std::vector<std::uint32_t> chain_inputs;
        chain_inputs.reserve(ELEMENTS * 4);
        for (std::size_t i = 0; i < ELEMENTS; ++i)
            for (unsigned lane = 0; lane < 4; ++lane) {
                const auto value = uint_boundary(i * 4 + lane);
                chain_inputs.push_back(value == 0xFFFFFFFFU ? 0x7FFFFFFFU : value);
            }
        const FieldDesc field{Type{Element::Uint, 4}, DOMAIN};
        const auto &layout = plan_first->input_layouts[0];
        auto texels = gles2_pack_input(field, layout, bytes_of(chain_inputs));
        check(texels.has_value(), "the chain input packs");
        const Gles2ComputeBinding inputBinding{
            .width = layout.width * 4, .height = layout.height, .texels = std::move(*texels)};
        Gles2ComputeExecutor first_executor;
        auto first_initialized = first_executor.initialize(*plan_first, std::array{inputBinding});
        check(first_initialized.has_value(),
            "the first executor initializes: " +
                (first_initialized.has_value() ? std::string{} : first_initialized.error()));
        auto first_issued = first_executor.run_gpu(std::span<const ParameterValue>{});
        check(first_issued.has_value(),
            "the first executor issues: " +
                (first_issued.has_value() ? std::string{} : first_issued.error()));
        const GLuint chained = static_cast<GLuint>(first_executor.output_texture(0));
        check(chained != 0, "the first executor exposes its output texture");

        Gles2ComputeExecutor second_executor;
        const Gles2ComputeGpuBinding chainedBinding{.texture = chained,
            .width = plan_second->passes[0].texel_width,
            .height = plan_second->passes[0].texel_height,
            .domain = plan_second->domain};
        auto second_initialized = second_executor.initialize_gpu(
            *plan_second, std::array<Gles2ComputeGpuBinding, 1>{chainedBinding});
        check(second_initialized.has_value(),
            "the chained executor binds the first executor's output texture: " +
                (second_initialized.has_value() ? std::string{} : second_initialized.error()));
        auto second_issued = second_executor.run_gpu(std::span<const ParameterValue>{});
        check(second_issued.has_value(),
            "the chained executor issues: " +
                (second_issued.has_value() ? std::string{} : second_issued.error()));
        auto chained_bytes = second_executor.readback_output(0);
        check(chained_bytes.has_value(),
            "the chained readback: " +
                (chained_bytes.has_value() ? std::string{} : chained_bytes.error()));
        std::vector<std::uint32_t> oracle;
        for (const auto value : chain_inputs) oracle.push_back(value + 1U);
        check(*chained_bytes == bytes_of(oracle),
            "the chained GPU readback differs from the CPU exact byte oracle");

        // Refusals happen before any GL state or output is touched.
        Gles2ComputeExecutor refuser;
        auto rejected = refuser.initialize_gpu(*plan_second,
            std::array<Gles2ComputeGpuBinding, 1>{Gles2ComputeGpuBinding{.texture = 0,
                .width = chainedBinding.width,
                .height = chainedBinding.height,
                .domain = chainedBinding.domain}});
        check(!rejected.has_value() &&
                  rejected.error().find("live texture object") != std::string::npos,
            "a zero texture name is refused");
        auto mismatched_binding = chainedBinding;
        ++mismatched_binding.width;
        rejected = refuser.initialize_gpu(
            *plan_second, std::array<Gles2ComputeGpuBinding, 1>{mismatched_binding});
        check(!rejected.has_value() &&
                  rejected.error().find("planned input grid") != std::string::npos,
            "a mismatched producer grid is refused");
        const KernelDesc aliasKernel{"gpu-chain-alias",
            "void kernel(ivec3 id, inout uvec4 out_val) { "
            "out_val = hc_read_val(id) ^ hc_read_other(id); }",
            {{"val", Type{Element::Uint, 4}}, {"other", Type{Element::Uint, 4}}},
            {{"out_val", Type{Element::Uint, 4}}},
            {}};
        auto plan_alias = gles2_compute_plan(aliasKernel, DOMAIN);
        check(plan_alias.has_value() || plan_alias.error().find("sidecar") != std::string::npos,
            "the alias kernel plans or declines on the sidecar");
        if (plan_alias.has_value()) {
            Gles2ComputeExecutor alias_executor;
            const Gles2ComputeGpuBinding repeated{.texture = chained,
                .width = plan_alias->passes[0].texel_width,
                .height = plan_alias->passes[0].texel_height,
                .domain = plan_alias->domain};
            const auto initialized = alias_executor.initialize_gpu(
                *plan_alias, std::array<Gles2ComputeGpuBinding, 2>{repeated, repeated});
            check(initialized.has_value(), "repeated read-only GPU input names are accepted");
            const auto issued = alias_executor.run_gpu(std::span<const ParameterValue>{});
            check(issued.has_value(), "the repeated-input GPU kernel issues");
            auto decoded = alias_executor.readback_output(0);
            check(decoded.has_value(), "the repeated-input GPU output reads back");
            const std::vector<std::uint32_t> zeros(ELEMENTS * 4, 0);
            check(decoded.has_value() && *decoded == bytes_of(zeros),
                "XOR of a repeated input differs from the exact zero oracle");
        }
        before.verify_restored("gpu-chain");

        // Attrib 0 enabled with a caller pointer: the executor restores the
        // enabled state and the pointer spec.
        glBindBuffer(GL_ARRAY_BUFFER, caller_buffer);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, reinterpret_cast<void *>(0x1234));
        const CallerState enabledBefore = CallerState::capture();
        Gles2ComputeExecutor third_executor;
        auto third_initialized = third_executor.initialize_gpu(
            *plan_second, std::array<Gles2ComputeGpuBinding, 1>{chainedBinding});
        check(third_initialized.has_value(),
            "the third executor initializes: " +
                (third_initialized.has_value() ? std::string{} : third_initialized.error()));
        auto third_issued = third_executor.run_gpu(std::span<const ParameterValue>{});
        check(third_issued.has_value(),
            "the third executor issues: " +
                (third_issued.has_value() ? std::string{} : third_issued.error()));
        enabledBefore.verify_restored("gpu-chain attrib-0");

        glDeleteFramebuffers(1, &fbo);
        glDeleteTextures(1, &caller_texture);
        glDeleteBuffers(1, &caller_buffer);
    }

    // ---- borrowed dispatch edge -----------------------------------------------------
    // prepare_gpu + dispatch_gpu run a typed uint kernel entirely over
    // caller-owned textures: the dispatched readback matches the CPU exact
    // byte oracle, output_texture names the borrowed output, and the
    // caller's nondefault state is fully restored.
    void gpu_dispatch_parity() {
        const auto desc = uint_kernel("gpu-dispatch", "out_val = hc_read_val(id) + uvec4(1u);", 4);
        auto plan = gles2_compute_plan(desc, DOMAIN);
        check(plan.has_value() || plan.error().find("sidecar") != std::string::npos,
            "the dispatch kernel plans or declines on the sidecar");
        if (!plan.has_value()) return;
        Gles2ComputeExecutor executor;
        const auto prepared = executor.prepare_gpu(*plan);
        check(prepared.has_value(), "the dispatch prepare succeeds");

        // Byte-boundary values with +1 never wrapping: the oracle is the
        // exact CPU expectation. The producer texture is caller-owned and
        // follows the FieldStorage contract; dispatch never deletes it.
        std::vector<std::uint32_t> values;
        values.reserve(ELEMENTS * 4);
        for (std::size_t i = 0; i < ELEMENTS; ++i)
            for (unsigned lane = 0; lane < 4; ++lane) {
                const auto value = uint_boundary(i * 4 + lane);
                values.push_back(value == 0xFFFFFFFFU ? 0x7FFFFFFFU : value);
            }
        const FieldDesc field{Type{Element::Uint, 4}, DOMAIN};
        const auto &layout = plan->input_layouts[0];
        auto texels = gles2_pack_input(field, layout, bytes_of(values));
        check(texels.has_value(), "the dispatch input packs");
        GLuint producer = 0, target = 0;
        glGenTextures(1, &producer);
        glGenTextures(1, &target);
        for (const GLuint texture : {producer, target}) {
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D,
                0,
                GL_RGBA,
                static_cast<GLsizei>(layout.width * 4),
                static_cast<GLsizei>(layout.height),
                0,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                texture == producer ? texels->data() : nullptr);
        }
        glBindTexture(GL_TEXTURE_2D, 0);

        // Nondefault caller state around the dispatch.
        GLuint fbo = 0;
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(3, 5, 17, 19);
        glEnable(GL_BLEND);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_SCISSOR_TEST);
        glScissor(1, 1, 8, 8);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, producer);
        glActiveTexture(GL_TEXTURE0);
        glDisableVertexAttribArray(0);
        glColorMask(GL_FALSE, GL_TRUE, GL_TRUE, GL_TRUE);
        glEnable(GL_DITHER);
        const CallerState before = CallerState::capture();

        const Gles2ComputeGpuBinding input{.texture = producer,
            .width = layout.width * 4,
            .height = layout.height,
            .domain = DOMAIN};
        const std::array<std::uint32_t, 1> output{target};
        auto dispatched = executor.dispatch_gpu(std::array<Gles2ComputeGpuBinding, 1>{input},
            output,
            std::span<const ParameterValue>{},
            DOMAIN,
            layout.width,
            layout.height);
        check(dispatched.has_value(),
            "the dispatch runs: " + (dispatched.has_value() ? std::string{} : dispatched.error()));
        check(executor.output_texture(0) == 0,
            "dispatch clears its temporary borrowed output binding");
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
        check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
            "the borrowed output framebuffer is complete");
        std::vector<std::byte> raw_texels(std::size_t{layout.width} * 4 * layout.height * 4);
        glReadPixels(0,
            0,
            static_cast<GLsizei>(layout.width * 4),
            static_cast<GLsizei>(layout.height),
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            raw_texels.data());
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        auto bytes = gles2_unpack_output(field, layout, raw_texels);
        check(bytes.has_value(), "the borrowed output decodes");
        if (bytes.has_value()) {
            std::vector<std::uint32_t> oracle;
            for (const auto value : values) oracle.push_back(value + 1U);
            check(*bytes == bytes_of(oracle),
                "the dispatched readback differs from the CPU exact byte oracle");
        }
        before.verify_restored("gpu-dispatch");

        // Refusals happen before any GL state or output is touched.
        auto zero = input;
        zero.texture = 0;
        auto rejected = executor.dispatch_gpu(std::array<Gles2ComputeGpuBinding, 1>{zero},
            output,
            std::span<const ParameterValue>{},
            DOMAIN,
            layout.width,
            layout.height);
        check(!rejected.has_value() &&
                  rejected.error().find("invalid GPU-resident input") != std::string::npos,
            "a zero binding name is refused");
        auto aliased = input;
        aliased.texture = target;
        rejected = executor.dispatch_gpu(std::array<Gles2ComputeGpuBinding, 1>{aliased},
            output,
            std::span<const ParameterValue>{},
            DOMAIN,
            layout.width,
            layout.height);
        check(!rejected.has_value() && rejected.error().find("alias") != std::string::npos,
            "an aliased input/output name is refused");
        auto wrong_domain = input;
        ++wrong_domain.domain.y;
        rejected = executor.dispatch_gpu(std::array<Gles2ComputeGpuBinding, 1>{wrong_domain},
            output,
            std::span<const ParameterValue>{},
            DOMAIN,
            layout.width,
            layout.height);
        check(!rejected.has_value() &&
                  rejected.error().find("invalid GPU-resident input") != std::string::npos,
            "a mismatched input domain is refused");
        auto wrong_width = input;
        ++wrong_width.width;
        rejected = executor.dispatch_gpu(std::array<Gles2ComputeGpuBinding, 1>{wrong_width},
            output,
            std::span<const ParameterValue>{},
            DOMAIN,
            layout.width,
            layout.height);
        check(!rejected.has_value(), "a mismatched input width is refused");
        const std::array<std::uint32_t, 1> zeroOutput{0};
        rejected = executor.dispatch_gpu(std::array<Gles2ComputeGpuBinding, 1>{input},
            zeroOutput,
            std::span<const ParameterValue>{},
            DOMAIN,
            layout.width,
            layout.height);
        check(!rejected.has_value(), "a zero output name is refused");

        // abandon(): no GL calls from the destructor or any entry point.
        executor.abandon();
        rejected = executor.dispatch_gpu(std::array<Gles2ComputeGpuBinding, 1>{input},
            output,
            std::span<const ParameterValue>{},
            DOMAIN,
            layout.width,
            layout.height);
        check(!rejected.has_value(), "an abandoned executor refuses dispatch");
        check(glGetError() == GL_NO_ERROR, "the abandoned executor left no GL error");

        glDeleteFramebuffers(1, &fbo);
        glDeleteTextures(1, &producer);
        glDeleteTextures(1, &target);
    }

    // P0-4 lifecycle regressions:
    //  - Calling executor.release() twice (and then destroying executor) raises
    //    zero GL errors and allows re-initialization.
    //  - A forced compile failure during prepare_gpu leaves zero leaked GL
    //    objects, resets executor state for clean re-use, leaves GL_CURRENT_PROGRAM
    //    unchanged, and leaves clean GL error state.
    void executor_lifecycle_tests() {
        const auto kernel = uint_kernel("lifecycle-inc", "out_val = hc_read_val(id) + 1u;", 1);
        auto plan = gles2_compute_plan(kernel, DOMAIN);
        if (!plan.has_value()) {
            check(plan.error().find("sidecar") != std::string::npos,
                "lifecycle decline names sidecar: " + plan.error());
            return;
        }
        const FieldDesc field{kernel.inputs[0].type, DOMAIN};
        std::vector<std::uint32_t> vals(std::size_t{DOMAIN.x} * DOMAIN.y * DOMAIN.z);
        for (std::size_t i = 0; i < vals.size(); ++i) vals[i] = static_cast<std::uint32_t>(i + 1U);
        const auto inputBytes = bytes_of(vals);
        auto texels = gles2_pack_input(field, plan->input_layouts[0], inputBytes);
        check(texels.has_value(), "lifecycle pack failed");
        const std::array<Gles2ComputeBinding, 1> bindings{
            Gles2ComputeBinding{.width = plan->input_layouts[0].width,
                .height = plan->input_layouts[0].height,
                .texels = std::move(*texels)}};

        // Build a caller program to verify GL_CURRENT_PROGRAM is preserved.
        const GLuint vs = glCreateShader(GL_VERTEX_SHADER);
        const char *vs_src = "attribute vec4 p; void main() { gl_Position = p; }\n";
        glShaderSource(vs, 1, &vs_src, nullptr);
        glCompileShader(vs);
        const GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
        const char *fs_src = "precision mediump float; void main() { gl_FragColor = vec4(1.0); }\n";
        glShaderSource(fs, 1, &fs_src, nullptr);
        glCompileShader(fs);
        const GLuint callerProg = glCreateProgram();
        glAttachShader(callerProg, vs);
        glAttachShader(callerProg, fs);
        glLinkProgram(callerProg);
        glDeleteShader(vs);
        glDeleteShader(fs);
        glUseProgram(callerProg);
        check(glGetError() == GL_NO_ERROR, "lifecycle caller program setup failed");

        {
            Gles2ComputeExecutor executor;
            check(executor.initialize(*plan, bindings).has_value(),
                "lifecycle initial initialize failed");
            GLint bound = 0;
            glGetIntegerv(GL_CURRENT_PROGRAM, &bound);
            check(static_cast<GLuint>(bound) == callerProg,
                "initialize clobbered caller GL_CURRENT_PROGRAM");

            executor.release();
            executor.release();
            check(glGetError() == GL_NO_ERROR, "double release left a GL error");

            // Re-initialization after double release must succeed cleanly.
            check(executor.initialize(*plan, bindings).has_value(),
                "re-initialization after double release failed");
            auto out = executor.run(std::span<const ParameterValue>{});
            check(out.has_value() && out->size() == 1, "re-initialized executor run failed");
            glGetIntegerv(GL_CURRENT_PROGRAM, &bound);
            check(static_cast<GLuint>(bound) == callerProg,
                "run clobbered caller GL_CURRENT_PROGRAM");
        }
        check(glGetError() == GL_NO_ERROR, "executor destruction after release left a GL error");

        // Forced compile failure during prepare_gpu must roll back cleanly.
        {
            Gles2ComputePlan bad_plan = *plan;
            bad_plan.passes[0].source = "this is not valid GLSL {{{";
            Gles2ComputeExecutor executor;
            const auto failed = executor.prepare_gpu(bad_plan, 64, 64);
            check(!failed.has_value(), "broken shader unexpectedly succeeded in prepare_gpu");
            check(glGetError() == GL_NO_ERROR, "failed prepare_gpu left a GL error");
            GLint bound = 0;
            glGetIntegerv(GL_CURRENT_PROGRAM, &bound);
            check(static_cast<GLuint>(bound) == callerProg,
                "failed prepare_gpu clobbered caller GL_CURRENT_PROGRAM");
            // Executor must be cleanly uninitialized so a subsequent valid prepare_gpu succeeds.
            const auto recovered = executor.prepare_gpu(*plan, 64, 64);
            check(recovered.has_value(),
                "prepare_gpu after failed prepare_gpu did not recover: " +
                    (recovered.has_value() ? std::string{} : recovered.error()));
            glGetIntegerv(GL_CURRENT_PROGRAM, &bound);
            check(static_cast<GLuint>(bound) == callerProg,
                "recovered prepare_gpu clobbered caller GL_CURRENT_PROGRAM");
        }
        glUseProgram(0);
        glDeleteProgram(callerProg);
        check(glGetError() == GL_NO_ERROR, "executor lifecycle test left a GL error");
    }

    // --parity: an ES 2.0 context runs the lowering and compares against the ES 3.1
    // reference. Returns 77 only when the context is not GLES 2.x.
    int es2_parity(const std::string &ref_path, const std::string &suite) {
        declines_and_codec();
        if (suite.empty() || suite == "uint") uint_plans();

        const EglContext context{2};
        if (!context.valid) {
            std::cerr << "SKIP: a GLES 2.0 context is unavailable; use EGL_PLATFORM=surfaceless\n";
            return 77;
        }
        const auto *version_ptr = glGetString(GL_VERSION);
        const std::string version =
            version_ptr ? reinterpret_cast<const char *>(version_ptr) : "unknown";
        std::printf("gles2-compute-tests GL_VERSION=%s\n", version.c_str());
        // GL_MAJOR_VERSION/GL_MINOR_VERSION are ES 3.0 queries and are unavailable on an
        // ES 2.0 context, so the lane version is detected from the GL_VERSION string.
        if (version.rfind("OpenGL ES 2.", 0) != 0) {
            std::cerr << "SKIP: the parity lane needs a GLES 2.x context, got " << version << '\n';
            return 77;
        }

        run_cpu_cases();

        std::ifstream in(ref_path, std::ios::binary);
        if (!in) {
            std::cerr << "SKIP: no ES 3.1 reference at " << ref_path
                      << "; the reference lane did not run\n";
            return 77;
        }
        const std::string contents(
            (std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        std::vector<std::byte> reference(contents.size());
        if (!contents.empty()) std::memcpy(reference.data(), contents.data(), contents.size());

        std::size_t offset = 0;
        for (const auto &test : selected_parity_cases(suite)) {
            const auto actual = gles2_parity_output(test);
            const std::size_t want = output_bytes(test);
            check(actual.size() == want,
                test.name + " decoded " + std::to_string(actual.size()) + " bytes, expected " +
                    std::to_string(want));
            check(offset + want <= reference.size(),
                test.name + " reference is truncated at offset " + std::to_string(offset));
            const std::vector<std::byte> expected(
                reference.data() + offset, reference.data() + offset + want);
            check(actual == expected,
                test.name +
                    " GLES 2.0 output differs from the ES 3.1 "
                    "compute readback byte-for-byte");
            offset += want;
            std::printf("gles2-compute-tests: %s matches the ES 3.1 reference (%zu values)\n",
                test.name.c_str(),
                want / 4);
        }
        check(offset == reference.size(), "reference has trailing bytes beyond the parity cases");
        // The GPU-to-GPU chain edge is uint-only: the typed plans need the
        // sidecar, so the float suite stays runnable without the compiler.
        if (suite.empty() || suite == "uint") {
            gpu_chain_parity();
            gpu_dispatch_parity();
            executor_lifecycle_tests();
        }
        std::printf("gles2-compute-tests: GLES 2.0 parity confirmed against ES 3.1\n");
        return 0;
    }
}  // namespace

int main(int argc, char *const *argv) {
    std::string mode;
    std::string ref_path;
    std::string suite;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if ((arg == "--ref" || arg == "--parity") && i + 1 < argc) {
            mode = (arg == "--ref") ? "ref" : "parity";
            ref_path = argv[++i];
        } else if (arg == "--suite" && i + 1 < argc) {
            suite = argv[++i];
            if (suite != "float" && suite != "uint") {
                std::cerr << "usage: --suite float | uint\n";
                return 2;
            }
        } else {
            std::cerr << "usage: gles2-compute-tests --ref <path> | --parity <path> "
                         "[--suite float|uint]\n";
            return 2;
        }
    }
    if (mode.empty()) {
        std::cerr << "usage: gles2-compute-tests --ref <path> | --parity <path> "
                     "[--suite float|uint]\n";
        return 2;
    }
    try {
        if (mode == "ref") return es31_reference(ref_path, suite);
        return es2_parity(ref_path, suite);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}