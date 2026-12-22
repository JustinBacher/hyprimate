// Public Device acceptance on a real GLES 2.0 context. The sidecar is built
// beside this executable; the argument makes that dependency explicit.
#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "compute/Compute.hpp"

namespace {
    using namespace hyprimate::compute;

    void check(bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(std::string{message});
    }

    struct EglContext {
        EGLDisplay display = EGL_NO_DISPLAY;
        EGLSurface surface = EGL_NO_SURFACE;
        EGLContext context = EGL_NO_CONTEXT;
        bool valid = false;

        EglContext() {
            display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
            EGLint major = 0, minor = 0;
            if (display == EGL_NO_DISPLAY || eglInitialize(display, &major, &minor) == EGL_FALSE ||
                eglBindAPI(EGL_OPENGL_ES_API) == EGL_FALSE)
                return;
            constexpr EGLint attributes[] = {EGL_SURFACE_TYPE,
                EGL_PBUFFER_BIT,
                EGL_RENDERABLE_TYPE,
                EGL_OPENGL_ES2_BIT,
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
            if (eglChooseConfig(display, attributes, &config, 1, &count) == EGL_FALSE || count != 1)
                return;
            constexpr EGLint surfaceAttributes[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
            constexpr EGLint contextAttributes[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
            surface = eglCreatePbufferSurface(display, config, surfaceAttributes);
            context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttributes);
            valid = surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT &&
                    eglMakeCurrent(display, surface, surface, context) == EGL_TRUE;
        }
        ~EglContext() {
            if (display == EGL_NO_DISPLAY) return;
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
            if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
            eglTerminate(display);
        }
    };

    struct Owner {
        EGLContext context = EGL_NO_CONTEXT;
        bool live = true;
    };
    // NOLINTNEXTLINE(misc-const-correctness): fixed callback signature
    bool current(void *opaque) noexcept {
        const auto *owner = static_cast<const Owner *>(opaque);
        return owner && owner->live && eglGetCurrentContext() == owner->context;
    }
    GlResolver::Proc resolve(const char *name, void *) noexcept {
        return eglGetProcAddress(name);
    }

    template <typename T>
    std::vector<std::byte> bytes(const std::vector<T> &values) {
        std::vector<std::byte> result(values.size() * sizeof(T));
        std::memcpy(result.data(), values.data(), result.size());
        return result;
    }

    std::vector<std::uint32_t> read(Device &device, const Field &field) {
        const auto layout = field.layout();
        std::vector<std::uint32_t> values(layout.elements * field.descriptor().type.lanes);
        const auto data = std::as_writable_bytes(std::span(values));
        check(static_cast<bool>(device.readback(field, data)), "public Device readback failed");
        return values;
    }

    KernelDesc descriptor(std::string name, std::string body) {
        return {.name = std::move(name),
            .source = std::move(body),
            .inputs = {{"a", {Element::Uint, 2}}, {"b", {Element::Uint, 2}}},
            .outputs = {{"result", {Element::Uint, 2}}},
            .parameters = {}};
    }

    void run() {
        const EglContext egl;
        if (!egl.valid) throw std::runtime_error("no ES2 test context");
        const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        if (!version || !std::string_view{version}.starts_with("OpenGL ES 2."))
            throw std::runtime_error("test context is not ES2");
        Owner owner{egl.context};
        Device device;
        const auto initialized = device.initialize({resolve, current, &owner});
        check(static_cast<bool>(initialized),
            "public Device ES2 initialization failed: " +
                (initialized ? std::string{} : initialized.error()));
        check(device.capabilities().major == 2 && device.capabilities().slibs.available,
            "ES2 packed backend was not advertised");
        check(device.capabilities().formats[2] && device.capabilities().formats[3],
            "ES2 unsigned storage was not advertised");

        constexpr Domain domain{5, 2, 1};
        auto input = device.allocate({{Element::Uint, 2}, domain});
        auto intermediate = device.allocate({{Element::Uint, 2}, domain});
        auto output = device.allocate({{Element::Uint, 2}, domain});
        check(input && intermediate && output, "uvec2 field allocation failed");
        std::vector<std::uint32_t> source(20);
        for (std::size_t i = 0; i < source.size(); ++i)
            source[i] = static_cast<std::uint32_t>(i) * 0x01020304U + 0xF1234567U;
        check(static_cast<bool>(device.upload(*input, bytes(source))), "uvec2 upload failed");

        const auto add = descriptor("device-add",
            "void kernel(ivec3 id, inout uvec2 result) { result = hc_read_a(id) + hc_read_b(id); "
            "}");
        const auto twice = descriptor("device-twice",
            "void kernel(ivec3 id, inout uvec2 result) { result = hc_read_a(id) ^ hc_read_b(id); "
            "}");
        // Verify Device::prepare on GLES 2.0 leaves the caller's GL_CURRENT_PROGRAM unchanged.
        GLuint caller_program = 0;
        {
            const GLuint vs = glCreateShader(GL_VERTEX_SHADER);
            const char *vs_src = "attribute vec4 p; void main() { gl_Position = p; }\n";
            glShaderSource(vs, 1, &vs_src, nullptr);
            glCompileShader(vs);
            const GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
            const char *fs_src =
                "precision mediump float; void main() { gl_FragColor = vec4(1.0); }\n";
            glShaderSource(fs, 1, &fs_src, nullptr);
            glCompileShader(fs);
            caller_program = glCreateProgram();
            glAttachShader(caller_program, vs);
            glAttachShader(caller_program, fs);
            glLinkProgram(caller_program);
            glDeleteShader(vs);
            glDeleteShader(fs);
        }
        glUseProgram(caller_program);
        auto add_kernel = device.prepare(add);
        GLint current_program = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &current_program);
        check(static_cast<GLuint>(current_program) == caller_program,
            "Device::prepare on GLES 2.0 clobbered caller GL_CURRENT_PROGRAM");
        glUseProgram(0);
        glDeleteProgram(caller_program);
        check(glGetError() == GL_NO_ERROR, "Device::prepare program preservation left a GL error");
        auto twice_kernel = device.prepare(twice);
        check(add_kernel && twice_kernel, "public Device uint preparation failed");
        check(add_kernel->backend() == Backend::Slibs, "ES2 did not use the raster backend");
        check(static_cast<bool>(device.prepare(add)), "cached public Device preparation failed");
        check(device.statistics().compiles == 2, "kernel cache recompiled a descriptor");

        GLuint caller_texture = 0;
        glGenTextures(1, &caller_texture);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, caller_texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glColorMask(GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);
        glClearColor(0.25F, 0.5F, 0.75F, 1.0F);
        const std::array<GLint, 4> viewport{0, 0, 16, 16};
        glViewport(0, 0, 16, 16);
        const std::array<std::reference_wrapper<const Kernel>, 2> kernels{
            std::cref(*add_kernel), std::cref(*twice_kernel)};
        {
            auto batch = device.begin(kernels);
            check(static_cast<bool>(batch), "public Device batch creation failed");
            const std::array<const Field *, 2> inputs{&*input, &*input};
            std::array<Field *, 1> first_output{&*intermediate};
            check(static_cast<bool>(batch->dispatch(*add_kernel, inputs, first_output, {})),
                "repeated-input uvec2 dispatch failed");
            const std::array<const Field *, 2> secondInputs{&*intermediate, &*input};
            std::array<Field *, 1> second_output{&*output};
            check(
                static_cast<bool>(batch->dispatch(*twice_kernel, secondInputs, second_output, {})),
                "chained uvec2 dispatch failed");
        }
        const auto actual = read(device, *output);
        for (std::size_t i = 0; i < source.size(); ++i)
            check(actual[i] == ((source[i] + source[i]) ^ source[i]),
                "uvec2 GPU-resident result differs from uint32 semantics");

        std::array<GLboolean, 4> mask{};
        std::array<GLfloat, 4> clear{};
        std::array<GLint, 4> actual_viewport{};
        glGetBooleanv(GL_COLOR_WRITEMASK, mask.data());
        glGetFloatv(GL_COLOR_CLEAR_VALUE, clear.data());
        glGetIntegerv(GL_VIEWPORT, actual_viewport.data());
        check(
            mask[0] == GL_FALSE && mask[1] == GL_TRUE && mask[2] == GL_FALSE && mask[3] == GL_TRUE,
            "public Device changed the caller color mask");
        check(clear[0] == 0.25F && clear[1] == 0.5F && clear[2] == 0.75F && clear[3] == 1.0F,
            "public Device changed the caller clear color");
        check(actual_viewport == viewport, "public Device changed the caller viewport");
        check(glGetError() == GL_NO_ERROR, "public Device left a GL error");

        const auto unsupported = device.prepare({.name = "float-not-packed",
            .source = "void kernel(ivec3 id, inout float result) { result = 1.0; }",
            .inputs = {},
            .outputs = {{"result", {Element::Float, 1}}},
            .parameters = {}});
        check(!unsupported, "ES2 accepted a non-packed float field");

        KernelDesc many{.name = "too-many-outputs",
            .source = {},
            .inputs = {},
            .outputs = {},
            .parameters = {}};
        std::string signature = "void kernel(ivec3 id";
        std::string body;
        for (unsigned i = 0; i < 9; ++i) {
            const auto name = "o" + std::to_string(i);
            many.outputs.push_back({name, {Element::Uint, 1}});
            signature += ", inout uint " + name;
            body += name + " = 1u; ";
        }
        many.source = signature + ") { " + body + "}";
        const auto bounded = device.prepare(many);
        check(!bounded && bounded.error().find("output count exceeds") != std::string::npos,
            "ES2 accepted more outputs than its finite binding scope: " +
                (bounded ? std::string{"accepted"} : bounded.error()));
        {
            const auto sampled = device.sample(*input);
            check(static_cast<bool>(sampled),
                "packed uint sample failed: " + (sampled ? std::string{} : sampled.error()));
            check(sampled && sampled->texture != 0 && sampled->width == 5 && sampled->height == 2 &&
                      sampled->physical_width == 10 && sampled->lanes == 2 &&
                      sampled->desc == FieldDesc{Type{Element::Uint, 2}, Domain{5, 2, 1}},
                "packed uint sampler record does not match the Device convention");
        }

        auto copied = device.allocate({{Element::Uint, 2}, domain});
        check(copied && device.copy(*output, *copied), "packed uint copy failed");
        check(read(device, *copied) == actual, "packed uint copy changed values");

        // Lane-layout probe: upload/readback must bridge the Device-convention
        // interleaved logical bytes and the planar per-lane texel grid, and the
        // kernel must see the planar order a raster sampler would address.
        {
            auto probe_field = device.allocate({{Element::Uint, 2}, domain});
            check(static_cast<bool>(probe_field), "lane probe field allocation failed");
            std::vector<std::uint32_t> probe_source(20);
            for (std::size_t i = 0; i < probe_source.size(); ++i)
                probe_source[i] = static_cast<std::uint32_t>(i) * 0x11111111U + 0x22222222U;
            check(static_cast<bool>(device.upload(*probe_field, bytes(probe_source))),
                "lane probe upload failed");
            const auto probeRound = read(device, *probe_field);
            for (std::size_t i = 0; i < probe_source.size(); ++i)
                check(probeRound[i] == probe_source[i],
                    "lane probe round-trip changed a per-lane value");

            const KernelDesc swap{.name = "device-lane-swap",
                .source =
                    "void kernel(ivec3 id, inout uvec2 result) { "
                    "result = uvec2(hc_read_a(id).y, hc_read_a(id).x); }",
                .inputs = {{"a", {Element::Uint, 2}}},
                .outputs = {{"result", {Element::Uint, 2}}},
                .parameters = {}};
            auto swap_kernel = device.prepare(swap);
            check(static_cast<bool>(swap_kernel), "lane probe kernel preparation failed");
            auto swap_output = device.allocate({{Element::Uint, 2}, domain});
            check(static_cast<bool>(swap_output), "lane probe output allocation failed");
            {
                const std::array<std::reference_wrapper<const Kernel>, 1> swapKernels{
                    std::cref(*swap_kernel)};
                auto batch = device.begin(swapKernels);
                check(static_cast<bool>(batch), "lane probe batch creation failed");
                const std::array<const Field *, 1> swapInputs{&*probe_field};
                std::array<Field *, 1> swap_out{&*swap_output};
                check(static_cast<bool>(batch->dispatch(*swap_kernel, swapInputs, swap_out, {})),
                    "lane probe dispatch failed");
            }
            const auto swapped = read(device, *swap_output);
            for (std::size_t i = 0; i < probe_source.size(); ++i)
                check(swapped[i] == probe_source[i ^ 1U],
                    "lane probe swap did not permute lane 0 and lane 1");
        }

        // Programs may outlive Device. release() destroys GL objects while the
        // context is live; the retained kernel remains a harmless value.
        const Kernel retained = std::move(*add_kernel);
        check(static_cast<bool>(device.release()), "public Device release failed");
        check(retained.backend() == Backend::Slibs, "retained kernel lost its backend metadata");
        glDeleteTextures(1, &caller_texture);
    }
}  // namespace

int main(int argc, char *const *argv) {
    if (argc != 2 || !std::filesystem::is_regular_file(argv[1])) {
        std::cerr << "usage: gles2-compute-device-tests <gles2-sidecar-library>\n";
        return EXIT_FAILURE;
    }
    try {
        run();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
