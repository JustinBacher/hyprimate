// Shared GLES fixture for the Cloth Resize, Transition, and Fault tests.
// Include once per test executable: this defines its glBufferSubData linker wrapper.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "GlHarness.hpp"
#include "hyprimate_window_v1.h"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "window/cloth/ClothFlutter.hpp"
#include "window/shared/SheetFrame.hpp"

namespace probe {
    struct Upload {
        std::vector<std::byte> bytes;
    };
    bool capture = false;
    std::vector<Upload> uploads;
}  // namespace probe

// Linked with --wrap=glBufferSubData: records what the runtime uploads while `capture` is set.
extern "C" void GL_APIENTRY __real_glBufferSubData(GLenum, GLintptr, GLsizeiptr, const void *);
extern "C" void GL_APIENTRY __wrap_glBufferSubData(
    GLenum target, GLintptr offset, GLsizeiptr size, const void *data) {
    if (probe::capture && target == GL_COPY_WRITE_BUFFER && size > 0) {
        probe::Upload upload{std::vector<std::byte>(static_cast<std::size_t>(size))};
        std::memcpy(upload.bytes.data(), data, upload.bytes.size());
        probe::uploads.push_back(std::move(upload));
    }
    __real_glBufferSubData(target, offset, size, data);
}

namespace {
    namespace s = hyprimate::shader;
    using namespace hyprimate;

    constexpr unsigned WIDTH = 640, HEIGHT = 360;
    constexpr double DT = 1.0 / 60.0;
    constexpr std::uint64_t SEED = 0x8d41aa10305f21b7ULL;
    constexpr Box SCREEN{0, 0, 1280, 960};
    constexpr Box REST{300, 240, static_cast<double>(WIDTH), static_cast<double>(HEIGHT)};
    constexpr std::size_t RGBA_BYTES = static_cast<std::size_t>(WIDTH) * HEIGHT * 4;

    void require(bool ok, std::string_view message) {
        if (!ok) throw std::runtime_error(std::string(message));
    }

    void box_wire(double (&out)[4], const Box &b) {
        out[0] = b.x;
        out[1] = b.y;
        out[2] = b.w;
        out[3] = b.h;
    }

    struct Targets {
        GLuint source = 0, output = 0, framebuffer = 0;
        GLuint native_window = 0, native_shade = 0, native_output = 0;
        GLuint native_window_framebuffer = 0, native_shade_framebuffer = 0,
               native_output_framebuffer = 0;
        Targets() {
            for (GLuint *texture :
                {&source, &output, &native_window, &native_shade, &native_output}) {
                glGenTextures(1, texture);
                glBindTexture(GL_TEXTURE_2D, *texture);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, WIDTH, HEIGHT);
            }
            const auto attach = [](GLuint &fbo, GLuint texture) {
                glGenFramebuffers(1, &fbo);
                glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                glFramebufferTexture2D(
                    GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
                require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                    "Cloth replay framebuffer is incomplete");
            };
            attach(framebuffer, output);
            attach(native_window_framebuffer, native_window);
            attach(native_shade_framebuffer, native_shade);
            attach(native_output_framebuffer, native_output);

