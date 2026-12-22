// Headless pixel tests for the same material and embedded shaders used by the plugin.
// EGL_PLATFORM=surfaceless selects Mesa's offscreen platform; no compositor is needed.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <numbers>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <GLES3/gl32.h>

#include "Check.hpp"
#include "GlAllocationFault.hpp"
#include "GlHarness.hpp"
#include "bubble_shaders_generated.hpp"
#include "shared/Core.hpp"
#include "window/bubble/Bubble.hpp"
#include "window/bubble/BubbleCurl.hpp"
#include "window/bubble/BubbleMaterial.hpp"
#include "window/bubble/BubbleMotion.hpp"
#include "window/bubble/BubblePackage.hpp"

namespace {
    static_assert(!std::is_copy_constructible_v<CBubbleMaterial>);
    static_assert(!std::is_copy_assignable_v<CBubbleMaterial>);
    static_assert(!std::is_move_constructible_v<CBubbleMaterial>);
    static_assert(!std::is_move_assignable_v<CBubbleMaterial>);

    constexpr int WIDTH = 256, HEIGHT = 256;
    using Pixel = std::array<unsigned char, 4>;
    using Image = std::vector<Pixel>;

    std::filesystem::path capture_dir;

    // PAM rows are top-to-bottom; glReadPixels returns bottom-to-top RGBA8 rows.
    void capture(const std::string &name, const Image &image) {
        if (capture_dir.empty()) {
            return;
        }
        const auto path = capture_dir / (name + ".pam");
        std::FILE *const file = std::fopen(path.string().c_str(), "wb");
        if (file == nullptr) {
            std::perror(path.string().c_str());
            ++g_failures;
            return;
        }
        bool ok = std::fprintf(file,
                      "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\n"
                      "TUPLTYPE RGB_ALPHA\nENDHDR\n",
                      WIDTH,
                      HEIGHT) > 0;
        for (int row = HEIGHT - 1; row >= 0; --row) {
            ok &= std::fwrite(image.data() + row * WIDTH, sizeof(Pixel), WIDTH, file) == WIDTH;
        }
        ok &= std::fclose(file) == 0;
        if (!ok) {
            std::fprintf(stderr, "Cannot write capture %s\n", path.string().c_str());
            ++g_failures;
        }
        CHECK(std::any_of(
            image.begin(), image.end(), [](const Pixel &pixel) { return pixel[3] != 0; }));
    }

    struct TexturePair {
        GLuint image;
        GLuint backdrop;
    };

    GLuint texture(const Image &pixels) {
        GLuint texture_id = 0;
        glGenTextures(1, &texture_id);
        glBindTexture(GL_TEXTURE_2D, texture_id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return texture_id;
    }

    struct Fixture {
        CBubbleMaterial material;
        SBubblePrograms programs{};
        GLuint window = 0, other_window = 0, scene = 0, black = 0;

        Fixture() {
            Image content(static_cast<std::size_t>(WIDTH) * HEIGHT);
            Image alternative(static_cast<std::size_t>(WIDTH) * HEIGHT);
            Image background(static_cast<std::size_t>(WIDTH) * HEIGHT);
            Image dark(static_cast<std::size_t>(WIDTH) * HEIGHT);
            auto content_pixel = content.begin();
            auto alternative_pixel = alternative.begin();
            auto background_pixel = background.begin();
            auto dark_pixel = dark.begin();
            for (int row = 0; row < HEIGHT; ++row) {
                for (int col = 0; col < WIDTH; ++col) {
                    // A recognizable, asymmetric client image, distinct from the desktop.
                    *content_pixel++ = {
                        static_cast<unsigned char>(40 + (col / 4)),
                        30,
                        static_cast<unsigned char>(110 + (row / 4)),
                        255,
                    };
                    *alternative_pixel++ = {20, 120, 30, 255};
                    // Red increases to the right, green upwards, blue marks an off-centre window
                    // behind.
                    *background_pixel++ = {
                        static_cast<unsigned char>(25 + (col * 3 / 4)),
                        static_cast<unsigned char>(25 + (row * 3 / 4)),
                        static_cast<unsigned char>(col > 130 && row > 100 ? 210 : 20),
                        255,
                    };
                    *dark_pixel++ = {0, 0, 0, 255};
                }
            }
            window = texture(content);
            other_window = texture(alternative);
            scene = texture(background);
            black = texture(dark);
            if (window == 0U || other_window == 0U || scene == 0U || black == 0U) {
                std::fprintf(stderr, "Cannot create bubble material test textures\n");
                std::abort();
            }
            programs = {
                .membrane = gl_harness::build_program(
                    bubble_shader::VERTEX.data(), bubble_shader::FRAGMENT.data()),
                .curl = gl_harness::build_program(
                    bubble_shader::CURL_VERTEX.data(), bubble_shader::CURL_FRAGMENT.data()),
                .particles = gl_harness::build_program(
                    bubble_shader::PARTICLE_VERTEX.data(), bubble_shader::PARTICLE_FRAGMENT.data()),
                .film = gl_harness::build_program(
                    bubble_shader::FILM_VERTEX.data(), bubble_shader::FILM_FRAGMENT.data()),
                .micro = gl_harness::build_program(bubble_shader::MICROBUBBLE_VERTEX.data(),
                    bubble_shader::MICROBUBBLE_FRAGMENT.data()),
            };
            if (programs.membrane == 0U || programs.curl == 0U || programs.particles == 0U ||
                programs.film == 0U || programs.micro == 0U || !material.initialize(programs)) {
                std::fprintf(stderr, "Cannot initialize bubble material test fixture\n");
                std::abort();
            }
        }
        Fixture(const Fixture &) = delete;
        Fixture &operator=(const Fixture &) = delete;
        Fixture(Fixture &&) = delete;
        Fixture &operator=(Fixture &&) = delete;
        ~Fixture() {
            material.release();
            for (const GLuint program : {programs.membrane,
                     programs.curl,
                     programs.particles,
                     programs.film,
                     programs.micro}) {
                if (program != 0U) {
                    glDeleteProgram(program);
                }
            }
            const std::array<GLuint, 4> textures{window, other_window, scene, black};
            glDeleteTextures(4, textures.data());
        }
        Image render(const hyprimate::BubbleFrame &frame,
            TexturePair textures,
            hyprimate::Vec2 pos,
            hyprimate::Vec2 size) {
            SBubbleTarget const target{
                .canvas = {.x = WIDTH, .y = HEIGHT},
                .origin = {.x = 0, .y = 0},
                .source_pos = pos,
                .source_size = size,
            };
            SBubbleImages images{};
            images.window = textures.image;
            images.texture_origin = {.x = 0, .y = 0};
            images.texture_size = {.x = WIDTH, .y = HEIGHT};
            images.wallpaper = textures.backdrop;
            // Frame unit coordinates map to the scene at the physical source position.
            images.wallpaper_origin = {.x = pos.x / WIDTH, .y = pos.y / HEIGHT};
            images.wallpaper_x = {.x = size.x / WIDTH, .y = 0};
            images.wallpaper_y = {.x = 0, .y = size.y / HEIGHT};
            images.wallpaper_pixel = {.x = 1.0 / WIDTH, .y = 1.0 / HEIGHT};
            glViewport(0, 0, WIDTH, HEIGHT);
            glDisable(GL_BLEND);
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
            material.draw_membranes(frame, target, images);
            Image result(static_cast<std::size_t>(WIDTH) * HEIGHT);
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, result.data());
            CHECK(glGetError() == GL_NO_ERROR);
            return result;
        }
    };

