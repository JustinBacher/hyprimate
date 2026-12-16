#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "Check.hpp"
#include "gl/Gles2Resources.hpp"

namespace {
    using hyprimate::gl::Gles2Capabilities;
    using hyprimate::gl::Gles2IndexWidth;
    using hyprimate::gl::Gles2InstancedAttributeScope;
    using hyprimate::gl::Gles2SamplerState;
    using hyprimate::gl::Gles2TextureSamplingScope;
    using hyprimate::gl::Gles2VertexArrayScope;
    using hyprimate::gl::Gles2VertexSourcePath;

    // ---- Fake-capability paths (no GL context) ----

    void index_width_selection() {
        Gles2Capabilities caps;  // nothing advertised
        const std::vector<std::uint32_t> fitting{0, 1, 65535};
        const std::vector<std::uint32_t> overflowing{0, 65536};

        const auto narrow = hyprimate::gl::select_gles2_index_width(caps, fitting);
        CHECK(narrow.has_value());
        CHECK(narrow.value() == Gles2IndexWidth::Uint16);
        CHECK(hyprimate::gl::select_gles2_index_width(caps, {}).value() == Gles2IndexWidth::Uint16);

        const auto declined = hyprimate::gl::select_gles2_index_width(caps, overflowing);
        CHECK(!declined.has_value());
        CHECK(declined.error().find("65536") != std::string::npos);
        CHECK(declined.error().find("GL_OES_element_index_uint") != std::string::npos);

        caps.element_index_uint = {true, true};
        const auto wide = hyprimate::gl::select_gles2_index_width(caps, overflowing);
        CHECK(wide.has_value());
        CHECK(wide.value() == Gles2IndexWidth::Uint32);
        // Narrowing stays available whenever every index fits.
        CHECK(hyprimate::gl::select_gles2_index_width(caps, fitting).value() ==
              Gles2IndexWidth::Uint16);
    }

    void instancing_admission() {
        Gles2Capabilities caps;
        const auto declined = hyprimate::gl::require_gles2_instancing(caps);
        CHECK(!declined.has_value());
        CHECK(declined.error().find("GL_EXT_instanced_arrays") != std::string::npos);
        CHECK(declined.error().find("GL_ANGLE_instanced_arrays") != std::string::npos);

        // Advertised but unresolved entry points get their own reason.
        caps.instanced_arrays = {true, false};
        const auto unresolved = hyprimate::gl::require_gles2_instancing(caps);
        CHECK(!unresolved.has_value());
        CHECK(unresolved.error().find("resolve") != std::string::npos);

        caps.instanced_arrays = {true, true};
        CHECK(hyprimate::gl::require_gles2_instancing(caps).has_value());

        // The draw helpers are inert, and issue no GL call, when unavailable.
        Gles2Capabilities bare;
        CHECK(!hyprimate::gl::gles2_draw_arrays_instanced(bare, GL_TRIANGLES, 0, 3, 1));
        CHECK(!hyprimate::gl::gles2_draw_elements_instanced(
            bare, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr, 1));
        Gles2InstancedAttributeScope scope(bare, 0, 1);
        (void)scope;
    }

    void vertex_path_selection() {
        Gles2Capabilities caps;
        CHECK(hyprimate::gl::select_gles2_vertex_path(caps) ==
              Gles2VertexSourcePath::ExplicitRebinding);
        caps.vertex_array_object = {true, true};
        CHECK(hyprimate::gl::select_gles2_vertex_path(caps) ==
              Gles2VertexSourcePath::VertexArrayObject);

        // Generation and deletion are inert when the path is unavailable.
        Gles2Capabilities bare;
        CHECK(hyprimate::gl::gles2_generate_vertex_array(bare) == 0);
        hyprimate::gl::gles2_delete_vertex_array(bare, 7);
        Gles2VertexArrayScope scope(bare, 3);
        (void)scope;
    }

