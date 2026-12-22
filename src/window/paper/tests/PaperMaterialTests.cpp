#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

#include <EGL/egl.h>
#include <GLES2/gl2.h>  // gl2ext.h needs the Khronos types and calling-convention macros.
#include <GLES2/gl2ext.h>
#include <GLES3/gl32.h>

#include "Check.hpp"
#include "GlAllocationFault.hpp"
#include "GlHarness.hpp"
#include "PaperPoseBank.hpp"
#include "window/paper/PaperBounds.hpp"
#include "window/paper/PaperMaterial.hpp"
#include "window/paper/PaperShaders.hpp"

// Allocation/readback prerequisites must stop the test rather than let later
// comparisons pass on empty or unrelated framebuffer contents.
#define REQUIRE(expr)                                 \
    do {                                              \
        if (!(expr)) {                                \
            report(false, #expr, __FILE__, __LINE__); \
            std::exit(EXIT_FAILURE);                  \
        }                                             \
    } while (false)

namespace {
    constexpr int WIDTH = 128, HEIGHT = 96;
    constexpr int SHADOW_CANVAS_WIDTH = 320, SHADOW_CANVAS_HEIGHT = 256;
    using Pixel = std::array<unsigned char, 4>;
    using Image = std::vector<Pixel>;
    struct Target {
        GLuint framebuffer = 0, texture = 0;
        explicit Target(GLsizei width = WIDTH, GLsizei height = HEIGHT) {
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexImage2D(
                GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glGenFramebuffers(1, &framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            REQUIRE(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        }
        ~Target() {
            glDeleteFramebuffers(1, &framebuffer);
            glDeleteTextures(1, &texture);
        }
        Target(const Target &) = delete;
        Target &operator=(const Target &) = delete;
    };
    GLuint upload(const Image &pixels, GLsizei width = WIDTH, GLsizei height = HEIGHT) {
        GLuint texture = 0;
        glGenTextures(1, &texture);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return texture;
    }
    Image read(GLuint framebuffer, int width = WIDTH, int height = HEIGHT) {
        Image pixels(static_cast<std::size_t>(width * height));
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return pixels;
    }
    Pixel top(const Image &pixels, int x, int y, int width = WIDTH, int height = HEIGHT) {
        return pixels[static_cast<std::size_t>((height - 1 - y) * width + x)];
    }
    void near(Pixel actual, Pixel expected) {
        bool equal = true;
        for (std::size_t channel = 0; channel < 4; ++channel)
            equal = equal && std::abs(static_cast<int>(actual[channel]) -
                                      static_cast<int>(expected[channel])) <= 1;
        if (!equal)
            std::fprintf(stderr,
                "pixel actual=(%u,%u,%u,%u) expected=(%u,%u,%u,%u)\n",
                actual[0],
                actual[1],
                actual[2],
                actual[3],
                expected[0],
                expected[1],
                expected[2],
                expected[3]);
        CHECK(equal);
    }
    SPaperTarget placement() {
        return {.canvas = {WIDTH, HEIGHT},
            .origin = {},
            .source = {0, 0, WIDTH, HEIGHT},
            .texture_origin = {},
            .texture_size = {WIDTH, HEIGHT}};
    }
    hyprimate::PaperSurface sheet() {
        const double unit = std::sqrt(static_cast<double>(WIDTH) * HEIGHT);
        const double x = WIDTH / (2 * unit), y = HEIGHT / (2 * unit);
        hyprimate::PaperSurface surface;
        surface.size = {WIDTH, HEIGHT};
        surface.shading = 0;
        surface.points = {
            {{-x, -y, 0}, {0, 0}}, {{x, -y, 0}, {1, 0}}, {{x, y, 0}, {1, 1}}, {{-x, y, 0}, {0, 1}}};
        surface.faces = {{{0, 1, 2}, {}}, {{0, 2, 3}, {}}};
        return surface;
    }
    Image printed_text() {
        Image pixels(WIDTH * HEIGHT);
        // One-pixel stems/counters, alternating lines, translucent coloured header.
        // The exact native endpoint must retain every stroke without resampling blur.
        for (int y = 0; y < HEIGHT; ++y)
            for (int x = 0; x < WIDTH; ++x) {
                const bool ink = y % 9 >= 2 && y % 9 < 7 && x % 6 < 4 &&
                                 (x % 6 == 0 || y % 9 == 2 || (y % 9 == 4 && x % 6 < 3));
                pixels[y * WIDTH + x] = ink ? Pixel{12, 18, 24, 255} : Pixel{236, 240, 244, 255};
                if (y < 12) pixels[y * WIDTH + x] = {static_cast<unsigned char>(x), 48, 64, 128};
            }
        return pixels;
    }
    void native_text_and_crop(
        CPaperMaterial &material, GLuint texture, const Target &output, const Image &source) {
        auto surface = sheet();
        surface.shading = 1;
        auto target = placement();
        CHECK(material.draw(surface, target, texture, output.framebuffer));
        const auto actual = read(output.framebuffer);
        std::size_t mismatches = 0;
        for (int y = 0; y < HEIGHT; ++y)
            for (int x = 0; x < WIDTH; ++x) {
                const auto pixel = top(actual, x, y);
                const auto expectedValue = source[y * WIDTH + x];
                bool equal = true;
                for (std::size_t channel = 0; channel < 4; ++channel)
                    equal = equal && std::abs(static_cast<int>(pixel[channel]) -
                                              static_cast<int>(expectedValue[channel])) <= 1;
                if (!equal && ++mismatches <= 4) {
                    std::fprintf(stderr, "native mismatch x=%d y=%d ", x, y);
                    near(pixel, expectedValue);
                }
            }
        CHECK(mismatches == 0);
        // Canvas/source/texture origins are independent. Source scaling uses geometric
        // mean units; cropping samples the corresponding capture rectangle, not all UVs.
        target.origin = {100, 200};
        target.source = {124, 216, 64, 48};
        target.texture_origin = {100, 200};
        CHECK(material.draw(surface, target, texture, output.framebuffer));
        const auto crop = read(output.framebuffer);
        near(top(crop, 8, 8), {0, 0, 0, 0});
        near(top(crop, 56, 40), source[40 * WIDTH + 56]);
        target.alpha = .5F;
        surface.opacity = .5F;
        CHECK(material.draw(surface, target, texture, output.framebuffer));
        const auto faded = read(output.framebuffer);
        auto expected = source[40 * WIDTH + 56];
        for (auto &channel : expected)
            channel = static_cast<unsigned char>(std::lround(channel * .25));
        near(top(faded, 56, 40), expected);
    }
    void sided_depth_and_holes(CPaperMaterial &material, const Target &output) {
        Image colors(WIDTH * HEIGHT);
        for (int y = 0; y < HEIGHT; ++y)
            for (int x = 0; x < WIDTH; ++x)
                colors[y * WIDTH + x] =
                    x < WIDTH / 2 ? Pixel{120, 12, 6, 128} : Pixel{4, 100, 20, 128};
        const auto texture = upload(colors);
        auto surface = sheet();
        // Two overlapping sheets, arbitrary submission order, opposite windings.
        for (auto &point : surface.points) point.uv = {.25, .5};
        auto front = sheet();
        for (auto &point : front.points) {
            point.position.z = .5;
            point.uv = {.75, .5};
        }
        surface.points.insert(surface.points.end(), front.points.begin(), front.points.end());
        surface.faces.push_back({{6, 5, 4}, {}});
        surface.faces.push_back({{7, 6, 4}, {}});
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        near(top(read(output.framebuffer), 64, 48), {4, 100, 20, 128});
        std::reverse(surface.faces.begin(), surface.faces.end());
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        near(top(read(output.framebuffer), 64, 48), {4, 100, 20, 128});
        // Transparent foreground does not hide the sheet behind or contaminate alpha.
        for (auto &pixel : colors)
            if (pixel[1] == 100) pixel = {0, 0, 0, 0};
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexSubImage2D(
            GL_TEXTURE_2D, 0, 0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, colors.data());
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        near(top(read(output.framebuffer), 64, 48), {120, 12, 6, 128});
        glDeleteTextures(1, &texture);
    }
    void crease_and_contact(CPaperMaterial &material, GLuint texture, const Target &output) {
        auto surface = sheet();
        surface.points[3].position.z = .4;
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        auto vertices = material.vertices();
        CHECK(vertices.size() == 24);
        CHECK(vertices[0].nx == vertices[12].nx);
        CHECK(vertices[0].ny == vertices[12].ny);
        CHECK(vertices[0].nz == vertices[12].nz);
        const auto linearX = (surface.points[0].position.x + surface.points[1].position.x) * .5;
        const auto linearY = (surface.points[0].position.y + surface.points[1].position.y) * .5;
        const auto linearZ = (surface.points[0].position.z + surface.points[1].position.z) * .5;
        const auto dx = vertices[1].x - linearX, dy = vertices[1].y - linearY,
                   dz = vertices[1].z - linearZ;
        CHECK(std::sqrt(dx * dx + dy * dy + dz * dz) > 1e-5);
        CHECK(std::sqrt(dx * dx + dy * dy + dz * dz) <= hyprimate::PAPER_PATCH_BULGE + 1e-6);
        // Only the second triangle marks the shared diagonal. Both sides must respect it.
        surface.faces[1].crease[0] = 1;
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        vertices = material.vertices();
        CHECK(std::abs(vertices[0].nx - vertices[12].nx) > .01F);
        constexpr std::array<std::size_t, 3> corners{0, 4, 8};
        for (std::size_t face = 0; face < surface.faces.size(); ++face)
            for (std::size_t corner = 0; corner < 3; ++corner) {
                const auto positionValue =
                    surface.points[surface.faces[face].vertex[corner]].position;
                const auto vertexValue = vertices[face * 12 + corners[corner]];
                CHECK(vertexValue.x == static_cast<float>(positionValue.x));
                CHECK(vertexValue.y == static_cast<float>(positionValue.y));
                CHECK(vertexValue.z == static_cast<float>(positionValue.z));
            }
        // A CCD contact anywhere on an incident face makes all its patches linear.
        surface.faces[1].crease[0] = 0;
        surface.points[0].contact = true;
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        vertices = material.vertices();
        CHECK(std::abs(vertices[1].x - linearX) < 1e-7);
        CHECK(std::abs(vertices[1].y - linearY) < 1e-7);
        CHECK(std::abs(vertices[1].z - linearZ) < 1e-7);
        // A render-only remesh of a planar panel must not change geometry or text.
        surface = sheet();
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        const auto before = read(output.framebuffer);
        surface.points.push_back({{0, 0, 0}, {.5, .5}});
        surface.faces = {{{0, 1, 4}, {}}, {{1, 2, 4}, {}}, {{2, 3, 4}, {}}, {{3, 0, 4}, {}}};
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        CHECK(before == read(output.framebuffer));
    }
    void invalid_crease(CPaperMaterial &material, GLuint texture, const Target &output) {
        auto surface = sheet();
        surface.points[3].position.z = .4;
        const std::array invalid{std::numeric_limits<float>::quiet_NaN(),
            std::numeric_limits<float>::infinity(),
            -std::numeric_limits<float>::infinity()};
        for (std::size_t face = 0; face < surface.faces.size(); ++face) {
            for (std::size_t edge = 0; edge < 3; ++edge) {
                for (const float value : invalid) {
                    surface.faces[face].crease[edge] = value;
                    CHECK(!material.draw(surface, placement(), texture, output.framebuffer));
                    surface.faces[face].crease[edge] = 0;
                    CHECK(material.draw(surface, placement(), texture, output.framebuffer));
                }
            }
        }
        const std::array finite{std::numeric_limits<float>::denorm_min(),
            std::numeric_limits<float>::max(),
            -std::numeric_limits<float>::max()};
        // Finite crease values remain usable: the material clamps them to [0, 1].
        for (const float value : finite) {
            surface.faces[1].crease[0] = value;
            CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        }
    }
    void continuous_crease(CPaperMaterial &material, GLuint texture, const Target &output) {
        auto surface = sheet();
        surface.points[3].position.z = .4;
        SPaperVertex previous_normal{}, previous_midpoint{};
        for (int step = 0; step <= 100; ++step) {
            surface.faces[1].crease[0] = static_cast<float>(step) / 100;
            CHECK(material.draw(surface, placement(), texture, output.framebuffer));
            const auto verticesValue = material.vertices();
            if (step > 0) {
                CHECK(std::abs(verticesValue[0].nx - previous_normal.nx) < .03F);
                CHECK(std::abs(verticesValue[0].ny - previous_normal.ny) < .03F);
                CHECK(std::abs(verticesValue[0].nz - previous_normal.nz) < .03F);
                CHECK(std::abs(verticesValue[1].x - previous_midpoint.x) < .0005F);
                CHECK(std::abs(verticesValue[1].y - previous_midpoint.y) < .0005F);
                CHECK(std::abs(verticesValue[1].z - previous_midpoint.z) < .0005F);
            }
            previous_normal = verticesValue[0];
            previous_midpoint = verticesValue[1];
        }
    }
    void composite_orientation(CPaperMaterial &material, GLuint texture, const Target &output) {
        auto surface = sheet();
        surface.shading = 1;
        auto target = placement();
        target.origin = {100, 200};
        target.source = {112, 208, 60, 40};
        target.texture_origin = {100, 200};
        // Asymmetric physical deformation distinguishes a framebuffer-boundary fix
        // from merely flipping the captured UVs inside otherwise inverted geometry.
        surface.points[1].position.x *= .7;
        surface.points[2].position.z = .15;
        CHECK(material.draw(surface, target, texture, output.framebuffer));
        const auto glLayout = read(output.framebuffer);
        target.output_top_first = true;
        CHECK(material.draw(surface, target, texture, output.framebuffer));
        const auto compositorLayout = read(output.framebuffer);
        for (int y = 0; y < HEIGHT; ++y)
            for (int x = 0; x < WIDTH; ++x)
                CHECK(compositorLayout[y * WIDTH + x] == top(glLayout, x, y));
        CHECK(compositorLayout[10 * WIDTH + 20][3] > 0);
        CHECK(compositorLayout[70 * WIDTH + 20][3] == 0);
        CHECK(compositorLayout[10 * WIDTH + 90][3] == 0);
    }
    void thickness_and_matte(CPaperMaterial &material, const Target &output) {
        const auto texture = upload(Image(WIDTH * HEIGHT, Pixel{210, 210, 210, 230}));
        auto surface = sheet();
        surface.shading = 1;
        for (auto &point : surface.points) {
            const double yValue = point.position.y;
            point.position.y = yValue * std::cos(1.25);
            point.position.z = yValue * std::sin(1.25);
        }
        surface.thickness = .003F;
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        const auto thin = read(output.framebuffer);
        surface.thickness = .006F;
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        const auto thick = read(output.framebuffer);
        CHECK(top(thin, 64, 48)[0] > top(thick, 64, 48)[0] + 1);
        for (std::size_t pixel = 0; pixel < thin.size(); ++pixel)
            CHECK(thin[pixel][3] == thick[pixel][3]);
        // Repeatability under a fixed physical/material camera: no temporal grain.
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        CHECK(thick == read(output.framebuffer));
        // The minified fibre ensemble keeps a matte diffuse lobe even when both
        // spatial grain bands are filtered out. Compare against the otherwise
        // identical Lambert+thickness response, not unrelated surface samples.
        const double lightZ = 1 / std::sqrt(1 + .32 * .32 + .42 * .42);
        const double diffuse = (.42 * std::sin(1.25) + std::cos(1.25)) * lightZ;
        const double lambert = std::clamp(1 + .62 * (diffuse - lightZ), .42, 1.08);
        const double grazing = 1 - std::cos(1.25);
        const double withoutMatte = 210 * lambert * (1 - .18 * grazing * grazing * .6);
        CHECK(top(thick, 64, 48)[0] + 2 < withoutMatte);
        glDeleteTextures(1, &texture);
    }
    void fold_shadow(CPaperMaterial &material, const Target &output) {
        const Image white(WIDTH * HEIGHT, Pixel{200, 200, 200, 220});
        const auto texture = upload(white);
        auto surface = sheet();
        surface.shading = 1;
        // A parallel, raised half-panel: same normals, so only geometric occlusion can
        // darken the receiver just to its right. No crease/depth means no fake decal.
        auto raised = sheet();
        for (auto &point : raised.points) {
            point.position.x = point.position.x * .3 - .15;
            point.position.y *= .5;
            point.position.z = .22;
        }
        surface.points.insert(surface.points.end(), raised.points.begin(), raised.points.end());
        surface.faces.push_back({{4, 5, 6}, {}});
        surface.faces.push_back({{4, 6, 7}, {}});
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        const auto shadow = read(output.framebuffer);
        bool found = false;
        for (int y = HEIGHT / 3; y < HEIGHT * 2 / 3; ++y)
            for (int x = WIDTH / 3; x < WIDTH * 2 / 3; ++x) {
                const auto pixelValue = top(shadow, x, y);
                CHECK(pixelValue[3] == 220);
                found = found || pixelValue[0] < 190;
            }
        CHECK(found);
        surface.shading = 0;
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        const auto unshaded = read(output.framebuffer);
        surface.shading = .5F;
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        const auto halfShade = read(output.framebuffer);
        for (std::size_t pixel = 0; pixel < shadow.size(); ++pixel) {
            CHECK(shadow[pixel][3] == unshaded[pixel][3]);
            CHECK(halfShade[pixel][3] == unshaded[pixel][3]);
            CHECK(halfShade[pixel][0] >= shadow[pixel][0]);
            CHECK(halfShade[pixel][0] <= unshaded[pixel][0]);
        }
        surface.shading = 1;
        surface.points.resize(4);
        surface.faces.resize(2);
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        near(top(read(output.framebuffer), 64, 48), {200, 200, 200, 220});
        // A caster entirely outside the CAMERA image must still darken a visible
        // receiver. Screen-depth effects cannot pass this directional-shadow test.
        auto offscreen = sheet();
        for (auto &point : offscreen.points) {
            point.position.x = point.position.x * .1 - .68;
            point.position.y *= .25;
            point.position.z = .7;
        }
        surface.points.insert(
            surface.points.end(), offscreen.points.begin(), offscreen.points.end());
        surface.faces.push_back({{4, 5, 6}, {}});
        surface.faces.push_back({{4, 6, 7}, {}});
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        const auto offscreenValue = read(output.framebuffer);
        bool cast = false;
        for (int y = HEIGHT / 3; y < HEIGHT * 3 / 4; ++y)
            for (int x = 0; x < WIDTH / 4; ++x) cast = cast || top(offscreenValue, x, y)[0] < 180;
        CHECK(cast);
        glDeleteTextures(1, &texture);
    }
    void desktop_shadow(CPaperMaterial &material, const Target &output) {
        const Image white(WIDTH * HEIGHT, Pixel{255, 255, 255, 255});
        const auto texture = upload(white);
        auto surface = sheet();
        for (auto &point : surface.points) {
            point.position.x *= .4;
            point.position.y *= .4;
        }
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        const auto reconstructed = read(output.framebuffer);
        surface.interaction_mesh = true;
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        const auto flat = read(output.framebuffer);
        CHECK(flat == reconstructed);
        CHECK(material.vertices().size() == surface.faces.size() * 3);
        surface.shadow_strength = 1;
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        CHECK(flat == read(output.framebuffer));  // no desktop darkening at z=0
        for (auto &point : surface.points) point.position.z = .35;
        surface.shadow_strength = 0;
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        const auto baseline = read(output.framebuffer);
        surface.shadow_strength = 1;
        glBlendEquationSeparate(GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_SUBTRACT);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        const auto shadow = read(output.framebuffer);
        GLint state = 0;
        glGetIntegerv(GL_BLEND_EQUATION_RGB, &state);
        CHECK(state == GL_FUNC_REVERSE_SUBTRACT);
        glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &state);
        CHECK(state == GL_FUNC_SUBTRACT);
        glGetIntegerv(GL_BLEND_SRC_RGB, &state);
        CHECK(state == GL_SRC_ALPHA);
        glGetIntegerv(GL_BLEND_DST_RGB, &state);
        CHECK(state == GL_ONE);
        glGetIntegerv(GL_BLEND_SRC_ALPHA, &state);
        CHECK(state == GL_ZERO);
        glGetIntegerv(GL_BLEND_DST_ALPHA, &state);
        CHECK(state == GL_ONE);
        int outside = 0;
        for (std::size_t pixel = 0; pixel < shadow.size(); ++pixel) {
            if (baseline[pixel][3] != 0 || shadow[pixel][3] == 0) continue;
            ++outside;
            CHECK(shadow[pixel][0] == 0 && shadow[pixel][1] == 0 && shadow[pixel][2] == 0);
            CHECK(shadow[pixel][3] < 46);
        }
        CHECK(outside > 20);
        near(top(shadow, 5, 5), {0, 0, 0, 0});
        near(top(shadow, 120, 88), {0, 0, 0, 0});
        const auto opaqueAlpha = top(shadow, 93, 78)[3];
        CHECK(opaqueAlpha > 0);
        auto holes = white;
        for (int y = 0; y < HEIGHT; ++y)
            for (int x = 45; x <= 82; ++x) holes[y * WIDTH + x] = {0, 0, 0, 0};
        const auto holesValue = upload(holes);
        CHECK(material.draw(surface, placement(), holesValue, output.framebuffer));
        const auto cutout = read(output.framebuffer);
        near(top(cutout, 76, 78), {0, 0, 0, 0});
        CHECK(top(cutout, 93, 78)[3] == opaqueAlpha);
        const Image translucent(WIDTH * HEIGHT, Pixel{128, 128, 128, 128});
        const auto half = upload(translucent);
        CHECK(material.draw(surface, placement(), half, output.framebuffer));
        const auto halfAlpha = top(read(output.framebuffer), 93, 78)[3];
        CHECK(halfAlpha > 0 && halfAlpha < opaqueAlpha);
        surface.shadow_strength = .5;
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        const auto halfStrength = top(read(output.framebuffer), 93, 78)[3];
        CHECK(halfStrength > 0 && halfStrength < opaqueAlpha);
        // Different caster heights must move the footprint, not fade a static rectangle.
        for (auto &point : surface.points) point.position.z = .08;
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        near(top(read(output.framebuffer), 93, 78), {0, 0, 0, 0});
        surface.shadow_strength = 0;
        for (auto &point : surface.points) point.position.z = .35;
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        CHECK(baseline == read(output.framebuffer));  // exact zero bypass after active shadow
        CHECK(glGetError() == GL_NO_ERROR);
        glBlendEquation(GL_FUNC_ADD);
        glDeleteTextures(1, &half);
        glDeleteTextures(1, &holesValue);
        glDeleteTextures(1, &texture);
    }
    void shadow_containment(CPaperMaterial &material) {
        const Image white(WIDTH * HEIGHT, Pixel{255, 255, 255, 255});
        const auto texture = upload(white);
        const Target shadowOutput(SHADOW_CANVAS_WIDTH, SHADOW_CANVAS_HEIGHT);
        const std::array cases{std::array{96.0, 72.0, 0.18, -0.12, 0.025, -0.015},
            std::array{112.0, 64.0, 0.36, 0.14, -0.035, 0.01},
            std::array{80.0, 88.0, 0.56, -0.22, 0.015, 0.04}};
        for (const auto &test : cases) {
            const double width = test[0], height = test[1], lift = test[2], lateral = test[3];
            const double slopeX = test[4], slopeY = test[5];
            const double unit = std::sqrt(width * height);
            const double x = width * .5 / unit, y = height * .5 / unit;
            auto surface = sheet();
            surface.size = {width, height};
            surface.interaction_mesh = true;
            surface.shadow_strength = 1;
            surface.points = {{{-x + lateral, -y, lift - slopeX - slopeY}, {0, 0}},
                {{x + lateral, -y, lift + slopeX - slopeY}, {1, 0}},
                {{x + lateral, y, lift + slopeX + slopeY}, {1, 1}},
                {{-x + lateral, y, lift - slopeX + slopeY}, {0, 1}}};
            const auto target = SPaperTarget{.canvas = {SHADOW_CANVAS_WIDTH, SHADOW_CANVAS_HEIGHT},
                .origin = {(width - SHADOW_CANVAS_WIDTH) * .5,
                    (height - SHADOW_CANVAS_HEIGHT) * .5},
                .source = {0, 0, width, height},
                .texture_origin = {},
                .texture_size = {WIDTH, HEIGHT}};
            CHECK(target.source.w * .5 - target.origin.x == SHADOW_CANVAS_WIDTH * .5);
            CHECK(target.source.h * .5 - target.origin.y == SHADOW_CANVAS_HEIGHT * .5);
            surface.shadow_strength = 0;
            CHECK(material.draw(surface, target, texture, shadowOutput.framebuffer));
            const auto baseline =
                read(shadowOutput.framebuffer, SHADOW_CANVAS_WIDTH, SHADOW_CANVAS_HEIGHT);
            surface.shadow_strength = 1;
            CHECK(material.draw(surface, target, texture, shadowOutput.framebuffer));
            const auto shadow =
                read(shadowOutput.framebuffer, SHADOW_CANVAS_WIDTH, SHADOW_CANVAS_HEIGHT);
            const auto bounds = hyprimate::paper_bounds(surface, target.source);
            const double offsetX = (SHADOW_CANVAS_WIDTH - width) * .5;
            const double offsetY = (SHADOW_CANVAS_HEIGHT - height) * .5;
            CHECK(offsetX + bounds.x > 0);
            CHECK(offsetX + bounds.x + bounds.w < SHADOW_CANVAS_WIDTH);
            CHECK(offsetY + bounds.y > 0);
            CHECK(offsetY + bounds.y + bounds.h < SHADOW_CANVAS_HEIGHT);
            int pixels = 0, shadow_pixels = 0;
            for (int py = 0; py < SHADOW_CANVAS_HEIGHT; ++py)
                for (int px = 0; px < SHADOW_CANVAS_WIDTH; ++px) {
                    const auto base =
                        top(baseline, px, py, SHADOW_CANVAS_WIDTH, SHADOW_CANVAS_HEIGHT);
                    const auto pixel =
                        top(shadow, px, py, SHADOW_CANVAS_WIDTH, SHADOW_CANVAS_HEIGHT);
                    if (base == pixel) continue;
                    ++pixels;
                    if (base[3] == 0 && pixel[3] > 0) ++shadow_pixels;
                    CHECK(px + .5 >= offsetX + bounds.x - 1);
                    CHECK(px + .5 <= offsetX + bounds.x + bounds.w + 1);
                    CHECK(py + .5 >= offsetY + bounds.y - 1);
                    CHECK(py + .5 <= offsetY + bounds.y + bounds.h + 1);
                }
            CHECK(pixels > 0);
            CHECK(shadow_pixels > 0);
        }
        glDeleteTextures(1, &texture);
    }
    Pixel shadow_backing_size_pixel() {
        constexpr std::string_view vertex = R"(#version 300 es
            void main() {
                vec2 point = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
                gl_Position = vec4(point * 2.0 - 1.0, 0.0, 1.0);
            })";
        constexpr std::string_view fragment = R"(#version 300 es
            precision highp float;
            uniform sampler2D shadow;
            out vec4 color;
            void main() {
                ivec2 size = textureSize(shadow, 0);
                color = vec4(float(size.x & 255), float(size.x >> 8),
                             float(size.y & 255), float(size.y >> 8)) / 255.0;
            })";
        const GLuint program = gl_harness::build_program(vertex, fragment);
        REQUIRE(program != 0);

        GLint old_active_texture = 0, old_program = 0, old_vao = 0;
        GLint old_read_framebuffer = 0, old_draw_framebuffer = 0;
        GLint old_viewport[4]{}, old_texture = 0, old_sampler = 0;
        const GLboolean oldBlend = glIsEnabled(GL_BLEND);
        const GLboolean oldDepth = glIsEnabled(GL_DEPTH_TEST);
        const GLboolean oldScissor = glIsEnabled(GL_SCISSOR_TEST);
        GLboolean old_color_mask[4]{};
        glGetIntegerv(GL_ACTIVE_TEXTURE, &old_active_texture);
        glGetIntegerv(GL_CURRENT_PROGRAM, &old_program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &old_vao);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_read_framebuffer);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw_framebuffer);
        glGetIntegerv(GL_VIEWPORT, old_viewport);
        glGetBooleanv(GL_COLOR_WRITEMASK, old_color_mask);

        glActiveTexture(GL_TEXTURE1);
        GLint shadow_texture = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &shadow_texture);
        REQUIRE(shadow_texture != 0);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_texture);
        glGetIntegerv(GL_SAMPLER_BINDING, &old_sampler);

        GLuint vao = 0;
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        const Target queryOutput(1, 1);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(shadow_texture));
        glBindSampler(0, 0);
        glUseProgram(program);
        glUniform1i(glGetUniformLocation(program, "shadow"), 0);
        glViewport(0, 0, 1, 1);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        const auto pixel = read(queryOutput.framebuffer, 1, 1).front();

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(old_texture));
        glBindSampler(0, static_cast<GLuint>(old_sampler));
        glActiveTexture(static_cast<GLenum>(old_active_texture));
        glUseProgram(static_cast<GLuint>(old_program));
        glBindVertexArray(static_cast<GLuint>(old_vao));
        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(old_read_framebuffer));
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(old_draw_framebuffer));
        glViewport(old_viewport[0], old_viewport[1], old_viewport[2], old_viewport[3]);
        (oldBlend == GL_TRUE ? glEnable : glDisable)(GL_BLEND);
        (oldDepth == GL_TRUE ? glEnable : glDisable)(GL_DEPTH_TEST);
        (oldScissor == GL_TRUE ? glEnable : glDisable)(GL_SCISSOR_TEST);
        glColorMask(old_color_mask[0], old_color_mask[1], old_color_mask[2], old_color_mask[3]);

        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(program);
        return pixel;
    }

    void isolation_and_resize(
        GLuint program, CPaperMaterial &material, GLuint texture, const Target &output) {
        CPaperMaterial scratch;
        REQUIRE(scratch.initialize(program));
        auto surface = sheet();
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        const auto before = read(output.framebuffer);
        auto small = placement();
        small.canvas = {64, 48};
        small.source = {0, 0, 64, 48};
        glDepthFunc(GL_GEQUAL);
        glDepthMask(GL_FALSE);
        glClearDepthf(.25F);
        glClearColor(.1F, .2F, .3F, .4F);
        CHECK(scratch.draw(surface, small, texture, output.framebuffer));
        GLint function = 0;
        GLboolean mask = GL_TRUE;
        GLfloat clear = 0;
        glGetIntegerv(GL_DEPTH_FUNC, &function);
        glGetBooleanv(GL_DEPTH_WRITEMASK, &mask);
        glGetFloatv(GL_DEPTH_CLEAR_VALUE, &clear);
        CHECK(function == GL_GEQUAL);
        CHECK(mask == GL_FALSE);
        CHECK(clear == .25F);
        CHECK(material.draw(surface, placement(), texture, output.framebuffer));
        CHECK(before == read(output.framebuffer));
        surface.faces[0].vertex[0] = 99999;
        CHECK(!material.draw(surface, placement(), texture, output.framebuffer));
        CHECK(!material.draw(sheet(), placement(), 0, output.framebuffer));
        // Grow in each axis independently, then return to a small shaded canvas.
        // Shadow allocation is separately capped, not the retained colour high-water.
        surface = sheet();
        surface.shading = 1;
        auto tall = placement();
        tall.canvas = {64, 1536};
        CHECK(scratch.draw(surface, tall, texture, output.framebuffer));
        auto wide = placement();
        wide.canvas = {1536, 64};
        CHECK(scratch.draw(surface, wide, texture, output.framebuffer));
        CHECK(shadow_backing_size_pixel() == (Pixel{0, 4, 0, 4}));
        CHECK(glGetError() == GL_NO_ERROR);
        CHECK(scratch.draw(surface, placement(), texture, output.framebuffer));
        CHECK(before == read(output.framebuffer));
        CHECK(glGetError() == GL_NO_ERROR);
        scratch.release();
    }

    void allocation_retry(GLuint program, GLuint texture, const Target &output) {
        using gl_harness::Allocation;
        auto surface = sheet();
        surface.shading = 1;
        const auto target = placement();
        auto grown = target;
        grown.canvas = {192, 160};
        for (const auto [allocation, occurrence] : std::array{std::pair{Allocation::Texture2d, 1U},
                 std::pair{Allocation::Texture2d, 2U},
                 std::pair{Allocation::Renderbuffer, 1U},
                 std::pair{Allocation::Buffer, 1U}}) {
            CPaperMaterial material;
            REQUIRE(material.initialize(program));
            {
                const gl_harness::FailAllocation fail(allocation, occurrence);
                CHECK(!material.draw(surface, target, texture, output.framebuffer));
            }
            REQUIRE(material.draw(surface, target, texture, output.framebuffer));
            GLint old_framebuffer = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_framebuffer);
            const auto before = read(output.framebuffer);
            REQUIRE(std::any_of(
                before.begin(), before.end(), [](const Pixel &pixel) { return pixel[3] != 0; }));
            GLint old_shadow = 0, old_buffer = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_shadow);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &old_buffer);
            auto larger_mesh = surface;
            // Coplanar duplicate triangles increase VBO demand without changing
            // the visible sheet or introducing solver/model dependencies.
            larger_mesh.faces.insert(
                larger_mesh.faces.end(), surface.faces.begin(), surface.faces.end());
            larger_mesh.faces.insert(
                larger_mesh.faces.end(), surface.faces.begin(), surface.faces.end());
            const bool bufferValue = allocation == Allocation::Buffer;
            {
                const gl_harness::FailAllocation fail(allocation, occurrence);
                CHECK(!material.draw(bufferValue ? larger_mesh : surface,
                    bufferValue ? target : grown,
                    texture,
                    output.framebuffer));
            }
            REQUIRE(material.draw(surface, target, texture, output.framebuffer));
            GLint framebuffer = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &framebuffer);
            CHECK(framebuffer == old_framebuffer);
            CHECK(before == read(output.framebuffer));
            GLint shadow = 0, buffer = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &shadow);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &buffer);
            CHECK(shadow == old_shadow);
            CHECK(buffer == old_buffer);
            REQUIRE(material.draw(bufferValue ? larger_mesh : surface,
                bufferValue ? target : grown,
                texture,
                output.framebuffer));
            const auto retried = read(output.framebuffer);
            REQUIRE(std::any_of(
                retried.begin(), retried.end(), [](const Pixel &pixel) { return pixel[3] != 0; }));
            REQUIRE(material.draw(bufferValue ? larger_mesh : surface,
                bufferValue ? target : grown,
                texture,
                output.framebuffer));
            CHECK(retried == read(output.framebuffer));
            REQUIRE(material.draw(surface, target, texture, output.framebuffer));
            CHECK(before == read(output.framebuffer));
            CHECK(glGetError() == GL_NO_ERROR);
            material.release();
        }
        CPaperMaterial material;
        CHECK(!material.initialize(0));
        const auto unlinked = glCreateProgram();
        REQUIRE(unlinked != 0);
        CHECK(!material.initialize(unlinked));
        CHECK(!material.initialize(unlinked));
        glDeleteProgram(unlinked);
        REQUIRE(material.initialize(program));
        auto invalid = target;
        for (const double dimension : {std::numeric_limits<double>::infinity(),
                 std::numeric_limits<double>::quiet_NaN(),
                 static_cast<double>(std::numeric_limits<GLsizei>::max())}) {
            invalid.canvas.x = dimension;
            CHECK(!material.draw(surface, invalid, texture, output.framebuffer));
        }
        REQUIRE(material.draw(surface, target, texture, output.framebuffer));
        CHECK(glGetError() == GL_NO_ERROR);
        material.release();
    }

    void benchmark(GLuint program,
        int frames,
        int windows,
        float shading,
        int width,
        int height,
        int cells,
        bool crumpled) {
        std::vector<CPaperMaterial> materials(static_cast<std::size_t>(windows));
        for (auto &material : materials) CHECK(material.initialize(program));
        const Target output(width, height);
        const auto tile = printed_text();
        Image dense(static_cast<std::size_t>(width) * height);
        for (int row = 0; row < height; ++row)
            for (int col = 0; col < width; ++col)
                dense[static_cast<std::size_t>(row) * width + col] =
                    tile[(row % HEIGHT) * WIDTH + col % WIDTH];
        const auto texture = upload(dense, width, height);
        const SPaperTarget target{
            .canvas = {static_cast<double>(width), static_cast<double>(height)},
            .source = {0, 0, static_cast<double>(width), static_cast<double>(height)},
            .texture_size = {static_cast<double>(width), static_cast<double>(height)},
            .output_top_first = true};
        auto bank = crumpled ? bench::paper_pose_bank(windows,
                                   {static_cast<double>(width), static_cast<double>(height)},
                                   shading)
                             : std::vector<std::vector<hyprimate::PaperSurface>>{};
        if (crumpled)
            for (const auto &poses : bank) CHECK(!poses.empty());
        std::printf("gl_renderer=%s\n", reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
        auto surface = sheet();
        surface.size = {static_cast<double>(width), static_cast<double>(height)};
        surface.shading = shading;
        // Typical 169-node sheet by default; a larger cell count stress-tests refinement.
        const int cellsValue = cells;
        const double unit = std::sqrt(static_cast<double>(width) * height);
        surface.points.clear();
        surface.faces.clear();
        for (int row = 0; row <= cellsValue; ++row)
            for (int col = 0; col <= cellsValue; ++col) {
                const double u = static_cast<double>(col) / cellsValue,
                             v = static_cast<double>(row) / cellsValue;
                surface.points.push_back({{(u - .5) * width / unit,
                                              (v - .5) * height / unit,
                                              .12 * std::sin(u * 18) * std::sin(v * 15)},
                    {u, v}});
            }
        for (int row = 0; row < cellsValue; ++row)
            for (int col = 0; col < cellsValue; ++col) {
                const auto first = static_cast<std::uint32_t>(row * (cellsValue + 1) + col);
                surface.faces.push_back({{first, first + 1, first + cellsValue + 2}, {0, 0, 0}});
                surface.faces.push_back(
                    {{first, first + cellsValue + 2, first + cellsValue + 1}, {0, 0, 0}});
            }
        for (std::size_t window = 0; window < materials.size(); ++window) {
            const auto &pose_value = crumpled ? bank[window].front() : surface;
            CHECK(materials[window].draw(pose_value, target, texture, output.framebuffer));
        }
        (void)read(output.framebuffer);  // Warmup synchronization is outside the timed interval.
        const auto gen =
            reinterpret_cast<PFNGLGENQUERIESEXTPROC>(eglGetProcAddress("glGenQueriesEXT"));
        const auto begin =
            reinterpret_cast<PFNGLBEGINQUERYEXTPROC>(eglGetProcAddress("glBeginQueryEXT"));
        const auto end = reinterpret_cast<PFNGLENDQUERYEXTPROC>(eglGetProcAddress("glEndQueryEXT"));
        const auto result = reinterpret_cast<PFNGLGETQUERYOBJECTUI64VEXTPROC>(
            eglGetProcAddress("glGetQueryObjectui64vEXT"));
        const auto deleteValue =
            reinterpret_cast<PFNGLDELETEQUERIESEXTPROC>(eglGetProcAddress("glDeleteQueriesEXT"));
        bool timer = false;
        GLint extensions = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &extensions);
        for (GLint index = 0; index < extensions; ++index)
            timer = timer ||
                    std::strcmp(reinterpret_cast<const char *>(glGetStringi(GL_EXTENSIONS, index)),
                        "GL_EXT_disjoint_timer_query") == 0;
        timer = timer && gen && begin && end && result && deleteValue;
        GLuint query = 0;
        if (timer) {
            gen(1, &query);
            begin(GL_TIME_ELAPSED_EXT, query);
        }
        const auto start = std::chrono::steady_clock::now();
        bool success = true;
        for (int frame = 0; frame < frames; ++frame) {
            if (!crumpled)
                for (auto &point : surface.points)
                    point.position.z =
                        .12 * std::sin(point.uv.x * 18 + frame * .01) * std::sin(point.uv.y * 15);
            for (std::size_t window = 0; window < materials.size(); ++window) {
                const auto &pose =
                    crumpled ? bank[window][static_cast<std::size_t>(frame) % bank[window].size()]
                             : surface;
                success =
                    materials[window].draw(pose, target, texture, output.framebuffer) && success;
            }
        }
        const auto stop = std::chrono::steady_clock::now();
        if (timer) end(GL_TIME_ELAPSED_EXT);
        const double cpu = std::chrono::duration<double, std::milli>(stop - start).count();
        (void)read(output.framebuffer);  // Resolve after submission, never glFinish in timed path.
        std::printf(
            "paper mode=%s frames=%d windows=%d canvas=%dx%d shading=%.3f "
            "first_physical_triangles=%zu cpu_submit_ms=%.3f cpu_ms_per_draw=%.6f success=%d\n",
            crumpled ? "crumpled" : "sine",
            frames,
            windows,
            width,
            height,
            shading,
            crumpled ? bank.front().front().faces.size() : surface.faces.size(),
            cpu,
            cpu / (frames * windows),
            success ? 1 : 0);
        if (timer) {
            GLuint64 elapsed = 0;
            GLint disjoint = 0;
            result(query, GL_QUERY_RESULT_EXT, &elapsed);
            glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
            std::printf("gpu_elapsed_ms=%.3f gpu_ms_per_draw=%.6f gpu_disjoint=%d\n",
                static_cast<double>(elapsed) / 1e6,
                static_cast<double>(elapsed) / (1e6 * frames * windows),
                disjoint);
            deleteValue(1, &query);
        } else
            std::puts("gpu_timer=unavailable");
        CHECK(success);
        for (auto &material : materials) material.release();
        glDeleteTextures(1, &texture);
    }
}  // namespace

