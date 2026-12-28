// Behavioral GPU tests for the standalone Page Turn package.
//
// Renders the real page.vert/page.frag through the GLES shader runtime on an offscreen target
// and checks the pixels: exact endpoints, all four turn directions (0 right-to-left, 1
// left-to-right, 2 top-to-bottom, 3 bottom-to-top) under both travel signs, both variants,
// which workspace each third of the frame shows early and late in the turn, mid-turn coverage,
// parameter influence, the default direction, and manifest validation of explicit overrides.
//
// Build and run with effects/page/tests/run_page_package_tests.sh <cmake-build-dir>. The script
// reuses the flags and link line of the rotation-package-tests target in that build directory.
// The GL implementation is whatever EGL provides on the surfaceless platform.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl32.h>

#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"

#ifndef HYPRIMATE_PAGE_PACKAGE
#error HYPRIMATE_PAGE_PACKAGE must name the page effect.json
#endif

namespace {
    using namespace hyprimate;
    using Pixel = std::array<std::uint8_t, 4>;
    using Pixels = std::vector<Pixel>;
    using shader::WorkspaceView;

    constexpr int WIDTH = 96;
    constexpr int HEIGHT = 64;
    constexpr std::size_t PIXEL_COUNT = static_cast<std::size_t>(WIDTH) * HEIGHT;
    constexpr Pixel CANARY{255, 0, 255, 255};
    // A mid-turn frame must visibly differ from both endpoints across at least this many pixels.
    constexpr std::size_t MIN_CHANGED_PIXELS = PIXEL_COUNT / 10;
    // A parameter, travel or direction change must alter at least this many pixels.
    constexpr std::size_t MIN_EFFECT_PIXELS = PIXEL_COUNT / 100;
    // Pixels within this per-channel distance count as unchanged.
    constexpr int SAME_TOLERANCE = 2;
    // Per-channel slack for the flat flip leaf, whose sampled position drifts by under a texel.
    constexpr int LEAF_TOLERANCE = 6;

    int g_failures = 0;

    void expect(bool passed, const std::string &what) {
        if (passed) return;
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }

    shader::GlProc resolve(const char *name) {
        return reinterpret_cast<shader::GlProc>(eglGetProcAddress(name));
    }