    void half_float_admission() {
        Gles2Capabilities caps;
        const auto declined = hyprimate::gl::require_gles2_half_float_textures(caps, "", false);
        CHECK(!declined.has_value());
        CHECK(declined.error().find("GL_OES_texture_half_float") != std::string::npos);

        caps.texture_half_float = {true, true};
        // Nearest filtering needs no _linear sub-flag.
        CHECK(hyprimate::gl::require_gles2_half_float_textures(caps, "", false).has_value());
        const auto linear = hyprimate::gl::require_gles2_half_float_textures(caps, "", true);
        CHECK(!linear.has_value());
        CHECK(linear.error().find("GL_OES_texture_half_float_linear") != std::string::npos);
        CHECK(hyprimate::gl::require_gles2_half_float_textures(
            caps, "GL_OES_texture_half_float_linear", true)
                .has_value());
    }

    void framebuffer_blit_declines() {
        const auto result = hyprimate::gl::require_gles2_framebuffer_blit();
        CHECK(!result.has_value());
        CHECK(result.error().find("glBlitFramebuffer") != std::string::npos);
    }

    void half_precision_conversions() {
        using hyprimate::gl::gles2_float_to_half;
        using hyprimate::gl::gles2_half_to_float;

        CHECK(gles2_float_to_half(0.0F) == 0x0000);
        CHECK(gles2_float_to_half(-0.0F) == 0x8000);
        CHECK(gles2_float_to_half(1.0F) == 0x3C00);
        CHECK(gles2_float_to_half(-1.0F) == 0xBC00);
        CHECK(gles2_float_to_half(0.5F) == 0x3800);
        CHECK(gles2_float_to_half(2.0F) == 0x4000);
        CHECK(gles2_float_to_half(65504.0F) == 0x7BFF);
        CHECK(gles2_float_to_half(65536.0F) == 0x7C00);  // overflow to infinity
        CHECK(gles2_float_to_half(1e30F) == 0x7C00);
        const float infinity = std::numeric_limits<float>::infinity();
        CHECK(gles2_float_to_half(infinity) == 0x7C00);
        CHECK(gles2_float_to_half(-infinity) == 0xFC00);
        const float quiet_nan = std::numeric_limits<float>::quiet_NaN();
        CHECK((gles2_float_to_half(quiet_nan) & 0x7C00) == 0x7C00);
        CHECK((gles2_float_to_half(quiet_nan) & 0x0200) != 0);

        // Subnormal boundaries and round-to-nearest-even ties.
        CHECK(gles2_float_to_half(std::ldexpf(1.0F, -14)) == 0x0400);  // smallest normal
        CHECK(gles2_float_to_half(std::ldexpf(1.0F, -24)) == 0x0001);  // smallest subnormal
        CHECK(gles2_float_to_half(std::ldexpf(1.0F, -25)) == 0x0000);  // tie to even
        CHECK(gles2_float_to_half(std::ldexpf(3.0F, -25)) == 0x0002);  // tie to even
        CHECK(gles2_float_to_half(std::ldexpf(1.0F, -26)) == 0x0000);  // underflow

        CHECK(gles2_half_to_float(0x3C00) == 1.0F);
        CHECK(gles2_half_to_float(0x0001) == std::ldexpf(1.0F, -24));
        CHECK(gles2_half_to_float(0x0400) == std::ldexpf(1.0F, -14));
        CHECK(gles2_half_to_float(0x7BFF) == 65504.0F);
        CHECK(std::isinf(gles2_half_to_float(0x7C00)));
        CHECK(std::isnan(gles2_half_to_float(0x7E00)));
        CHECK(gles2_half_to_float(0x8000) == -0.0F);
        CHECK(std::signbit(gles2_half_to_float(0x8000)));

        // Exhaustive round trip: every binary16 value except NaN survives the reverse
        // conversion (NaN canonicalizes to quiet form), including subnormals and infinities.
        bool round_trip_holds = true;
        for (std::uint32_t bits = 0; bits < 0x10000U; ++bits) {
            const auto half = static_cast<std::uint16_t>(bits);
            // NaN canonicalizes to quiet form per IEEE 754
            if ((half & 0x7C00U) == 0x7C00U && (half & 0x03FFU) != 0) continue;
            if (gles2_float_to_half(gles2_half_to_float(half)) != half) {
                round_trip_holds = false;
                break;
            }
        }
        CHECK(round_trip_holds);
    }