namespace {

    void shader_sentinels_and_shadow_holes(const Target &output) {
        constexpr std::string_view vertex = R"GLSL(#version 300 es
precision highp float;
out vec2 materialUV;
out vec3 surfaceNormal;
out vec3 surfacePosition;
uniform int shadowMode;
void main() {
    vec2 uv=gl_VertexID==0 ? vec2(0,0) : (gl_VertexID==1 ? vec2(2,0) : vec2(0,2));
    gl_Position=vec4(uv*2.0-1.0,0,1);
    materialUV=uv;
    surfaceNormal=vec3(0,0,1);
    surfacePosition=shadowMode==0 ? vec3(uv.x*0.001,uv.y*0.001,-0.1*uv.x) : vec3(0,0,0.35);
}
)GLSL";
        const GLuint program = gl_harness::build_program(vertex, paper_shader::FRAGMENT);
        CHECK(program != 0);
        if (!program) return;
        GLuint vao = 0, image_texture = 0, depth_texture = 0;
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        const Image white(WIDTH * HEIGHT, Pixel{255, 255, 255, 255});
        image_texture = upload(white);
        std::array<float, WIDTH * HEIGHT> empty_depth;
        empty_depth.fill(1.F);
        glGenTextures(1, &depth_texture);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, depth_texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_R32F, WIDTH, HEIGHT, 0, GL_RED, GL_FLOAT, empty_depth.data());
        glActiveTexture(GL_TEXTURE0);
        glUseProgram(program);
        glUniform1i(glGetUniformLocation(program, "image"), 0);
        glUniform1i(glGetUniformLocation(program, "sceneDepth"), 1);
        glUniform4f(glGetUniformLocation(program, "uvTransform"), 0, 0, 1, 1);
        glUniform4f(glGetUniformLocation(program, "uvBounds"), 0, 0, 1, 1);
        glUniform4f(glGetUniformLocation(program, "lightBounds"), 0, 0, 0.001F, 0.001F);
        glUniform2f(glGetUniformLocation(program, "shadowSize"), WIDTH, HEIGHT);
        glUniform2f(glGetUniformLocation(program, "lightRange"), -0.001F, 1);
        const std::array<float, 9> identity{1, 0, 0, 0, 1, 0, 0, 0, 1};
        glUniformMatrix3fv(
            glGetUniformLocation(program, "lightBasis"), 1, GL_FALSE, identity.data());
        glUniform1f(glGetUniformLocation(program, "opacity"), 1);
        glUniform1f(glGetUniformLocation(program, "shading"), 1);
        glUniform1f(glGetUniformLocation(program, "thickness"), 0.02F);
        glUniform1f(glGetUniformLocation(program, "shadowStrength"), 1);
        glBindFramebuffer(GL_FRAMEBUFFER, output.framebuffer);
        glViewport(0, 0, WIDTH, HEIGHT);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        const GLint mode = glGetUniformLocation(program, "shadowMode");
        const GLint pass = glGetUniformLocation(program, "depthPass");
        glUniform1i(mode, 0);
        glUniform1i(pass, 0);
        constexpr std::array<float, 4> clear{};
        glClearBufferfv(GL_COLOR, 0, clear.data());
        glDrawArrays(GL_TRIANGLES, 0, 3);
        near(top(read(output.framebuffer), 64, 48), {255, 255, 255, 255});

        Image holed = white;
        holed[48 * WIDTH + 64] = {0, 0, 0, 0};
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, image_texture);
        glTexSubImage2D(
            GL_TEXTURE_2D, 0, 0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, holed.data());
        glUniform1i(mode, 1);
        glUniform1i(pass, 2);
        glUniform4f(glGetUniformLocation(program, "lightBounds"), 0, 0, 1, 1);
        glUniform2f(glGetUniformLocation(program, "lightRange"), 0, 1);
        glClearBufferfv(GL_COLOR, 0, clear.data());
        glDrawArrays(GL_TRIANGLES, 0, 3);
        CHECK(read(output.framebuffer)[48 * WIDTH + 64][3] > 0);
        glDeleteTextures(1, &depth_texture);
        glDeleteTextures(1, &image_texture);
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(program);
    }
}  // namespace

