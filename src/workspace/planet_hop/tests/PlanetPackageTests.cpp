#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl32.h>
#include <png.h>

#include "GlHarness.hpp"
#include "PlanetTestRenderer.hpp"
#include "shader/GlesRuntime.hpp"
#include "workspace/planet_hop/PlanetScene.hpp"

namespace {
    namespace shader = hyprimate::shader;
    namespace planet = hyprimate::workspace::planet_hop;
    using hyprimate::workspace::JourneyEndpoint;
    using hyprimate::workspace::PlanetCaptureTextures;
    using hyprimate::workspace::PlanetFrameTextures;
    using hyprimate::workspace::PlanetLayerTextures;
    using hyprimate::workspace::PlanetRenderSettings;
    using shader::WorkspaceView;
    using Pixels = std::vector<unsigned char>;

    constexpr int WIDTH = 160, HEIGHT = 100;
    constexpr float DURATION = .8F;
    constexpr std::array<float, 9> PHASES{0.F, .025F, .1F, .25F, .5F, .75F, .9F, .975F, 1.F};
    constexpr std::array<WorkspaceView, 4> PLANES{WorkspaceView::Wallpaper,
        WorkspaceView::BeforeWindows, WorkspaceView::AfterWindows, WorkspaceView::AfterShell};

    shader::GlProc resolver(const char *name) {
        return reinterpret_cast<shader::GlProc>(eglGetProcAddress(name));
    }

    void over(Pixels &image, std::size_t offset, std::array<unsigned char, 3> color, unsigned alpha) {
        for (std::size_t c = 0; c < 3; ++c) {
            image[offset + c] = static_cast<unsigned char>(
                (image[offset + c] * (255 - alpha) + color[c] * alpha + 127) / 255);
        }
        image[offset + 3] = static_cast<unsigned char>(alpha +
            (image[offset + 3] * (255 - alpha) + 127) / 255);
    }

