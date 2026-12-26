#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>

// The GLES2 extension typedefs need the base GLES declarations from
// GLES3 to be included first.
// clang-format off
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
// clang-format on
#include <png.h>
#include <sys/stat.h>

#include "GlHarness.hpp"
#include "GoldenImage.hpp"
#include "config_settings_generated.hpp"
#include "shader/GlesRuntime.hpp"
#include "shared/ScopeExit.hpp"
#include "workspace/WorkspaceTransition.hpp"
#include "workspace/planet_hop/PlanetPackage.hpp"
#include "workspace/planet_hop/PlanetScene.hpp"

namespace {
    namespace shader = hyprimate::shader;
    namespace planet = hyprimate::workspace::planet_hop;
    using hyprimate::workspace::Direction;
    using hyprimate::workspace::JourneyEndpoint;
    using hyprimate::workspace::Transition;
    using shader::WorkspaceView;
    using Pixels = std::vector<unsigned char>;

    constexpr int WIDTH = 160, HEIGHT = 100;
    constexpr float DURATION = .8F;
    constexpr std::array<float, 9> FULL_PHASES{0.F, .025F, .1F, .25F, .5F, .75F, .9F, .975F, 1.F};
    constexpr std::array<float, 5> CORE_PHASES{0.F, .25F, .5F, .75F, 1.F};
    constexpr std::array<WorkspaceView, 4> PLANES{WorkspaceView::Wallpaper,
        WorkspaceView::BeforeWindows,
        WorkspaceView::AfterWindows,
        WorkspaceView::AfterShell};

    bool g_update_golden = false;
    bool g_quick_wide = false;
    bool g_software_renderer = false;

    struct WideSceneConfig {
        bool depth_enabled = true;
        float depth_strength = 0.018F;
        float fade = 0.2F;
        float elevation = 0.2F;
        float solar_background_scale = 0.75F;
        bool rotation_enabled = true;
        float rotation_limit = 0.35F;
    };

    struct LayerTextures {
        GLuint image = 0;
        GLuint backdrop = 0;
        GLuint previous_image = 0;
        GLuint previous_backdrop = 0;
        float live_mix = 1.F;
    };

    struct FloatingWindow {
        LayerTextures layer;
        std::array<float, 4> rect{};
    };

    struct NeighborInfo {
        JourneyEndpoint endpoint;
        planet::Vec3 center;
        GLuint image = 0;
        GLuint previous_image = 0;
    };

    shader::GlProc resolver(const char *name) {
        return reinterpret_cast<shader::GlProc>(eglGetProcAddress(name));
    }

    golden_image::Tolerance golden_tolerance() {
        if (g_software_renderer) {
            return {.max_delta = 1,
                .mean_delta = 0.01,
                .outlier_threshold = 1,
                .max_outliers = 0,
                .exact_alpha = true};
        }
        // Calibrated against NVIDIA RTX 2070 SUPER GLES 3.2 vs Mesa llvmpipe GLES 3.0
        // (measured: mean=0.0104..0.2406, max=1..47, outliers(>8)=0..3 / 16000 px, alpha_err=0).
        return {.max_delta = 64,
            .mean_delta = 0.40,
            .outlier_threshold = 8,
            .max_outliers = 16,
            .exact_alpha = true};
    }

    bool verify_golden(const std::string &name, const Pixels &pixels) {
        const auto path = std::filesystem::path(PLANET_GOLDEN_DIR) / (name + ".png");
        return golden_image::verify_or_update(path,
            static_cast<unsigned>(WIDTH),
            static_cast<unsigned>(HEIGHT),
            pixels.data(),
            golden_tolerance(),
            g_update_golden,
            name.c_str());
    }

    void over(
        Pixels &image, std::size_t offset, std::array<unsigned char, 3> color, unsigned alpha) {
        for (std::size_t c = 0; c < 3; ++c) {
            image[offset + c] = static_cast<unsigned char>(
                (image[offset + c] * (255 - alpha) + color[c] * alpha + 127) / 255);
        }
        image[offset + 3] =
            static_cast<unsigned char>(alpha + (image[offset + 3] * (255 - alpha) + 127) / 255);
    }

