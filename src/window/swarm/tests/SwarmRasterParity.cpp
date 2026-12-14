#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <utility>

#include "GlHarness.hpp"
#include "SwarmRasterParity.hpp"
#include "window/swarm/SwarmAtlas.hpp"
#include "window/swarm/SwarmGeometry.hpp"

#ifndef SWARM_TEST_SPRITE_DIR
#error "Swarm raster test requires the native sprite asset directory"
#endif

namespace {
    using hyprimate::swarm_geometry::CELL_PX;
    using hyprimate::swarm_geometry::SHAPE_CELLS;
    constexpr unsigned FRAME_COUNT = 8;
    constexpr unsigned ATLAS_WIDTH = (FRAME_COUNT + SHAPE_CELLS) * CELL_PX;
    constexpr unsigned ATLAS_HEIGHT = CELL_PX;

    [[noreturn]] void fail(std::string message) {
        throw std::runtime_error(std::move(message));
    }

    void require(bool condition, std::string message) {
        if (!condition) fail(std::move(message));
    }

    void configure_texture(GLenum filter) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(filter));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(filter));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    GLuint upload_native_atlas(std::span<const std::uint8_t> pixels) {
        GLuint texture = 0;
        glGenTextures(1, &texture);
        require(texture != 0, "cannot allocate native Swarm atlas texture");
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texture);
        configure_texture(GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D,
            0,
            GL_RGBA8,
            static_cast<GLsizei>(ATLAS_WIDTH),
            static_cast<GLsizei>(ATLAS_HEIGHT),
            0,
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            pixels.data());
        require(glGetError() == GL_NO_ERROR, "cannot upload native Swarm atlas texture");
        return texture;
    }

    class RasterStateGuard {
      public:
        RasterStateGuard(const RasterStateGuard &) = delete;
        RasterStateGuard &operator=(const RasterStateGuard &) = delete;
        RasterStateGuard(RasterStateGuard &&) = delete;
        RasterStateGuard &operator=(RasterStateGuard &&) = delete;
        RasterStateGuard() {
            glGetIntegerv(GL_VIEWPORT, m_viewport.data());
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &m_draw_framebuffer);
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &m_read_framebuffer);
            glGetIntegerv(GL_CURRENT_PROGRAM, &m_program);
            glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_vertex_array);
            glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &m_array_buffer);
            glGetIntegerv(GL_ACTIVE_TEXTURE, &m_active_texture);
            glGetIntegerv(GL_BLEND_SRC_RGB, &m_blend_src_rgb);
            glGetIntegerv(GL_BLEND_DST_RGB, &m_blend_dst_rgb);
            glGetIntegerv(GL_BLEND_SRC_ALPHA, &m_blend_src_alpha);
            glGetIntegerv(GL_BLEND_DST_ALPHA, &m_blend_dst_alpha);
            glGetIntegerv(GL_BLEND_EQUATION_RGB, &m_blend_equation_rgb);
            glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &m_blend_equation_alpha);
            glGetIntegerv(GL_SCISSOR_BOX, m_scissor_box.data());
            glGetIntegerv(GL_PACK_ALIGNMENT, &m_pack_alignment);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &m_pixel_pack_buffer);
            glGetBooleanv(GL_COLOR_WRITEMASK, m_color_mask.data());
            m_blend = glIsEnabled(GL_BLEND);
            m_scissor = glIsEnabled(GL_SCISSOR_TEST);
            m_depth = glIsEnabled(GL_DEPTH_TEST);
            m_cull = glIsEnabled(GL_CULL_FACE);
            for (std::size_t i = 0; i < TEXTURE_UNITS.size(); ++i) {
                glActiveTexture(GL_TEXTURE0 + TEXTURE_UNITS[i]);
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_textures[i]);
                glGetIntegerv(GL_SAMPLER_BINDING, &m_samplers[i]);
            }
            glActiveTexture(static_cast<GLenum>(m_active_texture));
        }

        ~RasterStateGuard() {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(m_draw_framebuffer));
            glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(m_read_framebuffer));
            glViewport(m_viewport[0], m_viewport[1], m_viewport[2], m_viewport[3]);
            glScissor(m_scissor_box[0], m_scissor_box[1], m_scissor_box[2], m_scissor_box[3]);
            set_enabled(GL_BLEND, m_blend);
            set_enabled(GL_SCISSOR_TEST, m_scissor);
            set_enabled(GL_DEPTH_TEST, m_depth);
            set_enabled(GL_CULL_FACE, m_cull);
            glBlendFuncSeparate(static_cast<GLenum>(m_blend_src_rgb),
                static_cast<GLenum>(m_blend_dst_rgb),
                static_cast<GLenum>(m_blend_src_alpha),
                static_cast<GLenum>(m_blend_dst_alpha));
            glBlendEquationSeparate(static_cast<GLenum>(m_blend_equation_rgb),
                static_cast<GLenum>(m_blend_equation_alpha));
            glColorMask(m_color_mask[0], m_color_mask[1], m_color_mask[2], m_color_mask[3]);
            glUseProgram(static_cast<GLuint>(m_program));
            glBindVertexArray(static_cast<GLuint>(m_vertex_array));
            glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(m_array_buffer));
            glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(m_pixel_pack_buffer));
            glPixelStorei(GL_PACK_ALIGNMENT, m_pack_alignment);
            for (std::size_t i = 0; i < TEXTURE_UNITS.size(); ++i) {
                glActiveTexture(GL_TEXTURE0 + TEXTURE_UNITS[i]);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(m_textures[i]));
                glBindSampler(TEXTURE_UNITS[i], static_cast<GLuint>(m_samplers[i]));
            }
            glActiveTexture(static_cast<GLenum>(m_active_texture));
        }

      private:
        static void set_enabled(GLenum capability, GLboolean enabled) {
            if (enabled)
                glEnable(capability);
            else
                glDisable(capability);
        }
        static constexpr std::array<GLuint, 2> TEXTURE_UNITS{0, 1};
        std::array<GLint, 4> m_viewport{}, m_scissor_box{};
        std::array<GLint, TEXTURE_UNITS.size()> m_textures{}, m_samplers{};
        std::array<GLboolean, 4> m_color_mask{};
        GLint m_draw_framebuffer = 0, m_read_framebuffer = 0, m_program = 0;
        GLint m_vertex_array = 0, m_array_buffer = 0, m_active_texture = GL_TEXTURE0;
        GLint m_blend_src_rgb = GL_ONE, m_blend_dst_rgb = GL_ZERO;
        GLint m_blend_src_alpha = GL_ONE, m_blend_dst_alpha = GL_ZERO;
        GLint m_blend_equation_rgb = GL_FUNC_ADD, m_blend_equation_alpha = GL_FUNC_ADD;
        GLint m_pack_alignment = 4, m_pixel_pack_buffer = 0;
        GLboolean m_blend = GL_FALSE, m_scissor = GL_FALSE, m_depth = GL_FALSE, m_cull = GL_FALSE;
    };

    constexpr char MESH_VERTEX[] = R"(#version 300 es
