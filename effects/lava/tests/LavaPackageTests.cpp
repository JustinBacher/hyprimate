#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl32.h>

#include "Check.hpp"
#include "GlHarness.hpp"
#include "GoldenImage.hpp"
#include "gl/ContextOwnerState.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "workspace/WorkspaceTransition.hpp"

#ifndef HYPRIMATE_LAVA_GOLDEN_DIR
#error HYPRIMATE_LAVA_GOLDEN_DIR must name the lava golden directory
#endif

namespace {
    using hyprimate::shader::Package;
    using hyprimate::shader::ValueType;
    using hyprimate::shader::WorkspaceView;
    using hyprimate::workspace::Direction;

    constexpr int WIDTH = 128;
    constexpr int HEIGHT = 96;
    constexpr std::array<double, 6> PHASES{0.0, 0.19, 0.43, 0.71, 0.986, 1.0};
    constexpr std::size_t MODE_COUNT = 2;
    constexpr std::size_t VARIANT_COUNT = 4;
    constexpr std::size_t DIRECTION_COUNT = 2;
    using Pixels = std::vector<unsigned char>;
    using DirectionImages = std::array<Pixels, DIRECTION_COUNT>;
    using VariantImages = std::array<DirectionImages, VARIANT_COUNT>;
    using ModeImages = std::array<VariantImages, MODE_COUNT>;

    auto resolver(const char *name) -> hyprimate::shader::GlProc {
        return eglGetProcAddress(name);
    }

    struct ExpectedDefaults {
        std::array<float, 4> sharedA{};
        std::array<float, 4> sharedB{};
        std::array<float, 4> specialA{};
        std::array<float, 2> specialB{};
    };

    ExpectedDefaults expected_defaults(int variant) {
        ExpectedDefaults expected{};
        expected.sharedA = {0.72F, 0.80F, 0.68F, 0.55F};
        expected.sharedB = {0.75F, 0.35F, 0.15F, 0.08F};
        switch (variant) {
            case 0:
                expected.specialA = {0.45F, 0.40F, 0.30F, 0.F};
                break;
            case 1:
                expected.specialA = {0.75F, 0.28F, 0.12F, 0.80F};
                break;
            case 2:
                expected.specialA = {0.65F, 0.50F, 0.40F, 0.55F};
                break;
            case 3:
                expected.specialA = {0.55F, 0.70F, 0.60F, 0.35F};
                expected.specialB = {0.25F, 0.45F};
                break;
            default:
                break;
        }
        return expected;
    }

    Pixels read_output(GLuint fbo, int width, int height) {
        Pixels pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return pixels;
    }

    struct Capture {
        Pixels composite;
        Pixels before_windows;
        Pixels after_windows;
        Pixels after_shell;
    };

    void over(Pixels &image,
        std::size_t offset,
        const std::array<unsigned char, 3> &color,
        unsigned char coverage) {
        const unsigned inverse = 255U - coverage;
        for (std::size_t channel = 0; channel != 3; ++channel) {
            const unsigned oldValue = image[offset + channel];
            const unsigned newValue = color[channel];
            image[offset + channel] = static_cast<unsigned char>(
                (oldValue * inverse + newValue * coverage + 127U) / 255U);
        }
        const unsigned oldCoverage = image[offset + 3];
        image[offset + 3] =
            static_cast<unsigned char>(coverage + (oldCoverage * inverse + 127U) / 255U);
    }

