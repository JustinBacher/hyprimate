#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "Check.hpp"
#include "GlAllocationFault.hpp"
#include "GlHarness.hpp"
#include "window/burn/BurnGroundDebris.hpp"
#include "window/burn/BurnGroundShader.hpp"
#include "window/burn/BurnMaterial.hpp"
#include "window/burn/BurnShaders.hpp"

namespace {
    bool observing_program_deletion = false;
    unsigned observed_program_deletions = 0;
    unsigned diagnostic_counts[3]{};

    void capture_diagnostic(const char *, const char *stage, const char *) noexcept {
        if (std::string_view{stage} == "vertex shader")
            ++diagnostic_counts[0];
        else if (std::string_view{stage} == "fragment shader")
            ++diagnostic_counts[1];
        else if (std::string_view{stage} == "program")
            ++diagnostic_counts[2];
    }
}  // namespace

extern "C" void __real_glDeleteProgram(GLuint program);
extern "C" void __wrap_glDeleteProgram(GLuint program) {
    if (observing_program_deletion) ++observed_program_deletions;
    __real_glDeleteProgram(program);
}

namespace {
    constexpr int WIDTH = 96, HEIGHT = 96;
    using Pixel = std::array<unsigned char, 4>;
    using Image = std::vector<Pixel>;
    constexpr hyprimate::Box CAPTURE{17, 31, WIDTH, HEIGHT};

