#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl32.h>

#include "Check.hpp"
#include "GlHarness.hpp"
#include "GoldenImage.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "workspace/WorkspaceTransition.hpp"
#include "workspace/rotation/GapFill.hpp"
#include "workspace/rotation/RotationGeometry.hpp"

#ifndef HYPRIMATE_ROTATION_PACKAGE
#error HYPRIMATE_ROTATION_PACKAGE must name the rotation effect.json
#endif
#ifndef HYPRIMATE_ROTATION_GOLDEN_DIR
#error HYPRIMATE_ROTATION_GOLDEN_DIR must name the rotation golden directory
#endif

namespace {
    using namespace hyprimate;
    using workspace::Direction;
    using workspace::GapFillStyle;
    using Pixel = std::array<std::uint8_t, 4>;
    using shader::WorkspaceView;
    constexpr int WIDTH = 96;
    constexpr int HEIGHT = 64;
    constexpr std::size_t PIXEL_COUNT = static_cast<std::size_t>(WIDTH) * HEIGHT;
    constexpr std::array<double, 5> PHASES{0.0, 0.2, 0.5, 0.8, 1.0};
    constexpr std::array<GapFillStyle, 4> STYLES{GapFillStyle::Morph,
        GapFillStyle::Background,
        GapFillStyle::Wallpaper,
        GapFillStyle::Still};
    constexpr Pixel CANARY{255, 0, 255, 255};

    shader::GlProc resolve(const char *name) {
        return reinterpret_cast<shader::GlProc>(eglGetProcAddress(name));
    }

    GLuint make_texture(const std::vector<Pixel> &pixels, GLint filter = GL_LINEAR) {
        GLuint name = 0;
        glGenTextures(1, &name);
        glBindTexture(GL_TEXTURE_2D, name);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return name;
    }

    struct Target {
        GLuint texture = 0;
        GLuint framebuffer = 0;

        Target() {
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, WIDTH, HEIGHT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glGenFramebuffers(1, &framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        }
        Target(const Target &) = delete;
        Target &operator=(const Target &) = delete;
        ~Target() {
            glDeleteFramebuffers(1, &framebuffer);
            glDeleteTextures(1, &texture);
        }
        void clear(Pixel value = CANARY) const {
            const std::array<GLfloat, 4> color{
                value[0] / 255.F, value[1] / 255.F, value[2] / 255.F, value[3] / 255.F};
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
            glClearBufferfv(GL_COLOR, 0, color.data());
        }
        std::vector<Pixel> read() const {
            std::vector<Pixel> pixels(PIXEL_COUNT);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        }
    };

    struct GlState {
        std::array<GLint, 13> values{};
        std::array<GLint, 4> viewport{};
        std::array<GLboolean, 4> mask{};
        std::array<GLboolean, 5> enabled{};
        bool operator==(const GlState &) const = default;
    };

    GlState capture_gl_state() {
        GlState current;
        const std::array<GLenum, 13> names{GL_READ_FRAMEBUFFER_BINDING,
            GL_DRAW_FRAMEBUFFER_BINDING,
            GL_CURRENT_PROGRAM,
            GL_VERTEX_ARRAY_BINDING,
            GL_ARRAY_BUFFER_BINDING,
            GL_ACTIVE_TEXTURE,
            GL_TEXTURE_BINDING_2D,
            GL_BLEND_SRC_RGB,
            GL_BLEND_DST_RGB,
            GL_BLEND_SRC_ALPHA,
            GL_BLEND_DST_ALPHA,
            GL_BLEND_EQUATION_RGB,
            GL_BLEND_EQUATION_ALPHA};
        for (std::size_t i = 0; i < names.size(); ++i) {
            glGetIntegerv(names[i], &current.values[i]);
        }
        glGetIntegerv(GL_VIEWPORT, current.viewport.data());
        glGetBooleanv(GL_COLOR_WRITEMASK, current.mask.data());
        const std::array<GLenum, 5> caps{
            GL_SCISSOR_TEST, GL_STENCIL_TEST, GL_DEPTH_TEST, GL_CULL_FACE, GL_BLEND};
        for (std::size_t i = 0; i < caps.size(); ++i) {
            current.enabled[i] = glIsEnabled(caps[i]);
        }
        return current;
    }

    GLuint make_dummy_program() {
        const GLuint programId =
            gl_harness::build_program("#version 300 es\nvoid main(){gl_Position=vec4(0.0);}",
                "#version 300 es\nprecision mediump float; out vec4 c; void main(){c=vec4(1.0);}");
        CHECK(programId != 0);
        return programId;
    }

    struct Endpoint {
        std::vector<Pixel> wallpaper;
        std::vector<Pixel> bottom;
        std::vector<Pixel> windows;
        std::vector<Pixel> shell;
        std::vector<Pixel> aggregate;
    };