            std::vector<std::uint8_t> image(static_cast<std::size_t>(WIDTH) * HEIGHT * 4);
            for (unsigned y = 0; y < HEIGHT; ++y) {
                for (unsigned x = 0; x < WIDTH; ++x) {
                    const std::size_t pixel = (static_cast<std::size_t>(y) * WIDTH + x) * 4;
                    image[pixel] = static_cast<std::uint8_t>(
                        16 + (170 * x / (WIDTH - 1)) + (32 * y / (HEIGHT - 1)));
                    image[pixel + 1] = static_cast<std::uint8_t>(
                        24 + (34 * x / (WIDTH - 1)) + (180 * y / (HEIGHT - 1)));
                    image[pixel + 2] = static_cast<std::uint8_t>(
                        18 + (126 * (WIDTH - 1 - x) / (WIDTH - 1)) + (82 * y / (HEIGHT - 1)));
                    image[pixel + 3] = static_cast<std::uint8_t>(
                        90 + (95 * x / (WIDTH - 1)) + (70 * y / (HEIGHT - 1)));
                }
            }
            glBindTexture(GL_TEXTURE_2D, source);
            glTexSubImage2D(
                GL_TEXTURE_2D, 0, 0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glBindTexture(GL_TEXTURE_2D, 0);
        }
        ~Targets() {
            for (const GLuint *framebuffer : {&framebuffer,
                     &native_window_framebuffer,
                     &native_shade_framebuffer,
                     &native_output_framebuffer}) {
                glDeleteFramebuffers(1, framebuffer);
            }
            for (const GLuint *texture :
                {&source, &output, &native_window, &native_shade, &native_output}) {
                glDeleteTextures(1, texture);
            }
        }
        s::Source src() const {
            return {source, WIDTH, HEIGHT};
        }
        s::Target dst() const {
            return {.framebuffer = framebuffer,
                .texture = output,
                .width = WIDTH,
                .height = HEIGHT,
                .clear_before_render = true};
        }
    };

    struct NativeVertex {
        float x, y, u, v, shade_u;
    };

    constexpr std::string_view NATIVE_SHEET_VERTEX_SHADER = R"(#version 300 es
precision highp float;
layout(location = 0) in vec2 sheet_position;
layout(location = 1) in vec2 sheet_uv;
layout(location = 2) in float shade_u;
uniform vec2 sheet_size;
out vec2 image_uv;
out float ramp_u;
void main() {
    vec2 pixel = sheet_size * (vec2(0.5) + sheet_position);
    gl_Position = vec4(2.0 * pixel / sheet_size - vec2(1.0), 0.0, 1.0);
    image_uv = sheet_uv;
    ramp_u = shade_u;
}
)";

    constexpr std::string_view NATIVE_WINDOW_FRAGMENT_SHADER = R"(#version 300 es
precision highp float;
in vec2 image_uv;
uniform sampler2D source_image;
uniform float opacity;
layout(location = 0) out vec4 color;
void main() { color = texture(source_image, image_uv) * opacity; }
)";

    constexpr std::string_view NATIVE_SHADE_FRAGMENT_SHADER = R"(#version 300 es
precision highp float;
in float ramp_u;
uniform sampler2D shade_ramp;
layout(location = 0) out vec4 color;
void main() { color = texture(shade_ramp, vec2(ramp_u, 0.5)); }
)";

    constexpr std::string_view NATIVE_COMPOSITE_VERTEX_SHADER = R"(#version 300 es
precision highp float;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

    constexpr std::string_view NATIVE_COMPOSITE_FRAGMENT_SHADER = R"(#version 300 es