    int diff(const Pixel &first, const Pixel &second, int channel) {
        return static_cast<int>(first[channel]) - static_cast<int>(second[channel]);
    }
    const Pixel &at(const Image &image, int column, int row) {
        return image[(row * WIDTH) + column];
    }

    // Transform feedback observes the production-generated curl vertex shader directly. The
    // selected vertices exercise each tangent branch with fractional peel samples; the CPU peel
    // geometry supplies the independent reference.
    void test_curl_shader_geometry() {
        const GLuint vertexValue =
            gl_harness::detail::compile(GL_VERTEX_SHADER, bubble_shader::CURL_VERTEX.data());
        const GLuint fragment =
            gl_harness::detail::compile(GL_FRAGMENT_SHADER, bubble_shader::CURL_FRAGMENT.data());
        CHECK(vertexValue != 0 && fragment != 0);
        if (vertexValue == 0 || fragment == 0) {
            if (vertexValue != 0) glDeleteShader(vertexValue);
            if (fragment != 0) glDeleteShader(fragment);
            return;
        }
        const GLuint program = glCreateProgram();
        glAttachShader(program, vertexValue);
        glAttachShader(program, fragment);
        constexpr std::array<const GLchar *, 4> varyings{
            "gl_Position", "rootPoint", "materialPoint", "roll"};
        glTransformFeedbackVaryings(
            program, varyings.size(), varyings.data(), GL_INTERLEAVED_ATTRIBS);
        glLinkProgram(program);
        glDeleteShader(vertexValue);
        glDeleteShader(fragment);
        GLint linked_value = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked_value);
        CHECK(linked_value != 0);
        if (linked_value == 0) {
            std::array<char, 4096> log{};
            glGetProgramInfoLog(program, log.size(), nullptr, log.data());
            std::fprintf(stderr, "curl transform feedback program: %s\n", log.data());
            glDeleteProgram(program);
            return;
        }