    using Capture = std::array<Pixels, 4>;
    Capture make_capture(bool destination, bool previous, bool shell_free) {
        Capture result;
        for (auto &plane : result) plane.resize(static_cast<std::size_t>(WIDTH) * HEIGHT * 4);
        for (int y = 0; y < HEIGHT; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                const auto i = static_cast<std::size_t>(y * WIDTH + x) * 4;
                // Different wallpapers and retained generations, with gradients that expose flips.
                result[0][i] = static_cast<unsigned char>((destination ? 35 : 105) + x / 4 + (previous ? 24 : 0));
                result[0][i + 1] = static_cast<unsigned char>(35 + y / 2 + (previous ? 28 : 0));
                result[0][i + 2] = static_cast<unsigned char>((destination ? 135 : 35) + y / 4 - (previous ? 15 : 0));
                result[0][i + 3] = 255;
                for (int plane = 1; plane < 4; ++plane) {
                    std::copy_n(result[plane - 1].data() + i, 3, result[plane].data() + i);
                    result[plane][i + 3] = 0; // coverage of this boundary only
                    if (!shell_free && plane == 1 && y > (destination ? 13 : 8) && y < (destination ? 45 : 38) &&
                        x > (destination ? 35 : 8) && x < (destination ? 148 : 112))
                        over(result[plane], i, destination ? std::array<unsigned char, 3>{35, 220, 160}
                                                         : std::array<unsigned char, 3>{220, 145, 30}, previous ? 150 : 105);
                    if (plane == 2) {
                        const int shift = destination ? 22 : 0;
                        if (x > 23 + shift && x < 100 + shift && y > 25 && y < 77)
                            over(result[plane], i, previous ? std::array<unsigned char, 3>{190, 55, 100}
                                                           : std::array<unsigned char, 3>{35, 75, 205}, 255);
                        if (x > 61 - shift && x < 135 - shift && y > 50 && y < 91)
                            over(result[plane], i, {215, 205, 55}, 145);
                    }
                    if (!shell_free && plane == 3 && x > (destination ? 4 : 12) && x < (destination ? 105 : 147) &&
                        y > (destination ? 70 : 4) && y < (destination ? 94 : 17))
                        over(result[plane], i, previous ? std::array<unsigned char, 3>{235, 60, 180}
                                                       : std::array<unsigned char, 3>{65, 230, 225}, destination ? 95 : 165);
                }
            }
        }
        return result;
    }

    GLuint texture(const Pixels *pixels = nullptr) {
        GLuint id = 0;
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE,
            pixels ? pixels->data() : nullptr);
        return id;
    }

    class Fixture {
      public:
        explicit Fixture(bool shell_free = false) {
            for (int previous = 0; previous < 2; ++previous) {
                for (int destination = 0; destination < 2; ++destination) {
                    captures[previous][destination] = make_capture(destination != 0, previous != 0, shell_free);
                    for (std::size_t plane = 0; plane < PLANES.size(); ++plane) {
                        const auto index = shader::workspace_view_index(destination != 0, PLANES[plane], previous != 0);
                        views[index] = texture(&captures[previous][destination][plane]);
                    }
                }
            }
            output = texture();
            glGenFramebuffers(1, &framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, output, 0);
        }
        Fixture(const Fixture &) = delete;
        Fixture &operator=(const Fixture &) = delete;
        ~Fixture() {
            glDeleteFramebuffers(1, &framebuffer);
            glDeleteTextures(1, &output);
            glDeleteTextures(static_cast<GLsizei>(views.size()), views.data());
        }
        bool valid() const {
            return output != 0 && framebuffer != 0 && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
                glGetError() == GL_NO_ERROR;
        }
        GLuint view(bool destination, WorkspaceView plane, bool previous = false) const {
            return views[shader::workspace_view_index(destination, plane, previous)];
        }
        PlanetCaptureTextures native_capture(bool destination, float mix) const {
            const auto layer = [&](WorkspaceView image, WorkspaceView backdrop) -> PlanetLayerTextures {
                return {.image = view(destination, image), .backdrop = view(destination, backdrop),
                    .previous_image = view(destination, image, true),
                    .previous_backdrop = view(destination, backdrop, true), .live_mix = mix};
            };
            return {.composite = view(destination, WorkspaceView::AfterShell),
                .wallpaper = view(destination, WorkspaceView::Wallpaper),
                .bottom = layer(WorkspaceView::BeforeWindows, WorkspaceView::Wallpaper),
                .windows = layer(WorkspaceView::AfterWindows, WorkspaceView::BeforeWindows),
                .top = layer(WorkspaceView::AfterShell, WorkspaceView::AfterWindows),
                .floating = {},
                .previous_wallpaper = view(destination, WorkspaceView::Wallpaper, true), .live_mix = mix};
        }
        PlanetFrameTextures native(float source_mix, float destination_mix, bool reversed) const {
            return {.source = native_capture(reversed, source_mix),
                .destination = native_capture(!reversed, destination_mix),
                .output = output, .width = WIDTH, .height = HEIGHT, .top_first = true,
                .source_identity = reversed ? 2 : 1, .destination_identity = reversed ? 1 : 2};
        }
        shader::Source source(float source_mix, float destination_mix, bool reversed) const {
            for (std::size_t previous = 0; previous < 2; ++previous) {
                for (std::size_t destination = 0; destination < 2; ++destination) {
                    for (std::size_t plane = 0; plane < shader::WORKSPACE_VIEW_PLANES; ++plane) {
                        const auto kind = static_cast<WorkspaceView>(plane);
                        const auto target = shader::workspace_view_index(destination != 0, kind, previous != 0);
                        mapped_views[target] = view(reversed ? destination == 0 : destination != 0, kind, previous != 0);
                    }
                }
            }
            return {.width = WIDTH, .height = HEIGHT, .workspace_views = mapped_views,
                .workspace_view_mix = {source_mix, destination_mix}};
        }
        shader::Target target() const {
            return {.framebuffer = framebuffer, .texture = output, .width = WIDTH, .height = HEIGHT};
        }
        void clear() const {
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glViewport(0, 0, WIDTH, HEIGHT);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glClearColor(1, 0, 1, 0);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        Pixels read() const {
            Pixels pixels(static_cast<std::size_t>(WIDTH) * HEIGHT * 4);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        }
        const Pixels &endpoint(bool reversed, bool destination) const {
            return captures[0][(destination != reversed) ? 1 : 0][3];
        }
      private:
        std::array<std::array<Capture, 2>, 2> captures;
        std::array<GLuint, shader::WORKSPACE_VIEW_COUNT> views{};
        mutable std::array<GLuint, shader::WORKSPACE_VIEW_COUNT> mapped_views{};
        GLuint output = 0, framebuffer = 0;
    };

    bool endpoint_matches(const Pixels &actual, const Pixels &expected) {
        for (std::size_t i = 0; i < actual.size(); i += 4) {
            if (actual[i] != expected[i] || actual[i + 1] != expected[i + 1] ||
                actual[i + 2] != expected[i + 2] || actual[i + 3] != 255) return false;
        }
        return true;
    }
    // Native HUD endpoint drawing can round the shell-free plane by one
    // channel value while the package ABI must copy its capture exactly.
    bool hud_endpoint_near(const Pixels &native, const Pixels &candidate) {
        for (std::size_t i = 0; i < native.size(); i += 4) {
            for (std::size_t c = 0; c < 3; ++c)
                if (std::abs(int(native[i + c]) - int(candidate[i + c])) > 1) return false;
            if (native[i + 3] != 255 || candidate[i + 3] != 255) return false;
        }
        return true;
    }
    bool opaque(const Pixels &image) {
        for (std::size_t offset = 3; offset < image.size(); offset += 4) {
            if (image[offset] != 255) return false;
        }
        return true;
    }

    std::size_t changed(const Pixels &a, const Pixels &b) {
        std::size_t count = 0;
        for (std::size_t i = 0; i < a.size(); i += 4)
            count += std::max({std::abs(int(a[i]) - int(b[i])), std::abs(int(a[i + 1]) - int(b[i + 1])),
                std::abs(int(a[i + 2]) - int(b[i + 2]))}) > 2;
        return count;
    }

    bool compare(const Pixels &native, const Pixels &candidate, bool endpoint) {
        std::uint64_t total = 0;
        std::size_t outliers = 0, alpha_errors = 0;
        int maximum = 0;
        for (std::size_t i = 0; i < native.size(); i += 4) {
            int worst = 0;
            for (std::size_t c = 0; c < 3; ++c) {
                const int delta = std::abs(int(native[i + c]) - int(candidate[i + c]));
                total += static_cast<unsigned>(delta);
                worst = std::max(worst, delta);
            }
            maximum = std::max(maximum, worst);
            outliers += worst > 24;
            alpha_errors += native[i + 3] != 255 || candidate[i + 3] != 255;
        }
        const double mean = static_cast<double>(total) / (3 * (native.size() / 4));
        // Same mesh and depth: allow small floating-point differences and at most
        // 0.2% high-contrast pixels from raster edge ownership, not broad drift.
        const bool ok = alpha_errors == 0 && (endpoint ? total == 0 :
            mean <= .5 && outliers * 500 <= native.size() / 4);
        if (!ok) std::fprintf(stderr, "Planet mismatch mean=%.5f max=%d outliers=%zu/%zu alpha=%zu\n",
            mean, maximum, outliers, native.size() / 4, alpha_errors);
        return ok;
    }

    bool dump(const char *label, int direction, float phase, const Pixels &pixels) {
        const char *directory = std::getenv("HYPRIMATE_PLANET_FRAME_DIR");
        if (!directory || !*directory) return true;
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        if (error) return false;
        const auto path = std::filesystem::path(directory) /
            (std::string("package-") + label + "-" + std::to_string(direction) + "-" + std::to_string(phase) + ".png");
        png_image image{};
        image.version = PNG_IMAGE_VERSION;
        image.width = WIDTH;
        image.height = HEIGHT;
        image.format = PNG_FORMAT_RGBA;
        return png_image_write_to_file(&image, path.c_str(), 0, pixels.data(), 0, nullptr) != 0;
    }

    bool run(const shader::Package &package, bool overlay_world, bool window_fade, Pixels &witness, bool hud = false) {
        if (package.parameters.size() != 2 || package.workspace_capture.profile != shader::WorkspaceCaptureProfile::SceneStack ||
            package.workspace_capture.timing != shader::WorkspaceCaptureTiming::Configured ||
            package.workspace_capture.live_layers != hud ||
            std::abs(package.workspace_capture.live_boundary - .22) > 1e-9 || !package.supports(shader::Event::Workspace)) {
            std::fprintf(stderr, "Planet manifest does not declare the focused scene_stack contract\n");
            return false;
        }
        const auto overrides = std::string("{\"overlay_world\":") + (overlay_world ? "true" : "false") +
            ",\"window_fade\":" + (window_fade ? "true}" : "false}");
        // Exercise the actual defaults as well as the three explicit variants.
        auto values = overlay_world || window_fade ? shader::parameter_values(package, overrides) :
            shader::parameter_values(package);
        std::string error;
        shader::Program program;
        shader::Instance instance;
        if (!values || !program.initialize(package, *values, error, resolver) ||
            !instance.initialize(program, WIDTH, HEIGHT, error)) {
            std::fprintf(stderr, "Planet package initialization failed: %s\n", values ? error.c_str() : values.error().c_str());
            return false;
        }
        Fixture fixture(hud);
        if (!fixture.valid()) { std::fprintf(stderr, "Planet fixture framebuffer failed\n"); return false; }
        PlanetTestRenderer renderer;
        if (!renderer.initialize_raw() || !renderer.prepare_depth("")) {
            std::fprintf(stderr, "native Planet renderer initialization failed\n");
            return false;
        }
        PlanetRenderSettings settings{};
        settings.overlay_mode = hud ? 1 : (overlay_world ? 0 : 2);
        settings.window_mode = window_fade ? 2 : 0;
        const auto variant = std::string(hud ? "-hud-overlay" : "-overlay") + (overlay_world ? "world" : "fade") +
            "-windows" + (window_fade ? "fade" : "surface");
        std::uint64_t tick = 0;
        const auto render_package = [&](float progress, int direction, float smix, float dmix,
                                        bool reversed, bool live) {
            if (live) instance.advance({.tick = ++tick, .event = shader::Event::Workspace,
                .progress = progress, .elapsed = progress * DURATION, .duration = DURATION,
                .width = WIDTH, .height = HEIGHT, .direction = static_cast<float>(direction)});
            fixture.clear();
            return instance.render(fixture.source(smix, dmix, reversed), fixture.target(), live, error);
        };
        for (int direction : {1, -1}) {
            const bool reversed = direction < 0;
            const JourneyEndpoint from{.identity = reversed ? 2 : 1,
                .numbered = reversed ? 2U : 1U, .logical_order = reversed ? 2U : 1U};
            const JourneyEndpoint to{.identity = reversed ? 1 : 2,
                .numbered = reversed ? 1U : 2U, .logical_order = reversed ? 1U : 2U};
            const auto journey = planet::make_journey(from, to, {}, double(WIDTH) / HEIGHT);
            for (const auto mixes : {std::array{1.F, 1.F}, std::array{.3F, .7F}, std::array{0.F, 0.F}}) {
                for (bool descending : {false, true}) {
                    for (std::size_t phase_index = 0; phase_index < PHASES.size(); ++phase_index) {
                        const float phase = PHASES[descending ? PHASES.size() - 1 - phase_index : phase_index];
                        Pixels native;
                        {
                            auto native_textures = fixture.native(mixes[0], mixes[1], reversed);
                            native_textures.native_hud = hud;
                            fixture.clear();
                            if (!renderer.draw_raw(native_textures, planet::evaluate(journey, phase, double(WIDTH) / HEIGHT), phase, settings)) {
                                std::fprintf(stderr, "native Planet draw rejected direction=%d phase=%g\n", direction, phase);
                                return false;
                            }
                            native = fixture.read();
                        }
                        if (!render_package(phase, direction, mixes[0], mixes[1], reversed, true)) {
                            std::fprintf(stderr, "Planet package render failed: %s\n", error.c_str());
                            return false;
                        }
                        const auto candidate = fixture.read();
                        const bool endpoint = phase == 0 || phase == 1;
                        if (!dump(("native" + variant).c_str(), direction, phase, native) ||
                            !dump(("candidate" + variant).c_str(), direction, phase, candidate)) {
                            std::fprintf(stderr, "writing Planet PNG evidence failed\n");
                            return false;
                        }
                        if (!opaque(candidate) ||
                            !(hud && endpoint ? hud_endpoint_near(native, candidate) : compare(native, candidate, endpoint)) ||
                            (endpoint && !endpoint_matches(candidate, fixture.endpoint(reversed, phase == 1)))) {
                            std::fprintf(stderr, "direction=%d phase=%g mixes=%g,%g; output was incomplete or mismatched\n",
                                direction, phase, mixes[0], mixes[1]);
                            return false;
                        }
                        if (endpoint && !hud && !endpoint_matches(native, fixture.endpoint(reversed, phase == 1))) return false;
                        if (direction == 1 && mixes[0] == 1.F && !descending && phase == .5F)
                            witness = candidate;
                        if ((phase == .25F || phase == .5F || phase == .75F) &&
                            changed(fixture.endpoint(reversed, false), candidate) < 32) {
                            std::fprintf(stderr, "Planet transition is unexpectedly flat at phase=%g\n", phase);
                            return false;
                        }
                        if (phase == .5F) {
                            instance.advance({.tick = ++tick, .event = shader::Event::Workspace,
                                .progress = .85F, .elapsed = .85F * DURATION, .duration = DURATION,
                                .width = WIDTH, .height = HEIGHT, .direction = static_cast<float>(direction)});
                            if (!render_package(phase, direction, mixes[0], mixes[1], reversed, false) ||
                                fixture.read() != candidate) {
                                std::fprintf(stderr, "Planet replay did not preserve committed frame: %s\n", error.c_str());
                                return false;
                            }
                        }
                    }
                }
            }
            if (!render_package(.25F, direction, 1.F, 1.F, reversed, true)) return false;
            const auto current = fixture.read();
            if (!render_package(.25F, direction, 0.F, 0.F, reversed, true)) return false;
            if (changed(current, fixture.read()) < 32) {
                std::fprintf(stderr, "Planet current/previous history is not visible\n");
                return false;
            }
        }
        // draw_raw leaves its native program bound. Unbind before its
        // renderer destroys the program and the next variant captures GL state.
        glUseProgram(0);
        if (glGetError() != GL_NO_ERROR) { std::fprintf(stderr, "Planet comparison left a GL error\n"); return false; }
        return true;
    }
}

