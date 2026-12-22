#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include <GLES3/gl32.h>

// Extension prototypes require core GLES types and calling conventions first.
#include <GLES2/gl2ext.h>
#include <png.h>
#include <unistd.h>

#include "Check.hpp"
#include "GlAllocationFault.hpp"
#include "GlHarness.hpp"
#include "PlanetRendererTestFixture.hpp"

namespace planet_renderer_tests {
    using namespace hyprimate::workspace;
    void check_depth(PlanetTestRenderer &renderer) {
        CHECK(renderer.prepare_depth(""));
        CHECK(!renderer.has_depth_image());
        CHECK(!renderer.prepare_depth("/planet-hop-missing-depth.png"));
        CHECK(!renderer.depth_error().empty());
        const auto path = (std::filesystem::temp_directory_path() /
                           ("planet-hop-depth-" + std::to_string(getpid()) + ".png"))
                              .string();
        const std::string oversize = path + ".oversize";
        png_image oversized{};
        oversized.version = PNG_IMAGE_VERSION;
        oversized.width = 4097;
        oversized.height = 1;
        oversized.format = PNG_FORMAT_GRAY;
        const std::vector<unsigned char> largeRow(4097);
        CHECK(png_image_write_to_file(
                  &oversized, oversize.c_str(), 0, largeRow.data(), 0, nullptr) != 0);
        CHECK(!renderer.prepare_depth(oversize));
        CHECK(!renderer.has_depth_image());
        std::filesystem::remove(oversize);
        const std::string malformed = path + ".bad";
        {
            std::ofstream invalid(malformed);
            invalid << "not a PNG";
        }
        CHECK(!renderer.prepare_depth(malformed));
        CHECK(!renderer.has_depth_image());
        std::filesystem::remove(malformed);
        const std::string emptyValue = path + ".empty";
        {
            const std::ofstream empty(emptyValue, std::ios::trunc);
        }
        CHECK(!renderer.prepare_depth(emptyValue));
        CHECK(!renderer.depth_error().empty());
        CHECK(renderer.depth_error().find("exceeds") == std::string::npos);
        std::filesystem::remove(emptyValue);
        png_image image{};
        image.version = PNG_IMAGE_VERSION;
        image.width = image.height = 2;
        image.format = PNG_FORMAT_GRAY;
        constexpr std::array<unsigned char, 4> pixels{0, 85, 170, 255};
        // Neither a missing file nor a failed decode may poison this path's cache.
        const std::string retryMissing = path + ".missing";
        std::filesystem::remove(retryMissing);
        CHECK(!renderer.prepare_depth(retryMissing));
        CHECK(png_image_write_to_file(&image, retryMissing.c_str(), 0, pixels.data(), 0, nullptr) !=
              0);
        CHECK(renderer.prepare_depth(retryMissing));
        CHECK(renderer.has_depth_image());
        CHECK(renderer.depth_error().empty());
        std::filesystem::remove(retryMissing);
        const std::string retryInvalid = path + ".invalid";
        {
            std::ofstream invalid(retryInvalid);
            invalid << "not a PNG";
        }
        CHECK(!renderer.prepare_depth(retryInvalid));
        CHECK(png_image_write_to_file(&image, retryInvalid.c_str(), 0, pixels.data(), 0, nullptr) !=
              0);
        CHECK(renderer.prepare_depth(retryInvalid));
        CHECK(renderer.has_depth_image());
        CHECK(renderer.depth_error().empty());
        std::filesystem::remove(retryInvalid);
        CHECK(png_image_write_to_file(&image, path.c_str(), 0, pixels.data(), 0, nullptr) != 0);
        CHECK(renderer.prepare_depth(path));
        CHECK(renderer.has_depth_image());
        CHECK(renderer.depth_error().empty());
        std::filesystem::remove(path);
        // A cached path is not synchronously re-decoded or restatted during rendering.
        CHECK(renderer.prepare_depth(path));
        CHECK(renderer.has_depth_image());
    }
    void check_allocation_retry() {
        const auto require = [](bool condition) {
            CHECK(condition);
            if (!condition) {
                std::exit(EXIT_FAILURE);
            }
        };
        PlanetTestRenderer renderer;
        require(renderer.initialize_raw());
        require(renderer.prepare_depth(""));
        constexpr std::array<unsigned char, 4> color{160, 90, 40, 255};
        const GLuint input = texture(1, 1, color.data());
        const GLuint outputValue = texture(WIDTH, HEIGHT, nullptr);
        require(input != 0 && outputValue != 0);
        PlanetFrameTextures textures;
        textures.source.wallpaper = textures.source.composite = input;
        textures.destination.wallpaper = textures.destination.composite = input;
        textures.output = outputValue;
        textures.width = WIDTH;
        textures.height = HEIGHT;
        const auto journey =
            planet_hop::make_journey({.identity = 1, .numbered = 1, .logical_order = 1},
                {.identity = 5, .numbered = 5, .logical_order = 2});
        auto frame = planet_hop::evaluate(journey, .5, static_cast<double>(WIDTH) / HEIGHT);
        PlanetRenderSettings settings;
        settings.quality = 0;
        settings.clouds = settings.lighting = false;
        settings.star_density = settings.atmosphere_intensity = 0;
        const auto draw = [&](double progress = .5,
                              std::span<const PlanetNeighborTextures> neighbors = {}) {
            return renderer.draw_raw(textures, frame, progress, settings, neighbors);
        };
        const auto read = [&] {
            std::vector<unsigned char> pixels(static_cast<std::size_t>(WIDTH * HEIGHT * 4));
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        };
        require(draw());
        const auto baseline = read();
        require(glGetError() == GL_NO_ERROR);
        // Neither a failed vertex store nor a failed index store publishes a VAO.
        for (const unsigned occurrence : {1U, 2U}) {
            settings.quality = static_cast<int>(occurrence);
            {
                const gl_harness::FailAllocation fail(gl_harness::Allocation::Buffer, occurrence);
                CHECK(!draw());
            }
            settings.quality = 0;
            require(draw());
            CHECK(read() == baseline);
            settings.quality = static_cast<int>(occurrence);
            require(draw());
            const auto retried = read();
            require(draw());
            CHECK(read() == retried);
        }
        settings.quality = 0;
        // Fill all eight depth slots, then fail the growth that would evict the
        // original size. The old small allocation and its pixels must still work.
        std::vector<GLuint> outputs;
        for (int index = 1; index < 8; ++index) {
            textures.width = WIDTH + index;
            textures.output = texture(textures.width, HEIGHT, nullptr);
            outputs.push_back(textures.output);
            require(textures.output != 0 && draw(0));
        }
        textures.width = WIDTH * 2;
        textures.height = HEIGHT * 2;
        textures.output = texture(textures.width, textures.height, nullptr);
        const GLuint large = textures.output;
        require(large != 0);
        {
            const gl_harness::FailAllocation fail(gl_harness::Allocation::Renderbuffer);
            CHECK(!draw(0));
        }
        textures.width = WIDTH;
        textures.height = HEIGHT;
        textures.output = outputValue;
        require(draw());
        CHECK(read() == baseline);
        textures.width = WIDTH * 2;
        textures.height = HEIGHT * 2;
        textures.output = large;
        require(draw(0));
        std::array<unsigned char, 4> center{};
        glReadPixels(WIDTH, HEIGHT, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, center.data());
        CHECK(center == color);
        textures.width = WIDTH;
        textures.height = HEIGHT;
        textures.output = outputValue;
        require(draw());
        CHECK(read() == baseline);

        // A failed color rebind can leave a COMPLETE FBO pointing at the old
        // image. Reject it rather than drawing into that retained attachment.
        GLuint volume = 0;
        glGenTextures(1, &volume);
        glBindTexture(GL_TEXTURE_3D, volume);
        glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        require(volume != 0 && glGetError() == GL_NO_ERROR);
        textures.output = volume;
        CHECK(!draw(0));
        CHECK(glGetError() == GL_INVALID_OPERATION);
        textures.output = outputValue;
        require(draw());
        CHECK(read() == baseline);

        // The optional custom PNG falls back procedurally on allocation failure,
        // retaining decoded pixels even after the source file has disappeared.
        const auto path = (std::filesystem::temp_directory_path() /
                           ("planet-hop-retry-" + std::to_string(getpid()) + ".png"))
                              .string();
        png_image image{};
        image.version = PNG_IMAGE_VERSION;
        image.width = image.height = 2;
        image.format = PNG_FORMAT_GRAY;
        constexpr std::array<unsigned char, 4> depth{0, 255, 85, 170};
        require(png_image_write_to_file(&image, path.c_str(), 0, depth.data(), 0, nullptr) != 0);
        require(renderer.prepare_depth(path));
        std::filesystem::remove(path);
        const auto depthSource = [&] {
            GLint program = 0;
            GLint custom = -1;
            glGetIntegerv(GL_CURRENT_PROGRAM, &program);
            const GLint location =
                glGetUniformLocation(static_cast<GLuint>(program), "depthSource");
            require(location >= 0);
            glGetUniformiv(static_cast<GLuint>(program), location, &custom);
            return custom;
        };
        {
            const gl_harness::FailAllocation fail(gl_harness::Allocation::Texture2d);
            require(draw());
            CHECK(depthSource() == 0);
            CHECK(read() == baseline);
        }
        CHECK(renderer.has_depth_image());
        require(draw());
        CHECK(depthSource() == 1);
        const auto customValue = read();
        require(draw());
        CHECK(read() == customValue);
        const std::string replacementValue = path + ".replacement";
        constexpr std::array<unsigned char, 4> otherDepth{255, 0, 170, 85};
        require(png_image_write_to_file(
                    &image, replacementValue.c_str(), 0, otherDepth.data(), 0, nullptr) != 0);
        require(renderer.prepare_depth(replacementValue));
        std::filesystem::remove(replacementValue);
        {
            const gl_harness::FailAllocation fail(gl_harness::Allocation::Texture2d);
            require(draw());
            CHECK(depthSource() == 0);
            CHECK(read() == baseline);  // Never sample the retained previous PNG.
        }
        require(draw());
        CHECK(depthSource() == 1);
        // Empty configuration intentionally releases custom depth.
        require(renderer.prepare_depth(""));
        require(draw());
        CHECK(depthSource() == 0);
        CHECK(read() == baseline);

        // Unknown inventory bodies require the neutral material. Failure is not
        // cached as readiness, and the same instance retries without reinitializing.
        frame.source_center = {.x = -20};
        frame.destination_center = {.x = 20};
        frame.source_rotation = frame.destination_rotation = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        frame.view_projection = {.15F, 0, 0, 0, 0, .225F, 0, 0, 0, 0, -.05F, 0, 0, 0, 0, 1};
        frame.inverse_view_projection = {
            1 / .15F, 0, 0, 0, 0, 1 / .225F, 0, 0, 0, 0, -20, 0, 0, 0, 0, 1};
        frame.camera_position = {.z = 10};
        frame.source_curvature = frame.destination_curvature = frame.endpoint_envelope = 1;
        settings.depth_enabled = false;
        const std::array<PlanetNeighborTextures, 1> unknown{
            {{.endpoint = {.identity = 3, .placement = 3}, .center = {}}}};
        {
            const gl_harness::FailAllocation fail(gl_harness::Allocation::Texture2d);
            CHECK(!draw(.5, unknown));
        }
        require(draw(.5, unknown));
        const auto neutral = read();
        require(draw(.5, unknown));
        CHECK(read() == neutral);
        require(draw());
        CHECK(read() != neutral);
        // Initialization caches the complete borrowed program tuple, not merely
        // the presence of a planet program or the first successful initialization.
        namespace shader = planet_shader;
        const PlanetPrograms programs{
            .planet = gl_harness::build_program(shader::VERTEX, shader::FRAGMENT),
            .quad = gl_harness::build_program(shader::QUAD_VERTEX, shader::QUAD_FRAGMENT),
            .sky = gl_harness::build_program(shader::SKY_VERTEX, shader::SKY_FRAGMENT)};
        const GLuint otherQuad =
            gl_harness::build_program(shader::QUAD_VERTEX, shader::QUAD_FRAGMENT);
        require(programs.planet != 0 && programs.quad != 0 && programs.sky != 0 && otherQuad != 0);
        PlanetGlRenderer raw;
        CHECK(!raw.initialize_raw({}));
        require(raw.initialize_raw(programs));
        require(raw.draw_raw(textures, frame, 0, settings));
        GLint current = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &current);
        CHECK(static_cast<GLuint>(current) == programs.quad);
        auto replacement = programs;
        replacement.quad = otherQuad;
        require(raw.initialize_raw(replacement));
        require(raw.draw_raw(textures, frame, 0, settings));
        glGetIntegerv(GL_CURRENT_PROGRAM, &current);
        CHECK(static_cast<GLuint>(current) == otherQuad);
        CHECK(!raw.initialize_raw({}));
        require(raw.draw_raw(textures, frame, 0, settings));
        glGetIntegerv(GL_CURRENT_PROGRAM, &current);
        CHECK(static_cast<GLuint>(current) == otherQuad);
        raw.release_raw();
        for (const GLuint program : {programs.planet, programs.quad, programs.sky, otherQuad}) {
            glDeleteProgram(program);
        }
        CHECK(glGetError() == GL_NO_ERROR);
        outputs.insert(outputs.end(), {input, outputValue, large, volume});
        glDeleteTextures(static_cast<GLsizei>(outputs.size()), outputs.data());
    }
    void check_renderer_ownership(PlanetTestRenderer &renderer,
        const PlanetFrameTextures &textures,
        const planet_hop::Journey &journey,
        const PlanetRenderSettings &settings,
        int width,
        int height,
        const std::vector<unsigned char> &expected,
        GLuint source,
        GLuint destination,
        GLuint output) {
        // The renderer owns the target framebuffer and depth attachment, not the
        // compositor-supplied color attachments. Test both sides of that boundary.
        GLint framebuffer = 0;
        GLint depth = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
        glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
            GL_DEPTH_ATTACHMENT,
            GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
            &depth);
        CHECK(framebuffer != 0 && depth != 0);
        renderer.release_raw();
        CHECK(glIsFramebuffer(static_cast<GLuint>(framebuffer)) == GL_FALSE);
        CHECK(glIsRenderbuffer(static_cast<GLuint>(depth)) == GL_FALSE);
        CHECK(glIsTexture(source) == GL_TRUE && glIsTexture(destination) == GL_TRUE &&
              glIsTexture(output) == GL_TRUE);
        CHECK(renderer.initialize_raw());
        CHECK(renderer.draw_raw(textures,
            planet_hop::evaluate(journey, 1.0, static_cast<double>(width) / height),
            1.0,
            settings));
        std::vector<unsigned char> actual(expected.size());
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
        CHECK(actual == expected);
        renderer.release_raw();
        const std::array<GLuint, 3> texturesValue{source, destination, output};
        glDeleteTextures(static_cast<GLsizei>(texturesValue.size()), texturesValue.data());
    }
}  // namespace planet_renderer_tests