precision highp float;
layout(location = 0) in vec4 position_uv;
out vec2 texture_uv;
void main() {
    texture_uv = position_uv.zw;
    gl_Position = vec4(position_uv.xy * 2.0 - 1.0, 0.0, 1.0);
}
)";
    constexpr char MESH_FRAGMENT[] = R"(#version 300 es
precision highp float;
in vec2 texture_uv;
uniform sampler2D image;
layout(location = 0) out vec4 color;
void main() { color = texture(image, texture_uv); }
)";
    constexpr char FIELD_VERTEX[] = R"(#version 300 es
precision highp float;
layout(location = 0) in vec2 quad;
layout(location = 1) in vec4 body;
layout(location = 2) in float cornerRadius;
uniform vec2 fieldSize;
uniform float k;
flat out vec4 box;
flat out float corner;
void main() {
    box = body;
    corner = cornerRadius;
    vec2 p = body.xy + quad * (body.zw + vec2(8.0 * k));
    gl_Position = vec4(p / fieldSize * 2.0 - 1.0, 0.0, 1.0);
}
)";
    constexpr char FIELD_FRAGMENT[] = R"(#version 300 es
precision highp float;
flat in vec4 box;
flat in float corner;
uniform float k;
out vec4 colour;
void main() {
    vec2 q = abs(gl_FragCoord.xy - box.xy) - box.zw + corner;
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - corner;
    float value = max(exp(min(-d / k, 4.0)) - exp(-8.0), 0.0);
    colour = vec4(value, 0.0, 0.0, 0.0);
}
)";
    constexpr char SURFACE_VERTEX[] = R"(#version 300 es