    Capture make_capture(bool destination, int width = WIDTH, int height = HEIGHT) {
        Capture capture;
        const std::size_t byteCount =
            static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
        capture.before_windows.resize(byteCount);
        capture.after_windows.resize(byteCount);
        for (int y = 0; y != height; ++y) {
            for (int x = 0; x != width; ++x) {
                const std::size_t offset = (static_cast<std::size_t>(y) * width + x) * 4;
                capture.before_windows[offset] = static_cast<unsigned char>(
                    24 + ((x * (destination ? 3 : 7) + y * 5 + (destination ? 31 : 11)) % 71));
                capture.before_windows[offset + 1] = static_cast<unsigned char>(
                    29 + ((x * 2 + y * (destination ? 9 : 3) + (destination ? 17 : 43)) % 67));
                capture.before_windows[offset + 2] = static_cast<unsigned char>(
                    36 + ((x * (destination ? 5 : 4) + y * 7 + (destination ? 53 : 19)) % 61));
                capture.before_windows[offset + 3] = 255;
                std::copy_n(capture.before_windows.data() + offset,
                    3,
                    capture.after_windows.data() + offset);
                capture.after_windows[offset + 3] = 0;
            }
        }

        const int left = destination ? width * 37 / WIDTH : width * 17 / WIDTH;
        const int right = destination ? width * 111 / WIDTH : width * 83 / WIDTH;
        const int top = destination ? height * 12 / HEIGHT : height * 19 / HEIGHT;
        const int bottom = destination ? height * 68 / HEIGHT : height * 73 / HEIGHT;
        const int secondLeft = destination ? width * 13 / WIDTH : width * 57 / WIDTH;
        const int secondRight = destination ? width * 61 / WIDTH : width * 104 / WIDTH;
        const int secondTop = destination ? height * 47 / HEIGHT : height * 39 / HEIGHT;
        const int secondBottom = destination ? height * 85 / HEIGHT : height * 82 / HEIGHT;
        for (int y = 0; y != height; ++y) {
            for (int x = 0; x != width; ++x) {
                const std::size_t offset = (static_cast<std::size_t>(y) * width + x) * 4;
                const bool firstWindow = x >= left && x < right && y >= top && y < bottom &&
                                         !(x == left + 12 && y > top + 5 && y < bottom - 4);
                if (firstWindow) {
                    const std::array<unsigned char, 3> dark{
                        static_cast<unsigned char>(8 + ((x + y) % 9)),
                        static_cast<unsigned char>(11 + ((2 * x + y) % 11)),
                        static_cast<unsigned char>(15 + ((x + 3 * y) % 13))};
                    over(capture.after_windows, offset, dark, 188);
                    if (y == top + 2 || x == left + 1) {
                        over(capture.after_windows, offset, {51, 43, 36}, 164);
                    }
                }
                const bool secondWindow =
                    x >= secondLeft && x < secondRight && y >= secondTop && y < secondBottom &&
                    (x < secondLeft + 29 || y < secondTop + 14 || (x + y) % 7 != 0);
                if (secondWindow) {
                    const std::array<unsigned char, 3> dark{
                        16, 20, static_cast<unsigned char>(26 + ((x + y) % 8))};
                    over(capture.after_windows, offset, dark, 137);
                }
            }
        }

        capture.after_shell = capture.after_windows;
        for (std::size_t offset = 3; offset < capture.after_shell.size(); offset += 4) {
            capture.after_shell[offset] = 0;
        }
        const int shieldY = destination ? height * 48 / HEIGHT : height * 31 / HEIGHT;
        const int shieldLeft = destination ? width * 22 / WIDTH : width * 12 / WIDTH;
        const int shieldRight = destination ? width * 116 / WIDTH : width * 94 / WIDTH;
        for (int x = shieldLeft; x < shieldRight; ++x) {
            const std::size_t offset = (static_cast<std::size_t>(shieldY) * width + x) * 4;
            over(capture.after_shell, offset, {198, 164, 91}, 255);
        }
        const int shellLeft = destination ? width * 77 / WIDTH : width * 36 / WIDTH;
        const int shellTop = destination ? height * 20 / HEIGHT : height * 51 / HEIGHT;
        const int shellW = std::max(4, width * 12 / WIDTH);
        const int shellH = std::max(4, height * 9 / HEIGHT);
        for (int y = shellTop; y < std::min(height, shellTop + shellH); ++y) {
            for (int x = shellLeft; x < std::min(width, shellLeft + shellW); ++x) {
                const std::size_t offset = (static_cast<std::size_t>(y) * width + x) * 4;
                over(capture.after_shell, offset, {92, 137, 174}, 178);
            }
        }

        capture.composite = capture.after_shell;
        for (std::size_t offset = 3; offset < capture.composite.size(); offset += 4) {
            capture.composite[offset] = 255;
        }
        return capture;
    }

    GLuint make_texture(const Pixels &pixels, int width = WIDTH, int height = HEIGHT) {
        GLuint texture = 0;
        glGenTextures(1, &texture);
        if (texture == 0) return 0;
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return texture;
    }

    class WorkspacePair {
      public:
        explicit WorkspacePair(int width = WIDTH, int height = HEIGHT)
            : width(width),
              height(height),
              source(make_capture(false, width, height)),
              destination(make_capture(true, width, height)) {
            upload(false, source);
            upload(true, destination);
        }
        WorkspacePair(const WorkspacePair &) = delete;
        WorkspacePair &operator=(const WorkspacePair &) = delete;
        ~WorkspacePair() {
            glDeleteTextures(static_cast<GLsizei>(textures.size()), textures.data());
        }

        GLuint view(bool is_destination, WorkspaceView kind) const {
            return textures[hyprimate::shader::workspace_view_index(is_destination, kind)];
        }

        hyprimate::shader::Source shader_source() const {
            return {.width = static_cast<unsigned>(width),
                .height = static_cast<unsigned>(height),
                .workspace_views = textures};
        }

        const Capture &capture(bool is_destination) const {
            return is_destination ? destination : source;
        }

      private:
        void upload(bool is_destination, const Capture &capture) {
            const std::array<const Pixels *, 4> images{&capture.composite,
                &capture.before_windows,
                &capture.after_windows,
                &capture.after_shell};
            constexpr std::array views{WorkspaceView::Composite,
                WorkspaceView::BeforeWindows,
                WorkspaceView::AfterWindows,
                WorkspaceView::AfterShell};
            for (std::size_t i = 0; i != views.size(); ++i) {
                const auto index =
                    hyprimate::shader::workspace_view_index(is_destination, views[i]);
                textures[index] = make_texture(*images[i], width, height);
                CHECK(textures[index] != 0);
            }
        }