    // ---- Real software ES 2.0 context ----

    struct Context {
        EGLDisplay display = EGL_NO_DISPLAY;
        EGLSurface surface = EGL_NO_SURFACE;
        EGLContext context = EGL_NO_CONTEXT;
        bool valid = false;
    };

    Context create_es2_context() {
        Context ctx;
        ctx.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (ctx.display == EGL_NO_DISPLAY) return ctx;
        EGLint major = 0, minor = 0;
        if (eglInitialize(ctx.display, &major, &minor) == EGL_FALSE) return ctx;
        if (eglBindAPI(EGL_OPENGL_ES_API) == EGL_FALSE) return ctx;
        const EGLint config_attributes[] = {EGL_SURFACE_TYPE,
            EGL_PBUFFER_BIT,
            EGL_RENDERABLE_TYPE,
            EGL_OPENGL_ES2_BIT,
            EGL_RED_SIZE,
            8,
            EGL_GREEN_SIZE,
            8,
            EGL_BLUE_SIZE,
            8,
            EGL_ALPHA_SIZE,
            8,
            EGL_NONE};
        EGLConfig config{};
        EGLint config_count = 0;
        if (eglChooseConfig(ctx.display, config_attributes, &config, 1, &config_count) ==
                EGL_FALSE ||
            config_count != 1)
            return ctx;
        const EGLint surface_attributes[] = {EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE};
        ctx.surface = eglCreatePbufferSurface(ctx.display, config, surface_attributes);
        const EGLint context_attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        ctx.context = eglCreateContext(ctx.display, config, EGL_NO_CONTEXT, context_attributes);
        if (ctx.surface == EGL_NO_SURFACE || ctx.context == EGL_NO_CONTEXT ||
            eglMakeCurrent(ctx.display, ctx.surface, ctx.surface, ctx.context) == EGL_FALSE)
            return ctx;
        ctx.valid = true;
        return ctx;
    }

    void require_gl(const char *what) {
        const GLenum status = glGetError();
        if (status != GL_NO_ERROR) {
            throw std::runtime_error(
                std::string(what) + " raised GL error 0x" + std::to_string(status));
        }
    }

    GLuint build_program(std::string_view vertex,
        std::string_view fragment,
        std::initializer_list<const char *> attributes) {
        const auto compile = [](GLenum stage, std::string_view source) {
            const GLuint shader = glCreateShader(stage);
            const char *text = source.data();
            const GLint length = static_cast<GLint>(source.size());
            glShaderSource(shader, 1, &text, &length);
            glCompileShader(shader);
            GLint compiled = GL_FALSE;
            glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
            if (compiled == GL_FALSE) {
                char log[1024] = {};
                glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
                glDeleteShader(shader);
                throw std::runtime_error(std::string("shader compile failed: ") + log);
            }
            return shader;
        };
        const GLuint program = glCreateProgram();
        const GLuint vertex_shader = compile(GL_VERTEX_SHADER, vertex);
        const GLuint fragment_shader = compile(GL_FRAGMENT_SHADER, fragment);
        glAttachShader(program, vertex_shader);
        glAttachShader(program, fragment_shader);
        GLint location = 0;
        for (const char *name : attributes) {
            glBindAttribLocation(program, location++, name);
        }
        glLinkProgram(program);
        glDeleteShader(vertex_shader);
        glDeleteShader(fragment_shader);
        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (linked == GL_FALSE) {
            char log[1024] = {};
            glGetProgramInfoLog(program, sizeof(log), nullptr, log);
            glDeleteProgram(program);
            throw std::runtime_error(std::string("program link failed: ") + log);
        }
        return program;
    }

