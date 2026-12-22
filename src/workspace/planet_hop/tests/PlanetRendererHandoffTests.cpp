#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <GLES3/gl32.h>
#include <png.h>

#include "Check.hpp"
#include "PlanetRendererTestFixture.hpp"
#include "workspace/WorkspaceTransition.hpp"

namespace planet_renderer_tests {
    using namespace hyprimate::workspace;
    void dump_frame(std::string_view label,
        double progress,
        int width,
        int height,
        const std::vector<unsigned char> &pixels) {
        const char *directory = std::getenv("HYPRIMATE_PLANET_FRAME_DIR");
        if (directory == nullptr || *directory == '\0') {
            return;
        }
        std::filesystem::create_directories(directory);
        const auto pathValue = std::filesystem::path(directory) /
                               (std::string(label) + "-" + std::to_string(progress) + ".png");
        png_image image{};
        image.version = PNG_IMAGE_VERSION;
        image.width = static_cast<png_uint_32>(width);
        image.height = static_cast<png_uint_32>(height);
        image.format = PNG_FORMAT_RGBA;
        CHECK(
            png_image_write_to_file(&image, pathValue.c_str(), 0, pixels.data(), 0, nullptr) != 0);
    }
    void check_raw_endpoints(PlanetTestRenderer &renderer,
        const PlanetFrameTextures &textures,
        const planet_hop::Journey &journey,
        const PlanetRenderSettings &settings,
        int width,
        int height,
        const std::vector<unsigned char> &source,
        const std::vector<unsigned char> &destination,
        std::vector<unsigned char> &actual) {
        const auto render = [&](double progress) {
            return renderer.draw_raw(textures,
                planet_hop::evaluate(journey, progress, static_cast<double>(width) / height),
                progress,
                settings);
        };
        for (const double endpoint : {0.0, 1.0}) {
            CHECK(render(endpoint));
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
            CHECK(equal_pixels(
                actual, endpoint == 0 ? source : destination, width, "raw-boundary", endpoint));
        }
        // The actual mesh path, not the exact-boundary composite shortcut, must meet native pixels.
        for (const double nearEndpoint : {1.0e-9, 1.0 - 1.0e-9}) {
            CHECK(render(nearEndpoint));
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
            CHECK(equal_pixels(actual,
                nearEndpoint < 0.5 ? source : destination,
                width,
                "raw-near-boundary",
                nearEndpoint));
        }
    }
    void check_reversal_landing(PlanetTestRenderer &renderer,
        const PlanetFrameTextures &textures,
        const planet_hop::Journey &journey,
        const PlanetRenderSettings &settings,
        int width,
        int height,
        const std::vector<unsigned char> &source,
        const std::vector<unsigned char> &destination) {
        const auto render = [&](double progress) {
            return renderer.draw_raw(textures,
                planet_hop::evaluate(journey, progress, static_cast<double>(width) / height),
                progress,
                settings);
        };
        Transition motion;
        CHECK(motion.begin(Direction::Forward, .8, [](double time) { return time; }));
        motion.advance(.28);
        const auto read = [&](double progress) {
            CHECK(render(progress));
            std::vector<unsigned char> pixels(source.size());
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        };
        const auto interrupted = read(motion.progress());
        motion.retarget(false, .8, motion.motion(), [](double position, bool destination) {
            return planet_hop::remaining_travel(position, destination, false);
        });
        CHECK(read(motion.progress()) == interrupted);
        motion.advance(.012);
        CHECK(motion.progress() > .35);
        const auto braking = read(motion.progress());
        CHECK(braking != interrupted && braking != destination);
        motion.advance(.15);
        CHECK(motion.active() && motion.progress() < .35);
        CHECK(read(motion.progress()) != destination);
        motion.advance(.103);
        CHECK(!motion.active());
        CHECK(equal_pixels(read(motion.progress()), source, width, "raw-reversal-landing", 0));
    }
    void check_native_floating(PlanetTestRenderer &renderer) {
        constexpr int testWidth = 96;
        constexpr int testHeight = 64;
        constexpr int cropW = 24;
        constexpr int cropH = 16;
        using Pixels = std::vector<unsigned char>;
        Pixels wall(static_cast<std::size_t>(testWidth * testHeight * 4), 24);
        for (int row = 0; row < testHeight; ++row) {
            for (int column = 0; column < testWidth; ++column) {
                const auto offsetValue = static_cast<std::size_t>((row * testWidth) + column) * 4;
                wall[offsetValue] = static_cast<unsigned char>(24 + (column / 4));
                wall[offsetValue + 1] = static_cast<unsigned char>(24 + (row / 2));
                wall[offsetValue + 3] = 255;
            }
        }
        Pixels source = wall;
        Pixels destination = wall;
        Pixels crop_a(static_cast<std::size_t>(cropW * cropH * 4));
        Pixels crop_b = crop_a;
        for (int row = 0; row < cropH; ++row) {
            for (int column = 0; column < cropW; ++column) {
                const std::array<unsigned char, 4> sourceColor{
                    210, static_cast<unsigned char>(row * 12), 35, 255};
                const std::array<unsigned char, 4> destinationColor{
                    30, static_cast<unsigned char>(row * 12), 220, 255};
                const auto copyValue =
                    [&](Pixels &target, int target_width, int column, int row, const auto &color) {
                        const auto offset = ((static_cast<std::size_t>(row) *
                                                 static_cast<std::size_t>(target_width)) +
                                                static_cast<std::size_t>(column)) *
                                            4;
                        std::ranges::copy(color, std::span{target}.subspan(offset).begin());
                    };
                copyValue(crop_a, cropW, column, row, sourceColor);
                copyValue(crop_b, cropW, column, row, destinationColor);
                copyValue(source, testWidth, 12 + column, 8 + row, sourceColor);
                copyValue(destination, testWidth, 60 + column, 40 + row, destinationColor);
            }
        }
        const GLuint wallValue = texture(testWidth, testHeight, wall.data());
        const GLuint src = texture(testWidth, testHeight, source.data());
        const GLuint dst = texture(testWidth, testHeight, destination.data());
        const GLuint cropA = texture(cropW, cropH, crop_a.data());
        const GLuint cropB = texture(cropW, cropH, crop_b.data());
        const GLuint out = texture(testWidth, testHeight, nullptr);
        std::array<PlanetFloatingTextures, 1> source_floating{
            {{.layer = {.image = cropA, .backdrop = 0},
                .rect = {12.F / testWidth, 8.F / testHeight, 24.F / testWidth, 16.F / testHeight},
                .cropped = true}}};
        std::array<PlanetFloatingTextures, 1> destination_floating{
            {{.layer = {.image = cropB, .backdrop = 0},
                .rect = {60.F / testWidth, 40.F / testHeight, 24.F / testWidth, 16.F / testHeight},
                .cropped = true}}};
        PlanetFrameTextures textures{};
        textures.source.composite = src;
        textures.destination.composite = dst;
        textures.source.wallpaper = textures.destination.wallpaper = wallValue;
        textures.source.floating = source_floating;
        textures.destination.floating = destination_floating;
        textures.output = out;
        textures.width = testWidth;
        textures.height = testHeight;
        textures.top_first = true;
        PlanetRenderSettings settings;
        settings.window_mode = 1;
        settings.overlay_mode = 0;
        settings.depth_enabled = settings.lighting = settings.clouds = false;
        settings.atmosphere_intensity = settings.elevation = 0;
        const auto journey =
            planet_hop::make_journey({.identity = 1, .numbered = 1, .logical_order = 1},
                {.identity = 2, .numbered = 2, .logical_order = 2});
        Pixels actual(source.size());
        for (const double progress : {0.0, 1.0e-5, 1.0 - 1.0e-5, 1.0}) {
            CHECK(renderer.draw_raw(
                textures, planet_hop::evaluate(journey, progress, 1.5), progress, settings));
            glReadPixels(0, 0, testWidth, testHeight, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
            CHECK(equal_pixels(actual,
                progress < 0.5 ? source : destination,
                testWidth,
                "native-floating",
                progress));
        }
        Pixels old_wall = wall;
        for (std::size_t i = 0; i < old_wall.size(); ++i) {
            if (i % 4 != 3) {
                old_wall[i] += 2;
            }
        }
        const GLuint oldWall = texture(testWidth, testHeight, old_wall.data());
        constexpr std::array<unsigned char, 4> oldColor{18, 84, 193, 255};
        constexpr std::array<unsigned char, 16> oldCropPixels{
            18, 84, 193, 255, 18, 84, 193, 255, 18, 84, 193, 255, 18, 84, 193, 255};
        const GLuint oldCrop = texture(2, 2, oldCropPixels.data());
        textures.source.previous_wallpaper = oldWall;
        textures.source.live_mix = 0.5F;
        source_floating[0].layer.previous_image = oldCrop;
        source_floating[0].layer.live_mix = 0.5F;
        for (const int shift : {0, 4}) {
            source_floating[0].rect[0] = static_cast<float>(12 + shift) / testWidth;
            source_floating[0].rect[1] = static_cast<float>(8 + shift) / testHeight;
            Pixels expected = wall;
            for (std::size_t i = 0; i < expected.size(); ++i) {
                if (i % 4 != 3) {
                    ++expected[i];
                }
            }
            for (int row = 0; row < cropH; ++row) {
                for (int column = 0; column < cropW; ++column) {
                    const auto targetValue =
                        static_cast<std::size_t>(
                            ((8 + shift + row) * testWidth) + 12 + shift + column) *
                        4;
                    const auto input = static_cast<std::size_t>((row * cropW) + column) * 4;
                    for (std::size_t channel = 0; channel < 4; ++channel) {
                        expected[targetValue + channel] = static_cast<unsigned char>(
                            (crop_a[input + channel] + oldColor[channel]) / 2);
                    }
                }
            }
            CHECK(renderer.draw_raw(
                textures, planet_hop::evaluate(journey, 1.0e-5, 1.5), 1.0e-5, settings));
            glReadPixels(0, 0, testWidth, testHeight, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
            CHECK(equal_pixels(actual, expected, testWidth, "moving-crop-history", shift));
        }
        // Exact native boundaries always use current native composites, not a retained history.
        CHECK(renderer.draw_raw(textures, planet_hop::evaluate(journey, 0, 1.5), 0, settings));
        glReadPixels(0, 0, testWidth, testHeight, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
        CHECK(equal_pixels(actual, source, testWidth, "history-native-boundary", 0));
        constexpr std::array<unsigned char, 4> oldAColor{16, 32, 48, 255};
        constexpr std::array<unsigned char, 4> aColor{48, 64, 80, 255};
        constexpr std::array<unsigned char, 4> oldBColor{80, 96, 112, 255};
        constexpr std::array<unsigned char, 4> bColor{112, 128, 144, 255};
        const GLuint oldA = texture(1, 1, oldAColor.data());
        const GLuint liveA = texture(1, 1, aColor.data());
        const GLuint oldB = texture(1, 1, oldBColor.data());
        const GLuint liveB = texture(1, 1, bColor.data());
        textures.source.top = {.image = liveA,
            .backdrop = 0,
            .previous_image = oldA,
            .previous_backdrop = 0,
            .live_mix = 0.25F};
        textures.destination.top = {.image = liveB,
            .backdrop = 0,
            .previous_image = oldB,
            .previous_backdrop = 0,
            .live_mix = 0.75F};
        settings.overlay_mode = 1;
        const auto expectHud = [&](const std::array<unsigned char, 4> &color, const char *label) {
            CHECK(renderer.draw_raw(
                textures, planet_hop::evaluate(journey, 0.5, 1.5), 0.5, settings));
            glReadPixels(0, 0, testWidth, testHeight, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
            Pixels expected(actual.size());
            for (std::size_t offset = 0; offset < expected.size(); offset += 4) {
                std::ranges::copy(color, std::span{expected}.subspan(offset).begin());
            }
            CHECK(equal_pixels(actual, expected, testWidth, label, 0.5));
        };
        expectHud({64, 80, 96, 255}, "four-capture-HUD-history");
        textures.source.top.previous_image = textures.destination.top.previous_image = 0;
        textures.source.top.live_mix = textures.destination.top.live_mix =
            0;  // No prior capture must select live anyway.
        expectHud({80, 96, 112, 255}, "HUD-no-previous");
        textures.source.top.previous_image = out;
        CHECK(!renderer.draw_raw(textures, planet_hop::evaluate(journey, 0.5, 1.5), 0.5, settings));
        GLint fragment_units = 0;
        GLint combined_units = 0;
        glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &fragment_units);
        glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &combined_units);
        CHECK(fragment_units >= 8 && combined_units >= 9);
        const std::array<GLuint, 12> texturesValue{
            wallValue, src, dst, cropA, cropB, out, oldWall, oldCrop, oldA, liveA, oldB, liveB};
        glDeleteTextures(static_cast<GLsizei>(texturesValue.size()), texturesValue.data());
        CHECK(glGetError() == GL_NO_ERROR);
    }
    unsigned int uncovered_pixels(std::span<const unsigned char> interior) {
        unsigned int missing = 0;
        for (std::size_t index = 0; index < interior.size(); index += 4) {
            if (interior[index] < 200 || interior[index + 2] > 55) {
                ++missing;
            }
        }
        return missing;
    }
    void check_continuous_surface(PlanetTestRenderer &renderer) {
        CHECK(renderer.prepare_depth(""));
        std::vector<unsigned char> pattern(std::size_t{WIDTH} * HEIGHT * 4);
        for (int y = 0; y < HEIGHT; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                const auto offset = static_cast<std::size_t>(y * WIDTH + x) * 4;
                pattern[offset] = static_cast<unsigned char>(64 + 128 * x / WIDTH);
                pattern[offset + 1] = static_cast<unsigned char>(64 + 128 * y / HEIGHT);
                pattern[offset + 2] = 80;
                pattern[offset + 3] = 255;
            }
        }
        const GLuint wall = texture(WIDTH, HEIGHT, pattern.data());
        const GLuint out = texture(WIDTH, HEIGHT, nullptr);
        PlanetFrameTextures textures{};
        textures.source.wallpaper = textures.source.composite = wall;
        textures.destination.wallpaper = textures.destination.composite = wall;
        textures.width = WIDTH;
        textures.height = HEIGHT;
        textures.output = out;
        textures.top_first = true;
        PlanetRenderSettings settings;
        settings.depth_enabled = settings.lighting = settings.clouds = false;
        settings.star_density = settings.atmosphere_intensity = 0;
        planet_hop::Frame frame;
        frame.aspect = 1.5;
        frame.radius = 1;
        frame.coverage = .7;
        frame.source_center = frame.destination_center = {.x = 400};
        frame.source_rotation = frame.destination_rotation = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        frame.source_curvature = frame.destination_curvature = frame.endpoint_envelope = 1;
        frame.camera_position = {.z = 30};
        frame.view_projection = {.4F, 0, 0, 0, 0, .6F, 0, 0, 0, 0, -.02F, 0, 0, 0, 0, 1};
        frame.inverse_view_projection = {
            1 / .4F, 0, 0, 0, 0, 1 / .6F, 0, 0, 0, 0, -50, 0, 0, 0, 0, 1};
        const auto read = [&](std::span<const PlanetNeighborTextures> neighbors = {}) {
            CHECK(renderer.draw_raw(textures, frame, .5, settings, neighbors));
            std::vector<unsigned char> pixels(pattern.size());
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        };
        const auto sky = read();
        frame.destination_center = {};
        for (int quality = 0; quality < 3; ++quality) {
            settings.quality = quality;
            for (const double bend : {.25, .5, .75, 1.0}) {
                frame.destination_curvature = bend;
                const auto pixelsValue = read();
                dump_frame(
                    "closed-surface-q" + std::to_string(quality), bend, WIDTH, HEIGHT, pixelsValue);
                const double pixelX = .4 * WIDTH / 2, pixelY = .6 * HEIGHT / 2;
                for (int y = 0; y < HEIGHT; ++y) {
                    for (int x = 0; x < WIDTH; ++x) {
                        const double wx = (x + .5 - WIDTH / 2) / pixelX;
                        const double wy = -(y + .5 - HEIGHT / 2) / pixelY;
                        const auto inverse = inverse_chart(wx, wy, bend, frame.aspect);
                        const auto offsetValue = static_cast<std::size_t>(y * WIDTH + x) * 4;
                        const bool same = std::equal(pixelsValue.begin() + offsetValue,
                            pixelsValue.begin() + offsetValue + 4,
                            sky.begin() + offsetValue);
                        // Check actual boundary support and all safe interior
                        // pixels against meaningful desktop texture coordinates.
                        if (inverse[2] < 1.0e-7 &&
                            std::max(std::abs(inverse[0]), std::abs(inverse[1])) < .9) {
                            CHECK(!same);
                            const double uValue = (1 + inverse[0]) / 2;
                            const double vValue = (1 - inverse[1]) / 2;
                            CHECK(std::abs(pixelsValue[offsetValue] - (64 + 128 * uValue)) < 12);
                            CHECK(
                                std::abs(pixelsValue[offsetValue + 1] - (64 + 128 * vValue)) < 12);
                        }
                        if (!same) {
                            CHECK(pixelsValue[offsetValue] >= 64);
                            CHECK(pixelsValue[offsetValue + 1] >= 64);
                            CHECK(pixelsValue[offsetValue + 2] == 80);
                        }
                        if (inverse[2] * std::min(pixelX, pixelY) > 1.5) CHECK(same);
                    }
                }
            }
        }
        // Exercise the real inactive-world pass while a primary is still
        // unrolling, not just when every surface is already a round globe.
        std::array<PlanetNeighborTextures, 1> neighbors{
            {{.endpoint = {.identity = 3, .placement = 3}, .center = {.z = -2}, .image = wall}}};
        for (const double bendValue : {.25, .5, .75, 1.0}) {
            frame.destination_curvature = bendValue;
            neighbors[0].center.z = -2;
            const auto primary = read();
            CHECK(read(neighbors) == primary);
            neighbors[0].center.z = 2;
            CHECK(read(neighbors) != primary);
        }
        // Keep chart coordinates attached to that same geometry; a patterned
        // desktop is stronger evidence than a solid-colour silhouette.
        settings.quality = 2;
        frame.view_projection[0] = .5F;
        frame.view_projection[5] = .75F;
        frame.inverse_view_projection[0] = 2;
        frame.inverse_view_projection[5] = 1 / .75F;
        for (const double bendValue : {.1, .3, .6, 1.0}) {
            frame.destination_curvature = bendValue;
            const auto pixelsValue2 = read();
            for (const auto uv : {std::array{.2, .35}, std::array{.5, .5}, std::array{.8, .65}}) {
                const auto point = planet_hop::project_surface({.u = uv[0],
                    .v = uv[1],
                    .aspect = frame.aspect,
                    .radius = 1,
                    .coverage = .7,
                    .curvature = bendValue,
                    .rotation = frame.destination_rotation});
                const int xValue = static_cast<int>((.5 + .25 * point.position.x) * WIDTH);
                const int yValue = static_cast<int>((.5 - .375 * point.position.y) * HEIGHT);
                const auto offsetValue2 = static_cast<std::size_t>(yValue * WIDTH + xValue) * 4;
                CHECK(std::abs(static_cast<int>(pixelsValue2[offsetValue2]) - (64 + 128 * uv[0])) <
                      12);
                CHECK(std::abs(static_cast<int>(pixelsValue2[offsetValue2 + 1]) -
                               (64 + 128 * uv[1])) < 12);
                CHECK(pixelsValue2[offsetValue2 + 2] == 80);
            }
        }
        // Conspicuous edge colours must reach the geometric perimeter itself.
        // Beyond it is sky, not a dark margin or clamped wallpaper extension.
        constexpr std::array<unsigned char, 4> rightEdge{230, 30, 180, 255};
        constexpr std::array<unsigned char, 4> leftEdge{20, 200, 220, 255};
        for (int y = 0; y < HEIGHT; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                const auto offsetValue3 = static_cast<std::size_t>(y * WIDTH + x) * 4;
                const auto color = x >= WIDTH * 5 / 6 ? rightEdge
                                   : x < WIDTH / 6
                                       ? leftEdge
                                       : ((x / 8 + y / 8) % 2 == 0
                                                 ? std::array<unsigned char, 4>{235, 190, 30, 255}
                                                 : std::array<unsigned char, 4>{35, 60, 130, 255});
                std::ranges::copy(color, std::span{pattern}.subspan(offsetValue3).begin());
            }
        }
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, wall);
        glTexSubImage2D(
            GL_TEXTURE_2D, 0, 0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pattern.data());
        for (const double bendValue : {.15, .3, .6, 1.}) {
            frame.destination_curvature = bendValue;
            const auto edge = planet_hop::project_surface({.u = 1,
                .v = .5,
                .aspect = 1.5,
                .radius = 1,
                .coverage = .7,
                .curvature = bendValue,
                .rotation = frame.destination_rotation});
            for (const double scale : {.9, 1., 1.1}) {
                frame.view_projection[0] = static_cast<float>(scale / edge.position.x);
                frame.inverse_view_projection[0] = 1 / frame.view_projection[0];
                const auto pixelsValue3 = read();
                dump_frame("textured-material-perimeter-" + std::to_string(bendValue),
                    scale,
                    WIDTH,
                    HEIGHT,
                    pixelsValue3);
                const double perimeter = (.5 + .5 * scale) * WIDTH;
                const int inside = std::min(WIDTH - 3, static_cast<int>(perimeter) - 3);
                const auto offsetValue4 =
                    static_cast<std::size_t>((HEIGHT / 2) * WIDTH + inside) * 4;
                for (std::size_t channel = 0; channel < 4; ++channel)
                    CHECK(std::abs(static_cast<int>(pixelsValue3[offsetValue4 + channel]) -
                                   rightEdge[channel]) <= 1);
                for (int x = static_cast<int>(std::ceil(perimeter)) + 1; x < WIDTH; ++x) {
                    const auto outside = static_cast<std::size_t>((HEIGHT / 2) * WIDTH + x) * 4;
                    CHECK(std::equal(pixelsValue3.begin() + outside,
                        pixelsValue3.begin() + outside + 4,
                        sky.begin() + outside));
                }
            }
        }
        frame.view_projection[0] = .5F;
        frame.inverse_view_projection[0] = 2;
        auto windows = pattern;
        for (int y = 0; y < HEIGHT; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                const auto offsetValue5 = static_cast<std::size_t>(y * WIDTH + x) * 4;
                const bool window =
                    x >= WIDTH / 8 && x < WIDTH * 3 / 8 && y >= HEIGHT / 8 && y < HEIGHT * 3 / 8;
                windows[offsetValue5] = window ? 220 : 0;
                windows[offsetValue5 + 1] = window ? 20 : 0;
                windows[offsetValue5 + 2] = window ? 30 : 0;
                windows[offsetValue5 + 3] = window ? 255 : 0;
            }
        }
        const GLuint windowsValue = texture(WIDTH, HEIGHT, windows.data());
        constexpr std::array<unsigned char, 4> green{20, 220, 30, 255};
        const GLuint crop = texture(1, 1, green.data());
        const std::array<PlanetFloatingTextures, 1> floatingValue{
            {{.layer = {.image = crop}, .rect = {.62F, .27F, .16F, .16F}}}};
        textures.source.windows = textures.destination.windows = {.image = windowsValue};
        textures.source.floating = textures.destination.floating = floatingValue;
        // Recompose native endpoints from the same layers, as the production
        // native-HUD path does; a wallpaper-only composite would fake a jump.
        textures.native_hud = true;
        settings.elevation = 0;
        for (const double bendValue : {.1, .3, .6, 1.0}) {
            frame.destination_curvature = bendValue;
            const auto pixelsValue4 = read();
            for (const auto uvValue : {std::array{.25, .25}, std::array{.7, .35}}) {
                const auto pointValue = planet_hop::project_surface({.u = uvValue[0],
                    .v = uvValue[1],
                    .aspect = 1.5,
                    .radius = 1,
                    .coverage = .7,
                    .curvature = bendValue,
                    .rotation = frame.destination_rotation});
                const int xValue2 = static_cast<int>((.5 + .25 * pointValue.position.x) * WIDTH);
                const int yValue2 = static_cast<int>((.5 - .375 * pointValue.position.y) * HEIGHT);
                const auto offsetValue6 = static_cast<std::size_t>(yValue2 * WIDTH + xValue2) * 4;
                CHECK(pixelsValue4[offsetValue6] == (uvValue[0] < .5 ? 220 : 20));
                CHECK(pixelsValue4[offsetValue6 + 1] == (uvValue[0] < .5 ? 20 : 220));
                CHECK(pixelsValue4[offsetValue6 + 2] == 30);
            }
            dump_frame("attached-windows", bendValue, WIDTH, HEIGHT, pixelsValue4);
        }
        const auto journey =
            planet_hop::make_journey({.identity = 1, .numbered = 1, .logical_order = 1},
                {.identity = 2, .numbered = 2, .logical_order = 2});
        // Inspect real journey frames, not only the analytic orthographic fixture.
        settings = {};
        for (const double positionValue :
            {0., .01, .05, .1, .18, .3, .5, .7, .82, .9, .95, .99, 1.}) {
            frame = planet_hop::evaluate(journey, positionValue, 1.5);
            CHECK(renderer.draw_raw(textures, frame, positionValue, settings));
            std::vector<unsigned char> pixels(pattern.size());
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            dump_frame("journey", positionValue, WIDTH, HEIGHT, pixels);
        }
        for (const double endpointValue : {0., 1.}) {
            frame = planet_hop::evaluate(journey, endpointValue, 1.5);
            CHECK(renderer.draw_raw(textures, frame, endpointValue, settings));
            std::vector<unsigned char> native(pattern.size());
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, native.data());
            const double near = endpointValue == 0 ? 1.0e-9 : 1.0 - 1.0e-9;
            frame = planet_hop::evaluate(journey, near, 1.5);
            CHECK(renderer.draw_raw(textures, frame, near, settings));
            std::vector<unsigned char> pixels(pattern.size());
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            CHECK(equal_pixels(pixels, native, WIDTH, "populated-native-handoff", near));
        }
        const std::array<GLuint, 4> ids{wall, out, windowsValue, crop};
        glDeleteTextures(static_cast<GLsizei>(ids.size()), ids.data());
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void check_landing_coverage(PlanetTestRenderer &renderer) {
        constexpr std::array<unsigned char, 4> paper{0, 0, 255, 255};
        constexpr std::array<unsigned char, 4> ink{255, 0, 0, 255};
        const GLuint wall = texture(1, 1, paper.data());
        const GLuint foreground = texture(1, 1, ink.data());
        const GLuint out = texture(WIDTH, HEIGHT, nullptr);
        PlanetFrameTextures textures{};
        textures.source.wallpaper = textures.destination.wallpaper = wall;
        textures.source.composite = textures.destination.composite = foreground;
        textures.output = out;
        textures.width = WIDTH;
        textures.height = HEIGHT;
        textures.top_first = true;
        const auto journey =
            planet_hop::make_journey({.identity = 1, .numbered = 1, .logical_order = 1},
                {.identity = 2, .numbered = 2, .logical_order = 2});
        std::array<unsigned char, std::size_t{WIDTH} * HEIGHT> interior{};
        const std::array<PlanetFloatingTextures, 1> floatingValue{
            {{.layer = {.image = foreground, .backdrop = 0}, .rect = {0.1F, 0.1F, 0.8F, 0.8F}}}};
        PlanetRenderSettings settings;
        settings.overlay_mode = 0;
        for (int mode = 0; mode < 4; ++mode) {
            settings.window_mode = mode == 3 ? 0 : mode;
            for (auto *capture : {&textures.source, &textures.destination}) {
                capture->windows = mode == 0 || mode == 2
                                       ? PlanetLayerTextures{.image = foreground, .backdrop = 0}
                                       : PlanetLayerTextures{};
                capture->floating = mode == 1 ? std::span{floatingValue}
                                              : std::span<const PlanetFloatingTextures>{};
                capture->bottom = mode == 3
                                      ? PlanetLayerTextures{.image = foreground, .backdrop = 0}
                                      : PlanetLayerTextures{};
            }
            // A nearly opaque foreground (including a bottom shell on an empty workspace)
            // must cover every interior pixel, not just at progress 0/1 on the composite path.
            for (const double remaining : {.025, .018, .013, .010, .007, .005, .003, .001}) {
                for (const double progress : {remaining, 1 - remaining}) {
                    CHECK(renderer.draw_raw(textures,
                        planet_hop::evaluate(
                            journey, progress, static_cast<double>(WIDTH) / HEIGHT),
                        progress,
                        settings));
                    glReadPixels(WIDTH / 4,
                        HEIGHT / 4,
                        WIDTH / 2,
                        HEIGHT / 2,
                        GL_RGBA,
                        GL_UNSIGNED_BYTE,
                        interior.data());
                    const unsigned int missing = uncovered_pixels(interior);
                    if (missing != 0) {
                        (void)std::fprintf(stderr,
                            "landing mode=%d p=%.3f wallpaper leaks through %u foreground pixels\n",
                            mode,
                            progress,
                            missing);
                    }
                    CHECK(missing == 0);
                }
            }
        }
        const std::array<GLuint, 3> ids{wall, foreground, out};
        glDeleteTextures(static_cast<GLsizei>(ids.size()), ids.data());
    }
}  // namespace planet_renderer_tests