precision highp float;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
    constexpr char SURFACE_FRAGMENT[] = R"(#version 300 es
precision highp float;
precision highp int;
uniform sampler2D tex;
uniform sampler2D field;
uniform ivec2 fieldSize;
uniform int standingAt;
uniform float k;
uniform float canvasRadius;
layout(location = 0) out vec4 colour;
float roundedBox(vec2 p, vec2 halfSize, float radius) {
    vec2 q = abs(p) - halfSize + radius;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
}
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 local = p - ivec2(standingAt, 0);
    float value = texelFetch(field, clamp(local, ivec2(0), fieldSize - 1), 0).r;
    float d = -k * log(max(value, exp(-8.0)));
    vec2 halfSize = vec2(fieldSize) * 0.5;
    float r = min(canvasRadius, min(halfSize.x, halfSize.y));
    float boundary = roundedBox(vec2(local) + 0.5 - halfSize, halfSize, r);
    d = max(d, boundary);
    float width = max(fwidth(d), 1.0);
    float a = 1.0 - smoothstep(-0.5 * width, 0.5 * width, d);
    colour = p.x < standingAt ? texelFetch(tex, p, 0) : vec4(a);
}
)";

    void ensure_texture(GLuint &texture,
        GLuint &framebuffer,
        GLenum format,
        unsigned width,
        unsigned height,
        GLenum filter) {
        if (texture == 0) glGenTextures(1, &texture);
        if (framebuffer == 0) glGenFramebuffers(1, &framebuffer);
        require(texture != 0 && framebuffer != 0, "cannot allocate native Swarm raster target");
        glBindTexture(GL_TEXTURE_2D, texture);
        configure_texture(filter);
        glTexImage2D(GL_TEXTURE_2D,
            0,
            static_cast<GLint>(format),
            static_cast<GLsizei>(width),
            static_cast<GLsizei>(height),
            0,
            GL_RGBA,
            format == GL_RGBA16F ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE,
            nullptr);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
            "native Swarm raster framebuffer is incomplete");
    }

    void clear_target() {
        constexpr std::array<GLfloat, 4> CLEAR{};
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearBufferfv(GL_COLOR, 0, CLEAR.data());
    }
}  // namespace

namespace swarm_replay_test {
    struct NativeRaster::Impl {
        hyprimate::SwarmSpriteSheet sheet;
        std::vector<std::uint8_t> atlas;
        GLuint atlas_texture = 0;
        GLuint layer_texture = 0, layer_framebuffer = 0;
        GLuint field_texture = 0, field_framebuffer = 0;
        GLuint smooth_texture = 0, smooth_framebuffer = 0;
        GLuint output_texture = 0, output_framebuffer = 0;
        GLuint mesh_program = 0, mesh_vao = 0, mesh_vertices = 0;
        GLuint field_program = 0, field_vao = 0, field_quad = 0, field_bodies = 0;
        GLuint surface_program = 0, surface_vao = 0;
        GLint mesh_image = -1;
        GLint field_size = -1, field_k = -1;
        GLint surface_tex = -1, surface_field = -1, surface_size = -1;
        GLint surface_standing = -1, surface_k = -1, surface_radius = -1;
        Impl(const Impl &) = delete;
        Impl &operator=(const Impl &) = delete;
        Impl(Impl &&) = delete;
        Impl &operator=(Impl &&) = delete;

