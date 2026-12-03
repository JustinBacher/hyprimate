#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <string_view>
#include <time.h>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "SwarmAcceptanceFixture.hpp"
#include "SwarmOffscreenDevice.hpp"

namespace {
    namespace s = hyprimate::shader;
    using namespace swarm_acceptance_fixture;

    void require(bool condition, std::string_view message) {
        if (!condition) throw std::runtime_error(std::string(message));
    }

    class Targets {
      public:
        Targets(unsigned width, unsigned height) : m_width(width), m_height(height) {
            glGenTextures(1, &m_source);
            glBindTexture(GL_TEXTURE_2D, m_source);
            configure();
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
            std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
            for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x) {
                const bool transparent = (x < width / 4 && y < height / 5) ||
                    (x > 3 * width / 4 && y > 4 * height / 5);
                const unsigned alpha = transparent ? 0U :
                    ((x + 3 * y) % 7 == 0 ? 255U : 64U + ((17 * x + 29 * y) % 191));
                const std::array channels{31U + ((13 * x + 7 * y) % 224),
                    19U + ((5 * x + 23 * y) % 232), 37U + ((19 * x + 11 * y) % 218)};
                const auto offset = (static_cast<std::size_t>(y) * width + x) * 4;
                for (unsigned c = 0; c < 3; ++c)
                    pixels[offset + c] = static_cast<std::uint8_t>((channels[c] * alpha + 127) / 255);
                pixels[offset + 3] = static_cast<std::uint8_t>(alpha);
            }
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA,
                GL_UNSIGNED_BYTE, pixels.data());