// NOLINTNEXTLINE(misc-const-correctness): standard hosted main signature.
int main(int argc, char **argv) {
    const gl_harness::CContext context(WIDTH, HEIGHT);
    if (!context.valid()) {
        std::fprintf(stderr, "PaperMaterialTests: GLES 3 context unavailable\n");
        return 77;
    }
    const auto program = gl_harness::build_program(paper_shader::VERTEX, paper_shader::FRAGMENT);
    CHECK(program != 0);
    if (program == 0) return 1;
    glDisable(GL_DITHER);
    const Target output;
    const auto source = printed_text();
    const auto texture = upload(source);
    CPaperMaterial material;
    REQUIRE(material.initialize(program));
    if (argc > 1 &&
        (std::strcmp(argv[1], "--benchmark") == 0 || std::strcmp(argv[1], "--crumpled") == 0)) {
        const int frames = argc > 2 ? std::clamp(std::atoi(argv[2]), 1, 100000) : 240;
        const int windows = argc > 3 ? std::clamp(std::atoi(argv[3]), 1, 32) : 4;
        const float shading = argc > 4 ? std::clamp(std::strtof(argv[4], nullptr), 0.F, 1.F) : .7F;
        const int benchWidth = argc > 5 ? std::clamp(std::atoi(argv[5]), 64, 4096) : 1280;
        const int benchHeight = argc > 6 ? std::clamp(std::atoi(argv[6]), 64, 4096) : 720;
        const int cells = argc > 7 ? std::clamp(std::atoi(argv[7]), 2, 64) : 12;
        benchmark(program,
            frames,
            windows,
            shading,
            benchWidth,
            benchHeight,
            cells,
            std::strcmp(argv[1], "--crumpled") == 0);
    } else {
        native_text_and_crop(material, texture, output, source);
        sided_depth_and_holes(material, output);
        crease_and_contact(material, texture, output);
        invalid_crease(material, texture, output);
        continuous_crease(material, texture, output);
        composite_orientation(material, texture, output);
        thickness_and_matte(material, output);
        fold_shadow(material, output);
        desktop_shadow(material, output);
        shadow_containment(material);
        isolation_and_resize(program, material, texture, output);
        allocation_retry(program, texture, output);
        shader_sentinels_and_shadow_holes(output);
    }
    material.release();
    glDeleteTextures(1, &texture);
    glDeleteProgram(program);
    return g_failures == 0 ? 0 : 1;
}