        explicit Impl(std::string_view sprite_name) {
            RasterStateGuard state;
            if (!hyprimate::bake_swarm_atlas(
                    sprite_name, SWARM_TEST_SPRITE_DIR, false, sheet, atlas))
                fail("cannot bake selected native Swarm atlas: " + std::string(sprite_name));
            atlas_texture = upload_native_atlas(atlas);
            mesh_program = gl_harness::build_program(MESH_VERTEX, MESH_FRAGMENT);
            field_program = gl_harness::build_program(FIELD_VERTEX, FIELD_FRAGMENT);
            surface_program = gl_harness::build_program(SURFACE_VERTEX, SURFACE_FRAGMENT);
            require(mesh_program && field_program && surface_program,
                "cannot compile native Swarm raster reference shaders");
            mesh_image = glGetUniformLocation(mesh_program, "image");
            field_size = glGetUniformLocation(field_program, "fieldSize");
            field_k = glGetUniformLocation(field_program, "k");
            surface_tex = glGetUniformLocation(surface_program, "tex");
            surface_field = glGetUniformLocation(surface_program, "field");
            surface_size = glGetUniformLocation(surface_program, "fieldSize");
            surface_standing = glGetUniformLocation(surface_program, "standingAt");
            surface_k = glGetUniformLocation(surface_program, "k");
            surface_radius = glGetUniformLocation(surface_program, "canvasRadius");
            require(mesh_image >= 0 && field_size >= 0 && field_k >= 0 && surface_tex >= 0 &&
                        surface_field >= 0 && surface_size >= 0 && surface_standing >= 0 &&
                        surface_k >= 0 && surface_radius >= 0,
                "native Swarm raster reference shader is missing a uniform");

            glGenVertexArrays(1, &mesh_vao);
            glGenBuffers(1, &mesh_vertices);
            glGenVertexArrays(1, &field_vao);
            glGenBuffers(1, &field_quad);
            glGenBuffers(1, &field_bodies);
            glGenVertexArrays(1, &surface_vao);
            require(
                mesh_vao && mesh_vertices && field_vao && field_quad && field_bodies && surface_vao,
                "cannot allocate native Swarm raster reference geometry");

            constexpr std::array<float, 8> QUAD{-1, -1, 1, -1, -1, 1, 1, 1};
            glBindVertexArray(field_vao);
            glBindBuffer(GL_ARRAY_BUFFER, field_quad);
            glBufferData(GL_ARRAY_BUFFER, sizeof(QUAD), QUAD.data(), GL_STATIC_DRAW);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
            glBindBuffer(GL_ARRAY_BUFFER, field_bodies);
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(
                1, 4, GL_FLOAT, GL_FALSE, sizeof(hyprimate::SwarmSurfaceBody), nullptr);
            glVertexAttribDivisor(1, 1);
            glEnableVertexAttribArray(2);
            glVertexAttribPointer(2,
                1,
                GL_FLOAT,
                GL_FALSE,
                sizeof(hyprimate::SwarmSurfaceBody),
                reinterpret_cast<const void *>(
                    offsetof(hyprimate::SwarmSurfaceBody, corner_radius)));
            glVertexAttribDivisor(2, 1);
            glBindVertexArray(0);
        }