    struct Target {
        GLuint framebuffer = 0, texture = 0;
        bool valid = false;
        explicit Target(int width = WIDTH, int height = HEIGHT) {
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexImage2D(
                GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glGenFramebuffers(1, &framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            valid = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
            CHECK(valid);
        }
        ~Target() {
            glDeleteFramebuffers(1, &framebuffer);
            glDeleteTextures(1, &texture);
        }
        Target(const Target &) = delete;
        Target &operator=(const Target &) = delete;
    };
    Image read(const Target &target) {
        Image image(WIDTH * HEIGHT);
        glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
        glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
        return image;
    }
    GLuint upload(const Image &pixels) {
        GLuint texture = 0;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return texture;
    }
    SBurnTarget placement() {
        return {.canvas = {WIDTH, HEIGHT},
            .origin = {CAPTURE.x, CAPTURE.y},
            .source = CAPTURE,
            .texture_origin = {CAPTURE.x, CAPTURE.y},
            .texture_size = {WIDTH, HEIGHT},
            .alpha = 1,
            .output_top_first = true};
    }
    void advance(hyprimate::BurnSimulation &simulation, int steps) {
        for (int index = 0; index < steps; ++index) simulation.advance(.01, CAPTURE);
    }
    void near(Pixel actual, Pixel expected) {
        for (unsigned channel = 0; channel < 4; ++channel)
            CHECK(std::abs(static_cast<int>(actual[channel]) - expected[channel]) <= 2);
    }
    void resource_context_replacement(const Target &target, GLuint texture, const Image &source) {
        using hyprimate::gl::ContextOwnerState;
        using hyprimate::gl::EglContextId;
        const EGLDisplay display = eglGetCurrentDisplay();
        const EGLContext original = eglGetCurrentContext();
        const EGLSurface drawSurface = eglGetCurrentSurface(EGL_DRAW);
        const EGLSurface readSurface = eglGetCurrentSurface(EGL_READ);
        const EglContextId owner{display, original};
        EGLint config_id = 0, count = 0;
        EGLConfig config{};
        if (!eglQueryContext(display, original, EGL_CONFIG_ID, &config_id)) {
            CHECK(false);
            return;
        }
        const EGLint filter[]{EGL_CONFIG_ID, config_id, EGL_NONE};
        if (!eglChooseConfig(display, filter, &config, 1, &count) || count != 1) {
            CHECK(false);
            return;
        }
        const EGLint attributes[]{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        const EGLContext alternate = eglCreateContext(display, config, EGL_NO_CONTEXT, attributes);
        CHECK(alternate != EGL_NO_CONTEXT);
        if (alternate == EGL_NO_CONTEXT) return;

        CBurnResources resources;
        hyprimate::BurnParams params;
        params.duration = 1;
        params.ember_density = params.fragment_density = 0;
        params.consume = true;
        hyprimate::BurnSimulation simulation;
        simulation.open(CAPTURE, params, 29);
        advance(simulation, 150);
        const auto draw = [&](const Target &output, GLuint image) {
            glBindFramebuffer(GL_FRAMEBUFFER, output.framebuffer);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            constexpr std::array<GLfloat, 4> clear{0, 0, 0, 0};
            glClearBufferfv(GL_COLOR, 0, clear.data());
            const bool ok =
                resources.material().draw(simulation, placement(), image, output.framebuffer);
            CHECK(ok);
            if (ok) {
                const auto pixels = read(output);
                for (std::size_t index = 0; index < source.size(); ++index)
                    near(pixels[index], source[index]);
            }
        };
        CHECK(resources.accept(ContextOwnerState::current));
        {
            const gl_harness::FailAllocation fail(gl_harness::Allocation::buffer, 1);
            CHECK(!resources.initialize());
            CHECK(resources.program() == 0);
        }
        CHECK(resources.initialize());
        const GLuint firstProgram = resources.program();
        CHECK(firstProgram != 0);
        CHECK(resources.supports({WIDTH, HEIGHT}));
        draw(target, texture);
        CHECK(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
        observed_program_deletions = 0;
        observing_program_deletion = true;
        CHECK(!resources.accept(hyprimate::gl::detail::classify_context_owner(owner, {}, false)));
        observing_program_deletion = false;
        CHECK(observed_program_deletions == 0);
        CHECK(resources.program() == firstProgram);
        if (!eglMakeCurrent(display, drawSurface, readSurface, original)) {
            CHECK(false);
            eglDestroyContext(display, alternate);
            return;
        }
        CHECK(resources.accept(hyprimate::gl::detail::classify_context_owner(owner, owner, true)));
        CHECK(resources.initialize());
        CHECK(resources.program() == firstProgram);
        CHECK(glIsProgram(firstProgram) == GL_TRUE);
        draw(target, texture);

        if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, alternate)) {
            CHECK(false);
            resources.release();
            eglMakeCurrent(display, drawSurface, readSurface, original);
            eglDestroyContext(display, alternate);
            return;
        }
        {
            // Detect any attempted program deletion, independently of driver name allocation.
            const GLuint sentinel = glCreateProgram();
            CHECK(sentinel != 0);
            observed_program_deletions = 0;
            observing_program_deletion = true;
            CHECK(resources.accept(
                hyprimate::gl::detail::classify_context_owner(owner, {display, alternate}, false)));
            observing_program_deletion = false;
            CHECK(observed_program_deletions == 0);
            CHECK(resources.program() == 0);
            if (sentinel) CHECK(glIsProgram(sentinel) == GL_TRUE);
            const Target alternateTarget;
            const GLuint alternateTexture = upload(source);
            CHECK(alternateTarget.valid && alternateTexture != 0);
            {
                const gl_harness::FailAllocation fail(gl_harness::Allocation::buffer, 1);
                CHECK(!resources.initialize());
                CHECK(resources.program() == 0);
                if (sentinel) CHECK(glIsProgram(sentinel) == GL_TRUE);
            }
            CHECK(resources.initialize());
            const GLuint secondProgram = resources.program();
            CHECK(secondProgram != 0);
            draw(alternateTarget, alternateTexture);
            CHECK(resources.initialize());
            CHECK(resources.program() == secondProgram);
            draw(alternateTarget, alternateTexture);
            glUseProgram(0);
            resources.release();
            CHECK(glIsProgram(secondProgram) == GL_FALSE);
            if (sentinel) CHECK(glIsProgram(sentinel) == GL_TRUE);
            glDeleteTextures(1, &alternateTexture);
            if (sentinel) glDeleteProgram(sentinel);
        }
        CHECK(eglMakeCurrent(display, drawSurface, readSurface, original));
        CHECK(eglDestroyContext(display, alternate));
    }

    GLuint production_program() {
        const auto vertex = burn_shader::vertex();
        const auto fragment = burn_shader::fragment();
        constexpr const char *invalid = "#version 300 es\nthis is not GLSL\n";
        constexpr const char *mismatch = R"GLSL(#version 300 es
precision highp float;
in vec3 materialUV;
out vec4 color;
void main() { color = vec4(materialUV, 1.0); }
)GLSL";
        CHECK(hyprimate::gl::build_program(invalid, fragment.c_str(), "Burn", capture_diagnostic) ==
              0);
        CHECK(
            hyprimate::gl::build_program(vertex.c_str(), invalid, "Burn", capture_diagnostic) == 0);
        CHECK(hyprimate::gl::build_program(vertex.c_str(), mismatch, "Burn", capture_diagnostic) ==
              0);
        CHECK(diagnostic_counts[0] == 1 && diagnostic_counts[1] == 1 && diagnostic_counts[2] == 1);
        const GLuint program = hyprimate::gl::build_program(
            vertex.c_str(), fragment.c_str(), "Burn", capture_diagnostic);
        CHECK(diagnostic_counts[0] == 1 && diagnostic_counts[1] == 1 && diagnostic_counts[2] == 1);
        CHECK(program != 0);
        if (program) {
            GLint attached = -1;
            glGetProgramiv(program, GL_ATTACHED_SHADERS, &attached);
            CHECK(attached == 0);
        }
        return program;
    }