        struct Capture {
            std::array<float, 4> clip;
            std::array<float, 2> root;
            std::array<float, 3> material;
            float roll;
        };
        GLuint vao = 0, buffer = 0, feedback = 0;
        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &buffer);
        glGenTransformFeedbacks(1, &feedback);
        glBindVertexArray(vao);
        glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, buffer);
        glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, sizeof(Capture), nullptr, GL_STREAM_READ);
        glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, feedback);
        glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, buffer);
        glUseProgram(program);
        const auto seT2 = [&](const char *name, float x, float y) {
            glUniform2f(glGetUniformLocation(program, name), x, y);
        };
        const auto seT3 = [&](const char *name, float x, float y, float z) {
            glUniform3f(glGetUniformLocation(program, name), x, y, z);
        };
        seT2("size", 400, 400);
        seT2("canvas", 400, 400);
        seT2("origin", 0, 0);
        seT2("sourcePos", 0, 0);
        seT2("sourceSize", 400, 400);
        glUniform1i(glGetUniformLocation(program, "sheetMode"), 1);
        glUniform1i(glGetUniformLocation(program, "sheetHole"), 0);
        seT3("pivot", 13, -17, 9);
        seT3("axis", 0, 0, 1);
        seT3("translation", 4, 5, -2);
        glUniform1f(glGetUniformLocation(program, "rotation"), .43F);
        glUniform1f(glGetUniformLocation(program, "shrink"), .67F);

        const auto close = [](double first, double second) {
            return std::abs(first - second) < 3e-4;
        };
        for (const bool spherical : {false, true}) {
            hyprimate::BubbleSurface surface{};
            surface.half_size = {.x = 200, .y = 180};
            surface.spherical = spherical;
            surface.aureole = .81;
            auto &hole = surface.holes[0];
            hole.centre = spherical ? hyprimate::Vec3{.x = .6, .y = .3, .z = std::sqrt(.55)}
                                    : hyprimate::Vec3{.x = 7, .y = -11, .z = 0};
            hole.radius = spherical ? .32 : 43;
            hole.amplitude = {.011, .007, .004, .002};
            hole.phase = {.4, 1.3, 2.2, -.7};
            glUniform2f(glGetUniformLocation(program, "sheet.halfSize"), 200, 180);
            glUniform1i(glGetUniformLocation(program, "sheet.spherical"), spherical);
            glUniform1f(glGetUniformLocation(program, "sheet.aureole"), .81F);
            seT3("sheet.holes[0].centre", hole.centre.x, hole.centre.y, hole.centre.z);
            glUniform1f(glGetUniformLocation(program, "sheet.holes[0].radius"), hole.radius);
            glUniform4f(glGetUniformLocation(program, "sheet.holes[0].amplitude"),
                hole.amplitude[0],
                hole.amplitude[1],
                hole.amplitude[2],
                hole.amplitude[3]);
            glUniform4f(glGetUniformLocation(program, "sheet.holes[0].phase"),
                hole.phase[0],
                hole.phase[1],
                hole.phase[2],
                hole.phase[3]);
            glEnable(GL_RASTERIZER_DISCARD);
            for (const int x : {7, 55}) {
                for (const int y : {4, 8}) {
                    const int vertex = ((x * 12) + y) * 6;
                    const double phi = (2 * std::numbers::pi * x) / 96;
                    const double fraction = static_cast<double>(y) / 12;
                    const auto cpu = hyprimate::bubble_peel_sample(surface, hole, phi, fraction);
                    const auto rootValue = hyprimate::bubble_peel_sample(surface, hole, phi, 0);
                    const double px = cpu.position.x - 13;
                    const double py = cpu.position.y + 17;
                    const double rotatedX = (px * std::cos(.43)) - (py * std::sin(.43));
                    const double rotatedY = (px * std::sin(.43)) + (py * std::cos(.43));
                    const double worldX = 13 + 4 + (.67 * rotatedX);
                    const double worldY = -17 + 5 + (.67 * rotatedY);
                    glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, buffer);
                    glBeginTransformFeedback(GL_POINTS);
                    glDrawArrays(GL_POINTS, vertex, 1);
                    glEndTransformFeedback();
                    Capture gpu{};
                    const auto *captured = static_cast<const Capture *>(glMapBufferRange(
                        GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(Capture), GL_MAP_READ_BIT));
                    CHECK(captured != nullptr);
                    if (captured != nullptr) {
                        gpu = *captured;
                        glUnmapBuffer(GL_TRANSFORM_FEEDBACK_BUFFER);
                    }
                    CHECK(close(gpu.clip[0], worldX / 200));
                    CHECK(close(gpu.clip[1], worldY / 200));
                    CHECK(close(gpu.root[0], rootValue.position.x));
                    CHECK(close(gpu.root[1], rootValue.position.y));
                    CHECK(close(gpu.roll, fraction));
                }
            }
        }
        glDisable(GL_RASTERIZER_DISCARD);
        glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, 0);
        glBindVertexArray(0);
        glDeleteTransformFeedbacks(1, &feedback);
        glDeleteBuffers(1, &buffer);
        glDeleteVertexArrays(1, &vao);
        glUseProgram(0);
        glDeleteProgram(program);
        CHECK(glGetError() == GL_NO_ERROR);
    }

    // The material must upload every generated sheet, including the last mask. Compare the
    // attached curl with and without that uploaded mask, keeping all other uniforms unchanged.
    void test_last_sheet_mask(Fixture &fixture) {
        hyprimate::BubbleFrame frame{};
        frame.size = {.x = 400, .y = 400};
        auto &surface = frame.window;
        surface.half_size = {.x = 200, .y = 200};
        surface.speed = 300;
        surface.hole_count = hyprimate::K_BUBBLE_HOLES;
        const double offset = std::sqrt(5000.0);
        surface.holes[0].centre = {0, -offset, 0};
        surface.holes[1].centre = {offset, 0, 0};
        surface.holes[2].centre = {0, offset, 0};
        surface.holes[3].centre = {-offset, 0, 0};
        for (std::size_t i = 0; i < surface.holes.size(); ++i) {
            auto &hole = surface.holes[i];
            const double phiValue = std::atan2(-hole.centre.y, -hole.centre.x);
            const double cornerPhi = std::atan2(-200 - hole.centre.y, -200 - hole.centre.x);
            const double delta =
                (i == 0 || i == 3) ? std::remainder(cornerPhi - phiValue, 2 * std::numbers::pi) : 0;
            for (std::size_t mode = 0; mode < hyprimate::K_BUBBLE_RIM_MODES.size(); ++mode) {
                const double half = hyprimate::K_BUBBLE_RIM_MODES[mode] * delta * .5;
                hole.phase[mode] = std::numbers::pi -
                                   (hyprimate::K_BUBBLE_RIM_MODES[mode] * phiValue) - half +
                                   (std::cos(half) < 0 ? std::numbers::pi : 0);
            }
        }
        surface.closing = true;
        surface.clock = 1;
        surface.aureole = 1;
        surface.visibility = 1;
        surface.content = 1;
        std::array<hyprimate::BubbleSheet, hyprimate::K_BUBBLE_MAX_SHEETS> sheets{};
        const auto count = hyprimate::bubble_sheets(surface, sheets);
        CHECK(count == sheets.size());
        if (count != sheets.size()) {
            return;
        }
        const auto &last = sheets.back();
        for (std::size_t i = 0; i < surface.holes.size(); ++i) {
            surface.holes[i].radius = last.radii[i];
            for (std::size_t mode = 0; mode < surface.holes[i].amplitude.size(); ++mode) {
                surface.holes[i].amplitude[mode] =
                    last.onsets[i] * (.014 - (.002 * static_cast<double>(mode)));
            }
        }
        const auto materialImage =
            fixture.render(frame, {fixture.window, fixture.scene}, {28, 28}, {200, 200});
        capture("holes-four-seventh-mask-detached", materialImage);
        const GLuint program = fixture.programs.curl;
        glUseProgram(program);
        const GLint maskCount = glGetUniformLocation(program, "maskCount");
        GLint uploaded_count = 0;
        glGetUniformiv(program, maskCount, &uploaded_count);
        CHECK(uploaded_count == static_cast<GLint>(sheets.size()));
        char name[32];
        std::snprintf(name, sizeof(name), "masks[%zu].domain", sheets.size() - 1);
        const GLint domainValue = glGetUniformLocation(program, name);
        std::snprintf(name, sizeof(name), "masks[%zu].radii", sheets.size() - 1);
        const GLint radiiValue = glGetUniformLocation(program, name);
        std::snprintf(name, sizeof(name), "masks[%zu].onsets", sheets.size() - 1);
        const GLint onsetsValue = glGetUniformLocation(program, name);
        CHECK(domainValue >= 0 && radiiValue >= 0 && onsetsValue >= 0);
        std::array<GLfloat, 4> domain{}, radii{}, onsets{};
        glGetUniformfv(program, domainValue, domain.data());
        glGetUniformfv(program, radiiValue, radii.data());
        glGetUniformfv(program, onsetsValue, onsets.data());
        CHECK(domain[0] == static_cast<float>(last.hole));
        CHECK(domain[1] == static_cast<float>(last.phi));
        CHECK(domain[2] == static_cast<float>(last.half_angle));
        for (std::size_t i = 0; i < radii.size(); ++i) {
            CHECK(radii[i] == static_cast<float>(last.radii[i]));
            CHECK(onsets[i] == static_cast<float>(last.onsets[i]));
        }
        // The material has already drawn the attached curl with its own mask count.
        // Overlay it once more unchanged, then repeat from the same material image with
        // only the final mask omitted. This isolates the last mask from ordinary overdraw.
        const auto overlay = [&]() {
            glUniform1f(glGetUniformLocation(program, "sheet.visibility"), 1);
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            glDrawArraysInstanced(
                GL_TRIANGLES, 0, 96 * 12 * 6, static_cast<GLsizei>(hyprimate::K_BUBBLE_HOLES));
            glDisable(GL_BLEND);
            Image pixels(static_cast<std::size_t>(WIDTH) * HEIGHT);
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            CHECK(glGetError() == GL_NO_ERROR);
            return pixels;
        };
        const auto with = overlay();
        const auto repeated =
            fixture.render(frame, {fixture.window, fixture.scene}, {28, 28}, {200, 200});
        CHECK(repeated == materialImage);
        glUseProgram(program);
        glUniform4f(radiiValue, 0, 0, 0, 0);
        const auto without = overlay();
        std::size_t removed = 0;
        for (std::size_t i = 0; i < without.size(); ++i) {
            if (without[i][3] > with[i][3]) {
                ++removed;
            }
        }
        CHECK(removed > 0);

        // A detached sheet keeps its birth-time rim, not its parent's later amplitudes.
        // Hide the attached surface so only the sheet geometry can affect these pixels.
        surface.visibility = 0;
        surface.rupture_visibility = 1;
        surface.clock = last.birth + std::min(.01, (1 - last.birth) * .25);
        for (auto &hole : surface.holes) hole.amplitude.fill(0);
        const auto detached =
            fixture.render(frame, {fixture.window, fixture.scene}, {28, 28}, {200, 200});
        CHECK(std::any_of(
            detached.begin(), detached.end(), [](const Pixel &pixel) { return pixel[3] != 0; }));
        for (auto &hole : surface.holes) hole.amplitude.fill(.15);
        const auto changedParent =
            fixture.render(frame, {fixture.window, fixture.scene}, {28, 28}, {200, 200});
        CHECK(changedParent == detached);
    }

    void test_allocation_retry(Fixture &fixture) {
        for (const auto [allocation, occurrence] :
            std::array{std::pair{gl_harness::Allocation::Buffer, 1U},
                std::pair{gl_harness::Allocation::Buffer, 2U},
                std::pair{gl_harness::Allocation::Texture2d, 1U}}) {
            CBubbleMaterial material;
            {
                const gl_harness::FailAllocation fail{allocation, occurrence};
                CHECK(!material.initialize(fixture.programs));
            }
            for (const GLuint program : {fixture.programs.membrane,
                     fixture.programs.curl,
                     fixture.programs.particles,
                     fixture.programs.film,
                     fixture.programs.micro}) {
                CHECK(glIsProgram(program) == GL_TRUE);
            }
            GLint previous_pbo = 0, previous_row_length = 0, previous_skip_pixels = 0,
                  previous_skip_rows = 0;
            glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &previous_pbo);
            glGetIntegerv(GL_UNPACK_ROW_LENGTH, &previous_row_length);
            glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &previous_skip_pixels);
            glGetIntegerv(GL_UNPACK_SKIP_ROWS, &previous_skip_rows);
            GLuint pbo = 0;
            glGenBuffers(1, &pbo);
            if (pbo == 0U) {
                std::fprintf(stderr, "Cannot create unpack test buffer\n");
                std::abort();
            }
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
            glBufferData(GL_PIXEL_UNPACK_BUFFER, 64, nullptr, GL_STATIC_DRAW);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 9);
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, 2);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 3);
            if (!material.initialize(fixture.programs)) {
                std::fprintf(stderr, "Bubble material retry failed\n");
                std::abort();
            }
            GLint restored = 0;
            glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &restored);
            CHECK(restored == static_cast<GLint>(pbo));
            glGetIntegerv(GL_UNPACK_ROW_LENGTH, &restored);
            CHECK(restored == 9);
            glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &restored);
            CHECK(restored == 2);
            glGetIntegerv(GL_UNPACK_SKIP_ROWS, &restored);
            CHECK(restored == 3);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(previous_pbo));
            glPixelStorei(GL_UNPACK_ROW_LENGTH, previous_row_length);
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, previous_skip_pixels);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, previous_skip_rows);
            glDeleteBuffers(1, &pbo);
            CHECK(!material.initialize({}));
            auto mismatch = fixture.programs;
            mismatch.membrane = mismatch.curl;
            CHECK(!material.initialize(mismatch));
            CHECK(material.initialize(fixture.programs));
            const SBubbleTarget target{.canvas = {.x = WIDTH, .y = HEIGHT},
                .origin = {.x = 0, .y = 0},
                .source_pos = {.x = 64, .y = 64},
                .source_size = {.x = 128, .y = 128}};
            const std::array particles{hyprimate::BubbleParticle{
                .centre = {.x = 0, .y = 0}, .radius = 15, .tail = {.x = 0, .y = 0}}};
            const std::array bubbles{hyprimate::BubbleMicro{
                .centre = {.x = 25, .y = 0}, .radius = 12, .growth = 1, .thickness = 450}};
            const auto render = [&](CBubbleMaterial &draw_material) {
                glViewport(0, 0, WIDTH, HEIGHT);
                glDisable(GL_BLEND);
                glClearColor(0, 0, 0, 0);
                glClear(GL_COLOR_BUFFER_BIT);
                draw_material.draw_particles(particles, {.x = 128, .y = 128}, target, false);
                draw_material.draw_microbubbles(bubbles, {.x = 128, .y = 128}, target);
                Image image(static_cast<std::size_t>(WIDTH) * HEIGHT);
                glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
                CHECK(glGetError() == GL_NO_ERROR);
                return image;
            };
            const auto baseline = render(fixture.material);
            CHECK(render(material) == baseline);
            CHECK(std::ranges::any_of(baseline, [](const Pixel &pixel) { return pixel[3] != 0; }));
            {
                const gl_harness::FailAllocation fail{gl_harness::Allocation::Buffer};
                CHECK(material.initialize(fixture.programs));
                CHECK(render(material) == baseline);
            }
            CHECK(render(material) == baseline);
            material.release();
            CHECK(render(fixture.material) == baseline);
        }
    }

    void test_settled(Fixture &fixture) {
        hyprimate::BubbleFrame frame{};
        frame.size = {.x = 120, .y = 80};
        frame.window.half_size = {.x = 60, .y = 40};
        frame.window.visibility = 1;
        frame.window.transparency = 1;
        const auto result = fixture.render(frame,
            {.image = fixture.window, .backdrop = fixture.scene},
            {.x = 50, .y = 70},
            frame.size);
        // Exact native pixels, including a location away from the centre and the outer clear area.
        for (const auto [pixelXValue, pixelYValue] :
            std::array<std::array<int, 2>, 3>{{{55, 75}, {100, 110}, {165, 145}}}) {
            const Pixel expected{
                static_cast<unsigned char>(40 + (pixelXValue / 4)),
                30,
                static_cast<unsigned char>(110 + (pixelYValue / 4)),
                255,
            };
            CHECK(at(result, pixelXValue, pixelYValue) == expected);
        }
        CHECK(std::get<3>(at(result, 40, 60)) == 0);
        // A companion behind the settled client must not show through it.
        auto &satellite = std::get<0>(frame.formation);
        frame.formation_count = 1;
        satellite.radius = 20;
        satellite.growth = satellite.visibility = 1;
        satellite.thickness = 450;
        CHECK(result == fixture.render(frame,
                            {.image = fixture.window, .backdrop = fixture.scene},
                            {.x = 50, .y = 70},
                            frame.size));
    }

    void test_settling(Fixture &fixture) {
        hyprimate::BubbleFrame frame{};
        frame.size = {.x = 160, .y = 100};
        frame.window.half_size = {.x = 80, .y = 50};
        frame.window.visibility = 1;
        frame.window.thickness = 400;
        frame.window.motion.extent = {.x = 76, .y = 48};
        const auto settled = fixture.render(frame,
            {.image = fixture.window, .backdrop = fixture.scene},
            {.x = 48, .y = 78},
            frame.size);
        // Crossing from a tiny remaining contraction into the native fast path must
        // restore client pixels continuously, not abruptly swap scene and window.
        for (double const roundValue : {.004, .002, .001}) {
            frame.window.motion.round = roundValue;
            const auto settling = fixture.render(frame,
                {.image = fixture.window, .backdrop = fixture.scene},
                {.x = 48, .y = 78},
                frame.size);
            for (const auto [pixelXValue, pixelYValue] :
                std::array<std::array<int, 2>, 3>{{{90, 110}, {128, 128}, {170, 145}}}) {
                for (int channel = 0; channel < 4; ++channel) {
                    CHECK(std::abs(diff(at(settling, pixelXValue, pixelYValue),
                              at(settled, pixelXValue, pixelYValue),
                              channel)) <= 2);
                }
            }
        }
    }

    void test_transparency(Fixture &fixture) {
        hyprimate::BubbleFrame frame{};
        frame.size = {.x = 160, .y = 100};
        frame.window.half_size = {.x = 80, .y = 50};
        frame.window.visibility = 1;
        frame.window.thickness = 400;
        frame.window.motion.round = .5;
        frame.window.motion.extent = {.x = 76, .y = 48};
        const hyprimate::Vec2 pos{.x = 48, .y = 78};
        frame.window.transparency = 0;
        const auto opaque = fixture.render(
            frame, {.image = fixture.window, .backdrop = fixture.scene}, pos, frame.size);
        CHECK(opaque ==
              fixture.render(frame, (TexturePair{fixture.window, fixture.black}), pos, frame.size));
        frame.window.transparency = 1;
        const auto clear = fixture.render(
            frame, {.image = fixture.window, .backdrop = fixture.scene}, pos, frame.size);
        CHECK(clear ==
              fixture.render(
                  frame, (TexturePair{fixture.other_window, fixture.scene}), pos, frame.size));
        frame.window.transparency = .5;
        const auto halfway = fixture.render(
            frame, {.image = fixture.window, .backdrop = fixture.scene}, pos, frame.size);
        const auto *opaque_channel = at(opaque, 128, 128).begin();
        const auto *clear_channel = at(clear, 128, 128).begin();
        const auto *halfway_channel = at(halfway, 128, 128).begin();
        for (int channel = 0; channel < 3; ++channel, ++halfway_channel) {
            const int average = (static_cast<int>(*opaque_channel++) + *clear_channel++) / 2;
            CHECK(std::abs(int(*halfway_channel) - average) <= 1);
        }
        CHECK(opaque != clear);
        // This changes the transmitted imagery, not the geometry or film coverage.
        auto clear_pixel = clear.begin();
        for (const auto &pixel : opaque) {
            CHECK(std::get<3>(pixel) == std::get<3>(*clear_pixel));
            ++clear_pixel;
        }
    }

    struct WindowDimensions {
        int width;
        int height;
    };

    void test_moving(
        Fixture &fixture, WindowDimensions dimensions, double round, hyprimate::Vec2 extent) {
        const hyprimate::Vec2 pos{
            .x = (WIDTH - dimensions.width) / 2.0,
            .y = (HEIGHT - dimensions.height) / 2.0,
        };
        hyprimate::BubbleFrame frame{};
        frame.size = {
            .x = static_cast<double>(dimensions.width),
            .y = static_cast<double>(dimensions.height),
        };
        frame.window.half_size = {.x = dimensions.width / 2.0, .y = dimensions.height / 2.0};
        frame.window.corner = 4;
        frame.window.visibility = 1;
        frame.window.thickness = 400;
        frame.window.motion.round = round;
        frame.window.motion.extent = extent;
        frame.window.motion.drag = {.x = 5, .y = -3};
        frame.window.motion.carry = {.x = 3, .y = 2};
        const auto desktop = fixture.render(
            frame, {.image = fixture.window, .backdrop = fixture.scene}, pos, frame.size);
        const auto noBackdrop =
            fixture.render(frame, {.image = fixture.window, .backdrop = 0}, pos, frame.size);
        const std::string prefix =
            "moving_" + std::to_string(dimensions.width) + "x" + std::to_string(dimensions.height);
        capture(prefix + "_scaled_backdrop", desktop);
        capture(prefix + "_no_backdrop", noBackdrop);
        const auto dark = fixture.render(
            frame, {.image = fixture.window, .backdrop = fixture.black}, pos, frame.size);
        const auto differentWindow = fixture.render(
            frame, {.image = fixture.other_window, .backdrop = fixture.scene}, pos, frame.size);
        const int centerX = (WIDTH / 2) + 3;
        const int centerY = (HEIGHT / 2) + 2;
        // A changing desktop behind the same client must be visible in the moving film.
        int desktop_response = 0;
        int window_response = 0;
        for (int channel = 0; channel < 3; ++channel) {
            desktop_response +=
                std::abs(diff(at(desktop, centerX, centerY), at(dark, centerX, centerY), channel));
            window_response += std::abs(diff(
                at(desktop, centerX, centerY), at(differentWindow, centerX, centerY), channel));
        }
        CHECK(desktop_response > 8);
        CHECK(window_response > 8);
        CHECK(desktop_response > window_response);
        // Source orientation: compare the response to the scene, cancelling the unchanged window
        // and film.
        const int sampleOffsetX = static_cast<int>(extent.x * .32);
        const int sampleOffsetY = static_cast<int>(extent.y * .32);
        const auto response = [&](int column, int row, int channel) {
            return diff(at(desktop, column, row), at(dark, column, row), channel);
        };
        CHECK(response(centerX + sampleOffsetX, centerY, 0) >
              response(centerX - sampleOffsetX, centerY, 0) + 2);
        CHECK(response(centerX, centerY + sampleOffsetY, 1) >
              response(centerX, centerY - sampleOffsetY, 1) + 2);
        // A blue rectangle represents a second window behind the bubble, not wallpaper alone.
        CHECK(response(centerX + sampleOffsetX, centerY + sampleOffsetY, 2) >
              response(centerX - sampleOffsetX, centerY + sampleOffsetY, 2) + 20);
        // Colour changes cannot alter the silhouette; interior and well outside remain distinct.
        CHECK(std::get<3>(at(desktop, centerX, centerY)) > 128);
        // Moving the same film over the screen changes the desktop under its centre.
        const hyprimate::Vec2 shifted{.x = pos.x - 20, .y = pos.y - 20};
        const auto shiftedScene = fixture.render(
            frame, {.image = fixture.other_window, .backdrop = fixture.scene}, shifted, frame.size);
        const auto shiftedDark = fixture.render(
            frame, {.image = fixture.other_window, .backdrop = fixture.black}, shifted, frame.size);
        const auto originalScene = fixture.render(
            frame, {.image = fixture.other_window, .backdrop = fixture.scene}, pos, frame.size);
        const auto originalDark = fixture.render(
            frame, {.image = fixture.other_window, .backdrop = fixture.black}, pos, frame.size);
        CHECK(diff(at(originalScene, centerX, centerY), at(originalDark, centerX, centerY), 0) >
              diff(at(shiftedScene, centerX - 20, centerY - 20),
                  at(shiftedDark, centerX - 20, centerY - 20),
                  0) +
                  2);
        CHECK(diff(at(originalScene, centerX, centerY), at(originalDark, centerX, centerY), 1) >
              diff(at(shiftedScene, centerX - 20, centerY - 20),
                  at(shiftedDark, centerX - 20, centerY - 20),
                  1) +
                  2);
        CHECK(std::get<3>(at(desktop, 2, 2)) == 0);
        bool same_silhouette = true;
        auto dark_pixel = dark.begin();
        for (const auto &pixel : desktop) {
            same_silhouette &= (std::get<3>(pixel) > 8) == (std::get<3>(*dark_pixel++) > 8);
        }
        CHECK(same_silhouette);
        // The GPU outline must still enclose the CPU motion model's axis-edge points.
        for (int axis = 0; axis < 2; ++axis) {
            for (int const sign : {-1, 1}) {
                hyprimate::Vec2 edge{};
                if (axis == 0) {
                    edge.x = sign * frame.window.half_size.x;
                } else {
                    edge.y = sign * frame.window.half_size.y;
                }
                const auto mapped = hyprimate::bubble_motion_point(
                    frame.window.half_size, frame.window.motion, edge);
                const int pixelX = static_cast<int>(std::lround((WIDTH / 2.0) + mapped.x));
                const int pixelY = static_cast<int>(std::lround((HEIGHT / 2.0) + mapped.y));
                const int offsetX = axis == 0 ? sign * 8 : 0;
                const int offsetY = axis == 1 ? sign * 8 : 0;
                CHECK(std::get<3>(at(desktop, pixelX - offsetX, pixelY - offsetY)) > 128);
                CHECK(std::get<3>(at(desktop, pixelX + offsetX, pixelY + offsetY)) < 8);
            }
        }
    }
    void test_carried_circle_raster_bounds(Fixture &fixture) {
        constexpr hyprimate::Vec2 size{160, 120};
        constexpr hyprimate::Vec2 pos{96, 140};
        hyprimate::Bubble bubble;
        bubble.seed_motion(0x123456789abcdef0ULL);
        const hyprimate::BubbleMotionParams params{.strength = 1.5,
            .microbubbles = 1,
            .trail = 1,
            .roundness = 1,
            .shape = hyprimate::BubbleShape::Circle,
            .shape_speed = 100,
            .transparency = 1};
        for (int tick = 1; tick <= 13; ++tick) {
            bubble.drive(tick < 13 ? hyprimate::Vec2{4, 1} : hyprimate::Vec2{-3, -.7}, true);
            bubble.advance(1.0 / 60, size, {-80, -60, 160, 120}, params);
        }
        const auto &frame = bubble.frame(size);
        const auto image =
            fixture.render(frame, {.image = fixture.window, .backdrop = 0}, pos, size);
        // This pixel exposed a far-field inverse/AA ghost after the first reversal.
        CHECK(std::get<3>(at(image, 172, 21)) == 0);
        hyprimate::bubble_package::Packet packet{};
        hyprimate::bubble_package::project(bubble, size, 1, packet);
        std::size_t visible = 0;
        for (int y = 0; y < HEIGHT; ++y)
            for (int x = 0; x < WIDTH; ++x) {
                if (std::get<3>(at(image, x, y)) == 0) continue;
                ++visible;
                const double localX = x + .5 - pos.x;
                const double localY = y + .5 - pos.y;
                CHECK(localX >= packet.bounds.x - 1 && localY >= packet.bounds.y - 1 &&
                      localX <= packet.bounds.x + packet.bounds.w + 1 &&
                      localY <= packet.bounds.y + packet.bounds.h + 1);
            }
        CHECK(visible > 0);
    }

    // A bud swells the drawn outline exactly where the CPU motion model puts it.
    void test_bud(Fixture &fixture) {
        constexpr int w = 160, h = 100;
        const hyprimate::Vec2 pos{.x = (WIDTH - w) / 2.0, .y = (HEIGHT - h) / 2.0};
        hyprimate::BubbleFrame frame{};
        frame.size = {.x = w, .y = h};
        frame.window.half_size = {.x = w / 2.0, .y = h / 2.0};
        frame.window.corner = 4;
        frame.window.visibility = 1;
        frame.window.thickness = 400;
        frame.window.motion.round = .3;
        frame.window.motion.extent = {.x = w / 2.0 * .92, .y = h / 2.0 * .92};
        const hyprimate::Vec2 top{.x = 20, .y = -h / 2.0};
        auto &bud = std::get<0>(frame.window.motion.buds);
        bud.foot = hyprimate::bubble_round_point(frame.window.half_size, frame.window.motion, top);
        bud.width = 12;
        bud.height = 6;
        const auto swollen = fixture.render(
            frame, {.image = fixture.window, .backdrop = fixture.scene}, pos, frame.size);
        const auto crest =
            hyprimate::bubble_motion_point(frame.window.half_size, frame.window.motion, top);
        const int xValue = static_cast<int>(std::lround(WIDTH / 2.0 + crest.x));
        const int yValue = static_cast<int>(std::lround(HEIGHT / 2.0 + crest.y));
        CHECK(std::get<3>(at(swollen, xValue, yValue + 2)) > 128);
        CHECK(std::get<3>(at(swollen, xValue, yValue - 3)) < 8);
        bud = {};
        const auto flat = fixture.render(
            frame, {.image = fixture.window, .backdrop = fixture.scene}, pos, frame.size);
        CHECK(std::get<3>(at(flat, xValue, yValue + 2)) < 8);
    }

    void test_companion_optics(Fixture &fixture) {
        hyprimate::BubbleFrame frame{};
        frame.size = {.x = 128, .y = 128};
        frame.formation_count = 1;
        auto &bubble = std::get<0>(frame.formation);
        bubble.growth = bubble.visibility = 1;
        bubble.thickness = 650;
        bubble.seed = .3;
        const hyprimate::Vec2 pos{.x = 64, .y = 64};
        for (const double radiusValue : {3.0, 8.0, 24.0, 48.0}) {
            bubble.radius = radiusValue;
            const auto layer = fixture.render(
                frame, {.image = fixture.window, .backdrop = fixture.scene}, pos, frame.size);
            CHECK(
                layer ==
                fixture.render(
                    frame, {.image = fixture.window, .backdrop = fixture.black}, pos, frame.size));
            CHECK(layer ==
                  fixture.render(
                      frame, {.image = fixture.other_window, .backdrop = 0}, pos, frame.size));
            double centre = 0, ring = 0, ring_min = 1e9, ring_max = 0;
            int centre_count = 0, ring_count = 0;
            for (int y = 0; y < HEIGHT; ++y) {
                for (int x = 0; x < WIDTH; ++x) {
                    const double distance = std::hypot(x + .5 - 128, y + .5 - 128) / radiusValue;
                    const double alpha = std::get<3>(at(layer, x, y));
                    if (distance < .4) {
                        centre += alpha;
                        ++centre_count;
                    }
                    if (distance > 1 - 1.5 / radiusValue && distance < 1 - .5 / radiusValue) {
                        ring += alpha;
                        ++ring_count;
                        const double light = std::get<0>(at(layer, x, y)) +
                                             std::get<1>(at(layer, x, y)) +
                                             std::get<2>(at(layer, x, y));
                        ring_min = std::min(ring_min, light);
                        ring_max = std::max(ring_max, light);
                    }
                    if (distance > 1 + 1.5 / radiusValue) {
                        CHECK(alpha == 0);
                    }
                }
            }
            if (centre_count > 0) {
                CHECK(centre / centre_count < 255 * .25);
            }
            CHECK(ring_count > 0 && ring > 0);
            if (radiusValue >= 8) {
                CHECK(ring / ring_count > 1.5 * centre / centre_count);
            }
            CHECK(ring / ring_count < 255 * .8);
            if (radiusValue >= 24) {
                CHECK(ring_max > ring_min + 12);
            }
        }
        // Subpixel motion of a tiny bubble should not flicker.
        bubble.radius = 2.5;
        double first = 0, lowest = 1e9, highest = 0;
        for (int i = 0; i < 8; ++i) {
            bubble.centre = {.x = i * .125, .y = i * .0625};
            const auto layer = fixture.render(
                frame, {.image = fixture.window, .backdrop = fixture.scene}, pos, frame.size);
            double total = 0;
            for (const auto &pixel : layer) {
                total += std::get<3>(pixel);
            }
            if (i == 0) {
                first = total;
            }
            lowest = std::min(lowest, total);
            highest = std::max(highest, total);
        }
        CHECK(first > 0 && highest < lowest * 1.15);
    }

    void test_formation(Fixture &fixture) {
        for (const hyprimate::Vec2 size : {hyprimate::Vec2{.x = 64, .y = 180},
                 hyprimate::Vec2{.x = 200, .y = 60},
                 hyprimate::Vec2{.x = 150, .y = 150},
                 hyprimate::Vec2{.x = 180, .y = 126}}) {
            const hyprimate::Vec2 pos{.x = (WIDTH - size.x) / 2, .y = (HEIGHT - size.y) / 2};
            hyprimate::Bubble bubble;
            bubble.begin(hyprimate::Transition::Open, hyprimate::BubbleDuration{1}, 42, size);
            bool companions_drawn = false, companions_after_landing = false;
            for (int step = 0; step < 100; ++step) {
                bubble.advance(.01);
                if (step % 5 != 4) {
                    continue;
                }
                const auto frameValue = bubble.frame(size);
                const auto drawn = fixture.render(
                    frameValue, {.image = fixture.window, .backdrop = fixture.scene}, pos, size);
                if (step == 49 && size.x == 64 && size.y == 180) {
                    capture("formation_distinct_companion_64x180_tick050", drawn);
                }
                auto primary = frameValue;
                primary.formation_count = 0;
                const auto without = fixture.render(
                    primary, {.image = fixture.window, .backdrop = fixture.scene}, pos, size);
                companions_drawn |= drawn != without;
                if (bubble.landed() && drawn != without) {
                    companions_after_landing = true;
                }
                if (step == 99) {
                    CHECK(drawn == without);
                }
                auto satellites = frameValue;
                satellites.window.visibility = 0;
                const auto sceneValue = fixture.render(
                    satellites, {.image = fixture.window, .backdrop = fixture.scene}, pos, size);
                CHECK(sceneValue == fixture.render(satellites,
                                        {.image = fixture.other_window, .backdrop = fixture.black},
                                        pos,
                                        size));
                CHECK(!glIsEnabled(GL_SCISSOR_TEST) && !glIsEnabled(GL_BLEND));
            }
            CHECK(companions_drawn);
            CHECK(companions_after_landing);
        }
    }

    // Fixed native-model reference: seed 42, one-second open, 64x180 logical surface,
    // source pixels at 1:1 scale and origin (96,38); sample at 0.25/0.50/0.75/1.00 seconds.
    void test_phase_progression(Fixture &fixture) {
        constexpr hyprimate::Vec2 size{.x = 64, .y = 180};
        constexpr hyprimate::Vec2 pos{.x = 96, .y = 38};
        hyprimate::Bubble bubble;
        bubble.begin(hyprimate::Transition::Open, hyprimate::BubbleDuration{1}, 42, size);
        for (int tick = 1; tick <= 4; ++tick) {
            bubble.advance(.25);
            const auto frameValue = bubble.frame(size);
            const auto imageValue = fixture.render(
                frameValue, {.image = fixture.window, .backdrop = fixture.scene}, pos, size);
            capture("phase_seed42_open_64x180_tick0" + std::to_string(tick * 25), imageValue);
        }
    }
    void test_wake_malformed_segments(Fixture &fixture) {
        using hyprimate::BubbleWakeView;
        constexpr std::size_t maxValue = std::numeric_limits<std::size_t>::max();
        const SBubbleTarget target{
            .canvas = {.x = WIDTH, .y = HEIGHT},
            .origin = {.x = 0, .y = 0},
            .source_pos = {.x = 0, .y = 0},
            .source_size = {.x = WIDTH, .y = HEIGHT},
        };
        const auto render = [&](const BubbleWakeView &wake) {
            glViewport(0, 0, WIDTH, HEIGHT);
            glDisable(GL_BLEND);
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            fixture.material.draw_wake(wake, target);
            Image image(static_cast<std::size_t>(WIDTH) * HEIGHT);
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
            CHECK(glGetError() == GL_NO_ERROR);
            glDisable(GL_BLEND);
            return image;
        };

        BubbleWakeView wake;
        wake.size = {.x = WIDTH, .y = HEIGHT};
        wake.nodes[0] = {.position = {.x = -60, .y = 0},
            .direction = {.x = 1, .y = 0},
            .half_width = 12,
            .arc = 0,
            .thickness = 500};
        wake.nodes[1] = {.position = {.x = 60, .y = 0},
            .direction = {.x = 1, .y = 0},
            .half_width = 12,
            .arc = 120,
            .thickness = 500};
        wake.node_count = 2;
        wake.segments[0] = {.first = 0, .count = 2, .from = 0, .to = 120};
        wake.segment_count = 1;
        wake.bubbles[0] = {
            .centre = {.x = 0, .y = 50}, .radius = 14, .growth = 1, .thickness = 500};
        wake.bubble_count = 1;
        const auto both = render(wake);
        auto no_film = wake;
        no_film.segment_count = 0;
        const auto bubble = render(no_film);
        auto no_bubble = wake;
        no_bubble.bubble_count = 0;
        const auto film = render(no_bubble);
        capture("wake_film_and_microbubble", both);
        capture("wake_film_only", film);
        capture("wake_microbubble_only", bubble);
        auto empty = no_film;
        empty.bubble_count = 0;
        const auto emptyValue = render(empty);
        CHECK(both != bubble);
        CHECK(both != film);
        CHECK(film != emptyValue);
        CHECK(bubble != emptyValue);

        // These nodes are physically readable and would draw a second, distinct strip.
        // Neither an unpublished suffix nor an oversized shader upload may draw it.
        for (std::size_t i = 0; i < 49; ++i) {
            auto &node = wake.nodes[2 + i];
            node = wake.nodes[0];
            node.arc = 120.0 * static_cast<double>(i) / 48.0;
            node.position = {.x = -60.0 + node.arc, .y = -45.0};
        }
        wake.segment_count = 2;
        wake.node_count = 51;
        wake.segments[1] = {.first = 2, .count = 48, .from = 0, .to = 120};
        CHECK(render(wake) != both);
        wake.segments[1].count = 49;
        CHECK(render(wake) == both);
        wake.node_count = 2;
        wake.segments[1].count = 48;
        CHECK(render(wake) == both);

        // Keep a valid sibling and a microbubble even when other descriptors wrap, extend past
        // the logical nodes, or appear valid only after shader-capacity truncation.
        for (const BubbleWakeView::Segment bad :
            {BubbleWakeView::Segment{.first = maxValue, .count = 2},
                BubbleWakeView::Segment{.first = 1, .count = maxValue},
                BubbleWakeView::Segment{.first = 0, .count = 49},
                BubbleWakeView::Segment{.first = 2, .count = 2}}) {
            wake.segments[1] = bad;
            wake.segment_count = 2;
            CHECK(render(wake) == both);
        }
        // A corrupt logical count must not extend the physical node array.
        wake.node_count = maxValue;
        wake.segments[1] = {.first = wake.nodes.size() - 1, .count = 2};
        CHECK(render(wake) == both);
        wake.segments[1] = {.first = wake.nodes.size() - 48, .count = 49};
        CHECK(render(wake) == both);
        wake.segments[1] = {.first = maxValue, .count = 2};
        CHECK(render(wake) == both);
        wake.segment_count = maxValue;
        wake.bubble_count = maxValue;
        CHECK(render(wake) == both);
    }
}  // namespace