    void clear_to_black() {
        glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    void read_pixel(GLint x, GLint y, std::uint8_t (&pixel)[4]) {
        glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    }

    GLint query_texture_parameter(GLenum pname) {
        GLfloat value = 0.0F;
        glGetTexParameterfv(GL_TEXTURE_2D, pname, &value);
        return static_cast<GLint>(value);
    }

    GLuint current_vertex_array_binding() {
        GLint value = 0;
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &value);
        return static_cast<GLuint>(value);
    }

    constexpr const char *kColorVertex = R"GLSL(
attribute vec2 a_position;
void main() {
    gl_Position = vec4(a_position, 0.0, 1.0);
}
)GLSL";
    constexpr const char *kColorFragment = R"GLSL(
precision mediump float;
uniform vec4 u_color;
void main() {
    gl_FragColor = u_color;
}
)GLSL";
    constexpr const char *kTextureVertex = R"GLSL(
attribute vec2 a_position;
varying vec2 v_uv;
void main() {
    v_uv = a_position * 0.5 + 0.5;
    gl_Position = vec4(a_position, 0.0, 1.0);
}
)GLSL";
    constexpr const char *kTextureFragment = R"GLSL(
precision mediump float;
varying vec2 v_uv;
uniform sampler2D u_tex;
void main() {
    gl_FragColor = texture2D(u_tex, v_uv);
}
)GLSL";

    void vertex_array_path(const Gles2Capabilities &caps) {
        if (hyprimate::gl::select_gles2_vertex_path(caps) !=
            Gles2VertexSourcePath::VertexArrayObject) {
            // The explicit-rebinding fallback owns no object state to verify.
            return;
        }
        const GLuint first = hyprimate::gl::gles2_generate_vertex_array(caps);
        const GLuint second = hyprimate::gl::gles2_generate_vertex_array(caps);
        CHECK(first != 0);
        CHECK(second != 0);
        if (first == 0 || second == 0) return;
        CHECK(current_vertex_array_binding() == 0);

        const GLuint program = build_program(kColorVertex, kColorFragment, {"a_position"});
        const GLuint color = glGetUniformLocation(program, "u_color");
        const std::vector<float> triangle{-1.0F, -1.0F, 3.0F, -1.0F, -1.0F, 3.0F};
        GLuint buffer = 0;
        glGenBuffers(1, &buffer);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glBufferData(GL_ARRAY_BUFFER, sizeof(triangle) * 4, nullptr, GL_STATIC_DRAW);
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(triangle) * 4, triangle.data());

        {
            Gles2VertexArrayScope outer(caps, first);
            CHECK(current_vertex_array_binding() == first);
            {
                Gles2VertexArrayScope inner(caps, second);
                CHECK(current_vertex_array_binding() == second);
            }
            CHECK(current_vertex_array_binding() == first);

            // The draw sees the attribute state captured inside the scope.
            glUseProgram(program);
            glUniform4f(color, 1.0F, 0.0F, 0.0F, 1.0F);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
            clear_to_black();
            glDrawArrays(GL_TRIANGLES, 0, 3);
            std::uint8_t pixel[4] = {0, 0, 0, 255};
            read_pixel(32, 32, pixel);
            CHECK(pixel[0] > 250);
            CHECK(pixel[1] < 5);
            CHECK(pixel[2] < 5);
            glDeleteBuffers(1, &buffer);
            glDeleteProgram(program);
        }
        CHECK(current_vertex_array_binding() == 0);
        hyprimate::gl::gles2_delete_vertex_array(caps, first);
        hyprimate::gl::gles2_delete_vertex_array(caps, second);
        require_gl("vertex array path");
    }

    void instanced_draw(const Gles2Capabilities &caps) {
        const auto admission = hyprimate::gl::require_gles2_instancing(caps);
        if (!admission.has_value()) {
            // The runtime declines the pass; the fake-capability test above
            // already pins the decline reason.
            return;
        }
        // Corner triangles plus per-vertex offsets that tile to two half-screen
        // quads: with divisor 1 instance 0 lands left and instance 1 right;
        // with divisor 0 the offsets interleave per vertex and the right half
        // stays black, which is what the post-scope redraw checks.
        const std::vector<float> corners{
            -0.5F, -0.5F, 0.5F, -0.5F, -0.5F, 0.5F, 0.5F, -0.5F, 0.5F, 0.5F, -0.5F, 0.5F};
        const std::vector<float> offsets{
            -0.5F, 0.0F, 0.5F, 0.0F, -0.5F, 0.0F, 0.5F, 0.0F, -0.5F, 0.0F, 0.5F, 0.0F};
        const GLuint program = build_program(R"GLSL(
attribute vec2 a_corner;
attribute vec2 a_offset;
void main() {
    gl_Position = vec4(a_corner + a_offset, 0.0, 1.0);
}
)GLSL",
            kColorFragment,
            {"a_corner", "a_offset"});
        const GLuint color = glGetUniformLocation(program, "u_color");
        GLuint corner_buffer = 0, offset_buffer = 0;
        glGenBuffers(1, &corner_buffer);
        glGenBuffers(1, &offset_buffer);
        glBindBuffer(GL_ARRAY_BUFFER, corner_buffer);
        glBufferData(GL_ARRAY_BUFFER, sizeof(corners) * 4, corners.data(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        glBindBuffer(GL_ARRAY_BUFFER, offset_buffer);
        glBufferData(GL_ARRAY_BUFFER, sizeof(offsets) * 4, offsets.data(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, nullptr);

        glUseProgram(program);
        glUniform4f(color, 1.0F, 0.0F, 0.0F, 1.0F);

        {
            Gles2InstancedAttributeScope instance_offsets(caps, 1, 1);
            clear_to_black();
            CHECK(hyprimate::gl::gles2_draw_arrays_instanced(caps, GL_TRIANGLES, 0, 6, 2));
            std::uint8_t left[4] = {0, 0, 0, 255}, right[4] = {0, 0, 0, 255};
            read_pixel(24, 32, left);
            read_pixel(40, 32, right);
            CHECK(left[0] > 250);
            CHECK(right[0] > 250);
        }
        // The scope restored divisor 0 (ES 2.0 has no divisor query, so the
        // redraw proves it behaviorally): both instances now read per-vertex
        // offsets and neither half-quad lands on the right sample point.
        clear_to_black();
        CHECK(hyprimate::gl::gles2_draw_arrays_instanced(caps, GL_TRIANGLES, 0, 6, 2));
        std::uint8_t left[4] = {0, 0, 0, 255}, right[4] = {0, 0, 0, 255};
        read_pixel(24, 32, left);
        read_pixel(40, 32, right);
        CHECK(right[0] < 5);

        glDisableVertexAttribArray(1);
        glDeleteBuffers(1, &corner_buffer);
        glDeleteBuffers(1, &offset_buffer);
        glDeleteProgram(program);
        require_gl("instanced draw");
    }

    void index_width_draw(const Gles2Capabilities &caps) {
        const std::vector<std::uint32_t> indices{0, 1, 2};
        const auto width = hyprimate::gl::select_gles2_index_width(caps, indices);
        CHECK(width.has_value());
        if (!width.has_value()) return;
        CHECK(width.value() == Gles2IndexWidth::Uint16);
        const GLenum type =
            width.value() == Gles2IndexWidth::Uint16 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
        // The upload matches the selected width: 16-bit indices are narrowed.
        std::vector<std::uint16_t> narrow(indices.begin(), indices.end());
        const GLuint program = build_program(kColorVertex, kColorFragment, {"a_position"});
        const GLuint color = glGetUniformLocation(program, "u_color");
        const std::vector<float> triangle{-1.0F, -1.0F, 3.0F, -1.0F, -1.0F, 3.0F};
        GLuint vertex_buffer = 0, index_buffer = 0;
        glGenBuffers(1, &vertex_buffer);
        glGenBuffers(1, &index_buffer);
        glBindBuffer(GL_ARRAY_BUFFER, vertex_buffer);
        glBufferData(GL_ARRAY_BUFFER, sizeof(triangle) * 4, triangle.data(), GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, index_buffer);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER,
            narrow.size() * sizeof(std::uint16_t),
            narrow.data(),
            GL_STATIC_DRAW);
        glUseProgram(program);
        glUniform4f(color, 0.0F, 1.0F, 0.0F, 1.0F);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        clear_to_black();
        glDrawElements(GL_TRIANGLES, 3, type, nullptr);
        std::uint8_t pixel[4] = {0, 0, 0, 255};
        read_pixel(32, 32, pixel);
        CHECK(pixel[1] > 250);
        CHECK(pixel[0] < 5);
        glDeleteBuffers(1, &vertex_buffer);
        glDeleteBuffers(1, &index_buffer);
        glDeleteProgram(program);
        require_gl("index width draw");
    }

    void half_float_textures(const Gles2Capabilities &caps, std::string_view extensions) {
        const auto admission =
            hyprimate::gl::require_gles2_half_float_textures(caps, extensions, false);
        if (!admission.has_value()) return;  // not advertised; admission declines.
        // Exact binary16 values, row-major from the bottom row.
        const std::vector<float> rgba{1.0F,
            0.5F,
            0.25F,
            0.0F,
            0.0F,
            1.0F,
            0.5F,
            0.25F,
            0.25F,
            0.0F,
            1.0F,
            0.5F,
            0.5F,
            0.25F,
            0.0F,
            1.0F};
        const auto texel = [&](int row, int column) -> std::array<float, 4> {
            return {rgba[(row * 2 + column) * 4 + 0],
                rgba[(row * 2 + column) * 4 + 1],
                rgba[(row * 2 + column) * 4 + 2],
                rgba[(row * 2 + column) * 4 + 3]};
        };
        GLuint texture = 0;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        std::string error;
        const bool uploaded = hyprimate::gl::gles2_upload_half_float_texture(
            caps, extensions, false, GL_TEXTURE_2D, 2, 2, rgba, error);
        CHECK(uploaded);
        if (!uploaded) {
            std::fprintf(stderr, "%s\n", error.c_str());
            glDeleteTextures(1, &texture);
            return;
        }
        // A span that does not match the claimed size is refused.
        CHECK(!hyprimate::gl::gles2_upload_half_float_texture(caps,
            extensions,
            false,
            GL_TEXTURE_2D,
            2,
            2,
            std::span<const float>(rgba.data(), 8),
            error));
        CHECK(!error.empty());

        const GLuint program = build_program(kTextureVertex, kTextureFragment, {"a_position"});
        const GLuint sampler = glGetUniformLocation(program, "u_tex");
        const std::vector<float> quad{-1.0F, -1.0F, 3.0F, -1.0F, -1.0F, 3.0F};
        GLuint quad_buffer = 0;
        glGenBuffers(1, &quad_buffer);
        glBindBuffer(GL_ARRAY_BUFFER, quad_buffer);
        glBufferData(GL_ARRAY_BUFFER, sizeof(quad) * 4, quad.data(), GL_STATIC_DRAW);
        glUseProgram(program);
        glUniform1i(sampler, 0);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);

        clear_to_black();
        glDrawArrays(GL_TRIANGLES, 0, 3);
        // NEAREST quadrant samples: bottom-left, bottom-right, top-left,
        // top-right texel values, one byte of rounding tolerance.
        const int expected[4][4] = {
            {255, 128, 64, 0}, {0, 255, 128, 64}, {64, 0, 255, 128}, {128, 64, 0, 255}};
        const int samples[4][2] = {{16, 16}, {48, 16}, {16, 48}, {48, 48}};
        for (int quadrant = 0; quadrant < 4; ++quadrant) {
            std::uint8_t pixel[4] = {0, 0, 0, 255};
            read_pixel(samples[quadrant][0], samples[quadrant][1], pixel);
            for (int channel = 0; channel < 4; ++channel) {
                const int actual = static_cast<int>(pixel[channel]);
                CHECK(std::abs(actual - expected[quadrant][channel]) <= 1);
            }
        }

        if (hyprimate::gl::has_extension(extensions, "GL_OES_texture_half_float_linear")) {
            const bool linear_uploaded = hyprimate::gl::gles2_upload_half_float_texture(
                caps, extensions, true, GL_TEXTURE_2D, 2, 2, rgba, error);
            CHECK(linear_uploaded);
            if (linear_uploaded) {
                clear_to_black();
                glDrawArrays(GL_TRIANGLES, 0, 3);
                // Pixel (32, 32) centers on the texel-grid corner; bilinear
                // weights there are 0.484375/0.515625 on both axes.
                const double weight_near = 0.484375, weight_far = 0.515625;
                std::uint8_t pixel[4] = {0, 0, 0, 255};
                read_pixel(32, 32, pixel);
                for (int channel = 0; channel < 4; ++channel) {
                    const double blended = weight_near * weight_near * texel(0, 0)[channel] +
                                           weight_near * weight_far * texel(0, 1)[channel] +
                                           weight_far * weight_near * texel(1, 0)[channel] +
                                           weight_far * weight_far * texel(1, 1)[channel];
                    const int actual = static_cast<int>(pixel[channel]);
                    CHECK(std::abs(actual - static_cast<int>(blended * 255.0)) <= 2);
                }
            }
        }
        glDeleteBuffers(1, &quad_buffer);
        glDeleteTextures(1, &texture);
        glDeleteProgram(program);
        require_gl("half-float textures");
    }

    void sampling_scope_restores() {
        GLuint texture = 0;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        {
            const Gles2SamplerState state{GL_LINEAR, GL_LINEAR, GL_REPEAT, GL_MIRRORED_REPEAT};
            Gles2TextureSamplingScope scope(GL_TEXTURE_2D, state);
            CHECK(query_texture_parameter(GL_TEXTURE_MIN_FILTER) == GL_LINEAR);
            CHECK(query_texture_parameter(GL_TEXTURE_MAG_FILTER) == GL_LINEAR);
            CHECK(query_texture_parameter(GL_TEXTURE_WRAP_S) == static_cast<GLint>(GL_REPEAT));
            CHECK(query_texture_parameter(GL_TEXTURE_WRAP_T) ==
                  static_cast<GLint>(GL_MIRRORED_REPEAT));
        }
        CHECK(query_texture_parameter(GL_TEXTURE_MIN_FILTER) == GL_NEAREST);
        CHECK(query_texture_parameter(GL_TEXTURE_MAG_FILTER) == GL_NEAREST);
        CHECK(query_texture_parameter(GL_TEXTURE_WRAP_S) == static_cast<GLint>(GL_CLAMP_TO_EDGE));
        CHECK(query_texture_parameter(GL_TEXTURE_WRAP_T) == static_cast<GLint>(GL_CLAMP_TO_EDGE));
        glDeleteTextures(1, &texture);
        require_gl("sampling scope");
    }
}  // namespace

int main() {
    // Fake-capability paths need no context.
    index_width_selection();
    instancing_admission();
    vertex_path_selection();
    half_float_admission();
    framebuffer_blit_declines();
    half_precision_conversions();
    if (g_failures != 0) return EXIT_FAILURE;

    const Context ctx = create_es2_context();
    if (!ctx.valid) return 77;
    const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
    if (version == nullptr || !std::string_view(version).starts_with("OpenGL ES 2.")) return 77;
    const Gles2Capabilities caps = hyprimate::gl::current_gles2_capabilities();
    if (!caps.gles2_admitted) return 77;
    const auto *raw_extensions = glGetString(GL_EXTENSIONS);
    const std::string_view extensions =
        raw_extensions != nullptr ? std::string_view(reinterpret_cast<const char *>(raw_extensions))
                                  : std::string_view{};

    int result = EXIT_SUCCESS;
    try {
        vertex_array_path(caps);
        instanced_draw(caps);
        index_width_draw(caps);
        half_float_textures(caps, extensions);
        sampling_scope_restores();
        require_gl("resource paths");
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        result = EXIT_FAILURE;
    }
    return result == EXIT_SUCCESS && g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}