    bool allocation_failure_retry(
        GLuint program, const Target &target, GLuint texture, const Image &source) {
        hyprimate::BurnParams params;
        params.duration = 1;
        params.ember_density = params.fragment_density = 0;
        params.consume = true;
        hyprimate::BurnSimulation simulation;
        simulation.open(CAPTURE, params, 29);
        advance(simulation, 150);
        CHECK(simulation.front().progress == 1);
        if (simulation.front().progress != 1) return false;
        const auto drawValue =
            [&](CBurnMaterial &material, const SBurnTarget &placement, const Target &output) {
                const bool ok = material.draw(simulation, placement, texture, output.framebuffer);
                CHECK(ok);
                if (!ok) return false;
                const auto image = read(output);
                for (std::size_t index = 0; index < source.size(); ++index)
                    near(image[index], source[index]);
                return true;
            };
        for (const unsigned occurrence : {1U, 2U}) {
            CBurnMaterial material;
            {
                const gl_harness::FailAllocation FAIL(gl_harness::Allocation::buffer, occurrence);
                const bool INITIALIZED = material.initialize(program);
                CHECK(!INITIALIZED);
                if (INITIALIZED) {
                    material.release();
                    return false;
                }
            }
            CHECK(!material.draw(simulation, placement(), texture, target.framebuffer));
            const bool INITIALIZED = material.initialize(program);
            CHECK(INITIALIZED);
            if (!INITIALIZED) return false;
            const bool drawn = drawValue(material, placement(), target);
            material.release();
            if (!drawn) return false;
        }
        const Target larger{384, HEIGHT};
        if (!larger.valid) return false;
        auto growth = placement();
        growth.canvas.x = 384;
        for (const auto allocation :
            {gl_harness::Allocation::texture_2d, gl_harness::Allocation::renderbuffer}) {
            CBurnMaterial material;
            const bool INITIALIZED = material.initialize(program);
            CHECK(INITIALIZED);
            if (!INITIALIZED) return false;
            {
                const gl_harness::FailAllocation FAIL(allocation);
                CHECK(!material.draw(simulation, placement(), texture, target.framebuffer));
            }
            if (!drawValue(material, placement(), target)) {
                material.release();
                return false;
            }
            {
                const gl_harness::FailAllocation FAIL(allocation);
                CHECK(!material.draw(simulation, growth, texture, larger.framebuffer));
            }
            // Failed growth must preserve both the old FBO and its capacity.
            if (!drawValue(material, placement(), target) || !drawValue(material, growth, larger)) {
                material.release();
                return false;
            }
            material.release();
        }
        return true;
    }
    void opening_and_consume(
        CBurnMaterial &material, const Target &target, GLuint texture, const Image &source) {
        hyprimate::BurnParams params;
        params.duration = 1;
        params.ember_density = params.fragment_density = 0;
        params.variation = 1;
        params.consume = true;
        hyprimate::BurnSimulation simulation;
        simulation.open(CAPTURE, params, 29);
        CHECK(material.draw(simulation, placement(), texture, target.framebuffer));
        for (const auto &pixel : read(target)) CHECK(pixel[3] == 0);
        advance(simulation, 40);
        const double threshold = simulation.front().progress;
        CHECK(threshold > 0 && threshold < 1);
        CHECK(material.draw(simulation, placement(), texture, target.framebuffer));
        const auto reveal = read(target);
        unsigned retained = 0, removed = 0;
        for (int row = 0; row < HEIGHT; ++row) {
            for (int column = 0; column < WIDTH; ++column) {
                const double arrival = hyprimate::burn_arrival(
                    {(column + .5) / WIDTH, (row + .5) / HEIGHT}, 29, params.variation);
                if (std::abs(arrival - threshold) < .008) continue;
                const auto indexValue = static_cast<std::size_t>(row * WIDTH + column);
                if (arrival < threshold) {
                    near(reveal[indexValue], source[indexValue]);
                    ++retained;
                } else {
                    CHECK(reveal[indexValue][3] == 0);
                    ++removed;
                }
            }
        }
        CHECK(retained > 300 && removed > 300);
        advance(simulation, 100);
        CHECK(simulation.front().progress == 1);
        CHECK(material.draw(simulation, placement(), texture, target.framebuffer));
        const auto complete = read(target);
        for (std::size_t index = 0; index < source.size(); ++index)
            near(complete[index], source[index]);
        simulation.close(CAPTURE, params, 29);
        advance(simulation, 40);
        glDepthFunc(GL_GREATER);
        glDepthMask(GL_FALSE);
        glClearColor(.13F, .27F, .39F, .41F);
        CHECK(material.draw(simulation, placement(), texture, target.framebuffer));
        GLint depth_function = 0;
        GLboolean depth_mask = GL_TRUE;
        std::array<GLfloat, 4> clear{};
        glGetIntegerv(GL_DEPTH_FUNC, &depth_function);
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask);
        glGetFloatv(GL_COLOR_CLEAR_VALUE, clear.data());
        CHECK(depth_function == GL_GREATER && depth_mask == GL_FALSE);
        CHECK(std::abs(clear[0] - .13F) < .0001F && std::abs(clear[3] - .41F) < .0001F);
        const auto closing = read(target);
        // Consume does not globally dim, curl, or filter the untouched content.
        for (int row = 42; row < 54; ++row)
            for (int column = 42; column < 54; ++column)
                near(closing[static_cast<std::size_t>(row * WIDTH + column)],
                    source[static_cast<std::size_t>(row * WIDTH + column)]);
        CHECK(closing.front()[3] == 0 && closing.back()[3] == 0);
        // A folded sheet loses edge pixels through contraction while printed
        // pixels well inside the cold part remain at their native positions.
        hyprimate::BurnSimulation folded;
        params.consume = false;
        params.curl = 1;
        folded.close(CAPTURE, params, 29);
        advance(folded, 40);
        CHECK(material.draw(folded, placement(), texture, target.framebuffer));
        const auto curlValue = read(target);
        unsigned contracted = 0;
        for (std::size_t i = 0; i < curlValue.size(); ++i) {
            if (closing[i][3] > 240 && curlValue[i][3] < 16) ++contracted;
        }
        CHECK(contracted > 15);
        for (int row = 44; row < 52; ++row)
            for (int column = 44; column < 52; ++column) {
                const auto index = static_cast<std::size_t>(row * WIDTH + column);
                near(curlValue[index], source[index]);
            }
        advance(simulation, 150);
        CHECK(material.draw(simulation, placement(), texture, target.framebuffer));
        for (const auto &pixel : read(target)) CHECK(pixel[3] == 0);
    }
    void flake_carries_birth_print(const Target &target) {
        CBurnGroundDebris debris;
        {
            const gl_harness::FailAllocation fail(gl_harness::Allocation::buffer);
            CHECK(!debris.initialize());
        }
        CHECK(debris.initialize());
        Image paper(WIDTH * HEIGHT, Pixel{16, 25, 36, 255});
        for (std::size_t i = 0; i < paper.size(); ++i)
            if (i % WIDTH < WIDTH / 2) paper[i] = {230, 140, 80, 255};
        glActiveTexture(GL_TEXTURE0);
        const GLuint wall = upload(paper);
        // A cropped viewport on the right of an offset output. Both flakes are over
        // the dark half; only the first was torn from the light half.
        constexpr hyprimate::Box screen{100, -100, 192, 96}, view{196, -100, 96, 96};
        CBurnGround::Particle flake{.position = {220, -62},
            .source = {120, -50},
            .age = .15,
            .lifetime = 1,
            .size = 15,
            .angle = .4,
            .fold = .25,
            .char_depth = .35,
            .shape = .35,
            .velocity = {},
            .terminal = {}};
        const auto light = CBurnGroundDebris::pack(flake, screen);
        flake.position.x += 44;
        flake.source.x += 120;
        const std::array instances{light, CBurnGroundDebris::pack(flake, screen)};
        glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
        glViewport(0, 0, WIDTH, HEIGHT);
        constexpr std::array<float, 4> clear{};
        glClearBufferfv(GL_COLOR, 0, clear.data());
        debris.draw(instances, view, screen, {0, 0}, {1, 0}, {0, 1});
        const auto pixels = read(target);
        const auto left = pixels[38 * WIDTH + 24], right = pixels[38 * WIDTH + 68];
        CHECK(left[3] == 255 && right[3] == 255);
        CHECK(left[0] > right[0] + 80);
        CHECK(pixels[38 * WIDTH + 46][3] == 0);
        debris.release();
        glDeleteTextures(1, &wall);
    }
    // An opaque mask could look convincing on one wallpaper. Change the print under
    // the same cold damage: surviving paper must respond, the exposed backing must not.
    void missing_paper_and_surviving_print(const Target &target) {
        const GLuint program =
            gl_harness::build_program(burn_ground_shader::VERTEX, burn_ground_shader::fragment());
        CHECK(program != 0);
        if (!program) return;
        glUseProgram(program);
        glUniform4f(glGetUniformLocation(program, "viewUV"), 0, 0, 1, 1);
        glUniform2f(glGetUniformLocation(program, "axisX"), 1, 0);
        glUniform2f(glGetUniformLocation(program, "axisY"), 0, 1);
        glUniform4f(glGetUniformLocation(program, "logicalScreen"), 0, 0, 480, 480);
        glUniform1i(glGetUniformLocation(program, "field"), 1);
        glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
        glViewport(0, 0, WIDTH, HEIGHT);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        GLuint vao = 0;
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        Image field(WIDTH * HEIGHT);
        for (std::size_t i = 0; i < field.size(); ++i) {
            const auto col = i % WIDTH;
            field[i][2] = col < WIDTH / 3 ? 0 : col < WIDTH * 2 / 3 ? 140 : 244;
        }
        glActiveTexture(GL_TEXTURE1);
        const GLuint fieldValue = upload(field);
        glActiveTexture(GL_TEXTURE0);
        const auto render = [&](Pixel ink) {
            const GLuint wall = upload(Image(WIDTH * HEIGHT, ink));
            constexpr std::array<float, 4> clear{};
            glClearBufferfv(GL_COLOR, 0, clear.data());
            glDrawArrays(GL_TRIANGLES, 0, 3);
            auto image = read(target);
            glDeleteTextures(1, &wall);
            return image;
        };
        const auto dark = render({12, 24, 30, 255});
        const auto light = render({230, 210, 178, 255});
        int holes = 0, printed = 0;
        for (std::size_t i = 0; i < light.size(); ++i) {
            const auto col = i % WIDTH;
            if (col < WIDTH / 3 - 1) CHECK(light[i][3] == 0);
            if (col > WIDTH / 3 && col < WIDTH * 2 / 3 - 1 && light[i][0] > dark[i][0] + 32)
                ++printed;
            if (col > WIDTH * 2 / 3 && light[i][3] == 255 && light[i] == dark[i]) ++holes;
        }
        CHECK(printed > WIDTH * HEIGHT / 6);
        CHECK(holes > WIDTH * HEIGHT / 100);
        glDeleteTextures(1, &fieldValue);
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(program);
    }
    void opening_over_saturated_scorch(const Target &target) {
        const GLuint program =
            gl_harness::build_program(burn_ground_shader::VERTEX, burn_ground_shader::fragment());
        CHECK(program != 0);
        if (!program) return;
        glUseProgram(program);
        glUniform4f(glGetUniformLocation(program, "viewUV"), 0, 0, 1, 1);
        glUniform2f(glGetUniformLocation(program, "axisX"), 1, 0);
        glUniform2f(glGetUniformLocation(program, "axisY"), 0, 1);
        glUniform4f(glGetUniformLocation(program, "logicalScreen"), 0, 0, WIDTH, HEIGHT);
        glUniform1i(glGetUniformLocation(program, "field"), 1);
        glUniform4f(glGetUniformLocation(program, "openingRect[0]"), 0, 0, 1, 1);
        glUniform4f(glGetUniformLocation(program, "openingState[0]"), 0, 0, 1, 0);
        GLuint vao = 0;
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
        glViewport(0, 0, WIDTH, HEIGHT);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glActiveTexture(GL_TEXTURE1);
        const GLuint field = upload(Image(WIDTH * HEIGHT, Pixel{255, 0, 0, 0}));
        glActiveTexture(GL_TEXTURE0);
        const GLuint wall = upload(Image(WIDTH * HEIGHT, Pixel{210, 180, 140, 255}));
        const auto render = [&](int openings) {
            glUniform1i(glGetUniformLocation(program, "openingCount"), openings);
            constexpr std::array<float, 4> clear{};
            glClearBufferfv(GL_COLOR, 0, clear.data());
            glDrawArrays(GL_TRIANGLES, 0, 3);
            return read(target);
        };
        const auto scorch = render(0);
        const auto withOpening = render(1);
        CHECK(scorch != withOpening);
        glDeleteTextures(1, &wall);
        glDeleteTextures(1, &field);
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(program);
    }