      public:
        int width = WIDTH;
        int height = HEIGHT;
        Capture source;
        Capture destination;
        std::array<GLuint, hyprimate::shader::WORKSPACE_VIEW_COUNT> textures{};
    };

    class Target {
      public:
        explicit Target(int width = WIDTH, int height = HEIGHT) : width(width), height(height) {
            const Pixels blank(static_cast<std::size_t>(width) * height * 4, 0);
            texture = make_texture(blank, width, height);
            glGenFramebuffers(1, &framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            CHECK(texture != 0);
            CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        }
        Target(const Target &) = delete;
        Target &operator=(const Target &) = delete;
        ~Target() {
            glDeleteFramebuffers(1, &framebuffer);
            glDeleteTextures(1, &texture);
        }

        hyprimate::shader::Target shader_target() const {
            return {.framebuffer = framebuffer,
                .texture = texture,
                .width = static_cast<unsigned>(width),
                .height = static_cast<unsigned>(height)};
        }

        int width = WIDTH;
        int height = HEIGHT;
        GLuint texture = 0;
        GLuint framebuffer = 0;
    };

    bool check_material_parameters(
        const Package &package, const hyprimate::shader::Values &values, int variant) {
        const ExpectedDefaults material = expected_defaults(variant);
        bool matched = true;
        const auto checkFloat = [&](std::string_view name, float expected) {
            const auto parameter = std::find_if(package.parameters.begin(),
                package.parameters.end(),
                [&](const auto &item) { return item.name == name; });
            if (parameter == package.parameters.end() ||
                values.size() != package.parameters.size()) {
                matched = false;
                CHECK(false);
                return;
            }
            const auto index = static_cast<std::size_t>(parameter - package.parameters.begin());
            CHECK(values[index].type == ValueType::Float);
            CHECK(std::abs(values[index].numbers[0] - expected) < 0.000001F);
        };
        const auto variantParameter = std::find_if(package.parameters.begin(),
            package.parameters.end(),
            [](const auto &item) { return item.name == "variant"; });
        if (variantParameter == package.parameters.end() ||
            values.size() != package.parameters.size()) {
            CHECK(false);
            return false;
        }
        const auto variantIndex =
            static_cast<std::size_t>(variantParameter - package.parameters.begin());
        CHECK(values[variantIndex].type == ValueType::Int);
        CHECK(values[variantIndex].integer == variant);
        const std::array<std::pair<std::string_view, float>, 8> common{
            {{"viscosity", material.sharedA[0]},
                {"cooling_rate", material.sharedA[1]},
                {"crust_amount", material.sharedA[2]},
                {"glow_intensity", material.sharedA[3]},
                {"detail_preservation", material.sharedB[0]},
                {"trail_smear", material.sharedB[1]},
                {"edge_drip", material.sharedB[2]},
                {"ash_amount", material.sharedB[3]}}};
        for (const auto &[name, expected] : common) {
            checkFloat(name, expected);
        }
        constexpr std::array<std::array<std::string_view, 4>, 4> specialNames{{
            {{"cooling_flow_leading_bulge",
                "cooling_flow_trailing_stretch",
                "cooling_flow_molten_turbulence",
                ""}},
            {{"basalt_flow_crust_thickness",
                "basalt_flow_fissure_width",
                "basalt_flow_ember_visibility",
                "basalt_flow_mass_density"}},
            {{"pahoehoe_rope_strength",
                "pahoehoe_fold_scale",
                "pahoehoe_ripple_speed",
                "pahoehoe_surface_roll"}},
            {{"crust_plates_plate_size",
                "crust_plates_plate_rigidity",
                "crust_plates_seam_glow",
                "crust_plates_plate_drift"}},
        }};
        for (std::size_t i = 0; i < specialNames[static_cast<std::size_t>(variant)].size(); ++i) {
            const auto name = specialNames[static_cast<std::size_t>(variant)][i];
            if (!name.empty()) {
                checkFloat(name, material.specialA[i]);
            }
        }
        if (variant == 3) {
            checkFloat("crust_plates_plate_compression", material.specialB[0]);
            checkFloat("crust_plates_submelt_visibility", material.specialB[1]);
        }
        return matched;
    }