    // Opaque, spatially varying source so that sampling, orientation or direction errors change
    // pixels. Row 0 is the first uploaded row.
    Pixels make_source() {
        Pixels pixels(PIXEL_COUNT);
        for (int y = 0; y < HEIGHT; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                const auto r = static_cast<std::uint8_t>(x * 255 / (WIDTH - 1));
                const auto g = static_cast<std::uint8_t>(y * 255 / (HEIGHT - 1));
                const std::uint8_t b = (((x / 8) + (y / 8)) & 1) != 0 ? 220 : 30;
                pixels[static_cast<std::size_t>(y) * WIDTH + x] = {r, g, b, 255};
            }
        }
        return pixels;
    }

    Pixels make_destination() {
        Pixels pixels(PIXEL_COUNT);
        for (int y = 0; y < HEIGHT; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                const auto r = static_cast<std::uint8_t>(40 + y * 180 / (HEIGHT - 1));
                const auto g = static_cast<std::uint8_t>(200 - x * 100 / (WIDTH - 1));
                pixels[static_cast<std::size_t>(y) * WIDTH + x] = {r, g, 90, 255};
            }
        }
        return pixels;
    }

    GLuint make_texture(const Pixels &pixels) {
        GLuint name = 0;
        glGenTextures(1, &name);
        glBindTexture(GL_TEXTURE_2D, name);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return name;
    }

    // Offscreen RGBA8 color target, cleared to the canary before each render and read back after.
    struct Target {
        GLuint texture = 0;
        GLuint framebuffer = 0;

        Target() {
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, WIDTH, HEIGHT);
            glGenFramebuffers(1, &framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            expect(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "offscreen target framebuffer is complete");
        }
        Target(const Target &) = delete;
        Target &operator=(const Target &) = delete;
        ~Target() {
            glDeleteFramebuffers(1, &framebuffer);
            glDeleteTextures(1, &texture);
        }
        void clear() const {
            const std::array<GLfloat, 4> color{
                CANARY[0] / 255.F, CANARY[1] / 255.F, CANARY[2] / 255.F, CANARY[3] / 255.F};
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
            glClearBufferfv(GL_COLOR, 0, color.data());
        }
        Pixels read() const {
            Pixels pixels(PIXEL_COUNT);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        }
    };

    struct Scene {
        GLuint source = 0;
        GLuint destination = 0;
    };

    std::string overrides_json(int variant,
        double curl = 0.55,
        double shadow = 0.65,
        double tilt = 0.25,
        int direction = 0) {
        return "{\"variant\":" + std::to_string(variant) + ",\"curl\":" + std::to_string(curl) +
               ",\"shadow\":" + std::to_string(shadow) + ",\"tilt\":" + std::to_string(tilt) +
               ",\"direction\":" + std::to_string(direction) + "}";
    }

    // Prepares and renders one frame of the turn, mirroring production's prepare, advance, render
    // order. `travel` is the standard shader ABI sign: +1 forward, -1 reversed. Returns false,
    // after logging why, on any failure.
    bool render_turn(const shader::Package &package,
        const std::string &overrides,
        double progress,
        float travel,
        const Scene &scene,
        Pixels &out) {
        std::string error;
        const auto values = shader::parameter_values(package, overrides);
        if (!values) {
            std::fprintf(
                stderr, "parameter overrides %s: %s\n", overrides.c_str(), values.error().c_str());
            return false;
        }
        shader::Program program;
        if (!program.initialize(package, *values, error, resolve)) {
            std::fprintf(stderr, "page program prepare: %s\n", error.c_str());
            return false;
        }
        shader::Instance instance;
        if (!instance.initialize(program, WIDTH, HEIGHT, error)) {
            std::fprintf(stderr, "page instance prepare: %s\n", error.c_str());
            return false;
        }

        const Target target;
        target.clear();
        instance.advance({.tick = 1,
            .event = shader::Event::Workspace,
            .progress = static_cast<float>(progress),
            .width = static_cast<float>(WIDTH),
            .height = static_cast<float>(HEIGHT),
            .direction = travel});

        // The composite profile binds exactly the source and destination composite views.
        std::array<GLuint, shader::WORKSPACE_VIEW_COUNT> views{};
        views[shader::workspace_view_index(false, WorkspaceView::Composite)] = scene.source;
        views[shader::workspace_view_index(true, WorkspaceView::Composite)] = scene.destination;
        const shader::Source source{.width = WIDTH, .height = HEIGHT, .workspace_views = views};
        const shader::Target destination{.framebuffer = target.framebuffer,
            .texture = target.texture,
            .width = WIDTH,
            .height = HEIGHT};
        if (!instance.render(source, destination, true, error)) {
            std::fprintf(stderr, "page draw: %s\n", error.c_str());
            return false;
        }
        out = target.read();
        return glGetError() == GL_NO_ERROR;
    }

    // Largest per-channel difference over the color channels.
    int max_difference(const Pixels &a, const Pixels &b) {
        int largest = 0;
        for (std::size_t i = 0; i < PIXEL_COUNT; ++i) {
            for (std::size_t c = 0; c < 3; ++c) {
                largest = std::max(
                    largest, std::abs(static_cast<int>(a[i][c]) - static_cast<int>(b[i][c])));
            }
        }
        return largest;
    }

    bool pixel_differs(const Pixel &a, const Pixel &b, int tolerance = SAME_TOLERANCE) {
        for (std::size_t c = 0; c < 3; ++c) {
            if (std::abs(static_cast<int>(a[c]) - static_cast<int>(b[c])) > tolerance) {
                return true;
            }
        }
        return false;
    }

    std::size_t changed_pixels(const Pixels &a, const Pixels &b) {
        std::size_t changed = 0;
        for (std::size_t i = 0; i < PIXEL_COUNT; ++i) {
            if (pixel_differs(a[i], b[i])) ++changed;
        }
        return changed;
    }

    bool has_canary(const Pixels &pixels) {
        return std::find(pixels.begin(), pixels.end(), CANARY) != pixels.end();
    }

    const char *variant_name(int variant) {
        return variant == 0 ? "curl" : "flip";
    }

    const char *direction_name(int direction) {
        switch (direction) {
            case 1:
                return "left-to-right";
            case 2:
                return "top-to-bottom";
            case 3:
                return "bottom-to-top";
            default:
                return "right-to-left";
        }
    }

    // Coordinate along the turn axis of a screen UV, mirroring to_turn() in page.frag. UV follows
    // the uploaded texture convention: row 0 is v = 0, which is the top edge.
    double turn_coordinate(int direction, double u, double v) {
        switch (direction) {
            case 1:
                return 1.0 - u;
            case 2:
                return 1.0 - v;
            case 3:
                return v;
            default:
                return u;
        }
    }

    // Distance from the edge where the turn begins: the far edge of travel for +1, and the
    // opposite edge for -1.
    double distance_from_start(int direction, float travel, int x, int y) {
        const double u = (x + 0.5) / WIDTH;
        const double v = (y + 0.5) / HEIGHT;
        const double coordinate = turn_coordinate(direction, u, v);
        return travel > 0.F ? 1.0 - coordinate : coordinate;
    }

    void verify_endpoints_and_mid_turn(const shader::Package &package,
        const Scene &scene,
        const Pixels &source,
        const Pixels &destination,
        int variant,
        int direction,
        float travel) {
        const std::string json = overrides_json(variant, 0.55, 0.65, 0.25, direction);
        const std::string label = std::string{variant_name(variant)} + " " +
                                  direction_name(direction) +
                                  (travel > 0.F ? " forward" : " backward");
        Pixels start, end, mid, mid_again;
        const bool rendered = render_turn(package, json, 0.0, travel, scene, start) &&
                              render_turn(package, json, 1.0, travel, scene, end) &&
                              render_turn(package, json, 0.5, travel, scene, mid) &&
                              render_turn(package, json, 0.5, travel, scene, mid_again);
        expect(rendered, label + ": render succeeds");
        if (!rendered) return;

        std::fprintf(stderr,
            "%s: p=0 max diff vs source %d; p=1 max diff vs destination %d; "
            "p=0.5 changed vs source %zu, vs destination %zu of %zu\n",
            label.c_str(),
            max_difference(start, source),
            max_difference(end, destination),
            changed_pixels(mid, source),
            changed_pixels(mid, destination),
            PIXEL_COUNT);

        expect(max_difference(start, source) == 0, label + ": progress 0 shows the source exactly");
        expect(max_difference(end, destination) == 0,
            label + ": progress 1 shows the destination exactly");
        expect(!has_canary(start) && !has_canary(end) && !has_canary(mid),
            label + ": every output pixel is written by the shader");
        expect(changed_pixels(mid, source) >= MIN_CHANGED_PIXELS,
            label + ": mid-turn visibly differs from the source");
        expect(changed_pixels(mid, destination) >= MIN_CHANGED_PIXELS,
            label + ": mid-turn visibly differs from the destination");
        expect(mid == mid_again, label + ": identical inputs render identically");
    }

    // Early in the turn, the third of the frame farthest from the starting edge still shows the
    // source; late in the turn, the third nearest that edge shows the destination. Shadows are
    // off so the comparison is against the workspace content itself.
    void verify_orientation(const shader::Package &package,
        const Scene &scene,
        const Pixels &source,
        const Pixels &destination,
        int variant,
        int direction,
        float travel) {
        const std::string json = overrides_json(variant, 0.55, 0.0, 0.25, direction);
        const std::string label = std::string{variant_name(variant)} + " " +
                                  direction_name(direction) +
                                  (travel > 0.F ? " forward" : " backward") + ": orientation";
        Pixels early, late;
        const bool rendered = render_turn(package, json, 0.1, travel, scene, early) &&
                              render_turn(package, json, 0.9, travel, scene, late);
        expect(rendered, label + " (renders succeed)");
        if (!rendered) return;

        std::size_t farMismatches = 0;
        std::size_t nearMismatches = 0;
        for (int y = 0; y < HEIGHT; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                const auto i = static_cast<std::size_t>(y) * WIDTH + x;
                const double distance = distance_from_start(direction, travel, x, y);
                if (distance > 2.0 / 3.0 && pixel_differs(early[i], source[i])) ++farMismatches;
                if (distance < 1.0 / 3.0 && pixel_differs(late[i], destination[i]))
                    ++nearMismatches;
            }
        }
        expect(farMismatches == 0, label + ": far third shows the source early in the turn");
        expect(nearMismatches == 0, label + ": near third shows the destination late in the turn");
    }

    // With shadow off and a small flip progress, the leaf lies flat over the turning half and
    // samples the source at its own position, so the frame should read back as the source.
    // A wrong screen-space mapping for the leaf moves most pixels off the source.
    void verify_flip_leaf_orientation(
        const shader::Package &package, const Scene &scene, const Pixels &source, int direction) {
        const std::string json = overrides_json(1, 0.55, 0.0, 0.25, direction);
        const std::string label =
            "flip " + std::string{direction_name(direction)} + ": flat leaf reads back the source";
        Pixels out;
        const bool rendered = render_turn(package, json, 0.05, 1.F, scene, out);
        expect(rendered, label + " (renders succeed)");
        if (!rendered) return;
        std::size_t mismatches = 0;
        for (std::size_t i = 0; i < PIXEL_COUNT; ++i) {
            if (pixel_differs(out[i], source[i], LEAF_TOLERANCE)) ++mismatches;
        }
        std::fprintf(stderr,
            "%s: %zu of %zu pixels off the source\n",
            label.c_str(),
            mismatches,
            PIXEL_COUNT);
        expect(mismatches * 10 < PIXEL_COUNT * 3, label + ": under 30% of pixels off the source");
    }

    void verify_directions_differ(const shader::Package &package, const Scene &scene, int variant) {
        Pixels reference;
        const bool referenceRendered = render_turn(
            package, overrides_json(variant, 0.55, 0.65, 0.25, 0), 0.3, 1.F, scene, reference);
        expect(referenceRendered,
            std::string{variant_name(variant)} + ": right-to-left renders succeed");
        for (const int direction : {1, 2, 3}) {
            Pixels turned;
            const bool rendered =
                referenceRendered && render_turn(package,
                                         overrides_json(variant, 0.55, 0.65, 0.25, direction),
                                         0.3,
                                         1.F,
                                         scene,
                                         turned);
            const std::string label = std::string{variant_name(variant)} + ": " +
                                      direction_name(direction) + " differs from right-to-left";
            expect(rendered, label + " (renders succeed)");
            if (rendered) {
                expect(changed_pixels(turned, reference) >= MIN_EFFECT_PIXELS, label);
            }
        }
    }

    void verify_travel_matters(const shader::Package &package, const Scene &scene, int variant) {
        const std::string json = overrides_json(variant);
        Pixels forward, backward;
        const bool rendered = render_turn(package, json, 0.3, 1.F, scene, forward) &&
                              render_turn(package, json, 0.3, -1.F, scene, backward);
        expect(rendered, std::string{variant_name(variant)} + ": travel renders succeed");
        if (!rendered) return;
        expect(changed_pixels(forward, backward) >= MIN_EFFECT_PIXELS,
            std::string{variant_name(variant)} + ": reversing travel changes the turn");
    }

    void verify_parameter(const shader::Package &package,
        const Scene &scene,
        int variant,
        const char *name,
        const std::string &low,
        const std::string &high) {
        Pixels a, b;
        const bool rendered = render_turn(package, low, 0.5, 1.F, scene, a) &&
                              render_turn(package, high, 0.5, 1.F, scene, b);
        const std::string label =
            std::string{variant_name(variant)} + ": parameter " + name + " changes the turn";
        expect(rendered, label + " (renders succeed)");
        if (!rendered) return;
        expect(changed_pixels(a, b) >= MIN_EFFECT_PIXELS, label);
    }

    // An omitted direction is the right-to-left default and must match an explicit 0 exactly.
    void verify_default_direction(const shader::Package &package, const Scene &scene) {
        const std::array<std::array<std::string, 2>, 2> pairs{{
            {"{}", "{\"direction\":0}"},
            {"{\"variant\":1}", "{\"variant\":1,\"direction\":0}"},
        }};
        for (const auto &pair : pairs) {
            Pixels omitted, explicitZero;
            const bool rendered = render_turn(package, pair[0], 0.5, 1.F, scene, omitted) &&
                                  render_turn(package, pair[1], 0.5, 1.F, scene, explicitZero);
            const std::string label = "default direction " + pair[0] + " matches explicit 0";
            expect(rendered, label + " (renders succeed)");
            if (rendered) expect(max_difference(omitted, explicitZero) == 0, label);
        }
    }

    void verify_override_validation(const shader::Package &package) {
        const std::array<std::string, 6> rejected{"{\"variant\":2}",
            "{\"curl\":1.5}",
            "{\"tilt\":-0.1}",
            "{\"direction\":4}",
            "{\"direction\":-1}",
            "{\"unknown\":1}"};
        for (const auto &text : rejected) {
            expect(!shader::parameter_values(package, text), "override rejected: " + text);
        }
        expect(static_cast<bool>(shader::parameter_values(package, "{}")),
            "empty overrides keep manifest defaults");
        expect(static_cast<bool>(shader::parameter_values(package, "{\"direction\":3}")),
            "direction 3 override is accepted");
    }
}  // namespace