    using Capture = std::array<Pixels, 4>;
    Capture make_capture(bool destination, bool previous, bool shell_free) {
        Capture result;
        for (auto &plane : result) plane.resize(static_cast<std::size_t>(WIDTH) * HEIGHT * 4);
        for (int y = 0; y < HEIGHT; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                const auto i = static_cast<std::size_t>(y * WIDTH + x) * 4;
                // Different wallpapers and retained generations, with gradients that expose flips.
                result[0][i] = static_cast<unsigned char>(
                    (destination ? 35 : 105) + x / 4 + (previous ? 24 : 0));
                result[0][i + 1] = static_cast<unsigned char>(35 + y / 2 + (previous ? 28 : 0));
                result[0][i + 2] = static_cast<unsigned char>(
                    (destination ? 135 : 35) + y / 4 - (previous ? 15 : 0));
                result[0][i + 3] = 255;
                for (int plane = 1; plane < 4; ++plane) {
                    std::copy_n(result[plane - 1].data() + i, 3, result[plane].data() + i);
                    result[plane][i + 3] = 0;  // coverage of this boundary only
                    if (!shell_free && plane == 1 && y > (destination ? 13 : 8) &&
                        y < (destination ? 45 : 38) && x > (destination ? 35 : 8) &&
                        x < (destination ? 148 : 112))
                        over(result[plane],
                            i,
                            destination ? std::array<unsigned char, 3>{35, 220, 160}
                                        : std::array<unsigned char, 3>{220, 145, 30},
                            previous ? 150 : 105);
                    if (plane == 2) {
                        const int shift = destination ? 22 : 0;
                        if (x > 23 + shift && x < 100 + shift && y > 25 && y < 77)
                            over(result[plane],
                                i,
                                previous ? std::array<unsigned char, 3>{190, 55, 100}
                                         : std::array<unsigned char, 3>{35, 75, 205},
                                255);
                        if (x > 61 - shift && x < 135 - shift && y > 50 && y < 91)
                            over(result[plane], i, {215, 205, 55}, 145);
                    }
                    if (!shell_free && plane == 3 && x > (destination ? 4 : 12) &&
                        x < (destination ? 105 : 147) && y > (destination ? 70 : 4) &&
                        y < (destination ? 94 : 17))
                        over(result[plane],
                            i,
                            previous ? std::array<unsigned char, 3>{235, 60, 180}
                                     : std::array<unsigned char, 3>{65, 230, 225},
                            destination ? 95 : 165);
                }
            }
        }
        return result;
    }

    GLuint make_texture(const Pixels *pixels = nullptr) {
        GLuint id = 0;
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D,
            0,
            GL_RGBA8,
            WIDTH,
            HEIGHT,
            0,
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            pixels ? pixels->data() : nullptr);
        return id;
    }

    class Fixture {
      public:
        explicit Fixture(bool shell_free = false) {
            for (int previous = 0; previous < 2; ++previous) {
                for (int destination = 0; destination < 2; ++destination) {
                    captures[previous][destination] =
                        make_capture(destination != 0, previous != 0, shell_free);
                    for (std::size_t plane = 0; plane < PLANES.size(); ++plane) {
                        const auto index = shader::workspace_view_index(
                            destination != 0, PLANES[plane], previous != 0);
                        views[index] = make_texture(&captures[previous][destination][plane]);
                    }
                }
            }
            output = make_texture();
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
            return output != 0 && framebuffer != 0 &&
                   glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
                   glGetError() == GL_NO_ERROR;
        }
        GLuint view(bool destination, WorkspaceView plane, bool previous = false) const {
            return views[shader::workspace_view_index(destination, plane, previous)];
        }
        LayerTextures layer(
            bool destination, WorkspaceView image, WorkspaceView backdrop, float mix) const {
            return {.image = view(destination, image),
                .backdrop = view(destination, backdrop),
                .previous_image = view(destination, image, true),
                .previous_backdrop = view(destination, backdrop, true),
                .live_mix = mix};
        }
        shader::Source source(float source_mix, float destination_mix, bool reversed) const {
            for (std::size_t previous = 0; previous < 2; ++previous) {
                for (std::size_t destination = 0; destination < 2; ++destination) {
                    for (std::size_t plane = 0; plane < shader::WORKSPACE_VIEW_PLANES; ++plane) {
                        const auto kind = static_cast<WorkspaceView>(plane);
                        const auto target =
                            shader::workspace_view_index(destination != 0, kind, previous != 0);
                        mapped_views[target] = view(
                            reversed ? destination == 0 : destination != 0, kind, previous != 0);
                    }
                }
            }
            return {.width = WIDTH,
                .height = HEIGHT,
                .workspace_views = mapped_views,
                .workspace_view_mix = {source_mix, destination_mix}};
        }
        shader::Target target() const {
            return {
                .framebuffer = framebuffer, .texture = output, .width = WIDTH, .height = HEIGHT};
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
                actual[i + 2] != expected[i + 2] || actual[i + 3] != 255)
                return false;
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
            count += std::max({std::abs(int(a[i]) - int(b[i])),
                         std::abs(int(a[i + 1]) - int(b[i + 1])),
                         std::abs(int(a[i + 2]) - int(b[i + 2]))}) > 2;
        return count;
    }

    bool run_focused(const shader::Package &package,
        bool overlay_world,
        bool window_fade,
        Pixels &witness,
        bool hud = false,
        const std::string &material_overrides = {},
        bool exhaustive_phases = false,
        std::string_view golden_mid_name = {},
        bool verify_multi_phase_goldens = false) {
        if (package.workspace_capture.profile != shader::WorkspaceCaptureProfile::SceneStack ||
            package.workspace_capture.timing != shader::WorkspaceCaptureTiming::Configured ||
            package.workspace_capture.live_layers != hud ||
            std::abs(package.workspace_capture.live_boundary - .22) > 1e-9 ||
            !package.supports(shader::Event::Workspace)) {
            std::fprintf(
                stderr, "Planet manifest does not declare the focused scene_stack contract\n");
            return false;
        }
        const auto overrides = std::string("{\"overlay_world\":") +
                               (overlay_world ? "true" : "false") +
                               ",\"window_fade\":" + (window_fade ? "true" : "false") +
                               (material_overrides.empty() ? "" : "," + material_overrides) + "}";
        auto values = (overlay_world || window_fade || !material_overrides.empty())
                          ? shader::parameter_values(package, overrides)
                          : shader::parameter_values(package);
        std::string error;
        shader::Program program;
        shader::Instance instance;
        if (!values || !program.initialize(package, *values, error, resolver) ||
            !instance.initialize(program, WIDTH, HEIGHT, error)) {
            std::fprintf(stderr,
                "Planet package initialization failed: %s\n",
                values ? error.c_str() : values.error().c_str());
            return false;
        }
        Fixture fixture(hud);
        if (!fixture.valid()) {
            std::fprintf(stderr, "Planet fixture framebuffer failed\n");
            return false;
        }
        std::uint64_t tick = 0;
        const auto render_package =
            [&](float progress, int direction, float smix, float dmix, bool reversed, bool live) {
                if (live)
                    instance.advance({.tick = ++tick,
                        .event = shader::Event::Workspace,
                        .progress = progress,
                        .elapsed = progress * DURATION,
                        .duration = DURATION,
                        .width = WIDTH,
                        .height = HEIGHT,
                        .direction = static_cast<float>(direction)});
                fixture.clear();
                return instance.render(
                    fixture.source(smix, dmix, reversed), fixture.target(), live, error);
            };

        const std::span<const float> phases = exhaustive_phases
                                                  ? std::span<const float>{FULL_PHASES}
                                                  : std::span<const float>{CORE_PHASES};
        const std::vector<std::array<float, 2>> mix_list =
            exhaustive_phases
                ? std::vector<std::array<float, 2>>{{1.F, 1.F}, {.3F, .7F}, {0.F, 0.F}}
                : std::vector<std::array<float, 2>>{{1.F, 1.F}};

        for (const int direction : {1, -1}) {
            const bool reversed = direction < 0;
            for (const auto mixes : mix_list) {
                std::vector<Pixels> ascending(phases.size());
                for (const bool descending : {false, true}) {
                    for (std::size_t phase_index = 0; phase_index < phases.size(); ++phase_index) {
                        const std::size_t slot =
                            descending ? phases.size() - 1 - phase_index : phase_index;
                        const float phase = phases[slot];
                        if (!render_package(phase, direction, mixes[0], mixes[1], reversed, true)) {
                            std::fprintf(
                                stderr, "Planet package render failed: %s\n", error.c_str());
                            return false;
                        }
                        const auto candidate = fixture.read();
                        const bool endpoint = phase == 0.F || phase == 1.F;
                        if (!opaque(candidate)) {
                            std::fprintf(stderr,
                                "Planet frame not opaque direction=%d phase=%g\n",
                                direction,
                                phase);
                            return false;
                        }
                        if (endpoint && !endpoint_matches(
                                            candidate, fixture.endpoint(reversed, phase == 1.F))) {
                            std::fprintf(stderr,
                                "Planet endpoint mismatch direction=%d phase=%g\n",
                                direction,
                                phase);
                            return false;
                        }
                        if (!descending) {
                            ascending[slot] = candidate;
                        } else if (candidate != ascending[slot]) {
                            std::fprintf(stderr,
                                "Planet descending retrace diverged direction=%d phase=%g\n",
                                direction,
                                phase);
                            return false;
                        }
                        if (direction == 1 && mixes[0] == 1.F && !descending && phase == .5F)
                            witness = candidate;
                        if ((phase == .25F || phase == .5F || phase == .75F) &&
                            changed(fixture.endpoint(reversed, false), candidate) < 32) {
                            std::fprintf(stderr,
                                "Planet transition is unexpectedly flat at phase=%g\n",
                                phase);
                            return false;
                        }
                        if (!descending && mixes[0] == 1.F) {
                            if (verify_multi_phase_goldens) {
                                if (direction == 1 && phase == .25F &&
                                    !verify_golden("focused-default-fwd-p025", candidate))
                                    return false;
                                if (direction == 1 && phase == .5F &&
                                    !verify_golden("focused-default-fwd-p050", candidate))
                                    return false;
                                if (direction == 1 && phase == .75F &&
                                    !verify_golden("focused-default-fwd-p075", candidate))
                                    return false;
                                if (direction == -1 && phase == .5F &&
                                    !verify_golden("focused-default-rev-p050", candidate))
                                    return false;
                            } else if (!golden_mid_name.empty() && direction == 1 && phase == .5F) {
                                if (!verify_golden(std::string(golden_mid_name), candidate))
                                    return false;
                            }
                        }
                        if (phase == .5F && !descending) {
                            instance.advance({.tick = ++tick,
                                .event = shader::Event::Workspace,
                                .progress = .85F,
                                .elapsed = .85F * DURATION,
                                .duration = DURATION,
                                .width = WIDTH,
                                .height = HEIGHT,
                                .direction = static_cast<float>(direction)});
                            if (!render_package(
                                    phase, direction, mixes[0], mixes[1], reversed, false) ||
                                fixture.read() != candidate) {
                                std::fprintf(stderr,
                                    "Planet replay did not preserve committed frame: %s\n",
                                    error.c_str());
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
        glUseProgram(0);
        if (glGetError() != GL_NO_ERROR) {
            std::fprintf(stderr, "Planet focused check left a GL error\n");
            return false;
        }
        return true;
    }

    bool run_wide(const shader::Package &package,
        bool hud,
        bool floating,
        bool inventory,
        const WideSceneConfig &config = {},
        const std::string &material_overrides = {},
        double coverage = .7,
        bool check_layout_goldens = false,
        std::string_view single_golden_name = {},
        planet::Layout single_golden_layout = planet::Layout::Monitor,
        Pixels *monitor_witness = nullptr) {
        if (package.parameters.size() != 18 ||
            package.workspace_capture.scene != shader::WorkspaceScene::ItemCards ||
            package.workspace_capture.profile != shader::WorkspaceCaptureProfile::SceneStack ||
            package.workspace_capture.live_layers != hud) {
            std::fprintf(stderr,
                "wide Planet manifest does not declare the scene_stack planet_hop contract\n");
            return false;
        }
        auto values = material_overrides.empty()
                          ? shader::parameter_values(package)
                          : shader::parameter_values(package, "{" + material_overrides + "}");
        std::string error;
        shader::Program program;
        shader::Instance instance;
        if (!values || !program.initialize(package, *values, error, resolver) ||
            !instance.initialize(program, WIDTH, HEIGHT, error)) {
            std::fprintf(stderr,
                "wide Planet package initialization failed: %s\n",
                values ? error.c_str() : values.error().c_str());
            return false;
        }
        const Fixture fixture(hud);
        if (!fixture.valid()) return false;
        std::uint64_t tick = 0;

        const std::span<const float> phases =
            g_quick_wide ? std::span<const float>{CORE_PHASES}.subspan(2, 1)
                         : std::span<const float>{CORE_PHASES};

        for (const auto layout :
            {planet::Layout::Monitor, planet::Layout::All, planet::Layout::SolarSystem}) {
            bool preview_seen = false;
            for (const int direction : {1, -1}) {
                const bool reversed = direction < 0;
                const JourneyEndpoint from{.identity = reversed ? 2 : 1,
                    .numbered = reversed ? 2U : 1U,
                    .logical_order = reversed ? 2U : 1U,
                    .placement = reversed ? 1U : 0U,
                    .owner = 0,
                    .monitor_width = WIDTH,
                    .monitor_height = HEIGHT};
                const JourneyEndpoint to{.identity = reversed ? 1 : 2,
                    .numbered = reversed ? 1U : 2U,
                    .logical_order = reversed ? 1U : 2U,
                    .placement = reversed ? 0U : 1U,
                    .owner = 0,
                    .monitor_width = WIDTH,
                    .monitor_height = HEIGHT};
                planet::SceneOptions options{};
                options.planet_layout = layout;
                options.planet_coverage = coverage;
                options.rotation_enabled = config.rotation_enabled;
                options.rotation_limit = config.rotation_limit;
                const auto journey =
                    planet::make_journey(from, to, options, double(WIDTH) / HEIGHT);

                std::vector<Pixels> ascending(phases.size());
                for (const bool descending : {false, true}) {
                    if (g_quick_wide && descending) continue;
                    for (std::size_t phase_index = 0; phase_index < phases.size(); ++phase_index) {
                        const std::size_t slot =
                            descending ? phases.size() - 1 - phase_index : phase_index;
                        const float phase = phases[slot];
                        const auto frame = planet::evaluate(journey, phase, double(WIDTH) / HEIGHT);

                        const auto side_capture = [&](int side) {
                            const bool dest = side != 0 ? !reversed : reversed;
                            const float mix = side != 0 ? .7F : .3F;
                            return std::array<LayerTextures, 3>{fixture.layer(dest,
                                                                    WorkspaceView::BeforeWindows,
                                                                    WorkspaceView::Wallpaper,
                                                                    mix),
                                fixture.layer(dest,
                                    WorkspaceView::AfterWindows,
                                    WorkspaceView::BeforeWindows,
                                    mix),
                                fixture.layer(dest,
                                    WorkspaceView::AfterShell,
                                    WorkspaceView::AfterWindows,
                                    mix)};
                        };

                        std::array<FloatingWindow, 2> windows{};
                        if (floating) {
                            for (int side = 0; side < 2; ++side) {
                                const auto layers_side = side_capture(side);
                                windows[side] = {.layer = layers_side[1],
                                    .rect = hud ? std::array{0.F, 0.F, 1.F, 1.F}
                                                : (side == 0 ? std::array{.15F, .15F, .65F, .7F}
                                                             : std::array{.2F, .2F, .65F, .7F})};
                            }
                        }

                        std::vector<NeighborInfo> neighbors;
                        const unsigned count = layout == planet::Layout::SolarSystem ? 20U : 3U;
                        if (inventory) {
                            for (unsigned slot_idx = 2; slot_idx < count; ++slot_idx) {
                                const JourneyEndpoint neighbor{
                                    .identity = std::int64_t(slot_idx + 1),
                                    .numbered = slot_idx + 1,
                                    .logical_order = slot_idx + 1,
                                    .placement = slot_idx,
                                    .owner = 0,
                                    .monitor_width = WIDTH,
                                    .monitor_height = HEIGHT};
                                const auto position =
                                    planet::layout_position(neighbor, options, frame.aspect);
                                const planet::Vec3 center{position.x - frame.world_origin.x,
                                    position.y - frame.world_origin.y,
                                    position.z - frame.world_origin.z};
                                if (!planet::neighbor_visible(frame,
                                        center,
                                        frame.radius * config.solar_background_scale))
                                    continue;
                                neighbors.push_back({.endpoint = neighbor,
                                    .center = center,
                                    .image = fixture.view(false, WorkspaceView::AfterShell),
                                    .previous_image =
                                        fixture.view(true, WorkspaceView::AfterShell)});
                            }
                        }

                        const auto vec = [](planet::Vec3 v, double w) {
                            return std::array<float, 4>{
                                float(v.x), float(v.y), float(v.z), float(w)};
                        };
                        shader::WorkspaceSceneInputs scene{};
                        scene.projection = frame.view_projection;
                        scene.inverse = frame.inverse_view_projection;
                        scene.from = vec(frame.source_center, frame.source_curvature);
                        scene.to = vec(frame.destination_center, frame.destination_curvature);
                        scene.camera = vec(frame.camera_position, frame.endpoint_envelope);
                        scene.origin = vec(frame.world_origin, frame.travel_progress);
                        scene.options = {float(frame.radius),
                            float(frame.coverage),
                            config.rotation_enabled ? float(config.rotation_limit) : 0.F,
                            config.elevation};

                        std::vector<shader::WorkspaceSceneItem> previews;
                        for (const auto &neighbor : neighbors) {
                            const auto nslot = neighbor.endpoint.placement;
                            shader::WorkspaceSceneItem preview{};
                            const float phaseOffset =
                                float((nslot * 11400714819323198485ULL) >> 56U) / 255.F - .5F;
                            const float limit = config.rotation_enabled
                                                    ? std::clamp(config.rotation_limit, 0.F, .5F)
                                                    : 0.F;
                            const float angle =
                                limit * float(frame.endpoint_envelope) *
                                (.3F * phaseOffset +
                                    .08F * float(std::sin(phase * 3.141592653589793)));
                            preview.geometry =
                                vec(neighbor.center, frame.radius * config.solar_background_scale);
                            preview.material = {
                                float(WIDTH) / HEIGHT, angle, .5F, float(nslot % 3)};
                            const float tint = .04F * float(frame.endpoint_envelope);
                            preview.tint[nslot % 3] = -tint;
                            preview.tint[((nslot / 3) + 1) % 3] -= tint * .5F;
                            preview.tint[3] = 3.F;
                            preview.textures = {neighbor.image, 0, neighbor.previous_image, 0};
                            previews.push_back(preview);
                        }
                        scene.previews = previews;

                        std::vector<shader::WorkspaceSceneItem> layers;
                        const auto append =
                            [&](const LayerTextures &layer, int kind, int side, float opacity) {
                                shader::WorkspaceSceneItem item{};
                                item.textures = {layer.image,
                                    layer.backdrop,
                                    layer.previous_image,
                                    layer.previous_backdrop};
                                item.material = {float(kind), layer.live_mix, opacity, float(side)};
                                layers.push_back(item);
                            };
                        for (int side = 0; side < 2; ++side) {
                            const auto layers_side = side_capture(side);
                            const float d = side ? 1.F - phase : phase;
                            const float a =
                                std::clamp(d / std::clamp(config.fade, .02F, 1.F), 0.F, 1.F);
                            const float fade = 1.F - a * a * (3.F - 2.F * a);
                            if (!hud) append(layers_side[0], 0, side, fade);
                            if (!floating) {
                                append(layers_side[1], 1, side, 1.F);
                            } else {
                                const auto &window = windows[side];
                                const auto &rect = window.rect;
                                const double u = rect[0] + rect[2] * .5;
                                const double v = rect[1] + rect[3] * .5;
                                const auto center =
                                    side ? frame.destination_center : frame.source_center;
                                const auto &rotation =
                                    side ? frame.destination_rotation : frame.source_rotation;
                                const double curve =
                                    side ? frame.destination_curvature : frame.source_curvature;
                                const auto project = [&](double x, double elevation) {
                                    return planet::project_surface({.u = x,
                                        .v = v,
                                        .aspect = frame.aspect,
                                        .radius = frame.radius,
                                        .coverage = frame.coverage,
                                        .curvature = curve,
                                        .rotation = rotation,
                                        .center = center,
                                        .elevation = elevation});
                                };
                                const auto anchor = project(u,
                                    (config.depth_enabled ? std::abs(config.depth_strength) * .5F
                                                          : 0.F) +
                                        std::max(0.F, config.elevation));
                                const auto east = project(u + .001, 0).position;
                                const auto west = project(u - .001, 0).position;
                                planet::Vec3 right{
                                    east.x - west.x, east.y - west.y, east.z - west.z};
                                const double length = std::hypot(right.x, right.y, right.z);
                                if (length > 1e-6) {
                                    right = {right.x / length, right.y / length, right.z / length};
                                    const auto n = anchor.normal;
                                    const planet::Vec3 up{n.y * right.z - n.z * right.y,
                                        n.z * right.x - n.x * right.z,
                                        n.x * right.y - n.y * right.x};
                                    const float w = 2.F * float(frame.aspect) * rect[2];
                                    const float h = 2.F * rect[3];
                                    shader::WorkspaceSceneItem item{};
                                    const auto &layer = window.layer;
                                    item.textures = {layer.image,
                                        layer.backdrop,
                                        layer.previous_image,
                                        layer.previous_backdrop};
                                    item.transform = {float(right.x) * w,
                                        float(right.y) * w,
                                        float(right.z) * w,
                                        0,
                                        float(up.x) * h,
                                        float(up.y) * h,
                                        float(up.z) * h,
                                        0,
                                        0,
                                        0,
                                        1,
                                        0,
                                        float(anchor.position.x),
                                        float(anchor.position.y),
                                        float(anchor.position.z),
                                        1};
                                    item.geometry = rect;
                                    item.material = {2.F, layer.live_mix, 1.F, float(side)};
                                    layers.push_back(item);
                                }
                            }
                            if (!hud) append(layers_side[2], 3, side, fade);
                        }
                        scene.foreground = layers;

                        auto source = fixture.source(.3F, .7F, reversed);
                        source.workspace_scene = &scene;
                        instance.advance({.tick = ++tick,
                            .event = shader::Event::Workspace,
                            .progress = phase,
                            .elapsed = phase * DURATION,
                            .duration = DURATION,
                            .width = WIDTH,
                            .height = HEIGHT,
                            .direction = float(direction)});
                        fixture.clear();
                        if (!instance.render(source, fixture.target(), true, error)) {
                            std::fprintf(stderr, "wide Planet render failed: %s\n", error.c_str());
                            return false;
                        }
                        const auto actual = fixture.read();
                        const bool endpoint = phase == 0.F || phase == 1.F;
                        if (!opaque(actual)) {
                            std::fprintf(stderr,
                                "wide Planet not opaque layout=%d direction=%d phase=%g\n",
                                int(layout),
                                direction,
                                phase);
                            return false;
                        }
                        if (endpoint &&
                            !endpoint_matches(actual, fixture.endpoint(reversed, phase == 1.F))) {
                            std::fprintf(stderr,
                                "wide Planet endpoint mismatch layout=%d direction=%d phase=%g\n",
                                int(layout),
                                direction,
                                phase);
                            return false;
                        }
                        if (!descending) {
                            ascending[slot] = actual;
                        } else if (actual != ascending[slot]) {
                            std::fprintf(stderr,
                                "wide Planet descending retrace diverged layout=%d phase=%g\n",
                                int(layout),
                                phase);
                            return false;
                        }
                        if ((phase == .25F || phase == .5F || phase == .75F) &&
                            changed(fixture.endpoint(reversed, false), actual) < 32) {
                            std::fprintf(stderr,
                                "wide Planet transition flat layout=%d phase=%g\n",
                                int(layout),
                                phase);
                            return false;
                        }

                        if (!previews.empty() && phase > 0.F && phase < 1.F && !descending) {
                            scene.previews = {};
                            fixture.clear();
                            if (!instance.render(source, fixture.target(), true, error)) {
                                std::fprintf(stderr,
                                    "wide Planet without-preview render failed: %s\n",
                                    error.c_str());
                                return false;
                            }
                            preview_seen |= changed(actual, fixture.read()) > 2;
                            scene.previews = previews;
                        }

                        if (direction == 1 && !descending && phase == .5F) {
                            if (monitor_witness != nullptr && layout == planet::Layout::Monitor)
                                *monitor_witness = actual;
                            if (check_layout_goldens) {
                                const char *lname =
                                    layout == planet::Layout::Monitor
                                        ? "wide-monitor-p050"
                                        : (layout == planet::Layout::All ? "wide-all-p050"
                                                                         : "wide-solarsystem-p050");
                                if (!verify_golden(lname, actual)) return false;
                            } else if (!single_golden_name.empty() &&
                                       layout == single_golden_layout) {
                                if (!verify_golden(std::string(single_golden_name), actual))
                                    return false;
                            }
                        }

                        if (phase == .5F && !descending) {
                            // Restore committed frame at phase 0.5 before checking replay.
                            instance.advance({.tick = ++tick,
                                .event = shader::Event::Workspace,
                                .progress = phase,
                                .elapsed = phase * DURATION,
                                .duration = DURATION,
                                .width = WIDTH,
                                .height = HEIGHT,
                                .direction = float(direction)});
                            fixture.clear();
                            if (!instance.render(source, fixture.target(), true, error))
                                return false;
                            const auto committed = fixture.read();
                            instance.advance({.tick = ++tick,
                                .event = shader::Event::Workspace,
                                .progress = .85F,
                                .elapsed = .85F * DURATION,
                                .duration = DURATION,
                                .width = WIDTH,
                                .height = HEIGHT,
                                .direction = float(direction)});
                            fixture.clear();
                            if (!instance.render(source, fixture.target(), false, error) ||
                                fixture.read() != committed) {
                                std::fprintf(stderr,
                                    "wide Planet replay changed the committed frame: %s\n",
                                    error.c_str());
                                return false;
                            }
                            auto invalid = layers;
                            invalid.front().textures[0] = fixture.target().texture;
                            scene.foreground = invalid;
                            fixture.clear();
                            const auto untouched = fixture.read();
                            if (instance.render(source, fixture.target(), true, error) ||
                                fixture.read() != untouched) {
                                std::fprintf(
                                    stderr, "wide Planet accepted aliased scene capture\n");
                                return false;
                            }
                            scene.foreground = layers;
                        }
                    }
                }
            }
            if (inventory && !preview_seen) {
                std::fprintf(stderr,
                    "wide Planet preview did not affect any frame for layout=%d\n",
                    int(layout));
                return false;
            }
        }
        glUseProgram(0);
        return glGetError() == GL_NO_ERROR;
    }

    // Ported from PlanetRendererHandoffTests: near-endpoint curved mesh must meet
    // the exact endpoint capture smoothly without popping or leaking sky.
    bool check_near_endpoints(const shader::Package &package) {
        auto values = shader::parameter_values(package);
        std::string error;
        shader::Program program;
        shader::Instance instance;
        if (!values || !program.initialize(package, *values, error, resolver) ||
            !instance.initialize(program, WIDTH, HEIGHT, error)) {
            std::fprintf(stderr, "near-endpoint init failed: %s\n", error.c_str());
            return false;
        }
        const Fixture fixture(false);
        if (!fixture.valid()) return false;
        std::uint64_t tick = 0;
        for (const float phase : {1.0e-5F, 1.0F - 1.0e-5F}) {
            instance.advance({.tick = ++tick,
                .event = shader::Event::Workspace,
                .progress = phase,
                .elapsed = phase * DURATION,
                .duration = DURATION,
                .width = WIDTH,
                .height = HEIGHT,
                .direction = 1.F});
            fixture.clear();
            if (!instance.render(fixture.source(1.F, 1.F, false), fixture.target(), true, error)) {
                std::fprintf(stderr, "near-endpoint render failed: %s\n", error.c_str());
                return false;
            }
            const auto actual = fixture.read();
            const auto &expected = fixture.endpoint(false, phase > 0.5F);
            int max_rgb = 0;
            std::uint64_t total_rgb = 0;
            std::size_t alpha_err = 0;
            for (std::size_t i = 0; i < actual.size(); i += 4) {
                for (std::size_t c = 0; c < 3; ++c) {
                    const int d = std::abs(int(expected[i + c]) - int(actual[i + c]));
                    max_rgb = std::max(max_rgb, d);
                    total_rgb += static_cast<std::uint64_t>(d);
                }
                if (actual[i + 3] != 255) ++alpha_err;
            }
            const double mean_rgb =
                static_cast<double>(total_rgb) / (3.0 * static_cast<double>(WIDTH * HEIGHT));
            if (alpha_err != 0 || mean_rgb > 1.0 || max_rgb > 4) {
                std::fprintf(stderr,
                    "Planet near-endpoint discontinuity phase=%g mean=%.4f max=%d alpha_err=%zu\n",
                    phase,
                    mean_rgb,
                    max_rgb,
                    alpha_err);
                return false;
            }
        }
        return glGetError() == GL_NO_ERROR;
    }

    // Ported from PlanetRendererTests: each visual feature toggle must independently
    // alter the rendered frame when turned off, and depth_png must visibly differ from
    // procedural relief.
    bool check_effect_toggles(const shader::Package &package) {
        const Fixture fixture(false);
        if (!fixture.valid()) return false;
        const auto render_with = [&](const std::string &overrides, float phase, Pixels &out) {
            auto values = overrides.empty() ? shader::parameter_values(package)
                                            : shader::parameter_values(package, overrides);
            std::string error;
            shader::Program program;
            shader::Instance instance;
            if (!values || !program.initialize(package, *values, error, resolver) ||
                !instance.initialize(program, WIDTH, HEIGHT, error)) {
                std::fprintf(
                    stderr, "toggle init (%s) failed: %s\n", overrides.c_str(), error.c_str());
                return false;
            }
            instance.advance({.tick = 1,
                .event = shader::Event::Workspace,
                .progress = phase,
                .elapsed = phase * DURATION,
                .duration = DURATION,
                .width = WIDTH,
                .height = HEIGHT,
                .direction = 1.F});
            fixture.clear();
            if (!instance.render(fixture.source(1.F, 1.F, false), fixture.target(), true, error)) {
                std::fprintf(
                    stderr, "toggle render (%s) failed: %s\n", overrides.c_str(), error.c_str());
                return false;
            }
            out = fixture.read();
            return true;
        };

        Pixels baseline_p25;
        Pixels baseline_p50;
        if (!render_with({}, .25F, baseline_p25) || !render_with({}, .5F, baseline_p50))
            return false;

        struct ToggleCase {
            const char *name;
            const char *json;
            float phase;
            std::size_t min_changed;
        };
        constexpr std::array<ToggleCase, 5> cases{{
            {"stars_enabled", "{\"stars_enabled\":false}", .5F, 1},
            {"atmosphere_enabled", "{\"atmosphere_enabled\":false}", .5F, 16},
            {"lighting_enabled", "{\"lighting_enabled\":false}", .25F, 32},
            {"clouds_enabled", "{\"clouds_enabled\":false}", .25F, 16},
            {"depth_enabled", "{\"depth_enabled\":false}", .25F, 8},
        }};
        for (const auto &tc : cases) {
            Pixels toggled;
            if (!render_with(tc.json, tc.phase, toggled)) return false;
            const Pixels &ref = tc.phase == .25F ? baseline_p25 : baseline_p50;
            const std::size_t diff = changed(ref, toggled);
            if (diff < tc.min_changed) {
                std::fprintf(stderr,
                    "Planet toggle %s had insufficient visual effect (changed=%zu < %zu)\n",
                    tc.name,
                    diff,
                    tc.min_changed);
                return false;
            }
        }

        // Depth PNG vs procedural relief at matching depth_strength=0.06.
        Pixels proc_depth;
        Pixels png_depth;
        if (!render_with("{\"depth_png\":false,\"depth_strength\":0.06}", .5F, proc_depth) ||
            !render_with("{\"depth_png\":true,\"depth_strength\":0.06}", .5F, png_depth))
            return false;
        if (changed(proc_depth, png_depth) < 16) {
            std::fprintf(stderr, "Planet depth_png=true did not visibly differ from procedural\n");
            return false;
        }
        return glGetError() == GL_NO_ERROR;
    }

    // Ported from PlanetRendererHandoffTests & PlanetRendererTests:
    // 1. Mid-flight reversal via workspace::Transition brakes smoothly and lands on exact source.
    // 2. Non-default GL pixel unpack state and blend/scissor state do not break or leak errors.
    bool check_reversal_and_gl_state(const shader::Package &package) {
        auto values = shader::parameter_values(package);
        std::string error;
        shader::Program program;
        shader::Instance instance;
        if (!values || !program.initialize(package, *values, error, resolver) ||
            !instance.initialize(program, WIDTH, HEIGHT, error)) {
            std::fprintf(stderr, "reversal init failed: %s\n", error.c_str());
            return false;
        }
        const Fixture fixture(false);
        if (!fixture.valid()) return false;
        std::uint64_t tick = 0;
        const auto draw_at = [&](double progress, Pixels &out) {
            instance.advance({.tick = ++tick,
                .event = shader::Event::Workspace,
                .progress = static_cast<float>(progress),
                .elapsed = static_cast<float>(progress) * DURATION,
                .duration = DURATION,
                .width = WIDTH,
                .height = HEIGHT,
                .direction = 1.F});
            fixture.clear();
            if (!instance.render(fixture.source(1.F, 1.F, false), fixture.target(), true, error))
                return false;
            out = fixture.read();
            return true;
        };

        Transition motion;
        if (!motion.begin(Direction::Forward, .8, [](double t) { return t; })) return false;
        motion.advance(.28);
        Pixels interrupted;
        if (!draw_at(motion.progress(), interrupted)) return false;

        motion.retarget(false, .8, motion.motion(), [](double position, bool destination) {
            return planet::remaining_travel(position, destination, false);
        });
        Pixels at_retarget;
        if (!draw_at(motion.progress(), at_retarget) || at_retarget != interrupted) {
            std::fprintf(stderr, "Planet reversal jumped at retarget moment\n");
            return false;
        }
        motion.advance(.012);
        if (motion.progress() <= .35) {
            std::fprintf(stderr, "Planet reversal did not brake forward smoothly\n");
            return false;
        }
        Pixels braking;
        if (!draw_at(motion.progress(), braking) || braking == interrupted ||
            endpoint_matches(braking, fixture.endpoint(false, true))) {
            std::fprintf(stderr, "Planet reversal braking frame invalid\n");
            return false;
        }
        motion.advance(.15);
        if (!motion.active() || motion.progress() >= .35) return false;
        Pixels returning;
        if (!draw_at(motion.progress(), returning) ||
            endpoint_matches(returning, fixture.endpoint(false, true)))
            return false;
        motion.advance(.20);
        if (motion.active()) return false;
        Pixels landed;
        if (!draw_at(motion.progress(), landed) ||
            !endpoint_matches(landed, fixture.endpoint(false, false))) {
            std::fprintf(stderr, "Planet reversal landing did not match exact source\n");
            return false;
        }

        // Verify GL unpack state preservation across rendering.
        glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 7);
        Pixels state_frame;
        const bool ok = draw_at(.4, state_frame);
        GLint alignment = 0;
        GLint row_length = 0;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row_length);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        if (!ok || alignment != 8 || row_length != 7 || glGetError() != GL_NO_ERROR) {
            std::fprintf(stderr,
                "Planet render perturbed GL unpack state (align=%d row=%d)\n",
                alignment,
                row_length);
            return false;
        }
        return true;
    }

    bool configured_package_settings(const std::filesystem::path &manifest) {
        const auto bundle = shader::load_package(manifest.string());
        if (!bundle) return false;
        const auto asset = std::ranges::find_if(bundle->textures,
            [](const shader::Texture &texture) { return texture.name == "depth_image"; });
        const auto depth = std::ranges::find_if(bundle->parameters,
            [](const shader::Parameter &parameter) { return parameter.name == "depth_png"; });
        if (asset == bundle->textures.end() || depth == bundle->parameters.end()) return false;
        const auto assetIndex = asset - bundle->textures.begin();
        const auto depthIndex = depth - bundle->parameters.begin();

        auto directory =
            (std::filesystem::temp_directory_path() / "planet-package-depth-XXXXXX").string();
        if (!mkdtemp(directory.data())) return false;
        const hyprimate::ScopeExit cleanup{[&]() noexcept {
            std::error_code error;
            std::filesystem::remove_all(directory, error);
        }};
        const auto root = std::filesystem::path(directory);
        const auto png = root / "custom.png";
        const auto malformed = root / "malformed.png";
        const auto oversized = root / "oversized.png";
        const auto fifo = root / "fifo.png";
        std::ofstream(malformed) << "not a PNG";
        std::ofstream(oversized).put(' ');
        std::error_code error;
        std::filesystem::resize_file(oversized, 16 * 1024 * 1024 + 1, error);
        if (error || mkfifo(fifo.c_str(), 0600) != 0) return false;
        const std::array<unsigned char, 6> pixels{3, 57, 76, 133, 175, 244};
        png_image image{};
        image.version = PNG_IMAGE_VERSION;
        image.width = 3;
        image.height = 2;
        image.format = PNG_FORMAT_GRAY;
        if (!png_image_write_to_file(&image, png.c_str(), 0, pixels.data(), 0, nullptr))
            return false;

        hyprimate::config::SWorkspacePlanetHop planet_options{};
        planet_options.liveBoundary = .08;
        if (asset->image.size() !=
            static_cast<std::size_t>(asset->image_width) * asset->image_height * 4)
            return false;
        const std::vector<std::uint8_t> bundledReds = [&]() {
            std::vector<std::uint8_t> reds(
                static_cast<std::size_t>(asset->image_width) * asset->image_height);
            for (std::size_t i = 0; i < reds.size(); ++i) {
                reds[i] = asset->image[i * 4];
            }
            return reds;
        }();
        const auto defaults = shader::parameter_values(*bundle);
        if (!defaults) return false;
        auto bundled = planet::prepare_package(*bundle, *defaults, planet_options);
        if (!bundled || !shader::validate_package(bundled->package)) return false;
        const auto &bundled_configured = bundled->package.textures[assetIndex];
        if (bundled_configured.format != shader::Format::R8 ||
            bundled_configured.image_depth != 0 ||
            bundled_configured.image_width != asset->image_width ||
            bundled_configured.image_height != asset->image_height ||
            bundled_configured.image != bundledReds)
            return false;
        planet_options.depthSource = png.string();
        auto prepared = planet::prepare_package(*bundle, *defaults, planet_options);
        if (!prepared || !shader::validate_package(prepared->package) ||
            prepared->package.workspace_capture.live_boundary != planet_options.liveBoundary ||
            prepared->package.workspace_capture.live_boundary ==
                bundle->workspace_capture.live_boundary ||
            prepared->values[depthIndex].integer != 1)
            return false;
        const auto &configured = prepared->package.textures[assetIndex];
        const std::vector<std::uint8_t> expected{3, 57, 76, 133, 175, 244};
        if (configured.format != shader::Format::R8 || configured.image_depth != 0 ||
            configured.image_width != 3 || configured.image_height != 2 ||
            configured.image != expected)
            return false;

        const auto redPng = root / "red.png";
        const std::array<unsigned char, 8> redPixels{10, 200, 30, 255, 99, 0, 128, 40};
        png_image red_image{};
        red_image.version = PNG_IMAGE_VERSION;
        red_image.width = 2;
        red_image.height = 1;
        red_image.format = PNG_FORMAT_RGBA;
        if (!png_image_write_to_file(&red_image, redPng.c_str(), 0, redPixels.data(), 0, nullptr))
            return false;
        planet_options.depthSource = redPng.string();
        auto red_prepared = planet::prepare_package(*bundle, *defaults, planet_options);
        if (!red_prepared || !shader::validate_package(red_prepared->package) ||
            red_prepared->values[depthIndex].integer != 1)
            return false;
        const auto &red_configured = red_prepared->package.textures[assetIndex];
        const std::vector<std::uint8_t> redExpected{10, 99};
        if (red_configured.format != shader::Format::R8 || red_configured.image_width != 2 ||
            red_configured.image_height != 1 || red_configured.image_depth != 0 ||
            red_configured.image != redExpected)
            return false;

        planet_options.liveBoundary = .35;
        for (const auto &bad : {root / "missing.png", malformed, oversized, fifo, root}) {
            planet_options.depthSource = bad.string();
            auto rejected = planet::prepare_package(*bundle, *defaults, planet_options);
            if (rejected || rejected.error().empty()) return false;
            if (bad == malformed && rejected.error().find("depthSource") == std::string::npos)
                return false;
        }
        return true;
    }
}  // namespace

int main(int argc, char *const *argv) {
    bool require_es30 = false;
    bool settings_only = false;
    bool focused_geometry = false;
    bool wide_depth = false;
    if (argc < 2) {
        std::fprintf(stderr,
            "usage: planet-package-tests EFFECT.json "
            "[--require-es30] [--update-golden] [--settings|--focused-geometry|--wide-depth]\n");
        return 2;
    }
    for (int i = 2; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--require-es30")
            require_es30 = true;
        else if (arg == "--update-golden")
            g_update_golden = true;
        else if (arg == "--settings")
            settings_only = true;
        else if (arg == "--focused-geometry")
            focused_geometry = true;
        else if (arg == "--wide-depth")
            wide_depth = true;
        else {
            std::fprintf(stderr, "unknown option: %s\n", argv[i]);
            return 2;
        }
    }

    if (settings_only) {
        if (configured_package_settings(argv[1])) return 0;
        std::fprintf(
            stderr, "Configured Planet package did not preserve depth or capture boundary\n");
        return 1;
    }

    const gl_harness::CContext context(WIDTH, HEIGHT);
    if (!context.valid()) return 77;
    const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
    const auto *renderer_str = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
    std::printf("Planet package: %s | %s\n",
        version ? version : "unknown",
        renderer_str ? renderer_str : "unknown");
    if (renderer_str != nullptr) {
        const std::string_view r(renderer_str);
        g_software_renderer = r.find("llvmpipe") != std::string_view::npos ||
                              r.find("softpipe") != std::string_view::npos;
    }
    if (require_es30 && (!version || !std::string_view(version).starts_with("OpenGL ES 3.0 "))) {
        std::fprintf(stderr, "Mesa lane requires genuine GLES 3.0\n");
        return 1;
    }

    const auto package = shader::load_package(argv[1]);
    if (!package) {
        std::fprintf(stderr, "Planet package load failed: %s\n", package.error().c_str());
        return 1;
    }

    if (focused_geometry) {
        Pixels witness;
        return run_focused(*package,
                   false,
                   false,
                   witness,
                   false,
                   "\"planet_size\":1.35,\"planet_separation\":6.5",
                   false,
                   "focused-geometry-p050")
                   ? 0
                   : 1;
    }

    if (wide_depth) {
        g_quick_wide = true;
        const auto wide = shader::load_package(
            (std::filesystem::path(argv[1]).parent_path() / "effect-wide.json").string());
        if (!wide) {
            std::fprintf(stderr, "wide Planet package failed: %s\n", wide.error().c_str());
            return 1;
        }
        WideSceneConfig off{};
        off.depth_enabled = false;
        WideSceneConfig png{};
        png.depth_strength = .06F;
        return run_wide(*wide, false, false, false) &&
                       run_wide(*wide, false, false, false, off, "\"depth_enabled\":false") &&
                       run_wide(*wide,
                           false,
                           false,
                           false,
                           png,
                           "\"depth_png\":true,\"depth_strength\":0.06") &&
                       run_wide(*wide, false, false, false, {}, "\"sampling_quality\":0") &&
                       run_wide(*wide, false, false, false, {}, "\"sampling_quality\":1")
                   ? 0
                   : 1;
    }

    // 1. Focused package variants (overlay_world x window_fade) + multi-phase default goldens.
    std::array<Pixels, 4> witnesses;
    for (int overlay = 0; overlay < 2; ++overlay) {
        for (int windows = 0; windows < 2; ++windows) {
            const bool is_default = overlay == 0 && windows == 0;
            std::string_view golden_name;
            if (overlay == 1 && windows == 0) golden_name = "focused-overlayworld-p050";
            if (overlay == 0 && windows == 1) golden_name = "focused-windowfade-p050";
            if (!run_focused(*package,
                    overlay != 0,
                    windows != 0,
                    witnesses[overlay * 2 + windows],
                    false,
                    {},
                    is_default,
                    golden_name,
                    is_default)) {
                std::fprintf(stderr,
                    "Planet variant overlay_world=%d window_fade=%d failed\n",
                    overlay,
                    windows);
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

    // 2. Focused material modes, depth PNG, alternate settings, geometry, and sampling qualities.
    {
        Pixels witness;
        if (!run_focused(*package,
                false,
                false,
                witness,
                false,
                "\"stars_enabled\":false,\"atmosphere_enabled\":false,\"lighting_enabled\":false,"
                "\"clouds_enabled\":false,\"depth_enabled\":false",
                false,
                "focused-material-off-p050")) {
            std::fprintf(stderr, "Planet material-off check failed\n");
            return 1;
        }
        if (!run_focused(*package,
                false,
                false,
                witness,
                false,
                "\"depth_png\":true,\"depth_strength\":0.06",
                false,
                "focused-material-depth-p050")) {
            std::fprintf(stderr, "Planet material-depth check failed\n");
            return 1;
        }
        if (!run_focused(*package,
                false,
                false,
                witness,
                false,
                "\"star_density\":0.9,\"star_parallax\":1.7,\"atmosphere_intensity\":0.85,"
                "\"atmosphere_thickness\":0.18,\"light_direction\":[0.7,-0.25,0.45],"
                "\"night_brightness\":0.12,\"indirect_brightness\":0.55,\"cloud_coverage\":0.82,"
                "\"cloud_opacity\":0.55,\"cloud_speed\":0.35,\"depth_strength\":0.06,"
                "\"elevation\":0.55,\"fade\":0.45,\"planet_coverage\":0.45,\"rotation_limit\":1.2",
                false,
                "focused-material-alternate-p050")) {
            std::fprintf(stderr, "Planet material-alternate check failed\n");
            return 1;
        }
        if (!run_focused(*package,
                false,
                false,
                witness,
                false,
                "\"planet_size\":1.35,\"planet_separation\":6.5",
                false,
                "focused-geometry-p050")) {
            std::fprintf(stderr, "Planet focused-geometry check failed\n");
            return 1;
        }
        for (int quality = 0; quality < 2; ++quality) {
            if (!run_focused(*package,
                    false,
                    false,
                    witness,
                    false,
                    "\"sampling_quality\":" + std::to_string(quality))) {
                std::fprintf(stderr, "Planet sampling quality=%d check failed\n", quality);
                return 1;
            }
        }
    }

    // 3. Behavioral invariants ported from PlanetRendererTests & PlanetRendererHandoffTests.
    if (!check_near_endpoints(*package) || !check_effect_toggles(*package) ||
        !check_reversal_and_gl_state(*package)) {
        return 1;
    }

    // 4. Focused live-layers HUD package.
    const auto hudPackage = shader::load_package(
        (std::filesystem::path(argv[1]).parent_path() / "effect-live-layers.json").string());
    if (!hudPackage) {
        std::fprintf(stderr, "Planet HUD package load failed: %s\n", hudPackage.error().c_str());
        return 1;
    }
    std::array<Pixels, 4> hud_witnesses;
    for (int overlay = 0; overlay < 2; ++overlay) {
        for (int windows = 0; windows < 2; ++windows) {
            const std::string_view golden =
                (overlay == 0 && windows == 0) ? "focused-hud-p050" : std::string_view{};
            if (!run_focused(*hudPackage,
                    overlay != 0,
                    windows != 0,
                    hud_witnesses[overlay * 2 + windows],
                    true,
                    {},
                    false,
                    golden)) {
                std::fprintf(stderr,
                    "Planet HUD variant overlay_world=%d window_fade=%d failed\n",
                    overlay,
                    windows);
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

    // 5. Wide packages (normal and live-layers HUD), floating vs surface, inventory previews,
    // material variants, depth PNG, and sampling qualities.
    for (const bool hud : {false, true}) {
        const auto wide =
            shader::load_package((std::filesystem::path(argv[1]).parent_path() /
                                  (hud ? "effect-wide-live-layers.json" : "effect-wide.json"))
                    .string());
        if (!wide) {
            std::fprintf(stderr, "wide Planet package failed: %s\n", wide.error().c_str());
            return 1;
        }
        Pixels surface_witness;
        Pixels floating_witness;
        for (const bool floating : {false, true}) {
            for (const bool inventory : {false, true}) {
                const bool layout_goldens = !hud && floating && inventory;
                const std::string_view hud_golden =
                    (hud && floating && inventory) ? "wide-hud-p050" : std::string_view{};
                Pixels *witness_ptr = nullptr;
                if (!hud && !inventory)
                    witness_ptr = floating ? &floating_witness : &surface_witness;
                if (!run_wide(*wide,
                        hud,
                        floating,
                        inventory,
                        {},
                        {},
                        .7,
                        layout_goldens,
                        hud_golden,
                        planet::Layout::SolarSystem,
                        witness_ptr)) {
                    std::fprintf(stderr,
                        "wide Planet replay failed hud=%d floating=%d inventory=%d\n",
                        hud,
                        floating,
                        inventory);
                    return 1;
                }
            }
        }
        if (!hud && changed(surface_witness, floating_witness) < 32) {
            std::fprintf(stderr, "wide Planet floating windows did not visibly differ\n");
            return 1;
        }
        if (!hud) {
            WideSceneConfig off{};
            off.depth_enabled = false;
            if (!run_wide(*wide,
                    false,
                    true,
                    true,
                    off,
                    "\"stars_enabled\":false,\"atmosphere_enabled\":false,\"lighting_enabled\":"
                    "false,\"clouds_enabled\":false,\"depth_enabled\":false")) {
                std::fprintf(stderr, "wide Planet material-off check failed\n");
                return 1;
            }
            WideSceneConfig depth{};
            depth.depth_strength = .06F;
            if (!run_wide(*wide,
                    false,
                    true,
                    true,
                    depth,
                    "\"depth_png\":true,\"depth_strength\":0.06",
                    .7,
                    false,
                    "wide-material-depth-p050",
                    planet::Layout::Monitor)) {
                std::fprintf(stderr, "wide Planet material-depth check failed\n");
                return 1;
            }
            WideSceneConfig alternate{};
            alternate.depth_strength = .06F;
            alternate.elevation = .55F;
            alternate.fade = .45F;
            alternate.rotation_limit = 1.2F;
            if (!run_wide(*wide,
                    false,
                    true,
                    true,
                    alternate,
                    "\"star_density\":0.9,\"star_parallax\":1.7,\"atmosphere_intensity\":0.85,"
                    "\"atmosphere_thickness\":0.18,\"light_direction\":[0.7,-0.25,0.45],"
                    "\"night_brightness\":0.12,\"indirect_brightness\":0.55,\"cloud_coverage\":0."
                    "82,\"cloud_opacity\":0.55,\"cloud_speed\":0.35,\"depth_strength\":0.06",
                    .45,
                    false,
                    "wide-material-alternate-p050",
                    planet::Layout::SolarSystem)) {
                std::fprintf(stderr, "wide Planet material-alternate check failed\n");
                return 1;
            }
            for (int quality = 0; quality < 2; ++quality) {
                if (!run_wide(*wide,
                        false,
                        true,
                        true,
                        {},
                        "\"sampling_quality\":" + std::to_string(quality))) {
                    std::fprintf(stderr, "wide Planet sampling quality=%d check failed\n", quality);
                    return 1;
                }
            }
        }
    }
    std::puts(
        "focused and wide Planet packages passed golden, endpoint, toggle, reversal, and replay "
        "checks");
    return 0;
}