    void common_front_and_cold_ink(const Target &target) {
        constexpr std::string_view vertex = R"GLSL(#version 300 es
precision highp float;
void main() {
    vec2 p=gl_VertexID==0 ? vec2(-1,-1) : (gl_VertexID==1 ? vec2(3,-1) : vec2(-1,3));
    gl_Position=vec4(p,0,1);
}
)GLSL";
        const std::string fragment = std::string{R"GLSL(#version 300 es
precision highp float;
uniform float seedPhase, variation, heat;
uniform int mode;
layout(location=0) out vec4 color;
)GLSL"} + std::string{burn_shader::COMMON} +
                                     R"GLSL(
void main() {
    vec2 uv=gl_FragCoord.xy/vec2(96,96);
    if(mode==0) color=vec4(vec3(burnArrival(uv,seedPhase,variation)),1);
    else color=vec4(burnChar(vec3(uv.x<0.5 ? 0.1 : 0.9),0.0,0.055,vec2(0.25),heat),1);
}
)GLSL";
        const GLuint program = gl_harness::build_program(vertex, fragment);
        CHECK(program != 0);
        if (!program) return;
        GLuint vao = 0;
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
        glViewport(0, 0, WIDTH, HEIGHT);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glUseProgram(program);
        for (const unsigned seed : {0U, 29U, 4095U}) {
            for (const float variation : {0.F, .7F, 1.F}) {
                glUniform1i(glGetUniformLocation(program, "mode"), 0);
                glUniform1f(
                    glGetUniformLocation(program, "seedPhase"), hyprimate::burn_phase(seed));
                glUniform1f(glGetUniformLocation(program, "variation"), variation);
                glDrawArrays(GL_TRIANGLES, 0, 3);
                const auto image = read(target);
                for (int row = 0; row < HEIGHT; ++row) {
                    for (int column = 0; column < WIDTH; ++column) {
                        const double expected = hyprimate::burn_arrival(
                            {(column + .5) / WIDTH, (row + .5) / HEIGHT}, seed, variation);
                        CHECK(std::abs(
                                  image[static_cast<std::size_t>(row * WIDTH + column)][0] / 255. -
                                  expected) < .0041);
                    }
                }
            }
        }
        glUniform1i(glGetUniformLocation(program, "mode"), 1);
        glUniform1f(glGetUniformLocation(program, "heat"), 0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        const auto cold = read(target);
        const auto dark = cold[static_cast<std::size_t>(48 * WIDTH + 20)];
        const auto light = cold[static_cast<std::size_t>(48 * WIDTH + 76)];
        CHECK(light[0] > dark[0] + 55);  // legible gray ink even at complete carbonization
        CHECK(std::abs(static_cast<int>(light[0]) - light[2]) < 5);
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(program);
    }
}  // namespace