int main(int argc, char *const *argv) {
    bool require_es30 = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--require-es30") {
            require_es30 = true;
        } else if (arg == "--capture-dir" && i + 1 < argc) {
            capture_dir = argv[++i];
            if (capture_dir.empty()) {
                std::fprintf(stderr, "--capture-dir requires a non-empty directory\n");
                return 2;
            }
        } else {
            std::fprintf(stderr, "Usage: %s [--capture-dir DIR] [--require-es30]\n", argv[0]);
            return 2;
        }
    }
    if (!capture_dir.empty()) {
        std::error_code error;
        std::filesystem::create_directories(capture_dir, error);
        const bool isDirectory = !error && std::filesystem::is_directory(capture_dir, error);
        if (error || !isDirectory) {
            std::fprintf(stderr,
                "Cannot create capture directory %s: %s\n",
                capture_dir.string().c_str(),
                error ? error.message().c_str() : "not a directory");
            return 2;
        }
    }
    const gl_harness::CContext context{WIDTH, HEIGHT};
    if (!context.valid()) {
        (void)std::fprintf(stderr, "Cannot create GLES 3 offscreen context\n");
        return 1;
    }
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (require_es30 && (major != 3 || minor != 0)) {
        std::fprintf(
            stderr, "--require-es30: expected actual GLES 3.0 context, got %d.%d\n", major, minor);
        return 1;
    }
    test_curl_shader_geometry();
    {
        Fixture fixture;
        test_allocation_retry(fixture);
        test_last_sheet_mask(fixture);
        test_settled(fixture);
        test_wake_malformed_segments(fixture);
        test_settling(fixture);
        test_transparency(fixture);
        test_formation(fixture);
        test_phase_progression(fixture);
        test_companion_optics(fixture);
        test_moving(fixture, {.width = 160, .height = 100}, .35, {.x = 76, .y = 48});
        test_moving(fixture, {.width = 100, .height = 160}, .75, {.x = 46, .y = 74});
        test_moving(fixture, {.width = 150, .height = 90}, .85, {.x = 48, .y = 48});
        test_carried_circle_raster_bounds(fixture);
        test_bud(fixture);
    }
    return g_failures == 0 ? 0 : 1;
}