    Pixel over(Pixel foreground, Pixel backdrop) {
        const float alpha = foreground[3] / 255.F;
        Pixel result{};
        for (std::size_t channel = 0; channel < 3; ++channel) {
            const float value =
                foreground[channel] / 255.F + backdrop[channel] / 255.F * (1.F - alpha);
            result[channel] =
                static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.F, 1.F) * 255.F));
        }
        const float alphaOut = alpha + backdrop[3] / 255.F * (1.F - alpha);
        result[3] = static_cast<std::uint8_t>(std::lround(alphaOut * 255.F));
        return result;
    }

    // Static HUD panels as the host replays them after the scene draw
    // (package live layers): the authorized capture planes exclude the panels,
    // and the same premultiplied panels are composited over every frame, so
    // they stay fixed while the scene moves beneath.
    bool in_hud(int x, int y) {
        return (x >= 4 && x < 40 && y >= 6 && y < 26) || (x >= 56 && x < 92 && y >= 38 && y < 58);
    }

    Pixel hud_pixel(int x, int y) {
        if (x >= 4 && x < 40 && y >= 6 && y < 26) return Pixel{157, 64, 21, 170};
        if (x >= 56 && x < 92 && y >= 38 && y < 58) return Pixel{15, 85, 113, 120};
        return Pixel{0, 0, 0, 0};
    }

    std::vector<Pixel> replay_hud(const std::vector<Pixel> &scene) {
        auto result = scene;
        for (int y = 0; y < HEIGHT; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                const Pixel hud = hud_pixel(x, y);
                if (hud[3] != 0) {
                    const std::size_t index = static_cast<std::size_t>(y) * WIDTH + x;
                    result[index] = over(hud, result[index]);
                }
            }
        }
        return result;
    }

    std::vector<Pixel> settled_with_hud(const std::vector<Pixel> &aggregate) {
        auto opaque = aggregate;
        for (auto &pixel : opaque) pixel[3] = 255;
        return replay_hud(opaque);
    }

    Endpoint make_endpoint(bool destination, bool matching_wallpaper) {
        Endpoint endpoint;
        endpoint.wallpaper.resize(PIXEL_COUNT);
        endpoint.bottom.resize(PIXEL_COUNT);
        endpoint.windows.resize(PIXEL_COUNT);
        endpoint.shell.resize(PIXEL_COUNT);
        endpoint.aggregate.resize(PIXEL_COUNT);
        for (int y = 0; y < HEIGHT; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                const auto index = static_cast<std::size_t>(y) * WIDTH + x;
                const int stripe = ((x / 5) + (y / 7)) % 2;
                const Pixel wall = destination && !matching_wallpaper
                                       ? Pixel{static_cast<std::uint8_t>(24 + stripe * 120),
                                             static_cast<std::uint8_t>(30 + (x * 2) % 90),
                                             205,
                                             255}
                                       : Pixel{210,
                                             static_cast<std::uint8_t>(24 + stripe * 125),
                                             static_cast<std::uint8_t>(25 + (y * 2) % 90),
                                             255};
                endpoint.wallpaper[index] = wall;

                const bool bottomCovered = x > 8 && x < 53 && y > 9 && y < 56;
                const bool windowCovered =
                    x > 31 && x < 83 && y > 17 && y < 49 && ((x + y) % 5 != 0);
                const bool shellCovered = x > 61 && x < 91 && y > 4 && y < 22;
                const auto layer = [](bool covered, Pixel color, std::uint8_t alpha) {
                    if (!covered) return Pixel{0, 0, 0, 0};
                    const float a = alpha / 255.F;
                    for (std::size_t channel = 0; channel < 3; ++channel)
                        color[channel] = static_cast<std::uint8_t>(std::lround(color[channel] * a));
                    color[3] = alpha;
                    return color;
                };
                const auto red = destination ? Pixel{35, 215, 55, 0} : Pixel{235, 40, 25, 0};
                const auto green = destination ? Pixel{40, 210, 225, 0} : Pixel{30, 225, 205, 0};
                const auto blue = destination ? Pixel{225, 55, 210, 0} : Pixel{220, 205, 35, 0};
                const Pixel bottom = layer(bottomCovered, red, 177);
                const Pixel window = layer(windowCovered, green, 151);
                const Pixel shell = layer(shellCovered, blue, 199);
                endpoint.bottom[index] = over(bottom, wall);
                endpoint.windows[index] = over(window, endpoint.bottom[index]);
                endpoint.shell[index] = over(shell, endpoint.windows[index]);
                Pixel aggregate = endpoint.shell[index];
                aggregate[3] = over(shell, over(window, bottom))[3];
                endpoint.aggregate[index] = aggregate;
                endpoint.bottom[index][3] = bottom[3];
                endpoint.windows[index][3] = window[3];
                endpoint.shell[index][3] = shell[3];
            }
        }
        return endpoint;
    }

    struct Pair {
        Endpoint source;
        Endpoint destination;
        std::array<GLuint, 8> textures{};
        Target package_output;

        explicit Pair(bool matching_wallpaper)
            : source(make_endpoint(false, matching_wallpaper)),
              destination(make_endpoint(true, matching_wallpaper)) {
            textures = {make_texture(source.wallpaper),
                make_texture(source.bottom),
                make_texture(source.windows),
                make_texture(source.shell),
                make_texture(destination.wallpaper),
                make_texture(destination.bottom),
                make_texture(destination.windows),
                make_texture(destination.shell)};
        }
        Pair(const Pair &) = delete;
        Pair &operator=(const Pair &) = delete;
        ~Pair() {
            glDeleteTextures(static_cast<GLsizei>(textures.size()), textures.data());
        }

        std::array<GLuint, shader::WORKSPACE_VIEW_COUNT> views() const {
            std::array<GLuint, shader::WORKSPACE_VIEW_COUNT> result{};
            for (const bool isDestination : {false, true}) {
                const std::size_t base = isDestination ? 4 : 0;
                result[shader::workspace_view_index(isDestination, WorkspaceView::Wallpaper)] =
                    textures[base];
                result[shader::workspace_view_index(isDestination, WorkspaceView::BeforeWindows)] =
                    textures[base + 1];
                result[shader::workspace_view_index(isDestination, WorkspaceView::AfterWindows)] =
                    textures[base + 2];
                result[shader::workspace_view_index(isDestination, WorkspaceView::AfterShell)] =
                    textures[base + 3];
            }
            return result;
        }
    };

    shader::Values values_for(const shader::Package &package,
        GapFillStyle style,
        std::array<float, 4> straight_color,
        float blur) {
        const auto overrides =
            std::string{"{\"gap_fill_style\":"} + std::to_string(static_cast<int>(style)) +
            ",\"gap_fill_color\":[" + std::to_string(straight_color[0]) + "," +
            std::to_string(straight_color[1]) + "," + std::to_string(straight_color[2]) + "," +
            std::to_string(straight_color[3]) + "],\"gap_fill_blur\":" + std::to_string(blur) + "}";
        const auto result = shader::parameter_values(package, overrides);
        if (!result) {
            std::fprintf(stderr, "rotation parameter overrides: %s\n", result.error().c_str());
            return {};
        }
        return *result;
    }

    bool pixels_match(const std::vector<Pixel> &reference,
        const std::vector<Pixel> &candidate,
        const char *label) {
        int largest = 0;
        for (std::size_t i = 0; i < reference.size(); ++i) {
            if (candidate[i] == CANARY) {
                std::fprintf(stderr, "%s left canary at pixel %zu\n", label, i);
                return false;
            }
            for (std::size_t c = 0; c < 4; ++c) {
                largest = std::max(
                    largest, std::abs(static_cast<int>(reference[i][c]) - candidate[i][c]));
            }
        }
        if (largest != 0) std::fprintf(stderr, "%s mismatch max=%d\n", label, largest);
        return largest == 0;
    }

    std::vector<Pixel> opaque_copy(const std::vector<Pixel> &pixels) {
        auto result = pixels;
        for (auto &pixel : result) pixel[3] = 255;
        return result;
    }

    Pixel sample_linear(const std::vector<Pixel> &image, double px, double py) {
        const double tx = std::clamp(px - 0.5, 0.0, static_cast<double>(WIDTH - 1));
        const double ty = std::clamp(py - 0.5, 0.0, static_cast<double>(HEIGHT - 1));
        const int x0 = static_cast<int>(std::floor(tx));
        const int y0 = static_cast<int>(std::floor(ty));
        const int x1 = std::min(x0 + 1, WIDTH - 1);
        const int y1 = std::min(y0 + 1, HEIGHT - 1);
        const double fx = tx - x0;
        const double fy = ty - y0;
        const auto at = [&](int x, int y) -> const Pixel & {
            return image[static_cast<std::size_t>(y) * WIDTH + static_cast<std::size_t>(x)];
        };
        const Pixel &p00 = at(x0, y0);
        const Pixel &p10 = at(x1, y0);
        const Pixel &p01 = at(x0, y1);
        const Pixel &p11 = at(x1, y1);
        Pixel result{};
        for (std::size_t c = 0; c < 4; ++c) {
            const double top = p00[c] * (1.0 - fx) + p10[c] * fx;
            const double bottom = p01[c] * (1.0 - fx) + p11[c] * fx;
            const double value = top * (1.0 - fy) + bottom * fy;
            result[c] = static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0, 255.0)));
        }
        return result;
    }

    bool render_package(const shader::Package &package,
        const std::array<GLuint, shader::WORKSPACE_VIEW_COUNT> &workspace_views,
        const Target &target,
        GapFillStyle style,
        std::array<float, 4> straight_color,
        float blur,
        double phase,
        Direction direction,
        bool matching,
        std::uint64_t tick,
        std::vector<Pixel> &out) {
        const auto values = values_for(package, style, straight_color, blur);
        if (values.empty()) return false;
        std::string error;
        shader::Program program;
        if (!program.initialize(package, values, error, resolve)) {
            std::fprintf(stderr, "rotation package prepare: %s\n", error.c_str());
            return false;
        }
        shader::Instance instance;
        if (!instance.initialize(program, WIDTH, HEIGHT, error)) {
            std::fprintf(stderr, "rotation instance prepare: %s\n", error.c_str());
            return false;
        }
        target.clear();
        instance.advance({.tick = tick,
            .event = shader::Event::Workspace,
            .progress = static_cast<float>(phase),
            .width = static_cast<float>(WIDTH),
            .height = static_cast<float>(HEIGHT),
            .direction = direction == Direction::Forward ? 1.F : -1.F});
        const shader::Source source{.width = WIDTH,
            .height = HEIGHT,
            .workspace_views = workspace_views,
            .workspace_same_wallpaper = matching};
        const shader::Target destination{.framebuffer = target.framebuffer,
            .texture = target.texture,
            .width = WIDTH,
            .height = HEIGHT};
        if (!instance.render(source, destination, true, error)) {
            std::fprintf(stderr, "rotation package draw: %s\n", error.c_str());
            return false;
        }
        out = target.read();
        return glGetError() == GL_NO_ERROR;
    }

    // Analytical checks ported from the retired native RotationRendererTests:
    // exact endpoints, analytical RotationGeometry projection placement,
    // Transition retargeting (including 240 Hz 4.8 ms segments), all four
    // gap-fill behaviors (straight-color premultiplication, blur, still
    // wallpaper matching), and GL state preservation across instance.render().
    struct AnalyticalScene {
        std::vector<Pixel> source;
        std::vector<Pixel> dest;
        std::vector<Pixel> wall_a;
        std::vector<Pixel> wall_b;
        std::vector<Pixel> empty;
        std::array<GLuint, 8> textures{};
        Target output;

        AnalyticalScene()
            : source(PIXEL_COUNT),
              dest(PIXEL_COUNT),
              wall_a(PIXEL_COUNT),
              wall_b(PIXEL_COUNT),
              empty(PIXEL_COUNT, Pixel{0, 0, 0, 0}) {
            for (int row = 0; row < HEIGHT; ++row) {
                for (int col = 0; col < WIDTH; ++col) {
                    const auto index =
                        static_cast<std::size_t>(row) * WIDTH + static_cast<std::size_t>(col);
                    const bool window = col > 25 && col < 70 && row > 15 && row < 50;
                    wall_a[index] = {
                        static_cast<std::uint8_t>(((col / 4) % 2 != 0) ? 180 : 20), 40, 20, 255};
                    wall_b[index] = {
                        20, static_cast<std::uint8_t>(((col / 4) % 2 != 0) ? 180 : 20), 40, 255};
                    for (std::size_t channel = 0; channel < 3; ++channel) {
                        const std::uint8_t windowColor = channel == 2 ? 240 : 0;
                        source[index][channel] = window ? windowColor : wall_a[index][channel];
                        dest[index][channel] = window ? windowColor : wall_b[index][channel];
                    }
                    source[index][3] = dest[index][3] = window ? 255 : 0;
                }
            }
            textures = {make_texture(wall_a, GL_LINEAR),
                make_texture(wall_b, GL_LINEAR),
                make_texture(source, GL_LINEAR),
                make_texture(dest, GL_LINEAR),
                make_texture(empty, GL_LINEAR),
                make_texture(empty, GL_LINEAR),
                make_texture(empty, GL_LINEAR),
                make_texture(empty, GL_LINEAR)};
        }
        AnalyticalScene(const AnalyticalScene &) = delete;
        AnalyticalScene &operator=(const AnalyticalScene &) = delete;
        ~AnalyticalScene() {
            glDeleteTextures(static_cast<GLsizei>(textures.size()), textures.data());
        }

        std::array<GLuint, shader::WORKSPACE_VIEW_COUNT> views() const {
            std::array<GLuint, shader::WORKSPACE_VIEW_COUNT> result{};
            result[shader::workspace_view_index(false, WorkspaceView::Wallpaper)] = textures[0];
            result[shader::workspace_view_index(false, WorkspaceView::BeforeWindows)] = textures[4];
            result[shader::workspace_view_index(false, WorkspaceView::AfterWindows)] = textures[5];
            result[shader::workspace_view_index(false, WorkspaceView::AfterShell)] = textures[2];
            result[shader::workspace_view_index(true, WorkspaceView::Wallpaper)] = textures[1];
            result[shader::workspace_view_index(true, WorkspaceView::BeforeWindows)] = textures[6];
            result[shader::workspace_view_index(true, WorkspaceView::AfterWindows)] = textures[7];
            result[shader::workspace_view_index(true, WorkspaceView::AfterShell)] = textures[3];
            return result;
        }
    };

    bool verify_analytical_and_state(const shader::Package &package) {
        const AnalyticalScene scene;
        const auto workspaceViews = scene.views();

        // Prepare one long-lived Program/Instance per style+blur+color combination
        // for state-preservation and geometry verification.
        GLuint vao = 0;
        glGenVertexArrays(1, &vao);
        const GLuint dummyProgram = make_dummy_program();
        const Target extraReadTarget;
        const Target extraDrawTarget;
        glUseProgram(dummyProgram);
        glBindVertexArray(vao);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, extraReadTarget.framebuffer);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, extraDrawTarget.framebuffer);
        for (int unit = 0; unit < 4; ++unit) {
            glActiveTexture(GL_TEXTURE0 + unit);
            glBindTexture(GL_TEXTURE_2D, scene.textures[static_cast<std::size_t>(unit)]);
        }
        glViewport(3, 4, 17, 19);
        glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
        glEnable(GL_SCISSOR_TEST);
        glEnable(GL_STENCIL_TEST);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_CULL_FACE);
        glEnable(GL_BLEND);

        // Verify GL state preservation across instance.render().
        {
            const auto values =
                values_for(package, GapFillStyle::Background, {0.5F, 0.0F, 0.0F, 0.5F}, 0.F);
            CHECK(!values.empty());
            std::string error;
            shader::Program program;
            shader::Instance instance;
            CHECK(program.initialize(package, values, error, resolve));
            CHECK(instance.initialize(program, WIDTH, HEIGHT, error));
            // Re-establish dirty caller state right before render().
            glUseProgram(dummyProgram);
            glBindVertexArray(vao);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, extraReadTarget.framebuffer);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, extraDrawTarget.framebuffer);
            for (int unit = 0; unit < 4; ++unit) {
                glActiveTexture(GL_TEXTURE0 + unit);
                glBindTexture(GL_TEXTURE_2D, scene.textures[static_cast<std::size_t>(unit)]);
            }
            glViewport(3, 4, 17, 19);
            glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
            glEnable(GL_SCISSOR_TEST);
            glEnable(GL_STENCIL_TEST);
            glEnable(GL_DEPTH_TEST);
            glEnable(GL_CULL_FACE);
            glEnable(GL_BLEND);
            const GlState before = capture_gl_state();

            instance.advance({.tick = 1,
                .event = shader::Event::Workspace,
                .progress = 0.5F,
                .width = static_cast<float>(WIDTH),
                .height = static_cast<float>(HEIGHT),
                .direction = 1.F});
            const shader::Source source{.width = WIDTH,
                .height = HEIGHT,
                .workspace_views = workspaceViews,
                .workspace_same_wallpaper = false};
            const shader::Target destination{.framebuffer = scene.output.framebuffer,
                .texture = scene.output.texture,
                .width = WIDTH,
                .height = HEIGHT};
            CHECK(instance.render(source, destination, true, error));
            CHECK(capture_gl_state() == before);
            for (int unit = 0; unit < 4; ++unit) {
                glActiveTexture(GL_TEXTURE0 + unit);
                GLint binding = 0;
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
                CHECK(std::cmp_equal(
                    static_cast<GLuint>(binding), scene.textures[static_cast<std::size_t>(unit)]));
            }
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_STENCIL_TEST);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_CULL_FACE);
            glDisable(GL_BLEND);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glViewport(0, 0, WIDTH, HEIGHT);
            glUseProgram(0);
            glBindVertexArray(0);
            glActiveTexture(GL_TEXTURE0);
        }

        std::uint64_t tick = 10;
        const auto render = [&](double position,
                                Direction direction,
                                GapFillStyle style,
                                std::array<float, 4> straight_color,
                                float blur,
                                bool matching) {
            std::vector<Pixel> pixels;
            CHECK(render_package(package,
                workspaceViews,
                scene.output,
                style,
                straight_color,
                blur,
                position,
                direction,
                matching,
                ++tick,
                pixels));
            return pixels;
        };

        const auto opaqueSource = opaque_copy(scene.source);
        const auto opaqueDest = opaque_copy(scene.dest);
        constexpr std::array<float, 4> halfRedStraight{0.5F, 0.0F, 0.0F, 0.5F};

        for (const Direction direction : {Direction::Forward, Direction::Backward}) {
            const auto start =
                render(0.0, direction, GapFillStyle::Background, halfRedStraight, 0.F, false);
            const auto end =
                render(1.0, direction, GapFillStyle::Background, halfRedStraight, 0.F, false);
            CHECK(pixels_match(opaqueSource, start, "analytical start"));
            CHECK(pixels_match(opaqueDest, end, "analytical end"));

            // Analytical geometric placement via RotationGeometry::make_frame().
            const auto project = [](const auto &matrix, double xpos, double ypos) {
                return std::array{(matrix[0] * xpos) + (matrix[3] * ypos) + matrix[6],
                    (matrix[1] * xpos) + (matrix[4] * ypos) + matrix[7]};
            };
            const auto inside = [](const auto &point) {
                return point[0] >= 0.0 && point[0] <= WIDTH && point[1] >= 0.0 &&
                       point[1] <= HEIGHT;
            };
            for (const double position : {0.1, 0.25, 0.5, 0.75, 0.9}) {
                const auto frame = workspace::rotation::make_frame(
                    {.width = WIDTH, .height = HEIGHT}, position, direction);
                const auto image = render(
                    position, direction, GapFillStyle::Background, halfRedStraight, 0.F, false);
                std::size_t checkedProjected = 0;
                for (int row = 0; row < HEIGHT; ++row) {
                    for (int col = 0; col < WIDTH; ++col) {
                        const auto sourcePoint = project(frame.source, col + 0.5, row + 0.5);
                        const auto destPoint = project(frame.destination, col + 0.5, row + 0.5);
                        if (!inside(sourcePoint) && !inside(destPoint)) continue;
                        const bool first = inside(sourcePoint);
                        const auto &point = first ? sourcePoint : destPoint;
                        // Skip the 1-px outer border where float rounding can straddle inside().
                        if (point[0] < 1.0 || point[0] > WIDTH - 1.0 || point[1] < 1.0 ||
                            point[1] > HEIGHT - 1.0)
                            continue;
                        const Pixel expected =
                            sample_linear(first ? scene.source : scene.dest, point[0], point[1]);
                        const auto index =
                            static_cast<std::size_t>(row) * WIDTH + static_cast<std::size_t>(col);
                        for (std::size_t c = 0; c < 3; ++c) {
                            CHECK(std::abs(static_cast<int>(image[index][c]) - expected[c]) <= 4);
                        }
                        CHECK(image[index][3] == 255);
                        ++checkedProjected;
                    }
                }
                CHECK(checkedProjected > 1000);
                for (const auto styleValue :
                    {GapFillStyle::Morph, GapFillStyle::Wallpaper, GapFillStyle::Still}) {
                    const auto styled =
                        render(position, direction, styleValue, halfRedStraight, 0.F, false);
                    for (std::size_t i = 0; i < image.size(); ++i) {
                        CHECK((styled[i][2] > 220) == (image[i][2] > 220));
                    }
                }
            }

            // Transition interruption/retargeting and 240 Hz 4.8 ms segment checks.
            for (const auto styleValue : STYLES) {
                workspace::Transition motion;
                CHECK(motion.begin(direction, 0.8, [](double time) { return time; }));
                motion.advance(0.2);
                const auto interrupted =
                    render(motion.progress(), direction, styleValue, halfRedStraight, 0.F, false);
                motion.retarget(false, 0.8, motion.motion());
                CHECK(render(motion.progress(),
                          motion.direction(),
                          styleValue,
                          halfRedStraight,
                          0.F,
                          false) == interrupted);
                motion.advance(0.012);
                const auto braking = render(
                    motion.progress(), motion.direction(), styleValue, halfRedStraight, 0.F, false);
                CHECK(braking != interrupted && braking != end);
                motion.advance(0.189);
                CHECK(!motion.active());
                CHECK(render(motion.progress(),
                          motion.direction(),
                          styleValue,
                          halfRedStraight,
                          0.F,
                          false) == start);
                CHECK(motion.begin(direction, 0.8, [](double time) { return time; }));
                motion.advance(0.0048);
                motion.retarget(false, 0.8, motion.motion());
                motion.advance(1.0 / 240.0);
                CHECK(motion.active());  // At 240 Hz a 4.8 ms segment straddles two frames.
                motion.advance(1.0 / 240.0);
                CHECK(!motion.active() && render(motion.progress(),
                                              motion.direction(),
                                              styleValue,
                                              halfRedStraight,
                                              0.F,
                                              false) == start);
            }

            // Gap-fill mode differentiation, straight-color premultiplication, blur, and still.
            std::array<std::vector<Pixel>, 4> results;
            for (std::size_t style = 0; style < 4; ++style) {
                results[style] = render(
                    0.5, direction, static_cast<GapFillStyle>(style), halfRedStraight, 0.F, false);
            }
            int windows = 0;
            int gaps = 0;
            for (std::size_t i = 0; i < PIXEL_COUNT; ++i) {
                if (results[0][i][2] > 220) {
                    ++windows;
                    for (std::size_t style = 1; style < 4; ++style) {
                        CHECK(results[style][i][2] > 220);
                    }
                }
                if (results[1][i][3] < 255) {
                    ++gaps;
                    // Straight {0.5, 0, 0, 0.5} premultiplies to {0.25, 0, 0, 0.5} -> {64, 0, 0,
                    // 128}.
                    CHECK(std::abs(static_cast<int>(results[1][i][0]) - 64) <= 1);
                    CHECK(results[1][i][1] == 0 && results[1][i][2] == 0);
                    CHECK(std::abs(static_cast<int>(results[1][i][3]) - 128) <= 1);
                }
            }
            CHECK(windows > 0);
            CHECK(gaps > 0);

            const auto blurred =
                render(0.5, direction, GapFillStyle::Wallpaper, halfRedStraight, 16.F, false);
            CHECK(blurred != results[2]);
            for (std::size_t i = 0; i < PIXEL_COUNT; ++i) {
                if (results[2][i][2] > 220) CHECK(blurred[i][2] == results[2][i][2]);
            }

            const auto same =
                render(0.5, direction, GapFillStyle::Still, halfRedStraight, 0.F, true);
            CHECK(same != results[3]);
            for (std::size_t i = 0; i < PIXEL_COUNT; ++i) {
                if (results[3][i][2] > 220) CHECK(same[i][2] == results[3][i][2]);
            }
        }

        glDeleteProgram(dummyProgram);
        glDeleteVertexArrays(1, &vao);
        return glGetError() == GL_NO_ERROR;
    }

    const char *golden_name(GapFillStyle style,
        Direction direction,
        bool matching,
        bool include_effects,
        bool hud,
        double phase) {
        if (phase != 0.5) return nullptr;
        if (!hud && !matching && !include_effects && direction == Direction::Forward) {
            if (style == GapFillStyle::Morph) return "morph_fwd_diff.png";
            if (style == GapFillStyle::Background) return "background_fwd_diff.png";
            if (style == GapFillStyle::Wallpaper) return "wallpaper_fwd_diff_blur0.png";
            if (style == GapFillStyle::Still) return "still_fwd_diff.png";
        }
        if (!hud && !matching && !include_effects && direction == Direction::Backward &&
            style == GapFillStyle::Morph)
            return "morph_bwd_diff.png";
        if (!hud && !matching && include_effects && direction == Direction::Forward &&
            style == GapFillStyle::Wallpaper)
            return "wallpaper_fwd_diff_blur13.png";
        if (!hud && matching && !include_effects && direction == Direction::Forward &&
            style == GapFillStyle::Still)
            return "still_fwd_same.png";
        if (hud && !matching && !include_effects && direction == Direction::Backward &&
            style == GapFillStyle::Still)
            return "still_bwd_diff_hud.png";
        return nullptr;
    }

    bool run_case(const shader::Package &package,
        GapFillStyle style,
        Direction direction,
        bool matching,
        bool include_effects,
        bool hud,
        bool update_golden) {
        constexpr std::array<float, 4> straightColor{0.42F, 0.18F, 0.08F, 0.4F};
        const float blur = include_effects ? 13.F : 0.F;
        const auto values = values_for(package, style, straightColor, blur);
        CHECK(!values.empty());
        std::string error;
        shader::Program program;
        if (!program.initialize(package, values, error, resolve)) {
            std::fprintf(stderr, "rotation package prepare: %s\n", error.c_str());
            return false;
        }
        Pair pair(matching);
        shader::Instance instance;
        if (!instance.initialize(program, WIDTH, HEIGHT, error)) {
            std::fprintf(stderr, "rotation instance prepare: %s\n", error.c_str());
            return false;
        }
        const auto workspaceViews = pair.views();
        const shader::Target target{.framebuffer = pair.package_output.framebuffer,
            .texture = pair.package_output.texture,
            .width = WIDTH,
            .height = HEIGHT};
        const auto opaqueSource = opaque_copy(pair.source.aggregate);
        const auto opaqueDest = opaque_copy(pair.destination.aggregate);
        std::vector<std::vector<Pixel>> raw_candidates;
        for (const double phase : PHASES) {
            pair.package_output.clear();
            instance.advance({.tick = static_cast<std::uint64_t>(phase * 1000 + 1),
                .event = shader::Event::Workspace,
                .progress = static_cast<float>(phase),
                .width = static_cast<float>(WIDTH),
                .height = static_cast<float>(HEIGHT),
                .direction = direction == Direction::Forward ? 1.F : -1.F});
            const shader::Source source{.width = WIDTH,
                .height = HEIGHT,
                .workspace_views = workspaceViews,
                .workspace_same_wallpaper = matching};
            if (!instance.render(source, target, true, error)) {
                std::fprintf(stderr, "rotation package draw: %s\n", error.c_str());
                return false;
            }
            const auto candidate = pair.package_output.read();
            char label[160];
            std::snprintf(label,
                sizeof(label),
                "style=%d direction=%d matching=%d phase=%.2f blur=%.1f hud=%d",
                static_cast<int>(style),
                static_cast<int>(direction),
                matching,
                phase,
                blur,
                hud ? 1 : 0);
            for (const Pixel &p : candidate) CHECK(p != CANARY);
            if (phase == 0.0) {
                CHECK(pixels_match(opaqueSource, candidate, label));
            } else if (phase == 1.0) {
                CHECK(pixels_match(opaqueDest, candidate, label));
            } else {
                std::size_t diffSource = 0;
                std::size_t diffDest = 0;
                std::size_t bgGapPixels = 0;
                for (std::size_t i = 0; i < PIXEL_COUNT; ++i) {
                    if (candidate[i] != opaqueSource[i]) ++diffSource;
                    if (candidate[i] != opaqueDest[i]) ++diffDest;
                    if (style == GapFillStyle::Background && candidate[i][3] < 255) {
                        ++bgGapPixels;
                        // Straight {0.42, 0.18, 0.08, 0.4} -> premultiplied {43, 18, 8, 102}.
                        CHECK(std::abs(static_cast<int>(candidate[i][0]) - 43) <= 1);
                        CHECK(std::abs(static_cast<int>(candidate[i][1]) - 18) <= 1);
                        CHECK(std::abs(static_cast<int>(candidate[i][2]) - 8) <= 1);
                        CHECK(std::abs(static_cast<int>(candidate[i][3]) - 102) <= 1);
                    }
                }
                CHECK(diffSource > 100 && diffDest > 100);
                if (style == GapFillStyle::Background) CHECK(bgGapPixels > 0);
            }
            if (hud) {
                const std::string hudLabel = std::string(label) + " hud-replay";
                const auto replayedCandidate = replay_hud(candidate);
                if (phase == 0.0 || phase == 1.0) {
                    const auto &settled =
                        phase == 0.0 ? pair.source.aggregate : pair.destination.aggregate;
                    CHECK(pixels_match(
                        settled_with_hud(settled), replayedCandidate, hudLabel.c_str()));
                }
                if (const char *golden =
                        golden_name(style, direction, matching, include_effects, hud, phase)) {
                    const std::filesystem::path goldenPath =
                        std::filesystem::path(HYPRIMATE_ROTATION_GOLDEN_DIR) / golden;
                    const golden_image::Tolerance tolerance{.max_delta = 2,
                        .mean_delta = 0.10,
                        .outlier_threshold = 1,
                        .max_outliers = 0,
                        .exact_alpha = true};
                    CHECK(golden_image::verify_or_update(goldenPath,
                        WIDTH,
                        HEIGHT,
                        replayedCandidate.data()->data(),
                        tolerance,
                        update_golden,
                        golden));
                }
                raw_candidates.push_back(candidate);
            } else if (const char *golden =
                           golden_name(style, direction, matching, include_effects, hud, phase)) {
                const std::filesystem::path goldenPath =
                    std::filesystem::path(HYPRIMATE_ROTATION_GOLDEN_DIR) / golden;
                const golden_image::Tolerance tolerance{.max_delta = 2,
                    .mean_delta = 0.10,
                    .outlier_threshold = 1,
                    .max_outliers = 0,
                    .exact_alpha = true};
                CHECK(golden_image::verify_or_update(goldenPath,
                    WIDTH,
                    HEIGHT,
                    candidate.data()->data(),
                    tolerance,
                    update_golden,
                    golden));
            }
        }
        if (hud) {
            std::size_t moved = 0;
            if (raw_candidates.size() == PHASES.size()) {
                for (int y = 0; y < HEIGHT; ++y) {
                    for (int x = 0; x < WIDTH; ++x) {
                        if (!in_hud(x, y)) continue;
                        const std::size_t index = static_cast<std::size_t>(y) * WIDTH + x;
                        if (raw_candidates[1][index] != raw_candidates[3][index]) ++moved;
                    }
                }
            }
            if (moved < 100)
                std::fprintf(stderr,
                    "static HUD witness lacks moving scene beneath panels (moved=%zu)\n",
                    moved);
            CHECK(moved >= 100);
        }
        return glGetError() == GL_NO_ERROR;
    }

    bool prove(const shader::Package &package, bool update_golden) {
        bool passed = verify_analytical_and_state(package);
        for (const Direction direction : {Direction::Forward, Direction::Backward}) {
            for (const auto style : STYLES) {
                for (const bool matching : {false, true}) {
                    passed &=
                        run_case(package, style, direction, matching, false, false, update_golden);
                    if (style == GapFillStyle::Wallpaper || style == GapFillStyle::Background)
                        passed &= run_case(
                            package, style, direction, matching, true, false, update_golden);
                    passed &=
                        run_case(package, style, direction, matching, false, true, update_golden);
                    if (style == GapFillStyle::Wallpaper || style == GapFillStyle::Background)
                        passed &= run_case(
                            package, style, direction, matching, true, true, update_golden);
                }
            }
        }
        return passed;
    }
}  // namespace

int main(int argc, char *const *argv) {
    bool requireEs30 = false;
    bool updateGolden = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--require-es30") {
            requireEs30 = true;
        } else if (arg == "--update-golden") {
            updateGolden = true;
        } else {
            return 2;
        }
    }
    const gl_harness::CContext context{WIDTH, HEIGHT};
    if (!context.valid()) return 77;
    const auto version = std::string_view{reinterpret_cast<const char *>(glGetString(GL_VERSION))};
    std::printf("%s | %s\n", version.data(), glGetString(GL_RENDERER));
    if (requireEs30 && !version.starts_with("OpenGL ES 3.0 ")) return 1;
    auto package = shader::load_package(HYPRIMATE_ROTATION_PACKAGE);
    if (!package) {
        std::fprintf(stderr, "rotation package load: %s\n", package.error().c_str());
        return 1;
    }
    const bool passed = prove(*package, updateGolden);
    if (passed)
        std::puts(
            "rotation package verified across analytical geometry, transitions, GL state, "
            "directions, gap modes, endpoints, effects, golden references, and static-HUD replay");
    return passed && g_failures == 0 ? 0 : 1;
}