        ~Impl() {
            if (surface_vao) glDeleteVertexArrays(1, &surface_vao);
            if (field_bodies) glDeleteBuffers(1, &field_bodies);
            if (field_quad) glDeleteBuffers(1, &field_quad);
            if (field_vao) glDeleteVertexArrays(1, &field_vao);
            if (mesh_vertices) glDeleteBuffers(1, &mesh_vertices);
            if (mesh_vao) glDeleteVertexArrays(1, &mesh_vao);
            if (surface_program) glDeleteProgram(surface_program);
            if (field_program) glDeleteProgram(field_program);
            if (mesh_program) glDeleteProgram(mesh_program);
            if (output_framebuffer) glDeleteFramebuffers(1, &output_framebuffer);
            if (output_texture) glDeleteTextures(1, &output_texture);
            if (smooth_framebuffer) glDeleteFramebuffers(1, &smooth_framebuffer);
            if (smooth_texture) glDeleteTextures(1, &smooth_texture);
            if (field_framebuffer) glDeleteFramebuffers(1, &field_framebuffer);
            if (field_texture) glDeleteTextures(1, &field_texture);
            if (layer_framebuffer) glDeleteFramebuffers(1, &layer_framebuffer);
            if (layer_texture) glDeleteTextures(1, &layer_texture);
            if (atlas_texture) glDeleteTextures(1, &atlas_texture);
        }