    bool prepare_instance(const Package &package,
        int variant,
        hyprimate::shader::Program &program,
        hyprimate::shader::Instance &instance,
        std::string &error,
        std::string_view extra_overrides = {},
        int width = WIDTH,
        int height = HEIGHT) {
        std::string overrides = "{\"variant\":" + std::to_string(variant);
        if (!extra_overrides.empty()) {
            overrides += ',';
            overrides += extra_overrides;
        }
        overrides += '}';
        auto values = hyprimate::shader::parameter_values(package, overrides);
        if (!values) {
            std::fprintf(
                stderr, "Lava package parameter preparation failed: %s\n", values.error().c_str());
            CHECK(false);
            return false;
        }
        if (extra_overrides.empty()) {
            CHECK(check_material_parameters(package, *values, variant));
        }
        if (!program.initialize(package, std::move(*values), error, resolver)) {
            std::fprintf(stderr, "Lava package program initialization failed: %s\n", error.c_str());
            CHECK(false);
            return false;
        }
        if (!instance.initialize(
                program, static_cast<unsigned>(width), static_cast<unsigned>(height), error)) {
            std::fprintf(
                stderr, "Lava package instance initialization failed: %s\n", error.c_str());
            CHECK(false);
            return false;
        }
        return true;
    }

    bool render_package(hyprimate::shader::Instance &instance,
        const WorkspacePair &pair,
        const Target &target,
        double progress,
        Direction direction,
        std::uint64_t tick,
        std::string &error) {
        const hyprimate::shader::Frame frame{.tick = tick,
            .event = hyprimate::shader::Event::Workspace,
            .progress = static_cast<float>(progress),
            .width = static_cast<float>(pair.width),
            .height = static_cast<float>(pair.height),
            .direction = direction == Direction::Forward ? 1.F : -1.F};
        instance.advance(frame);
        return instance.render(pair.shader_source(), target.shader_target(), true, error);
    }

    bool endpoint_matches(const Pixels &actual, const Pixels &expected_scene) {
        if (actual.size() != expected_scene.size()) return false;
        for (std::size_t offset = 0; offset < actual.size(); offset += 4) {
            if (actual[offset] != expected_scene[offset] ||
                actual[offset + 1] != expected_scene[offset + 1] ||
                actual[offset + 2] != expected_scene[offset + 2] || actual[offset + 3] != 255) {
                return false;
            }
        }
        return true;
    }

    bool opaque_alpha(const Pixels &image) {
        for (std::size_t offset = 3; offset < image.size(); offset += 4) {
            if (image[offset] != 255) return false;
        }
        return true;
    }

    std::size_t different_pixels(const Pixels &first, const Pixels &second, int threshold = 2) {
        if (first.size() != second.size()) return std::max(first.size(), second.size());
        std::size_t different = 0;
        for (std::size_t offset = 0; offset < first.size(); offset += 4) {
            const int delta = std::max({std::abs(static_cast<int>(first[offset]) - second[offset]),
                std::abs(static_cast<int>(first[offset + 1]) - second[offset + 1]),
                std::abs(static_cast<int>(first[offset + 2]) - second[offset + 2])});
            different += static_cast<std::size_t>(delta > threshold);
        }
        return different;
    }

    double matching_fraction(const Pixels &first, const Pixels &second, int tolerance = 3) {
        if (first.size() != second.size() || first.empty()) return 0.0;
        std::size_t matched = 0;
        const std::size_t total = first.size() / 4;
        for (std::size_t offset = 0; offset < first.size(); offset += 4) {
            const int delta = std::max({std::abs(static_cast<int>(first[offset]) - second[offset]),
                std::abs(static_cast<int>(first[offset + 1]) - second[offset + 1]),
                std::abs(static_cast<int>(first[offset + 2]) - second[offset + 2])});
            matched += static_cast<std::size_t>(delta <= tolerance);
        }
        return static_cast<double>(matched) / static_cast<double>(total);
    }

    const char *golden_name(bool burn, int variant, Direction direction, std::size_t phase_index) {
        if (phase_index == 2 && direction == Direction::Forward) {
            static constexpr std::array<const char *, 4> meltNames{"melt_v0_fwd_043.png",
                "melt_v1_fwd_043.png",
                "melt_v2_fwd_043.png",
                "melt_v3_fwd_043.png"};
            static constexpr std::array<const char *, 4> burnNames{"burn_v0_fwd_043.png",
                "burn_v1_fwd_043.png",
                "burn_v2_fwd_043.png",
                "burn_v3_fwd_043.png"};
            return burn ? burnNames[static_cast<std::size_t>(variant)]
                        : meltNames[static_cast<std::size_t>(variant)];
        }
        if (phase_index == 2 && direction == Direction::Backward) {
            if (!burn && variant == 0) return "melt_v0_bwd_043.png";
            if (burn && variant == 3) return "burn_v3_bwd_043.png";
        }
        if (phase_index == 3 && direction == Direction::Forward) {
            if (!burn && variant == 1) return "melt_v1_fwd_071.png";
            if (burn && variant == 2) return "burn_v2_fwd_071.png";
        }
        return nullptr;
    }

