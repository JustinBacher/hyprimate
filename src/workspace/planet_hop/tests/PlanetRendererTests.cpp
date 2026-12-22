#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <GLES3/gl32.h>

// Extension prototypes require core GLES types and calling conventions first.
#include <GLES2/gl2ext.h>

#include "Check.hpp"
#include "GlHarness.hpp"
#include "PlanetRendererTestFixture.hpp"

namespace planet_renderer_tests {
    using namespace hyprimate::workspace;

    bool equal_pixels(const std::vector<unsigned char> &actual,
        const std::vector<unsigned char> &expected,
        int width,
        const char *label,
        double progress) {
        if (actual == expected) {
            return true;
        }
        const int height = static_cast<int>(actual.size() / 4 / static_cast<std::size_t>(width));
        int left = width;
        int right = 0;
        int top = height;
        int bottom = 0;
        int count = 0;
        std::array<int, 4> maximum{};
        for (std::size_t pixel = 0; pixel < actual.size() / 4; ++pixel) {
            bool differs = false;
            for (std::size_t channel = 0; channel < 4; ++channel) {
                const int delta = std::abs(static_cast<int>(actual[(pixel * 4) + channel]) -
                                           expected[(pixel * 4) + channel]);
                maximum[channel] = std::max(maximum[channel], delta);
                differs = differs || delta != 0;
            }
            if (!differs) {
                continue;
            }
            const int column = static_cast<int>(pixel % static_cast<std::size_t>(width));
            const int row = static_cast<int>(pixel / static_cast<std::size_t>(width));
            left = std::min(left, column);
            right = std::max(right, column);
            top = std::min(top, row);
            bottom = std::max(bottom, row);
            if (count < 8) {
                const std::size_t offset = pixel * 4;
                (void)std::fprintf(stderr,
                    "%s p=%.12g pixel(%d,%d) actual=%u,%u,%u,%u expected=%u,%u,%u,%u\n",
                    label,
                    progress,
                    column,
                    row,
                    actual[offset],
                    actual[offset + 1],
                    actual[offset + 2],
                    actual[offset + 3],
                    expected[offset],
                    expected[offset + 1],
                    expected[offset + 2],
                    expected[offset + 3]);
            }
            ++count;
        }
        (void)std::fprintf(stderr,
            "%s p=%.12g differing=%d bbox=%d,%d..%d,%d maxRGBA=%d,%d,%d,%d\n",
            label,
            progress,
            count,
            left,
            top,
            right,
            bottom,
            maximum[0],
            maximum[1],
            maximum[2],
            maximum[3]);
        return false;
    }
    GLuint texture(int width, int height, const unsigned char *pixels) {
        GLuint result = 0;
        glGenTextures(1, &result);
        glBindTexture(GL_TEXTURE_2D, result);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        return result;
    }

    // Independent orthographic oracle for the production square-to-disk chart.
    // Invert its monotone XY map rather than assuming an expanding ellipsoid.
    std::array<double, 2> chart_xy(double x, double y, double bend, double aspect) {
        const double cx = .7 * std::min(1., aspect);
        const double cy = .7 * std::min(1., 1 / aspect);
        const double sx = x * (cx + (1 - cx) * x * x);
        const double sy = y * (cy + (1 - cy) * y * y);
        return {(1 - bend) * aspect * x + bend * sx * std::sqrt(std::max(0., 1 - sy * sy / 2)),
            (1 - bend) * y + bend * sy * std::sqrt(std::max(0., 1 - sx * sx / 2))};
    }
    std::array<double, 3> inverse_chart(
        double world_x, double world_y, double bend, double aspect) {
        double x = std::clamp(world_x / ((1 - bend) * aspect + bend), -1., 1.);
        double y = std::clamp(world_y, -1., 1.);
        constexpr double step = 1.0e-5;
        for (int iteration = 0; iteration < 20; ++iteration) {
            const auto p = chart_xy(x, y, bend, aspect);
            const double ex = world_x - p[0], ey = world_y - p[1];
            if (std::hypot(ex, ey) < 1.0e-10) break;
            const auto east = chart_xy(x + step, y, bend, aspect);
            const auto west = chart_xy(x - step, y, bend, aspect);
            const auto north = chart_xy(x, y + step, bend, aspect);
            const auto south = chart_xy(x, y - step, bend, aspect);
            const double xx = (east[0] - west[0]) / (2 * step);
            const double yx = (east[1] - west[1]) / (2 * step);
            const double xy = (north[0] - south[0]) / (2 * step);
            const double yy = (north[1] - south[1]) / (2 * step);
            const double det = xx * yy - xy * yx;
            // The disk's four corners have a singular boundary Jacobian.
            // Retain a finite residual there so exterior pixels are still
            // checked as sky rather than disappearing through a NaN oracle.
            if (std::abs(det) < 1.0e-10) break;
            x = std::clamp(x + (yy * ex - xy * ey) / det, -1., 1.);
            y = std::clamp(y + (xx * ey - yx * ex) / det, -1., 1.);
        }
        const auto pValue = chart_xy(x, y, bend, aspect);
        return {x, y, std::hypot(world_x - pValue[0], world_y - pValue[1])};
    }