int main(int argc, char **argv) {
    if (argc < 2 || argc > 3 || (argc == 3 && std::string_view(argv[2]) != "--require-es30")) {
        std::fprintf(stderr, "usage: planet-package-tests EFFECT.json [--require-es30]\n");
        return 2;
    }
    const gl_harness::CContext context(WIDTH, HEIGHT);
    if (!context.valid()) return 77;
    const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
    std::printf("Planet package: %s | %s\n", version, glGetString(GL_RENDERER));
    if (argc == 3 && (!version || !std::string_view(version).starts_with("OpenGL ES 3.0 "))) {
        std::fprintf(stderr, "Mesa lane requires genuine GLES 3.0\n");
        return 1;
    }
    const auto package = shader::load_package(argv[1]);
    if (!package) { std::fprintf(stderr, "Planet package load failed: %s\n", package.error().c_str()); return 1; }
    std::array<Pixels, 4> witnesses;
    for (int overlay = 0; overlay < 2; ++overlay) {
        for (int windows = 0; windows < 2; ++windows) {
            if (!run(*package, overlay != 0, windows != 0, witnesses[overlay * 2 + windows])) {
                std::fprintf(stderr, "Planet variant overlay_world=%d window_fade=%d failed\n", overlay, windows);
                return 1;
            }
        }
    }
    for (int i = 0; i < 2; ++i) {
        if (changed(witnesses[i], witnesses[2 + i]) < 32 ||
            changed(witnesses[i * 2], witnesses[i * 2 + 1]) < 32) {
            std::fprintf(stderr, "Planet variant selection produced no visible layer change\n");
            return 1;
        }
    }
    const auto hud_package = shader::load_package((std::filesystem::path(argv[1]).parent_path() /
        "effect-live-layers.json").string());
    if (!hud_package) { std::fprintf(stderr, "Planet HUD package load failed: %s\n", hud_package.error().c_str()); return 1; }
    std::array<Pixels, 4> hud_witnesses;
    for (int overlay = 0; overlay < 2; ++overlay) {
        for (int windows = 0; windows < 2; ++windows) {
            if (!run(*hud_package, overlay != 0, windows != 0, hud_witnesses[overlay * 2 + windows], true)) {
                std::fprintf(stderr, "Planet HUD variant overlay_world=%d window_fade=%d failed\n", overlay, windows);
                return 1;
            }
        }
    }
    for (int windows = 0; windows < 2; ++windows) {
        if (hud_witnesses[windows] != hud_witnesses[2 + windows]) {
            std::fprintf(stderr, "Planet HUD unexpectedly draws captured shell layers\n");
            return 1;
        }
    }
    if (changed(hud_witnesses[0], hud_witnesses[1]) < 32) {
        std::fprintf(stderr, "Planet HUD window modes produced no visible difference\n");
        return 1;
    }
    std::puts("focused Planet ordinary and shell-free HUD packages matched native and replay in both directions with capture history");
    return 0;
}