int main() {
    const gl_harness::CContext context{WIDTH, HEIGHT};
    if (!context.valid()) return 77;
    std::printf("%s | %s\n",
        reinterpret_cast<const char *>(glGetString(GL_VERSION)),
        reinterpret_cast<const char *>(glGetString(GL_RENDERER)));

    const auto package = shader::load_package(HYPRIMATE_PAGE_PACKAGE);
    if (!package) {
        std::fprintf(stderr, "page package load: %s\n", package.error().c_str());
        return 1;
    }

    const Pixels source = make_source();
    const Pixels destination = make_destination();
    const Scene scene{.source = make_texture(source), .destination = make_texture(destination)};

    for (const int variant : {0, 1}) {
        for (const int direction : {0, 1, 2, 3}) {
            for (const float travel : {1.F, -1.F}) {
                verify_endpoints_and_mid_turn(
                    *package, scene, source, destination, variant, direction, travel);
            }
            verify_orientation(*package, scene, source, destination, variant, direction, 1.F);
            verify_orientation(*package, scene, source, destination, variant, direction, -1.F);
        }
        if (variant == 1) {
            for (const int direction : {0, 1, 2, 3}) {
                verify_flip_leaf_orientation(*package, scene, source, direction);
            }
        }
        verify_directions_differ(*package, scene, variant);
        verify_travel_matters(*package, scene, variant);
        verify_parameter(*package,
            scene,
            variant,
            "curl",
            overrides_json(variant, 0.0),
            overrides_json(variant, 1.0));
        verify_parameter(*package,
            scene,
            variant,
            "shadow",
            overrides_json(variant, 0.55, 0.0),
            overrides_json(variant, 0.55, 1.0));
        verify_parameter(*package,
            scene,
            variant,
            "tilt",
            overrides_json(variant, 0.55, 0.65, 0.0),
            overrides_json(variant, 0.55, 0.65, 1.0));
    }
    verify_default_direction(*package, scene);
    verify_override_validation(*package);

    glDeleteTextures(1, &scene.source);
    glDeleteTextures(1, &scene.destination);
    if (g_failures == 0) {
        std::puts(
            "page package verified: endpoints, travel signs, all four directions, variants, "
            "orientation, mid-turn coverage, parameter influence, default direction, and "
            "override validation");
        return 0;
    }
    std::fprintf(stderr, "%d page package check(s) failed\n", g_failures);
    return 1;
}