precision highp float;
uniform sampler2D layer;
layout(location = 0) out vec4 color;
void main() { color = texelFetch(layer, ivec2(gl_FragCoord.xy), 0); }
)";

    // Independent offscreen reference for the native sheet's textured window, RGBA shade ramp, and
    // GL_DST_ALPHA tint passes. Its inputs are native SheetFrame snapshots, not package shader
    // output.
    class NativeSheetRenderer {
      public:
        NativeSheetRenderer() {
            m_window_program = gl_harness::build_program(
                NATIVE_SHEET_VERTEX_SHADER, NATIVE_WINDOW_FRAGMENT_SHADER);
            m_shade_program =
                gl_harness::build_program(NATIVE_SHEET_VERTEX_SHADER, NATIVE_SHADE_FRAGMENT_SHADER);
            m_composite_program = gl_harness::build_program(
                NATIVE_COMPOSITE_VERTEX_SHADER, NATIVE_COMPOSITE_FRAGMENT_SHADER);
            require(m_window_program && m_shade_program && m_composite_program,
                "could not compile the native sheet reference shaders");
            m_window_size = glGetUniformLocation(m_window_program, "sheet_size");
            m_window_opacity = glGetUniformLocation(m_window_program, "opacity");
            m_window_source = glGetUniformLocation(m_window_program, "source_image");
            m_shade_size = glGetUniformLocation(m_shade_program, "sheet_size");
            m_shade_ramp = glGetUniformLocation(m_shade_program, "shade_ramp");
            m_composite_layer = glGetUniformLocation(m_composite_program, "layer");

            glGenVertexArrays(1, &m_vao);
            glBindVertexArray(m_vao);
            glGenBuffers(1, &m_vbo);
            glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0,
                2,
                GL_FLOAT,
                GL_FALSE,
                sizeof(NativeVertex),
                reinterpret_cast<const void *>(offsetof(NativeVertex, x)));
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(1,
                2,
                GL_FLOAT,
                GL_FALSE,
                sizeof(NativeVertex),
                reinterpret_cast<const void *>(offsetof(NativeVertex, u)));
            glEnableVertexAttribArray(2);
            glVertexAttribPointer(2,
                1,
                GL_FLOAT,
                GL_FALSE,
                sizeof(NativeVertex),
                reinterpret_cast<const void *>(offsetof(NativeVertex, shade_u)));
            m_vertices.reserve(SHEET_TRIANGLES * 3);

            std::array<std::uint8_t, 256 * 4> ramp{};
            for (int i = 0; i < 256; ++i) {
                const double shade = std::max((i - 128) / 127.0, -1.0);
                const auto byte = [](double unit) {
                    return static_cast<std::uint8_t>(
                        std::lround(std::clamp(unit, 0.0, 1.0) * 255.0));
                };
                const std::uint8_t light = byte(std::max(shade, 0.0) * 0.45);
                const std::uint8_t alpha = shade < 0.0 ? byte(-shade * 0.6) : light;
                ramp[static_cast<std::size_t>(i) * 4] = light;
                ramp[(static_cast<std::size_t>(i) * 4) + 1] = light;
                ramp[(static_cast<std::size_t>(i) * 4) + 2] = light;
                ramp[(static_cast<std::size_t>(i) * 4) + 3] = alpha;
            }
            glGenTextures(1, &m_ramp_texture);
            glBindTexture(GL_TEXTURE_2D, m_ramp_texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(
                GL_TEXTURE_2D, 0, GL_RGBA8, 256, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, ramp.data());
            glBindVertexArray(0);
        }

        ~NativeSheetRenderer() {
            glUseProgram(0);
            glDeleteTextures(1, &m_ramp_texture);
            glDeleteBuffers(1, &m_vbo);
            glDeleteVertexArrays(1, &m_vao);
            glDeleteProgram(m_window_program);
            glDeleteProgram(m_shade_program);
            glDeleteProgram(m_composite_program);
        }

        void render(const SheetFrame &frame, float opacity, bool shaded, const Targets &targets) {
            m_vertices.clear();
            for (const std::size_t triangle : frame.order) {
                const auto &corners = sheet_triangle(triangle);
                for (std::size_t corner = 0; corner < corners.size(); ++corner) {
                    const std::size_t id = corners[corner];
                    const Vec2 uv = sheet_uv(id);
                    const double texel =
                        128 +
                        (std::clamp(static_cast<double>(frame.shade[triangle][corner]), -1.0, 1.0) *
                            127.0);
                    m_vertices.push_back({.x = static_cast<float>(frame.position[id].x),
                        .y = static_cast<float>(frame.position[id].y),
                        .u = static_cast<float>(uv.x),
                        .v = static_cast<float>(uv.y),
                        .shade_u = static_cast<float>((texel + 0.5) / 256.0)});
                }
            }
            glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
            glBufferData(GL_ARRAY_BUFFER,
                static_cast<GLsizeiptr>(m_vertices.size() * sizeof(NativeVertex)),
                m_vertices.data(),
                GL_STREAM_DRAW);
            glBindVertexArray(m_vao);

            glDisable(GL_BLEND);
            glDisable(GL_CULL_FACE);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            draw_sheet_layer(targets.native_window_framebuffer,
                m_window_program,
                targets.source,
                m_window_size,
                m_window_source,
                opacity);
            if (shaded) {
                draw_sheet_layer(targets.native_shade_framebuffer,
                    m_shade_program,
                    m_ramp_texture,
                    m_shade_size,
                    m_shade_ramp,
                    1.F);
            }

            glBindFramebuffer(GL_FRAMEBUFFER, targets.native_output_framebuffer);
            glViewport(0, 0, WIDTH, HEIGHT);
            glClearColor(0.F, 0.F, 0.F, 0.F);
            glClear(GL_COLOR_BUFFER_BIT);
            glDisable(GL_BLEND);
            draw_composite_layer(targets.native_window);
            if (shaded) {
                glEnable(GL_BLEND);
                glBlendEquation(GL_FUNC_ADD);
                glBlendFunc(GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                draw_composite_layer(targets.native_shade);
                glDisable(GL_BLEND);
            }
            glBindVertexArray(0);
        }

      private:
        void draw_sheet_layer(GLuint framebuffer,
            GLuint program,
            GLuint texture,
            GLint size_uniform,
            GLint sampler_uniform,
            float opacity) {
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glViewport(0, 0, WIDTH, HEIGHT);
            glClearColor(0.F, 0.F, 0.F, 0.F);
            glClear(GL_COLOR_BUFFER_BIT);
            glUseProgram(program);
            glUniform2f(size_uniform, static_cast<float>(WIDTH), static_cast<float>(HEIGHT));
            if (program == m_window_program) glUniform1f(m_window_opacity, opacity);
            glUniform1i(sampler_uniform, 0);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, texture);
            glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(m_vertices.size()));
        }

        void draw_composite_layer(GLuint texture) {
            glUseProgram(m_composite_program);
            glUniform1i(m_composite_layer, 0);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, texture);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }

        GLuint m_window_program = 0, m_shade_program = 0, m_composite_program = 0;
        GLuint m_vao = 0, m_vbo = 0, m_ramp_texture = 0;
        GLint m_window_size = -1, m_window_opacity = -1, m_window_source = -1;
        GLint m_shade_size = -1, m_shade_ramp = -1, m_composite_layer = -1;
        std::vector<NativeVertex> m_vertices;
    };

    void read_rgba(GLuint framebuffer, std::vector<std::uint8_t> &pixels) {
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    }

    // A frame's observation as the host builds it for a translated Move.
    HyprimateWindowObservationV1 observation(
        std::uint64_t tick, const Box &current, const Box &previous, bool moved) {
        HyprimateWindowObservationV1 o{};
        o.tick = tick;
        o.acquisition_seed = SEED;
        o.event_seed = SEED ^ 0xabcdef1234567890ULL;
        o.event = HyprimateMove;
        o.previous_event = tick == 1 ? HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT
                                     : static_cast<std::uint32_t>(HyprimateMove);
        o.phase = HyprimateWindowObserve;
        o.flags = HyprimateWindowMovementEnabled | HyprimateWindowWorkspaceVisible;
        if (tick == 1) o.flags |= HyprimateWindowEventEntry;
        if (moved) o.flags |= HyprimateWindowMoveHeld;
        o.delta_s = DT;
        o.event_elapsed_s = static_cast<double>(tick) * DT;
        o.scale = 1;
        box_wire(o.body, current);
        box_wire(o.capture, current);
        box_wire(o.goal_body, current);
        box_wire(o.rest_capture, current);
        box_wire(o.screen, SCREEN);
        box_wire(o.work_area, SCREEN);
        if (moved) {
            o.motion_flags = HyprimateWindowMotionSample | HyprimateWindowTranslated;
            box_wire(o.motion_from_body, previous);
            box_wire(o.motion_from_capture, previous);
            box_wire(o.motion_body, current);
            box_wire(o.motion_capture, current);
            o.sample_s = DT;
        }
        return o;
    }
}  // namespace