            glGenFramebuffers(1, &m_source_framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, m_source_framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_source, 0);
            require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "raster profile source framebuffer incomplete");
            glGenTextures(1, &m_output);
            glBindTexture(GL_TEXTURE_2D, m_output);
            configure();
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
            glGenFramebuffers(1, &m_framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_output, 0);
            require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "raster profile output framebuffer incomplete");
            require(m_source != m_output, "raster profile source and target alias");
            require(glGetError() == GL_NO_ERROR, "cannot create raster profile targets");
        }
        ~Targets() {
            if (m_framebuffer) glDeleteFramebuffers(1, &m_framebuffer);
            if (m_source_framebuffer) glDeleteFramebuffers(1, &m_source_framebuffer);
            if (m_output) glDeleteTextures(1, &m_output);
            if (m_source) glDeleteTextures(1, &m_source);
        }
        Targets(const Targets &) = delete;
        Targets &operator=(const Targets &) = delete;
        s::Source source() const { return {m_source, m_width, m_height}; }
        s::Target target() const { return {.framebuffer = m_framebuffer, .texture = m_output,
            .width = m_width, .height = m_height, .clear_before_render = true}; }
      private:
        static void configure() {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        unsigned m_width, m_height;
        GLuint m_source = 0, m_output = 0, m_framebuffer = 0, m_source_framebuffer = 0;
    };

    s::GlProc resolve(const char *name) { return reinterpret_cast<s::GlProc>(eglGetProcAddress(name)); }

    void run_dimension(const std::string &path, unsigned width, unsigned height, unsigned count) {
        auto package = s::load_package(path);
        require(bool(package), package ? "" : package.error());
        auto values = s::parameter_values(*package);
        require(bool(values), values ? "" : values.error());
        (void)matched_default_parameters(*package, *values);
        const auto count_index = parameter_index(*package, "count");
        (*values)[count_index].integer = count;
        s::Program program;
        std::string error;
        require(program.initialize_window(std::move(*package), *values, error, resolve),
            "program prepare: " + error);
        Targets targets(width, height);
        {
            s::Instance instance;
            require(instance.initialize(program, width, height, error), "instance initialize: " + error);
            const Box goal{300, 210, double(width), double(height)};
            constexpr Box screen{0, 0, 1920, 1080};
            constexpr std::uint32_t edge_sides = HYPRIMATE_WINDOW_EDGE_SIDES_AVAILABLE |
                HYPRIMATE_WINDOW_EDGE_SIDES_ALONE;
            const auto source = targets.source();
            const auto target = targets.target();
            for (std::uint64_t tick = 1; tick <= 94; ++tick) {
                const double elapsed = static_cast<double>(tick) * FRAME_SECONDS;
                auto wire = observation(tick, elapsed, goal, screen);
                HyprimateWindowStepResultV1 result{};
                require(instance.observe_window(wire, *values, result, error, edge_sides),
                    "observe tick " + std::to_string(tick) + ": " + error);
                if (tick != 48 && tick != 84 && tick != 94) continue;
                wire.phase = HYPRIMATE_WINDOW_PROJECT;
                wire.delta_s = 0;
                s::Frame frame{};
                frame.tick = tick;
                frame.seed = ACQUISITION_SEED;
                frame.event = s::Event::Open;
                frame.elapsed = static_cast<float>(elapsed);
                frame.delta = static_cast<float>(FRAME_SECONDS);
                frame.duration = static_cast<float>(DURATION_SECONDS);
                frame.width = static_cast<float>(width);
                frame.height = static_cast<float>(height);
                frame.scale = 1;
                frame.geometry = {static_cast<float>(goal.x), static_cast<float>(goal.y),
                    static_cast<float>(goal.w), static_cast<float>(goal.h)};
                auto thread_cpu_ns = [] {
                    timespec value{};
                    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &value) != 0)
                        throw std::runtime_error("clock_gettime(CLOCK_THREAD_CPUTIME_ID) failed");
                    return static_cast<std::uint64_t>(value.tv_sec) * 1000000000ULL +
                        static_cast<std::uint64_t>(value.tv_nsec);
                };
                const auto wall_start = std::chrono::steady_clock::now();
                const auto cpu_start = thread_cpu_ns();
                instance.profile_wasm(true);
                const auto wasm_before = instance.wasm_statistics();
                const bool projected = instance.project_window(wire, frame, error);
                const auto wasm_after = instance.wasm_statistics();
                instance.profile_wasm(false);
                const auto cpu_ns = thread_cpu_ns() - cpu_start;
                const auto wall_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - wall_start).count();
                std::fprintf(stderr,
                    "PROJECT_PROFILE timing=INTRUSIVE_DIAGNOSTIC_ONLY width=%u height=%u count=%u tick=%llu "
                    "cpu_ns=%llu wall_ns=%llu entry_calls=%llu host_calls=%llu math_calls=%llu "
                    "transfer_bytes=%llu inclusive_ns=%llu host_ns=%llu\n",
                    width, height, count, static_cast<unsigned long long>(tick),
                    static_cast<unsigned long long>(cpu_ns), static_cast<unsigned long long>(wall_ns),
                    static_cast<unsigned long long>(wasm_after.entry_calls - wasm_before.entry_calls),
                    static_cast<unsigned long long>(wasm_after.host_calls - wasm_before.host_calls),
                    static_cast<unsigned long long>(wasm_after.math_calls - wasm_before.math_calls),
                    static_cast<unsigned long long>(wasm_after.transfer_bytes - wasm_before.transfer_bytes),
                    static_cast<unsigned long long>(wasm_after.inclusive_ns - wasm_before.inclusive_ns),
                    static_cast<unsigned long long>(wasm_after.host_ns - wasm_before.host_ns));
                std::fflush(stderr);
                require(projected, "project tick " + std::to_string(tick) + ": " + error);
                for (unsigned replay = 0; replay < 4; ++replay) {
                    std::fprintf(stderr,
                        "RASTER_PROFILE_CALL index=%u width=%u height=%u count=%u tick=%llu mode=%s\n",
                        replay, width, height, count, static_cast<unsigned long long>(tick),
                        replay ? "replay" : "owner");
                    std::fflush(stderr);
                    require(instance.render_window(source, target,
                        replay ? s::WindowDrawMode::Replay : s::WindowDrawMode::Owner, tick, error),
                        std::string(replay ? "replay" : "owner") + " render tick " +
                            std::to_string(tick) + ": " + error);
                }
                glFinish();
                require(glGetError() == GL_NO_ERROR, "GLES error after profiled sample");
            }
        }
        require(glGetError() == GL_NO_ERROR, "GLES error after instance release");
    }

    void run(const std::string &path, bool require_es30, std::string_view required_renderer,
        std::string_view required_pci) {
        gl_harness::CContext context(1280, 720);
        require(context.valid(), "cannot create GLES context");
        const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        require(renderer != nullptr, "cannot query GL renderer");
        const std::string_view actual_renderer{renderer};
        swarm_offscreen_device::require_renderer(actual_renderer, required_renderer);
        swarm_offscreen_device::require_owned_pci(required_pci);
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        std::printf("GL_VERSION=%s GL_RENDERER=%s\n", version, renderer);
        require(major > 3 || (major == 3 && minor >= 0), "requires GLES 3.0 or newer");
        if (require_es30)
            require(major == 3 && minor == 0 && std::string_view(renderer).find("llvmpipe") !=
                std::string_view::npos, "--require-es30 requires actual GLES 3.0 llvmpipe");
        run_dimension(path, 440, 300, 250);
        run_dimension(path, 1280, 720, 400);
        std::puts("DIAGNOSTIC_ONLY");
    }
}

int main(int argc, char **argv) {
    try {
        bool require_es30 = false;
        std::string_view required_renderer;
        std::string_view required_pci;
        if (argc < 2) {
            std::fprintf(stderr, "usage: %s package.effect.json [--require-es30] [--require-renderer NAME] [--require-pci PCI]\n", argv[0]);
            return 2;
        }
        for (int i = 2; i < argc; ++i) {
            const std::string_view option{argv[i]};
            if (option == "--require-es30" && !require_es30) require_es30 = true;
            else if (option == "--require-renderer" && required_renderer.empty() && i + 1 < argc) {
                required_renderer = argv[++i];
                if (required_renderer.empty()) {
                    std::fprintf(stderr, "--require-renderer requires a nonempty name\n");
                    return 2;
                }
            } else if (option == "--require-pci" && required_pci.empty() && i + 1 < argc) {
                required_pci = argv[++i];
                if (required_pci.empty()) {
                    std::fprintf(stderr, "--require-pci requires a nonempty address\n");
                    return 2;
                }
            } else {
                std::fprintf(stderr, "unknown or repeated option: %s\n", argv[i]);
                return 2;
            }
        }
        if (setenv("HYPRIMATE_RASTER_PASS_PROFILE", "1", 1) != 0)
            throw std::runtime_error("cannot enable Swarm raster pass profiling");
        run(argv[1], require_es30, required_renderer, required_pci);
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "Swarm raster profile: %s\n", error.what());
        return 1;
    }
}