    struct GlState {
        GLint read_framebuffer = 0;
        GLint draw_framebuffer = 0;
        GLint active_texture = 0;
        GLint program = 0;
        GLint vertex_array = 0;
        std::array<GLint, 4> viewport{};
        std::array<GLint, 6> textures{};
        std::array<GLint, 6> samplers{};
        std::array<GLboolean, 5> caps{};
        bool operator==(const GlState &) const = default;
    };

    GlState capture_gl_state() {
        GlState state{};
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &state.read_framebuffer);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &state.draw_framebuffer);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &state.active_texture);
        glGetIntegerv(GL_CURRENT_PROGRAM, &state.program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &state.vertex_array);
        glGetIntegerv(GL_VIEWPORT, state.viewport.data());
        for (int unit = 0; unit != 6; ++unit) {
            glActiveTexture(GL_TEXTURE0 + unit);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &state.textures[static_cast<std::size_t>(unit)]);
            glGetIntegerv(GL_SAMPLER_BINDING, &state.samplers[static_cast<std::size_t>(unit)]);
        }
        glActiveTexture(static_cast<GLenum>(state.active_texture));
        constexpr std::array<GLenum, 5> caps{
            GL_BLEND, GL_CULL_FACE, GL_DEPTH_TEST, GL_SCISSOR_TEST, GL_STENCIL_TEST};
        for (std::size_t i = 0; i < caps.size(); ++i) {
            state.caps[i] = glIsEnabled(caps[i]);
        }
        return state;
    }

    bool verify_gl_state_restore(
        const Package &package, const WorkspacePair &pair, const Target &target) {
        hyprimate::shader::Program program;
        hyprimate::shader::Instance instance;
        std::string error;
        if (!prepare_instance(package, 3, program, instance, error)) return false;

        GLuint vao = 0;
        glGenVertexArrays(1, &vao);
        const GLuint dummyProgram =
            gl_harness::build_program("#version 300 es\nvoid main(){gl_Position=vec4(0.0);}",
                "#version 300 es\nprecision mediump float; out vec4 c; void main(){c=vec4(1.0);}");
        CHECK(vao != 0 && dummyProgram != 0);
        const Target extraRead;
        const Target extraDraw;

        glUseProgram(dummyProgram);
        glBindVertexArray(vao);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, extraRead.framebuffer);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, extraDraw.framebuffer);
        for (int unit = 0; unit != 6; ++unit) {
            glActiveTexture(GL_TEXTURE0 + unit);
            glBindTexture(GL_TEXTURE_2D, pair.textures[static_cast<std::size_t>(unit)]);
        }
        glActiveTexture(GL_TEXTURE2);
        glViewport(5, 7, 33, 29);
        glEnable(GL_BLEND);
        glEnable(GL_CULL_FACE);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_SCISSOR_TEST);
        glEnable(GL_STENCIL_TEST);
        const GlState before = capture_gl_state();

        const bool rendered =
            render_package(instance, pair, target, 0.43, Direction::Forward, 1, error);
        CHECK(rendered);
        CHECK(capture_gl_state() == before);

        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_STENCIL_TEST);
        glViewport(0, 0, WIDTH, HEIGHT);
        glUseProgram(0);
        glBindVertexArray(0);
        glActiveTexture(GL_TEXTURE0);
        glDeleteProgram(dummyProgram);
        glDeleteVertexArrays(1, &vao);
        return rendered && glGetError() == GL_NO_ERROR;
    }

    bool verify_package_suite(const std::array<Package, MODE_COUNT> &packages,
        const WorkspacePair &pair,
        const Target &target,
        bool software_renderer,
        bool update_golden) {
        constexpr std::size_t witnessPhase = 2;
        ModeImages witnesses{};
        bool valid = true;

        for (std::size_t mode = 0; mode != MODE_COUNT; ++mode) {
            const bool burn = mode != 0;
            for (int variant = 0; variant != static_cast<int>(VARIANT_COUNT); ++variant) {
                hyprimate::shader::Program program;
                hyprimate::shader::Instance instance;
                std::string error;
                if (!prepare_instance(packages[mode], variant, program, instance, error)) {
                    valid = false;
                    continue;
                }
                for (std::size_t direction_index = 0; direction_index != DIRECTION_COUNT;
                    ++direction_index) {
                    const Direction direction =
                        direction_index == 0 ? Direction::Forward : Direction::Backward;
                    for (std::size_t phase_index = 0; phase_index != PHASES.size(); ++phase_index) {
                        const double progress = PHASES[phase_index];
                        if (!render_package(instance,
                                pair,
                                target,
                                progress,
                                direction,
                                static_cast<std::uint64_t>(
                                    1 + direction_index * PHASES.size() + phase_index),
                                error)) {
                            std::fprintf(stderr,
                                "Lava package render failed mode=%s variant=%d direction=%s "
                                "progress=%.3f: %s\n",
                                burn ? "burn" : "melt",
                                variant,
                                direction == Direction::Forward ? "forward" : "backward",
                                progress,
                                error.c_str());
                            CHECK(false);
                            valid = false;
                            continue;
                        }
                        Pixels candidate = read_output(target.framebuffer, WIDTH, HEIGHT);
                        CHECK(opaque_alpha(candidate));
                        if (progress == 0.0 || progress == 1.0) {
                            const bool destination = progress == 1.0;
                            const Pixels &expected = burn ? pair.capture(destination).after_shell
                                                          : pair.capture(destination).composite;
                            CHECK(endpoint_matches(candidate, expected));
                        } else if (progress >= 0.98) {
                            const Pixels &expected = burn ? pair.capture(true).after_shell
                                                          : pair.capture(true).composite;
                            CHECK(matching_fraction(candidate, expected) >= 0.95);
                        } else {
                            CHECK(different_pixels(candidate, pair.capture(false).composite) > 32);
                            CHECK(different_pixels(candidate, pair.capture(true).composite) > 32);
                        }
                        if (const char *golden =
                                golden_name(burn, variant, direction, phase_index)) {
                            const std::filesystem::path goldenPath =
                                std::filesystem::path(HYPRIMATE_LAVA_GOLDEN_DIR) / golden;
                            // Goldens are generated on deterministic Mesa llvmpipe (GLES 3.0).
                            // Software renderers match near-bit-exact; hardware GPUs (measured on
                            // NVIDIA GLES 3.2: mean 0.08-0.11, max 19-34 on <1.5% steep procedural
                            // crack/seam pixels) allow bounded seam sensitivity while guarding
                            // global fidelity and exact opaque alpha.
                            const golden_image::Tolerance tolerance =
                                software_renderer ? golden_image::Tolerance{.max_delta = 1,
                                                        .mean_delta = 0.01,
                                                        .outlier_threshold = 1,
                                                        .max_outliers = 0,
                                                        .exact_alpha = true}
                                                  : golden_image::Tolerance{.max_delta = 48,
                                                        .mean_delta = 0.30,
                                                        .outlier_threshold = 4,
                                                        .max_outliers = 240,
                                                        .exact_alpha = true};
                            CHECK(golden_image::verify_or_update(goldenPath,
                                WIDTH,
                                HEIGHT,
                                candidate.data(),
                                tolerance,
                                update_golden,
                                golden));
                        }
                        if (phase_index == witnessPhase) {
                            witnesses[mode][static_cast<std::size_t>(variant)][direction_index] =
                                std::move(candidate);
                        }
                    }
                }

                // Stateless retrace: advancing to 0.82 then back to 0.31 reproduces the exact
                // frame.
                CHECK(render_package(instance, pair, target, 0.31, Direction::Forward, 100, error));
                const Pixels first031 = read_output(target.framebuffer, WIDTH, HEIGHT);
                CHECK(render_package(instance, pair, target, 0.82, Direction::Forward, 101, error));
                const Pixels mid082 = read_output(target.framebuffer, WIDTH, HEIGHT);
                CHECK(render_package(instance, pair, target, 0.31, Direction::Forward, 102, error));
                const Pixels retraced031 = read_output(target.framebuffer, WIDTH, HEIGHT);
                CHECK(retraced031 == first031);
                CHECK(different_pixels(first031, mid082) > 32);
            }
        }

        // Mode separation, direction separation, and pairwise variant morphology distinction.
        for (std::size_t variant = 0; variant != VARIANT_COUNT; ++variant) {
            for (std::size_t direction = 0; direction != DIRECTION_COUNT; ++direction) {
                CHECK(different_pixels(
                          witnesses[0][variant][direction], witnesses[1][variant][direction]) > 32);
            }
            CHECK(different_pixels(witnesses[0][variant][0], witnesses[0][variant][1]) > 32);
            CHECK(different_pixels(witnesses[1][variant][0], witnesses[1][variant][1]) > 32);
        }
        for (std::size_t mode = 0; mode != MODE_COUNT; ++mode) {
            for (std::size_t first = 0; first != VARIANT_COUNT; ++first) {
                for (std::size_t second = first + 1; second != VARIANT_COUNT; ++second) {
                    CHECK(different_pixels(witnesses[mode][first][0], witnesses[mode][second][0]) >
                          96);
                }
            }
        }

        // Control-parameter sensitivity across shared and variant-specific parameters.
        struct ControlCase {
            std::size_t mode;
            int variant;
            std::string_view override_json;
        };
        constexpr std::array<ControlCase, 5> controlCases{{
            {0, 0, "\"glow_intensity\":0.05,\"crust_amount\":0.95"},
            {0, 1, "\"basalt_flow_crust_thickness\":0.15,\"basalt_flow_fissure_width\":0.85"},
            {0, 2, "\"pahoehoe_rope_strength\":0.10,\"pahoehoe_fold_scale\":0.95"},
            {1, 3, "\"crust_plates_plate_size\":0.15,\"crust_plates_seam_glow\":0.95"},
            {1, 0, "\"viscosity\":0.15,\"cooling_rate\":0.15"},
        }};
        for (const auto &control : controlCases) {
            hyprimate::shader::Program program;
            hyprimate::shader::Instance instance;
            std::string error;
            if (!prepare_instance(packages[control.mode],
                    control.variant,
                    program,
                    instance,
                    error,
                    control.override_json)) {
                valid = false;
                continue;
            }
            CHECK(render_package(instance, pair, target, 0.43, Direction::Forward, 1, error));
            const Pixels altered = read_output(target.framebuffer, WIDTH, HEIGHT);
            CHECK(opaque_alpha(altered));
            CHECK(different_pixels(altered,
                      witnesses[control.mode][static_cast<std::size_t>(control.variant)][0]) > 32);
        }

        // Aspect-ratio independence across wide, tall, and square targets.
        constexpr std::array<std::array<int, 2>, 3> aspectSizes{{
            {160, 64},
            {80, 128},
            {96, 96},
        }};
        for (const auto &extent : aspectSizes) {
            const int w = extent[0];
            const int h = extent[1];
            const WorkspacePair sizedPair(w, h);
            const Target sizedTarget(w, h);
            hyprimate::shader::Program program;
            hyprimate::shader::Instance instance;
            std::string error;
            if (!prepare_instance(packages[0], 2, program, instance, error, {}, w, h)) {
                valid = false;
                continue;
            }
            CHECK(render_package(
                instance, sizedPair, sizedTarget, 0.48, Direction::Forward, 1, error));
            const Pixels interior = read_output(sizedTarget.framebuffer, w, h);
            CHECK(opaque_alpha(interior));
            CHECK(different_pixels(interior, sizedPair.source.composite) >
                  static_cast<std::size_t>(w * h / 12));
        }

        // GL state preservation for both melt and burn-up passes.
        valid &= verify_gl_state_restore(packages[0], pair, target);
        valid &= verify_gl_state_restore(packages[1], pair, target);
        return valid && glGetError() == GL_NO_ERROR;
    }

    bool load_package(const char *path, Package &package) {
        auto loaded = hyprimate::shader::load_package(path);
        if (!loaded) {
            std::fprintf(stderr, "cannot load Lava package %s: %s\n", path, loaded.error().c_str());
            CHECK(false);
            return false;
        }
        package = std::move(*loaded);
        return true;
    }

    bool context_recreation(const std::array<Package, MODE_COUNT> &packages) {
        using hyprimate::gl::ContextOwnerState;
        using hyprimate::gl::EglContextId;
        using hyprimate::gl::detail::classify_context_owner;
        const EGLDisplay display = eglGetCurrentDisplay();
        const EGLContext caller = eglGetCurrentContext();
        const EGLSurface draw = eglGetCurrentSurface(EGL_DRAW);
        const EGLSurface read = eglGetCurrentSurface(EGL_READ);
        EGLint config_id = 0, count = 0;
        EGLConfig config{};
        if (!eglQueryContext(display, caller, EGL_CONFIG_ID, &config_id)) return false;
        const std::array filter{EGL_CONFIG_ID, config_id, EGL_NONE};
        if (!eglChooseConfig(display, filter.data(), &config, 1, &count) || count != 1)
            return false;
        const std::array attrs{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        EGLContext old_context = eglCreateContext(display, config, EGL_NO_CONTEXT, attrs.data());
        const EGLContext replacement =
            eglCreateContext(display, config, EGL_NO_CONTEXT, attrs.data());
        if (old_context == EGL_NO_CONTEXT || replacement == EGL_NO_CONTEXT) {
            if (old_context != EGL_NO_CONTEXT) eglDestroyContext(display, old_context);
            if (replacement != EGL_NO_CONTEXT) eglDestroyContext(display, replacement);
            return false;
        }
        const bool exercised = [&] {
            if (!eglMakeCurrent(display, draw, read, old_context)) return false;
            hyprimate::shader::Program old_program;
            hyprimate::shader::Instance old_instance;
            std::string error;
            if (!prepare_instance(packages[0], 3, old_program, old_instance, error)) return false;
            {
                const WorkspacePair pair;
                const Target target;
                if (!render_package(old_instance, pair, target, 0.43, Direction::Forward, 1, error))
                    return false;
            }
            const EglContextId oldOwner{display, old_context};
            if (!eglMakeCurrent(display, draw, read, replacement)) return false;
            const EGLBoolean destroyed = eglDestroyContext(display, old_context);
            CHECK(destroyed == EGL_TRUE);
            if (destroyed) old_context = EGL_NO_CONTEXT;
            const EglContextId current{display, replacement};
            CHECK(classify_context_owner(oldOwner, current, false) == ContextOwnerState::Replaced);
            CHECK(!oldOwner.current());
            const WorkspacePair pair;
            const Target target;
            const Pixels sentinel = read_output(target.framebuffer, WIDTH, HEIGHT);
            const GLuint sentinelProgram = gl_harness::build_program(
                "#version 300 es\nvoid main(){gl_Position=vec4(0.0);}",
                "#version 300 es\nprecision mediump float; out vec4 c; void main(){c=vec4(1.0);}");
            GLuint sentinel_vao = 0;
            glGenVertexArrays(1, &sentinel_vao);
            glBindVertexArray(sentinel_vao);
            glBindVertexArray(0);
            CHECK(sentinelProgram != 0 && sentinel_vao != 0);
            old_instance.abandon();
            old_program.abandon();
            CHECK(glIsTexture(target.texture) == GL_TRUE);
            CHECK(glIsFramebuffer(target.framebuffer) == GL_TRUE);
            CHECK(glIsProgram(sentinelProgram) == GL_TRUE);
            CHECK(glIsVertexArray(sentinel_vao) == GL_TRUE);
            CHECK(read_output(target.framebuffer, WIDTH, HEIGHT) == sentinel);
            glDeleteVertexArrays(1, &sentinel_vao);
            glDeleteProgram(sentinelProgram);

            for (std::size_t mode = 0; mode != MODE_COUNT; ++mode) {
                const bool burn = mode != 0;
                hyprimate::shader::Program program;
                hyprimate::shader::Instance instance;
                if (!prepare_instance(packages[mode], 3, program, instance, error)) return false;
                for (std::size_t index = 0; index != 3; ++index) {
                    const double progress = std::array{0.0, 0.43, 1.0}[index];
                    if (!render_package(
                            instance, pair, target, progress, Direction::Forward, index + 1, error))
                        return false;
                    const Pixels candidate = read_output(target.framebuffer, WIDTH, HEIGHT);
                    CHECK(opaque_alpha(candidate));
                    if (index != 1) {
                        const auto &capture = pair.capture(index == 2);
                        CHECK(endpoint_matches(
                            candidate, burn ? capture.after_shell : capture.composite));
                    } else {
                        CHECK(different_pixels(candidate, pair.capture(false).composite) > 32);
                        CHECK(different_pixels(candidate, pair.capture(true).composite) > 32);
                    }
                }
            }
            return true;
        }();
        const bool restored = eglMakeCurrent(display, draw, read, caller) == EGL_TRUE;
        if (old_context != EGL_NO_CONTEXT) eglDestroyContext(display, old_context);
        const bool removed = eglDestroyContext(display, replacement) == EGL_TRUE;
        if (exercised && restored && removed && g_failures == 0)
            std::puts(
                "Lava offscreen unshared context recreation passed; not a compositor "
                "graphics-reset witness");
        return exercised && restored && removed;
    }

    int run(int argc, char *const *argv) {
        bool requireEs30 = false;
        bool recreate = false;
        bool updateGolden = false;
        if (argc < 3) {
            std::fprintf(stderr,
                "usage: lava-package-tests MELT.json BURN-UP.json "
                "[--package-only-es30|--require-es30|--context-recreate|--update-golden]\n");
            return 2;
        }
        for (int i = 3; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            if (arg == "--package-only-es30" || arg == "--require-es30") {
                requireEs30 = true;
            } else if (arg == "--context-recreate") {
                recreate = true;
            } else if (arg == "--update-golden") {
                updateGolden = true;
            } else {
                std::fprintf(stderr, "unknown option: %s\n", argv[i]);
                return 2;
            }
        }
        const gl_harness::CContext context(WIDTH, HEIGHT);
        if (!context.valid()) {
            std::fprintf(stderr, "could not create surfaceless GLES context\n");
            return 77;
        }
        GLint major = 0;
        GLint minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        const auto *rendererStr = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        const std::string_view rendererView = rendererStr != nullptr ? rendererStr : "";
        const bool softwareRenderer = rendererView.find("llvmpipe") != std::string_view::npos ||
                                      rendererView.find("softpipe") != std::string_view::npos;
        std::printf("Lava package tests: GLES %d.%d | %s\n", major, minor, rendererView.data());
        if (requireEs30 && (major != 3 || minor != 0)) {
            std::fprintf(stderr, "ES3.0 lane requires exactly GLES 3.0\n");
            return 1;
        }

        std::array<Package, MODE_COUNT> packages;
        if (!load_package(argv[1], packages[0]) || !load_package(argv[2], packages[1])) return 1;
        if (recreate) {
            return context_recreation(packages) && g_failures == 0 ? 0 : 1;
        }
        const WorkspacePair pair;
        const Target target;
        const bool passed =
            verify_package_suite(packages, pair, target, softwareRenderer, updateGolden);
        if (passed && g_failures == 0) {
            std::puts(
                "Lava packages verified across goldens, endpoints, variants, directions, "
                "retrace, controls, aspect ratios, and GL state preservation");
        }
        return passed && g_failures == 0 ? 0 : 1;
    }
}  // namespace

int main(int argc, char *const *argv) {
    return run(argc, argv);
}