    template <typename Read>
    void check_inventory_filtering(const Read &read,
        std::array<PlanetNeighborTextures, 1> &neighbors,
        const std::vector<unsigned char> &sky,
        GLuint preview) {
        // A one-pixel checker mapped onto a small inactive sphere must sample its
        // cached mip chain, converging to the same appearance as its true mean.
        constexpr int checkerSize = 256;
        std::vector<unsigned char> checker(std::size_t{checkerSize} * checkerSize * 4);
        for (int row = 0; row < checkerSize; ++row) {
            for (int column = 0; column < checkerSize; ++column) {
                const auto offset = static_cast<std::size_t>((row * checkerSize) + column) * 4;
                const auto value = static_cast<unsigned char>((column + row) % 2 != 0 ? 255 : 0);
                checker[offset] = checker[offset + 1] = checker[offset + 2] = value;
                checker[offset + 3] = 255;
            }
        }
        const GLuint checkerValue = texture(checkerSize, checkerSize, checker.data());
        glGenerateMipmap(GL_TEXTURE_2D);
        constexpr std::array<unsigned char, 4> mean{128, 128, 128, 255};
        const GLuint average = texture(1, 1, mean.data());
        neighbors[0].image = average;
        const auto filteredReference = read(neighbors);
        neighbors[0].image = checkerValue;
        neighbors[0].image_mipped = true;
        const auto filtered = read(neighbors);
        CHECK(filtered != sky);
        for (std::size_t i = 0; i < filtered.size(); ++i) {
            CHECK(std::abs(
                      static_cast<int>(filtered[i]) - static_cast<int>(filteredReference[i])) <= 2);
        }
        neighbors[0].image = preview;
        neighbors[0].image_mipped = false;
        neighbors[0].previous_image = checkerValue;
        neighbors[0].previous_mipped = true;
        neighbors[0].live_mix = 0;
        CHECK(read(neighbors) == filtered);
        // Both native primary and history units must be back on ordinary linear
        // sampling before their un-mipped full-size capture textures are drawn.
        GLint sampler = 0;
        GLint filter = 0;
        for (const GLenum unit : {GL_TEXTURE0, GL_TEXTURE3}) {
            glActiveTexture(unit);
            glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
            CHECK(sampler != 0);
            glGetSamplerParameteriv(static_cast<GLuint>(sampler), GL_TEXTURE_MIN_FILTER, &filter);
            CHECK(filter == GL_LINEAR);
        }
        neighbors[0].previous_image = 0;
        neighbors[0].previous_mipped = false;
        neighbors[0].live_mix = 1;
        const std::array<GLuint, 2> mipTextures{checkerValue, average};
        glDeleteTextures(static_cast<GLsizei>(mipTextures.size()), mipTextures.data());
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void check_native_hud(PlanetTestRenderer &renderer,
        PlanetFrameTextures &textures,
        PlanetRenderSettings &settings,
        const std::array<GLuint, 3> &images) {
        const auto [wall, preview, windowsValue] = images;
        planet_hop::Frame frame;
        const auto journey =
            planet_hop::make_journey({.identity = 1, .numbered = 1, .logical_order = 1},
                {.identity = 5, .numbered = 5, .logical_order = 5});
        settings.overlay_mode = 1;
        textures.source.bottom = textures.source.top = {.image = preview};
        textures.destination.bottom = textures.destination.top = {.image = preview};
        textures.source.windows = textures.destination.windows = {.image = windowsValue};
        const auto native = [&](double progress) {
            frame = planet_hop::evaluate(journey, progress, static_cast<double>(WIDTH) / HEIGHT);
            CHECK(renderer.draw_raw(textures, frame, progress, settings));
            std::vector<unsigned char> pixels(std::size_t{WIDTH} * HEIGHT * 4);
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        };
        const std::array<PlanetFloatingTextures, 1> floatingValue{
            {{.layer = {.image = wall}, .rect = {.1F, .15F, .3F, .25F}}}};
        textures.source.floating = textures.destination.floating = floatingValue;
        for (const bool topFirst : {false, true}) {
            textures.top_first = topFirst;
            for (const double endpoint : {0., 1.}) {
                textures.native_hud = false;
                const auto baked = native(endpoint);
                CHECK(baked[1] == 255);  // Legacy mode still uses its original composite.
                textures.native_hud = true;
                const auto clean = native(endpoint);
                CHECK(clean[0] == 0 && clean[1] == 0 && clean[2] == 255);
                const auto patch =
                    static_cast<std::size_t>(
                        ((topFirst ? HEIGHT / 4 : 3 * HEIGHT / 4) * WIDTH) + (WIDTH / 5)) *
                    4;
                CHECK(clean[patch] == 255 && clean[patch + 1] == 0 && clean[patch + 2] == 0);
            }
        }
        textures.native_hud = true;
        const auto hudExcluded = native(.35);
        textures.source.bottom = textures.source.top = {};
        textures.destination.bottom = textures.destination.top = {};
        CHECK(native(.35) == hudExcluded);
        textures.source.bottom = textures.source.top = {.image = preview};
        textures.destination.bottom = textures.destination.top = {.image = preview};
        textures.native_hud = false;
        CHECK(native(.35) != hudExcluded);
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void check_inventory_and_native_hud(PlanetTestRenderer &renderer) {
        CHECK(renderer.prepare_depth(""));
        constexpr std::array<unsigned char, 4> red{255, 0, 0, 255};
        constexpr std::array<unsigned char, 4> greenValue{0, 255, 0, 255};
        constexpr std::array<unsigned char, 4> blue{0, 0, 255, 255};
        const GLuint wall = texture(1, 1, red.data());
        const GLuint preview = texture(1, 1, greenValue.data());
        const GLuint windows = texture(1, 1, blue.data());
        const GLuint out = texture(WIDTH, HEIGHT, nullptr);
        PlanetFrameTextures textures{};
        textures.source.wallpaper = textures.destination.wallpaper = wall;
        textures.source.composite = textures.destination.composite = preview;
        textures.output = out;
        textures.width = WIDTH;
        textures.height = HEIGHT;
        textures.source_identity = 1;
        textures.destination_identity = 5;
        PlanetRenderSettings settings;
        settings.clouds = settings.lighting = settings.depth_enabled = false;
        settings.star_density = settings.atmosphere_intensity = 0;
        planet_hop::Frame frame;
        frame.source_center = {.x = -20};
        frame.destination_center = {.x = 20};
        frame.source_rotation = frame.destination_rotation = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        frame.view_projection = {.15F, 0, 0, 0, 0, .225F, 0, 0, 0, 0, -.05F, 0, 0, 0, 0, 1};
        frame.inverse_view_projection = {
            1 / .15F, 0, 0, 0, 0, 1 / .225F, 0, 0, 0, 0, -20, 0, 0, 0, 0, 1};
        frame.camera_position = {.z = 10};
        frame.source_curvature = frame.destination_curvature = frame.endpoint_envelope = 1;
        frame.aspect = static_cast<double>(WIDTH) / HEIGHT;
        std::array<PlanetNeighborTextures, 1> neighbors{
            {{.endpoint = {.identity = 3, .placement = 3},
                .center = {.x = 0, .y = 0, .z = 0},
                .image = preview,
                .shared_wallpaper = false}}};
        const auto read = [&](std::span<const PlanetNeighborTextures> input = {},
                              double progress = .5) {
            CHECK(renderer.draw_raw(textures, frame, progress, settings, input));
            std::vector<unsigned char> pixels(std::size_t{WIDTH} * HEIGHT * 4);
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        };
        const auto sky = read();
        const auto populated = read(neighbors);
        CHECK(populated != sky);
        constexpr std::array<unsigned char, 4> capturedGreen{0, 255, 0, 0};
        const GLuint alphaPreview = texture(1, 1, capturedGreen.data());
        neighbors[0].image = alphaPreview;
        CHECK(read(neighbors) ==
              populated);  // Accumulated RGB is opaque despite capture coverage alpha.
        neighbors[0].image = preview;
        neighbors[0].endpoint.identity = 4;
        CHECK(read(neighbors) ==
              populated);  // Native object ID changes do not change durable placement identity.
        neighbors[0].endpoint.placement = 4;
        neighbors[0].shared_wallpaper = true;
        const auto shared = read(neighbors);
        CHECK(shared != populated);
        CHECK(read(neighbors) == shared);
        neighbors[0].shared_wallpaper = false;
        neighbors[0].endpoint.identity = 3;
        neighbors[0].endpoint.placement = 3;
        // A uniform opaque globe has no observable rotational texture features.
        // Use an asymmetric striped image so this checks material motion rather
        // than incidental silhouette pixel changes.
        std::array<unsigned char, 64 * 4> stripes{};
        for (std::size_t x = 0; x < 64; ++x) {
            stripes[x * 4] = static_cast<unsigned char>((x % 8) * 36);
            stripes[(x * 4) + 1] = static_cast<unsigned char>(255 - (x * 3));
            stripes[(x * 4) + 3] = 255;
        }
        const GLuint rotationImage = texture(64, 1, stripes.data());
        neighbors[0].image = rotationImage;
        settings.solar_background_scale = 2;
        const auto moved = read(neighbors, .2);
        CHECK(read(neighbors, .7) != moved);
        CHECK(read(neighbors, .2) == moved);  // Reversal retraces the same orientation exactly.
        settings.rotation_enabled = false;
        CHECK(read(neighbors, .2) == read(neighbors, .7));
        // Remote previews retain their owner's chart aspect, independently of
        // the viewer/camera aspect. A portrait capture is not a wide desktop.
        neighbors[0].endpoint.monitor_width = 100;
        neighbors[0].endpoint.monitor_height = 300;
        const auto portraitOwner = read(neighbors);
        neighbors[0].endpoint.monitor_width = 300;
        neighbors[0].endpoint.monitor_height = 100;
        const auto wideOwner = read(neighbors);
        CHECK(wideOwner != portraitOwner);
        const auto landmark = static_cast<std::size_t>((HEIGHT / 2) * WIDTH + WIDTH / 2 + 6) * 4;
        const double radiusValue = frame.radius * settings.solar_background_scale;
        const double landmarkX = 6.5 / (.15 * WIDTH / 2 * radiusValue);
        const double landmarkY = .5 / (.225 * HEIGHT / 2 * radiusValue);
        const auto wideUv = inverse_chart(landmarkX, landmarkY, 1, 3.);
        const auto portraitUv = inverse_chart(landmarkX, landmarkY, 1, 1. / 3);
        // Green is the stripe fixture's linear ramp: texture coordinate u
        // samples texel 64*u-.5, whose green value is 255-3*texel.
        CHECK(std::abs(wideOwner[landmark + 1] - (256.5 - 192 * (1 + wideUv[0]) / 2)) < 3);
        CHECK(std::abs(portraitOwner[landmark + 1] - (256.5 - 192 * (1 + portraitUv[0]) / 2)) < 3);
        CHECK(wideOwner[landmark + 1] > portraitOwner[landmark + 1]);
        // Keep the actual projection matrix fixed: changing only the viewer's
        // chart metadata must not remap the remote owner's recognizable image.
        for (const double viewerAspect : {.5, 4.}) {
            frame.aspect = viewerAspect;
            CHECK(read(neighbors) == wideOwner);
        }
        frame.aspect = static_cast<double>(WIDTH) / HEIGHT;
        neighbors[0].endpoint.monitor_width = neighbors[0].endpoint.monitor_height = 1;
        settings.rotation_enabled = true;
        settings.rotation_limit = 0;
        CHECK(read(neighbors, .2) == read(neighbors, .7));
        settings.rotation_limit = .35F;
        settings.solar_background_scale = .75F;
        neighbors[0].image = preview;
        unsigned int green = 0;
        for (std::size_t i = 0; i < populated.size(); i += 4) {
            green += static_cast<unsigned int>(populated[i + 1] > 200 && populated[i] < 20);
        }
        CHECK(green > 8);
        // Geometry is a bounded globe, not a full-screen preview plate.
        CHECK(populated.front() == sky.front() && populated[1] == sky[1]);
        for (int quality = 0; quality < 3; ++quality) {
            settings.quality = quality;
            CHECK(read(neighbors) != sky);
        }
        check_inventory_filtering(read, neighbors, sky, preview);
        for (const auto identityValue : {textures.source_identity, textures.destination_identity}) {
            neighbors[0].endpoint.identity = identityValue;
            CHECK(read(neighbors) == sky);
        }
        neighbors[0].endpoint.identity = 3;
        for (const auto centerValue : {planet_hop::Vec3{.x = 100, .y = 0, .z = 0},
                 planet_hop::Vec3{.x = 0, .y = 0, .z = 100},
                 planet_hop::Vec3{.x = std::numeric_limits<double>::quiet_NaN(), .y = 0, .z = 0}}) {
            neighbors[0].center = centerValue;
            CHECK(read(neighbors) == sky);
        }
        neighbors[0].center = {.x = 0, .y = 0, .z = 0};
        settings.solar_background_scale = .001F;  // Subpixel planets have no draw footprint.
        CHECK(read(neighbors) == sky);
        settings.solar_background_scale = .75F;
        neighbors[0].image = 0;
        GLuint unpack_buffer = 0;
        glGenBuffers(1, &unpack_buffer);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, unpack_buffer);
        glBufferData(GL_PIXEL_UNPACK_BUFFER, 8, nullptr, GL_STATIC_DRAW);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 7);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 2);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 3);
        const auto unknown = read(neighbors);
        CHECK(unknown != sky && unknown != populated);
        GLint unpack = 0;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpack);
        CHECK(unpack == 8);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &unpack);
        CHECK(unpack == 7);
        glGetIntegerv(GL_UNPACK_SKIP_ROWS, &unpack);
        CHECK(unpack == 2);
        glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &unpack);
        CHECK(unpack == 3);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack);
        CHECK(std::cmp_equal(unpack, unpack_buffer));
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glDeleteBuffers(1, &unpack_buffer);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        // A late actual capture crossfades from its own old preview or from
        // genuinely unknown neutral material, never another workspace's paper.
        neighbors[0].image = wall;
        const auto oldPreview = read(neighbors);
        neighbors[0].image = preview;
        neighbors[0].previous_image = wall;
        neighbors[0].live_mix = 0;
        CHECK(read(neighbors) == oldPreview);
        neighbors[0].live_mix = 1;
        CHECK(read(neighbors) == populated);
        neighbors[0].live_mix = .5F;
        const auto blended = read(neighbors);
        for (std::size_t i = 0; i < blended.size(); ++i) {
            CHECK(std::abs(static_cast<int>(blended[i]) -
                           ((static_cast<int>(oldPreview[i]) + static_cast<int>(populated[i])) /
                               2)) <= 2);
        }
        neighbors[0].previous_image = 0;
        neighbors[0].live_mix = 0;
        CHECK(read(neighbors) == unknown);
        neighbors[0].live_mix = .5F;
        CHECK(read(neighbors) != unknown && read(neighbors) != populated);
        neighbors[0].live_mix = 1;
        neighbors[0].previous_image = out;
        CHECK(!renderer.draw_raw(textures, frame, .5, settings, neighbors));
        neighbors[0].previous_image = 0;
        neighbors[0].image = out;
        CHECK(!renderer.draw_raw(textures, frame, .5, settings, neighbors));
        neighbors[0].image = preview;
        // Primary opaque geometry occludes the smaller distant inventory world;
        // a genuinely nearer inventory globe must instead cover the primary.
        frame.source_center = {};
        neighbors[0].center = {.x = 0, .y = 0, .z = -2};
        const auto primary = read();
        CHECK(read(neighbors) == primary);
        neighbors[0].center.z = 2;
        CHECK(read(neighbors) != primary);
        CHECK(glGetError() == GL_NO_ERROR);

        check_native_hud(renderer, textures, settings, {wall, preview, windows});
        const std::array<GLuint, 6> ids{wall, preview, windows, out, alphaPreview, rotationImage};
        glDeleteTextures(static_cast<GLsizei>(ids.size()), ids.data());
    }
    template <typename Render>
    void profile_frames(const Render &render,
        PlanetFrameTextures &textures,
        PlanetRenderSettings &settings,
        std::vector<unsigned char> &source,
        int frames) {
        const int widthValue = textures.width;
        const int heightValue = textures.height;
        // Exercise the same layer reconstruction/blend as populated desktops. No
        // Wayland surface rendering, screencopy or readback is included in these times.
        for (int row = 0; row < heightValue; ++row) {
            for (int column = 0; column < widthValue; ++column) {
                const auto offset = static_cast<std::size_t>((row * widthValue) + column) * 4;
                source[offset + 3] = (column > widthValue / 3 && column < 2 * widthValue / 3 &&
                                         row > heightValue / 3 && row < 2 * heightValue / 3)
                                         ? 208
                                         : 0;
            }
        }
        const GLuint plane = texture(widthValue, heightValue, source.data());
        for (auto *capture : {&textures.source, &textures.destination}) {
            capture->bottom = capture->windows =
                capture->top = {.image = plane, .backdrop = capture->wallpaper};
        }
        bool can_time = false;
        GLint extensions = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &extensions);
        for (GLint extension = 0; extension < extensions; ++extension) {
            const std::basic_string_view<GLubyte> name(glGetStringi(GL_EXTENSIONS, extension));
            can_time |= std::ranges::equal(name, std::string_view{"GL_EXT_disjoint_timer_query"});
        }
        GLuint query = 0;
        if (can_time) {
            glGenQueries(1, &query);
        }
        const auto measure = [&](const char *effects) {
            for (const double position : {.15, .3, .5, .75}) {
                CHECK(render(position));
            }
            glFinish();
            GLint disjoint = 0;
            if (query != 0) {
                glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
                glBeginQuery(GL_TIME_ELAPSED_EXT, query);
            }
            const auto start = std::chrono::steady_clock::now();
            for (int i = 0; i < frames; ++i) {
                CHECK(render(.05 + (.90 * static_cast<double>(i) / std::max(frames - 1, 1))));
            }
            if (query != 0) {
                glEndQuery(GL_TIME_ELAPSED_EXT);
            }
            glFinish();
            const double wall =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                    .count() /
                frames;
            (void)std::printf("planet-hop %dx%d quality=%d effects=%s complete-wall-ms/frame=%.3f",
                widthValue,
                heightValue,
                settings.quality,
                effects,
                wall);
            if (query != 0) {
                GLuint64 nanoseconds = 0;
                glGetQueryObjectui64vEXT(query, GL_QUERY_RESULT, &nanoseconds);
                glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
                if (disjoint == 0) {
                    (void)std::printf(
                        " gpu-ms/frame=%.3f", static_cast<double>(nanoseconds) / (1e6 * frames));
                }
            }
            (void)std::printf(" frames=%d\n", frames);
        };
        (void)std::printf("%s / %s\n", glGetString(GL_VENDOR), glGetString(GL_RENDERER));
        const auto all = settings;
        for (int quality = 0; quality < 3; ++quality) {
            settings.quality = quality;
            measure("all");
        }
        auto none = all;
        none.quality = 2;
        none.star_density = none.atmosphere_intensity = 0;
        none.lighting = none.clouds = none.depth_enabled = false;
        settings = none;
        measure("none");
        settings.star_density = all.star_density;
        measure("stars");
        settings = none;
        settings.atmosphere_intensity = all.atmosphere_intensity;
        measure("atmosphere");
        settings = none;
        settings.lighting = true;
        measure("lighting");
        settings = none;
        settings.clouds = true;
        measure("clouds");
        settings = none;
        settings.depth_enabled = true;
        measure("relief");
        if (query != 0) {
            glDeleteQueries(1, &query);
        }
        glDeleteTextures(1, &plane);
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void check_topology_layout_visibility(PlanetTestRenderer &renderer) {
        constexpr int heightValue = 240;  // Keep actual cruise bodies above subpixel LOD.
        const std::array<unsigned char, 4> blue{0, 0, 255, 255};
        const std::array<unsigned char, 4> green{0, 255, 0, 255};
        const GLuint desktop = texture(1, 1, blue.data());
        const GLuint preview = texture(1, 1, green.data());
        PlanetRenderSettings settings;
        settings.clouds = settings.lighting = settings.depth_enabled = false;
        settings.star_density = settings.atmosphere_intensity = 0;
        for (const auto layout : {planet_hop::Layout::Monitor,
                 planet_hop::Layout::All,
                 planet_hop::Layout::SolarSystem}) {
            for (const double aspectValue : {.6, 1., 16. / 9, 2.4}) {
                const int widthValue = static_cast<int>(heightValue * aspectValue);
                const GLuint out = texture(widthValue, heightValue, nullptr);
                PlanetFrameTextures textures{};
                textures.source.wallpaper = textures.source.composite = desktop;
                textures.destination.wallpaper = textures.destination.composite = desktop;
                textures.source_identity = 1;
                textures.destination_identity = 3;
                textures.output = out;
                textures.width = widthValue;
                textures.height = heightValue;
                const auto from = JourneyEndpoint{.identity = 1,
                    .numbered = 1,
                    .placement = 2,
                    .owner = 10,
                    .monitor_width = 1920,
                    .monitor_height = 1080};
                auto to = from;
                to.identity = 3;
                to.numbered = 3;
                to.placement = 6;
                planet_hop::SceneOptions options;
                options.planet_layout = layout;
                const double renderAspect = static_cast<double>(widthValue) / heightValue;
                const auto journey = planet_hop::make_journey(from, to, options, renderAspect);
                const auto read = [&](const planet_hop::Frame &scene,
                                      double progress,
                                      std::span<const PlanetNeighborTextures> neighbors) {
                    CHECK(renderer.draw_raw(textures, scene, progress, settings, neighbors));
                    std::vector<unsigned char> pixels(
                        static_cast<std::size_t>(widthValue) * heightValue * 4);
                    glReadPixels(
                        0, 0, widthValue, heightValue, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                    return pixels;
                };
                unsigned revealed_frames = 0;
                std::array<unsigned, 2> owner_visible_frames{};
                for (const double progressValue :
                    {1e-8, .32, .4, .45, .475, .5, .525, .55, .6, .68, 1 - 1e-8}) {
                    const auto sceneValue =
                        planet_hop::evaluate(journey, progressValue, renderAspect);
                    std::vector<PlanetNeighborTextures> neighbors;
                    for (const std::uint32_t number : {2U, 4U, 5U, 6U, 7U}) {
                        auto endpoint = from;
                        endpoint.identity = number;
                        endpoint.numbered = number;
                        endpoint.placement = number * 2;
                        if (number % 2 == 0 && number != 2) {
                            endpoint.owner = 20;
                            endpoint.monitor_x = 1920;
                            endpoint.monitor_width = 1280;
                            endpoint.monitor_height = 720;
                        }
                        if (number == 7) {
                            endpoint.numbered.reset();
                            endpoint.placement = 65;
                        }
                        if (!planet_hop::scene_member(endpoint, from, to, layout)) {
                            continue;
                        }
                        const auto position =
                            planet_hop::layout_position(endpoint, options, renderAspect);
                        const planet_hop::Vec3 centerValue{position.x - sceneValue.world_origin.x,
                            position.y - sceneValue.world_origin.y,
                            position.z - sceneValue.world_origin.z};
                        const double ownerBound =
                            .75 * std::max(1., endpoint.monitor_width / endpoint.monitor_height) /
                            std::max(1., sceneValue.aspect);
                        if (planet_hop::neighbor_visible(sceneValue, centerValue, ownerBound)) {
                            neighbors.push_back({.endpoint = endpoint,
                                .center = centerValue,
                                .image = preview,
                                .shared_wallpaper = false});
                        }
                    }
                    const auto empty = read(sceneValue, progressValue, {});
                    const auto populated = read(sceneValue, progressValue, neighbors);
                    for (std::size_t owner = 0; owner < owner_visible_frames.size(); ++owner) {
                        auto endpoint = from;
                        endpoint.identity = 2;
                        endpoint.numbered = 2;
                        endpoint.placement = 4;
                        if (owner == 1) {
                            endpoint.owner = 20;
                            endpoint.monitor_x = 1920;
                            endpoint.monitor_width = 1280;
                            endpoint.monitor_height = 720;
                        }
                        const auto positionValue =
                            planet_hop::layout_position(endpoint, options, renderAspect);
                        const planet_hop::Vec3 centerValue2{
                            positionValue.x - sceneValue.world_origin.x,
                            positionValue.y - sceneValue.world_origin.y,
                            positionValue.z - sceneValue.world_origin.z};
                        const double bound =
                            .75 * std::max(1., endpoint.monitor_width / endpoint.monitor_height) /
                            std::max(1., sceneValue.aspect);
                        std::array<PlanetNeighborTextures, 1> body{{{.endpoint = endpoint,
                            .center = centerValue2,
                            .image = preview,
                            .shared_wallpaper = false}}};
                        const bool eligible =
                            planet_hop::scene_member(endpoint, from, to, layout) &&
                            planet_hop::neighbor_visible(sceneValue, centerValue2, bound);
                        const auto pixelsValue = read(sceneValue,
                            progressValue,
                            eligible ? std::span<const PlanetNeighborTextures>{body}
                                     : std::span<const PlanetNeighborTextures>{});
                        if (progressValue < .01 || progressValue > .99) {
                            CHECK(pixelsValue == empty);
                        } else {
                            owner_visible_frames[owner] +=
                                static_cast<unsigned>(pixelsValue != empty);
                        }
                    }
                    if (progressValue < .01 || progressValue > .99) {
                        CHECK(populated == empty);
                    } else {
                        revealed_frames += static_cast<unsigned>(populated != empty);
                    }
                }
                CHECK(revealed_frames >= 2);
                CHECK(owner_visible_frames[0] >= 2);
                CHECK(layout == planet_hop::Layout::Monitor ? owner_visible_frames[1] == 0
                                                            : owner_visible_frames[1] >= 2);
                glDeleteTextures(1, &out);
            }
        }
        const std::array<GLuint, 2> ids{desktop, preview};
        glDeleteTextures(static_cast<GLsizei>(ids.size()), ids.data());
    }

    void run(bool profile, int width, int height, int frames) {
        PlanetTestRenderer renderer;
        check_depth(renderer);
        if (!renderer.initialize_raw()) {
            CHECK(false);
            std::exit(EXIT_FAILURE);
        }
        check_native_floating(renderer);
        if (!profile) {
            check_allocation_retry();
            check_continuous_surface(renderer);
            check_landing_coverage(renderer);
            check_inventory_and_native_hud(renderer);
            check_topology_layout_visibility(renderer);
        }
        std::vector<unsigned char> source(static_cast<std::size_t>(width * height) * 4);
        auto destination = source;
        for (int row = 0; row < height; ++row) {
            for (int column = 0; column < width; ++column) {
                const auto offset = static_cast<std::size_t>((row * width) + column) * 4;
                source[offset] = static_cast<unsigned char>(column * 255 / width);
                source[offset + 1] = static_cast<unsigned char>(row * 255 / height);
                source[offset + 2] = 48;
                source[offset + 3] = 255;
                destination[offset] = 24;
                destination[offset + 1] = static_cast<unsigned char>(column * 255 / width);
                destination[offset + 2] = static_cast<unsigned char>(row * 255 / height);
                destination[offset + 3] = 255;
            }
        }
        const GLuint src = texture(width, height, source.data());
        const GLuint dst = texture(width, height, destination.data());
        const GLuint out = texture(width, height, nullptr);
        PlanetFrameTextures textures{};
        textures.source.wallpaper = textures.source.composite = src;
        textures.destination.wallpaper = textures.destination.composite = dst;
        textures.output = out;
        textures.width = width;
        textures.height = height;
        const auto journey =
            planet_hop::make_journey({.identity = 1, .numbered = 1, .logical_order = 1},
                {.identity = 5, .numbered = 5, .logical_order = 2});
        PlanetRenderSettings settings;
        const auto render = [&](double progress) {
            return renderer.draw_raw(textures,
                planet_hop::evaluate(journey, progress, static_cast<double>(width) / height),
                progress,
                settings);
        };
        std::vector<unsigned char> actual(source.size());
        check_raw_endpoints(
            renderer, textures, journey, settings, width, height, source, destination, actual);
        if (!profile) {
            check_reversal_landing(
                renderer, textures, journey, settings, width, height, source, destination);
            const auto rendered = [&] -> const auto & {
                CHECK(render(.25));
                glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
                return actual;
            };
            // Each switch must make a visible difference with every other effect
            // left on. Re-enabling it must not perturb any persistent scene state.
            const auto enabled = settings;
            (void)rendered();
            const auto all = actual;
            const auto checkSwitch = [&](auto member, auto off) {
                settings.*member = off;
                CHECK(rendered() != all);
                settings = enabled;
                CHECK(rendered() == all);
            };
            checkSwitch(&PlanetRenderSettings::star_density, 0.F);
            checkSwitch(&PlanetRenderSettings::atmosphere_intensity, 0.F);
            checkSwitch(&PlanetRenderSettings::lighting, false);
            checkSwitch(&PlanetRenderSettings::clouds, false);
            checkSwitch(&PlanetRenderSettings::depth_enabled, false);
        }
        for (int quality = 0; quality < 3; ++quality) {
            settings.quality = quality;
            for (const double progressValue : {.01, .1, .3, .5, .7, .9, .99}) {
                CHECK(render(progressValue));
            }
            CHECK(glGetError() == GL_NO_ERROR);
        }
        // Uploading a changed depth image must not consume the compositor's unpack state.
        GLint alignment = 0;
        GLint row_length = 0;
        glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 7);
        check_depth(renderer);
        CHECK(render(.4));
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row_length);
        CHECK(alignment == 8 && row_length == 7);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        CHECK(!render(std::numeric_limits<double>::quiet_NaN()));
        textures.output = src;
        CHECK(!render(.5));
        textures.output = out;
        const GLuint alternate = texture(width, height / 2, nullptr);
        for (int repeat = 0; repeat < 4; ++repeat) {
            textures.output = alternate;
            textures.height = height / 2;
            CHECK(render(.4));
            textures.output = out;
            textures.height = height;
            CHECK(render(.6));
        }
        glDeleteTextures(1, &alternate);
        CHECK(glGetError() == GL_NO_ERROR);
        if (profile) {
            CHECK(renderer.prepare_depth(""));  // Profile the default procedural relief.
            profile_frames(render, textures, settings, source, frames);
        }
        check_renderer_ownership(
            renderer, textures, journey, settings, width, height, destination, src, dst, out);
    }
    struct ArgumentRange {
        long minimum;
        long maximum;
    };

    int profile_argument(const char *text, ArgumentRange range) {
        char *end = nullptr;
        errno = 0;
        const long value = std::strtol(text, &end, 10);
        if (end == text) {
            return static_cast<int>(range.minimum);
        }
        if (errno == ERANGE) {
            return static_cast<int>(value < 0 ? range.minimum : range.maximum);
        }
        return static_cast<int>(std::clamp(value, range.minimum, range.maximum));
    }
}  // namespace planet_renderer_tests
int main(int argc, char *const *argv) {
    const bool profile = argc > 1 && std::string_view(argv[1]) == "--profile";
    const int widthArg = profile && argc > 2 ? planet_renderer_tests::profile_argument(
                                                   argv[2], {.minimum = 16, .maximum = 7680})
                                             : planet_renderer_tests::WIDTH;
    const int heightArg = profile && argc > 3 ? planet_renderer_tests::profile_argument(
                                                    argv[3], {.minimum = 16, .maximum = 4320})
                                              : planet_renderer_tests::HEIGHT;
    const int frames = profile && argc > 4 ? planet_renderer_tests::profile_argument(
                                                 argv[4], {.minimum = 1, .maximum = 10000})
                                           : 120;
    const gl_harness::CContext context(widthArg, heightArg);
    if (!context.valid()) {
        return 77;
    }
    planet_renderer_tests::run(profile, widthArg, heightArg, frames);
    return g_failures == 0 ? 0 : 1;
}