        void draw_mesh(std::span<const Vertex> vertices,
            GLuint texture,
            bool blend,
            GLenum source_factor = GL_ONE,
            GLenum destination_factor = GL_ZERO) {
            if (vertices.empty()) return;
            glUseProgram(mesh_program);
            glBindVertexArray(mesh_vao);
            glBindBuffer(GL_ARRAY_BUFFER, mesh_vertices);
            glBufferData(GL_ARRAY_BUFFER,
                static_cast<GLsizeiptr>(vertices.size_bytes()),
                vertices.data(),
                GL_STREAM_DRAW);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, texture);
            glBindSampler(0, 0);
            glUniform1i(mesh_image, 0);
            if (blend) {
                glEnable(GL_BLEND);
                glBlendEquation(GL_FUNC_ADD);
                glBlendFunc(source_factor, destination_factor);
            } else {
                glDisable(GL_BLEND);
            }
            glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size()));
        }

        void filter_surface(const Meshes &meshes,
            unsigned layer_width,
            unsigned layer_height,
            GLuint &filtered_texture) {
            filtered_texture = layer_texture;
            if (!(meshes.smoothing_radius > 0.0)) return;
            const auto standing_at = static_cast<int>(std::ceil(meshes.standing_at));
            const unsigned field_width = layer_width - static_cast<unsigned>(standing_at);
            if (field_width == 0) return;
            ensure_texture(field_texture,
                field_framebuffer,
                GL_RGBA16F,
                field_width,
                layer_height,
                GL_NEAREST);

            glBindFramebuffer(GL_FRAMEBUFFER, field_framebuffer);
            glViewport(0, 0, static_cast<GLsizei>(field_width), static_cast<GLsizei>(layer_height));
            clear_target();
            glEnable(GL_BLEND);
            glBlendEquation(GL_FUNC_ADD);
            glBlendFunc(GL_ONE, GL_ONE);
            glUseProgram(field_program);
            glBindVertexArray(field_vao);
            glBindBuffer(GL_ARRAY_BUFFER, field_bodies);
            const auto body_bytes =
                static_cast<GLsizeiptr>(meshes.bodies.size() * sizeof(hyprimate::SwarmSurfaceBody));
            if (body_bytes != 0) {
                glBufferData(GL_ARRAY_BUFFER, body_bytes, meshes.bodies.data(), GL_STREAM_DRAW);
            }
            const float smooth_radius = static_cast<float>(std::max(meshes.smoothing_radius, 0.5));
            glUniform2f(
                field_size, static_cast<float>(field_width), static_cast<float>(layer_height));
            glUniform1f(field_k, smooth_radius);
            glDrawArraysInstanced(
                GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(meshes.bodies.size()));

            ensure_texture(
                smooth_texture, smooth_framebuffer, GL_RGBA8, layer_width, layer_height, GL_LINEAR);
            glBindFramebuffer(GL_FRAMEBUFFER, smooth_framebuffer);
            glViewport(0, 0, static_cast<GLsizei>(layer_width), static_cast<GLsizei>(layer_height));
            glDisable(GL_BLEND);
            glUseProgram(surface_program);
            glBindVertexArray(surface_vao);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, layer_texture);
            glBindSampler(0, 0);
            glUniform1i(surface_tex, 0);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, field_texture);
            glBindSampler(1, 0);
            glUniform1i(surface_field, 1);
            glUniform2i(
                surface_size, static_cast<GLint>(field_width), static_cast<GLint>(layer_height));
            glUniform1i(surface_standing, standing_at);
            glUniform1f(surface_k, smooth_radius);
            glUniform1f(surface_radius, static_cast<float>(meshes.corner_radius));
            glDrawArrays(GL_TRIANGLES, 0, 3);
            filtered_texture = smooth_texture;
        }

        std::vector<std::uint8_t> render(GLuint source,
            unsigned source_width,
            unsigned source_height,
            unsigned capture_width,
            unsigned capture_height,
            const Meshes &meshes) {
            RasterStateGuard state;
            glActiveTexture(GL_TEXTURE0);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_CULL_FACE);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            const unsigned layer_width = 2 * capture_width + 2;
            const unsigned layer_height = capture_height;
            ensure_texture(
                layer_texture, layer_framebuffer, GL_RGBA8, layer_width, layer_height, GL_LINEAR);
            glBindFramebuffer(GL_FRAMEBUFFER, layer_framebuffer);
            glViewport(0, 0, static_cast<GLsizei>(layer_width), static_cast<GLsizei>(layer_height));
            clear_target();
            draw_mesh(meshes.mask, atlas_texture, false);
            draw_mesh(meshes.walking_cut, atlas_texture, true, GL_ZERO, GL_SRC_ALPHA);

            GLuint composed = layer_texture;
            filter_surface(meshes, layer_width, layer_height, composed);
            glBindFramebuffer(GL_FRAMEBUFFER,
                composed == smooth_texture ? smooth_framebuffer : layer_framebuffer);
            glViewport(0, 0, static_cast<GLsizei>(layer_width), static_cast<GLsizei>(layer_height));
            draw_mesh(meshes.creatures, atlas_texture, true, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            draw_mesh(meshes.content, source, true, GL_DST_ALPHA, GL_ZERO);

            ensure_texture(output_texture,
                output_framebuffer,
                GL_RGBA8,
                source_width,
                source_height,
                GL_LINEAR);
            glBindFramebuffer(GL_FRAMEBUFFER, output_framebuffer);
            glViewport(
                0, 0, static_cast<GLsizei>(source_width), static_cast<GLsizei>(source_height));
            clear_target();
            draw_mesh(meshes.pieces, composed, true, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            std::vector<std::uint8_t> pixels(
                static_cast<std::size_t>(source_width) * source_height * 4);
            glReadPixels(0,
                0,
                static_cast<GLsizei>(source_width),
                static_cast<GLsizei>(source_height),
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                pixels.data());
            require(glGetError() == GL_NO_ERROR, "GLES error in native Swarm raster reference");
            return pixels;
        }
    };

    NativeRaster::NativeRaster() : NativeRaster("spider") {
    }
    NativeRaster::NativeRaster(std::string_view sprite) : m_impl(std::make_unique<Impl>(sprite)) {
    }
    NativeRaster::~NativeRaster() = default;

    std::span<const std::uint8_t> NativeRaster::atlas_pixels() const noexcept {
        return m_impl->atlas;
    }
    const hyprimate::SwarmSpriteSheet &NativeRaster::sprite_sheet() const noexcept {
        return m_impl->sheet;
    }
    unsigned NativeRaster::atlas_width() const noexcept {
        return ATLAS_WIDTH;
    }
    unsigned NativeRaster::atlas_height() const noexcept {
        return ATLAS_HEIGHT;
    }

    std::vector<std::uint8_t> NativeRaster::render(GLuint source,
        unsigned source_width,
        unsigned source_height,
        unsigned capture_width,
        unsigned capture_height,
        const Meshes &meshes) {
        return m_impl->render(
            source, source_width, source_height, capture_width, capture_height, meshes);
    }

}  // namespace swarm_replay_test