int main() {
    const gl_harness::CContext context{WIDTH, HEIGHT};
    if (!context.valid()) {
        std::fprintf(stderr, "Burn material: surfaceless EGL unavailable\n");
        return 77;
    }
    const Target target;
    if (!target.valid) return 1;
    const GLuint program = production_program();
    CHECK(program != 0);
    if (!program) return 1;
    CBurnMaterial material;
    CHECK(material.initialize(program));
    if (g_failures != 0) {
        material.release();
        glDeleteProgram(program);
        return 1;
    }
    Image source(WIDTH * HEIGHT);
    for (int row = 0; row < HEIGHT; ++row)
        for (int column = 0; column < WIDTH; ++column)
            source[static_cast<std::size_t>(row * WIDTH + column)] =
                row % 9 < 2 || column % 7 < 2 ? Pixel{15, 19, 23, 255} : Pixel{210, 225, 240, 255};
    const GLuint texture = upload(source);
    CHECK(texture != 0);
    if (texture) resource_context_replacement(target, texture, source);
    if (!texture || glGetError() != GL_NO_ERROR ||
        !allocation_failure_retry(program, target, texture, source)) {
        material.release();
        glDeleteTextures(1, &texture);
        glDeleteProgram(program);
        return 1;
    }
    opening_and_consume(material, target, texture, source);
    common_front_and_cold_ink(target);
    missing_paper_and_surviving_print(target);
    opening_over_saturated_scorch(target);
    flake_carries_birth_print(target);
    CHECK(glGetError() == GL_NO_ERROR);
    material.release();
    glDeleteTextures(1, &texture);
    glDeleteProgram(program);
    return g_failures == 0 ? 0 : 1;
}
