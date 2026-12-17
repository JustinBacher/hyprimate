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
            const EGLint config_attributes[] = {EGL_SURFACE_TYPE,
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
            if (eglChooseConfig(display, config_attributes, &config, 1, &count) == EGL_FALSE ||
                count != 1)
                return;
            const EGLint surface_attributes[] = {EGL_WIDTH,
                static_cast<EGLint>(WIDTH),
                EGL_HEIGHT,
                static_cast<EGLint>(HEIGHT),
                EGL_NONE};
            const EGLint context_attributes[] = {EGL_CONTEXT_CLIENT_VERSION, version, EGL_NONE};
            surface = eglCreatePbufferSurface(display, config, surface_attributes);
            context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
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
    constexpr Domain kDomain{6, 3, 1};
    constexpr std::size_t kElements = 18;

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

    [[nodiscard]] std::vector<std::byte> bytes_of(const std::vector<float> &values) {
        std::vector<std::byte> bytes(values.size() * 4);
        for (std::size_t i = 0; i < values.size(); ++i)
            std::memcpy(bytes.data() + i * 4, &values[i], 4);
        return bytes;
    }

    [[nodiscard]] std::vector<float> floats_of(std::span<const std::byte> bytes) {
        check(bytes.size() % 4 == 0, "float bytes are a multiple of four");
        std::vector<float> values(bytes.size() / 4);
        for (std::size_t i = 0; i < values.size(); ++i)
            std::memcpy(&values[i], bytes.data() + i * 4, 4);
        return values;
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
        const auto plan = gles2_compute_plan(cases[0].desc, kDomain);
        check(plan.has_value(), "the identity kernel plans for GLES 2.0");
        check(plan->passes.size() == cases[0].desc.outputs.size(), "one pass per declared output");
        const auto &source = plan->passes[0].source;
        check(source.find("precision highp float;") != std::string::npos,
            "the pass declares fragment highp precision");
        check(source.find("#version") == std::string::npos,
            "the pass carries no #version directive (defaults to ESSL 1.00)");
        check(source.find("void kernel(highp vec3 id") != std::string::npos,
            "the kernel signature is ESSL 1.00 (highp vec3 id)");

        // Non-float bindings need 32-bit integer targets (ES 3.0 features).
        {
            auto desc = cases[0].desc;
            desc.inputs[0].type.scalar = Element::Uint;
            expect_decline(desc, kDomain, "float-family");
        }
        {
            auto desc = cases[0].desc;
            desc.outputs[0].type.scalar = Element::Int;
            desc.source = "void kernel(ivec3 id, inout ivec4 color_out) { color_out = ivec4(0); }";
            expect_decline(desc, kDomain, "float-family");
        }
        {
            auto desc = cases[0].desc;
            desc.parameters.push_back(Slot{"scale", Type{Element::Uint, 1}});
            expect_decline(desc, kDomain, "float-family");
        }

        // ES 3.0-only body spellings have no ESSL 1.00 equivalent.
        expect_decline(
            float_kernel("uint_body", "acc = hc_read_src(id); uint q = uint(acc); acc = float(q);"),
            kDomain,
            "unsigned");
        expect_decline(
            float_kernel("suffix_body", "acc = hc_read_src(id) + 1u;"), kDomain, "unsigned suffix");
        expect_decline(float_kernel("bitcast_body",
                           "acc = uintBitsToFloat(floatBitsToUint(hc_read_src(id)));"),
            kDomain,
            "bit-cast");
        expect_decline(
            float_kernel("switch_body",
                "acc = hc_read_src(id); switch (int(acc)) { case 0: acc = 1.0; break; }"),
            kDomain,
            "ESSL 1.00 statement");

        // RGBA8 fixed-point codec round-trips exact grid values and declines the rest.
        {
            const FieldDesc field{Type{Element::Float, 1}, kDomain};
            const auto layout = *field_layout(field);
            const auto logical = bytes_of(grid(18, 1));
            const auto texels = gles2_pack_input(field, layout, logical);
            check(texels.has_value(), "grid values pack");
            const auto unpacked = gles2_unpack_output(field, layout, *texels);
            check(unpacked.has_value(), "packed grid values unpack");
            check(*unpacked == logical, "codec round-trips the grid bytes exactly");
        }
        {
            const FieldDesc field{Type{Element::Float, 1}, kDomain};
            const auto layout = *field_layout(field);
            std::vector<float> off_grid = grid(18, 1);
            off_grid[0] = 0.5F / 3.0F;  // not on the 2^-16 grid
            const auto texels = gles2_pack_input(field, layout, bytes_of(off_grid));
            check(!texels.has_value(), "an off-grid value is declined by the packer");
        }
        {
            const FieldDesc field{Type{Element::Float, 1}, kDomain};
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
        std::vector<std::vector<float>> inputs;  // per desc.inputs, Device-convention floats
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
            copy4.inputs = {grid(kElements, 4)};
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
            copy1.inputs = {grid(kElements, 1)};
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
            multi.inputs = {grid(kElements, 1)};
            cases.push_back(std::move(multi));
        }
        return cases;
    }

    [[nodiscard]] std::size_t output_floats(const ParityCase &test) {
        std::size_t total = 0;
        for (const auto &output : test.desc.outputs) total += kElements * output.type.lanes;
        return total;
    }

    // Runs one parity case through the production ES 3.x compute device and returns
    // the readback output floats (every output, concatenated in order). Throws on any
    // compute failure.
    [[nodiscard]] std::vector<float> production_compute(Device &device, const ParityCase &test) {
        std::vector<Field> inputs;
        inputs.reserve(test.desc.inputs.size());
        for (std::size_t i = 0; i < test.desc.inputs.size(); ++i) {
            const FieldDesc field{test.desc.inputs[i].type, kDomain};
            auto input = device.allocate(field);
            check(input.has_value(),
                test.name + " allocates input " + std::to_string(i) + ": " +
                    (input.has_value() ? std::string{} : input.error()));
            const auto uploaded = device.upload(*input, bytes_of(test.inputs[i]));
            check(uploaded.has_value(),
                test.name + " uploads input " + std::to_string(i) + ": " +
                    (uploaded.has_value() ? std::string{} : uploaded.error()));
            inputs.push_back(std::move(*input));
        }
        std::vector<Field> outputs;
        outputs.reserve(test.desc.outputs.size());
        for (std::size_t p = 0; p < test.desc.outputs.size(); ++p) {
            const FieldDesc field{test.desc.outputs[p].type, kDomain};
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
        std::vector<float> values;
        for (std::size_t p = 0; p < outputs.size(); ++p) {
            const auto lanes = test.desc.outputs[p].type.lanes;
            std::vector<std::byte> raw(kElements * lanes * 4);
            const auto read = device.readback(outputs[p], std::as_writable_bytes(std::span(raw)));
            check(read.has_value(),
                test.name + " reads back output " + std::to_string(p) + ": " +
                    (read.has_value() ? std::string{} : read.error()));
            const auto floats = floats_of(std::span<const std::byte>(raw));
            values.insert(values.end(), floats.begin(), floats.end());
        }
        return values;
    }

    // --ref: an ES 3.1 context runs the production compute path and writes the reference.
    int es31_reference(const std::string &path) {
        EglContext context{3};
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
        GlResolver resolver{resolve_proc, is_current, &owner};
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
        for (const auto &test : parity_cases()) {
            const auto values = production_compute(device, test);
            check(values.size() == output_floats(test),
                test.name + " readback length differs from the case");
            const auto bytes = bytes_of(values);
            out.write(reinterpret_cast<const char *>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
            total += values.size();
            std::printf(
                "gles2-compute-es31-ref: %s wrote %zu floats\n", test.name.c_str(), values.size());
        }
        out.close();
        std::printf(
            "gles2-compute-es31-ref: wrote %zu reference floats to %s\n", total, path.c_str());
        return 0;
    }

    // Runs every CPU case through the GLES 2.0 executor (current context) and compares
    // against the CPU expectation.
    void run_cpu_cases() {
        for (const auto &test : build_cases()) {
            auto plan = gles2_compute_plan(test.desc, kDomain);
            check(plan.has_value(),
                test.name + " plans: " + (plan.has_value() ? std::string{} : plan.error()));
            std::vector<Gles2ComputeBinding> bindings;
            for (std::size_t i = 0; i < test.desc.inputs.size(); ++i) {
                const FieldDesc field{test.desc.inputs[i].type, kDomain};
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
        auto plan = gles2_compute_plan(test.desc, kDomain);
        check(plan.has_value(),
            test.name + " plans: " + (plan.has_value() ? std::string{} : plan.error()));
        std::vector<Gles2ComputeBinding> bindings;
        for (std::size_t i = 0; i < test.desc.inputs.size(); ++i) {
            const FieldDesc field{test.desc.inputs[i].type, kDomain};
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
        auto initialized = executor.initialize(*plan, bindings);
        check(initialized.has_value(),
            test.name +
                " initializes: " + (initialized.has_value() ? std::string{} : initialized.error()));
        auto results = executor.run(std::span<const ParameterValue>{});
        check(results.has_value(),
            test.name + " runs: " + (results.has_value() ? std::string{} : results.error()));
        check(results->size() == test.desc.outputs.size(),
            test.name + " returns one result per output");
        std::vector<std::byte> bytes;
        for (const auto &output : *results) bytes.insert(bytes.end(), output.begin(), output.end());
        return bytes;
    }

    // --parity: an ES 2.0 context runs the lowering and compares against the ES 3.1
    // reference. Returns 77 only when the context is not GLES 2.x.
    int es2_parity(const std::string &ref_path) {
        declines_and_codec();

        EglContext context{2};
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
        for (const auto &test : parity_cases()) {
            const auto actual = gles2_parity_output(test);
            const std::size_t want = output_floats(test) * 4;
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
            std::printf("gles2-compute-tests: %s matches the ES 3.1 reference (%zu floats)\n",
                test.name.c_str(),
                want / 4);
        }
        check(offset == reference.size(), "reference has trailing bytes beyond the parity cases");
        std::printf("gles2-compute-tests: GLES 2.0 parity confirmed against ES 3.1\n");
        return 0;
    }
}  // namespace

int main(int argc, char **argv) {
    std::string mode;
    std::string ref_path;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if ((arg == "--ref" || arg == "--parity") && i + 1 < argc) {
            mode = (arg == "--ref") ? "ref" : "parity";
            ref_path = argv[++i];
        } else {
            std::cerr << "usage: gles2-compute-tests --ref <path> | --parity <path>\n";
            return 2;
        }
    }
    if (mode.empty()) {
        std::cerr << "usage: gles2-compute-tests --ref <path> | --parity <path>\n";
        return 2;
    }
    try {
        if (mode == "ref") return es31_reference(ref_path);
        return es2_parity(ref_path);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}