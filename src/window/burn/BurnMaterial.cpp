#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <vector>

#include "gl/RawGlState.hpp"
#include "gl/Storage.hpp"
#include "window/burn/BurnMaterial.hpp"
#include "window/burn/BurnParticleGeometry.hpp"

namespace {
    bool finite(hyprimate::Vec2 p) {
        return std::isfinite(p.x) && std::isfinite(p.y);
    }
    constexpr std::array<std::array<float, 2>, 6> CORNERS{
        {{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}}};
}  // namespace
namespace {
    // Depth and renderbuffer state are not covered by RawGlBracket.
    struct LocalState {
        GLint depth_function = 0, renderbuffer = 0;
        GLboolean depth_mask = GL_TRUE;
        LocalState() {
            glGetIntegerv(GL_DEPTH_FUNC, &depth_function);
            glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);
            glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask);
        }
        ~LocalState() {
            glDepthFunc(static_cast<GLenum>(depth_function));
            glDepthMask(depth_mask);
            glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(renderbuffer));
        }
        LocalState(const LocalState &) = delete;
        LocalState &operator=(const LocalState &) = delete;
    };
}  // namespace

void CBurnMaterial::bind_vertices(GLuint vao, GLuint buffer) {
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    constexpr std::array<GLint, 5> sizes{3, 2, 2, 3, 4};
    constexpr std::array<std::size_t, 5> offsets{offsetof(Vertex, x),
        offsetof(Vertex, u),
        offsetof(Vertex, local_u),
        offsetof(Vertex, nx),
        offsetof(Vertex, kind)};
    for (GLuint i = 0; i < sizes.size(); ++i) {
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(i,
            sizes[i],
            GL_FLOAT,
            GL_FALSE,
            sizeof(Vertex),
            reinterpret_cast<const void *>(offsets[i]));
    }
}

bool CBurnMaterial::initialize(GLuint program) {
    if (m_program != 0) return m_program == program;
    if (program == 0) return false;
    GLint texture_limit = 0, renderbuffer_limit = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &texture_limit);
    glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &renderbuffer_limit);
    m_target_limit = std::min({texture_limit, renderbuffer_limit, MAX_TARGET_EDGE});
    m_canvas = glGetUniformLocation(program, "canvasSize");
    m_source = glGetUniformLocation(program, "source");
    m_threshold = glGetUniformLocation(program, "threshold");
    m_seed = glGetUniformLocation(program, "seedPhase");
    m_width = glGetUniformLocation(program, "frontWidth");
    m_curl = glGetUniformLocation(program, "curl");
    m_variation = glGetUniformLocation(program, "variation");
    m_alpha = glGetUniformLocation(program, "alpha");
    m_closing = glGetUniformLocation(program, "closing");
    m_top_first = glGetUniformLocation(program, "topFirst");
    m_image = glGetUniformLocation(program, "image");
    m_uv = glGetUniformLocation(program, "uvTransform");
    m_uv_bounds = glGetUniformLocation(program, "uvBounds");
    glGenVertexArrays(2, m_vao.data());
    glGenBuffers(2, m_buffer.data());
    if (!m_vao[0] || !m_vao[1] || !m_buffer[0] || !m_buffer[1]) {
        release();
        return false;
    }
    // Immutable tessellation; no grid allocation or upload on animation frames.
    std::vector<Vertex> grid;
    try {
        grid.reserve(6 + GRID * GRID * 6);
        for (const auto &corner : CORNERS)
            grid.push_back(
                {0, 0, 0, corner[0], corner[1], corner[0], corner[1], 0, 0, 1, 0, 1, 1, 0});
        for (std::size_t y = 0; y < GRID; ++y) {
            for (std::size_t x = 0; x < GRID; ++x) {
                for (const auto &corner : CORNERS) {
                    const float u = (static_cast<float>(x) + corner[0]) / static_cast<float>(GRID);
                    const float v = (static_cast<float>(y) + corner[1]) / static_cast<float>(GRID);
                    grid.push_back({0, 0, 0, u, v, u, v, 0, 0, 1, 0, 1, 1, 0});
                }
            }
        }
    } catch (const std::exception &) {
        release();
        return false;
    }
    bind_vertices(m_vao[0], m_buffer[0]);
    if (!hyprimate::gl::allocate_buffer(GL_ARRAY_BUFFER,
            static_cast<GLsizeiptr>(grid.size() * sizeof(Vertex)),
            grid.data(),
            GL_STATIC_DRAW)) {
        release();
        return false;
    }
    bind_vertices(m_vao[1], m_buffer[1]);
    if (!hyprimate::gl::allocate_buffer(
            GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(m_debris)), nullptr, GL_DYNAMIC_DRAW)) {
        release();
        return false;
    }
    m_program = program;
    return true;
}

bool CBurnMaterial::resize(GLsizei width, GLsizei height) {
    if (width <= m_target_width && height <= m_target_height) {
        glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
        return true;
    }
    auto capacity_x =
        std::max(m_target_width, std::min(m_target_limit, ((width + 255) / 256) * 256));
    auto capacity_y =
        std::max(m_target_height, std::min(m_target_limit, ((height + 255) / 256) * 256));
    if (static_cast<double>(capacity_x) * capacity_y > MAX_TARGET_PIXELS) {
        // A tall window after an ultrawide one must not inherit an unusable
        // cross-product of their dimensions. draw() checked this exact size.
        capacity_x = width;
        capacity_y = height;
    }
    GLuint framebuffer = 0, color = 0, depth = 0;
    glGenFramebuffers(1, &framebuffer);
    glGenTextures(1, &color);
    glGenRenderbuffers(1, &depth);
    const auto discard = [&] {
        hyprimate::gl::delete_framebuffer(framebuffer);
        glDeleteTextures(1, &color);
        glDeleteRenderbuffers(1, &depth);
    };
    if (!framebuffer || !color || !depth) {
        discard();
        return false;
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, color);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (!hyprimate::gl::allocate_texture_2d(GL_RGBA8, capacity_x, capacity_y)) {
        discard();
        return false;
    }
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    if (!hyprimate::gl::allocate_renderbuffer(GL_DEPTH_COMPONENT24, capacity_x, capacity_y)) {
        discard();
        return false;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    GLint attached_color = 0, attached_depth = 0;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
        &attached_color);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,
        GL_DEPTH_ATTACHMENT,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
        &attached_depth);
    if (static_cast<GLuint>(attached_color) != color ||
        static_cast<GLuint>(attached_depth) != depth) {
        discard();
        return false;
    }
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        discard();
        return false;
    }
    hyprimate::gl::delete_framebuffer(m_framebuffer);
    glDeleteTextures(1, &m_color);
    glDeleteRenderbuffers(1, &m_depth);
    m_framebuffer = framebuffer;
    m_color = color;
    m_depth = depth;
    m_target_width = capacity_x;
    m_target_height = capacity_y;
    return true;
}

void CBurnMaterial::release() {
    glDeleteBuffers(2, m_buffer.data());
    glDeleteVertexArrays(2, m_vao.data());
    hyprimate::gl::delete_framebuffer(m_framebuffer);
    glDeleteTextures(1, &m_color);
    glDeleteRenderbuffers(1, &m_depth);
    m_framebuffer = m_color = m_depth = 0;
    m_target_width = m_target_height = 0;
    m_vao = {};
    m_buffer = {};
    m_program = 0;
}

std::size_t CBurnMaterial::debris(
    const hyprimate::BurnSimulation &simulation, const SBurnTarget &target) {
    const auto &capture = simulation.front().capture;
    std::size_t count = hyprimate::burn_fragment_vertices<Vertex>(std::span{m_debris},
        simulation.fragments(),
        capture,
        target.source,
        target.origin,
        simulation.params().curl);
    count += hyprimate::burn_particle_vertices<Vertex>(std::span{m_debris}.subspan(count),
        simulation.particles(),
        capture,
        target.source,
        target.origin);
    return count;
}

bool CBurnMaterial::draw(const hyprimate::BurnSimulation &simulation,
    const SBurnTarget &target,
    GLuint image,
    GLuint output_framebuffer) {
    const auto &front = simulation.front();
    if (m_program == 0 || !image || !simulation.initialized() ||
        !hyprimate::is_usable(front.capture) || !hyprimate::is_usable(target.source) ||
        !finite(target.canvas) || !finite(target.origin) || !finite(target.texture_origin) ||
        !finite(target.texture_size) || target.canvas.x < 1 || target.canvas.y < 1 ||
        target.texture_size.x < 1 || target.texture_size.y < 1 || !std::isfinite(target.alpha))
        return false;
    // RawGlBracket restores all state touched below. glClearBufferfv does not
    // mutate the compositor's clear colour.
    if (target.canvas.x > m_target_limit || target.canvas.y > m_target_limit ||
        target.canvas.x * target.canvas.y > MAX_TARGET_PIXELS)
        return false;
    const LocalState state;
    const auto width = static_cast<GLsizei>(target.canvas.x);
    const auto height = static_cast<GLsizei>(target.canvas.y);
    if (!resize(width, height)) return false;
    glViewport(0, 0, static_cast<GLsizei>(target.canvas.x), static_cast<GLsizei>(target.canvas.y));
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, width, height);
    glDisable(GL_STENCIL_TEST);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    constexpr std::array<GLfloat, 4> clear{};
    glClearBufferfv(GL_COLOR, 0, clear.data());
    constexpr GLfloat depth = 1;
    glClearBufferfv(GL_DEPTH, 0, &depth);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(m_program);
    glUniform2f(m_canvas, static_cast<float>(target.canvas.x), static_cast<float>(target.canvas.y));
    glUniform4f(m_source,
        static_cast<float>(target.source.x - target.origin.x),
        static_cast<float>(target.source.y - target.origin.y),
        static_cast<float>(target.source.w),
        static_cast<float>(target.source.h));
    glUniform1f(m_threshold, static_cast<float>(front.progress));
    glUniform1f(m_seed, hyprimate::burn_phase(front.seed));
    glUniform1f(
        m_variation, static_cast<float>(std::clamp(simulation.params().variation, 0.0, 1.0)));
    glUniform1f(m_width, static_cast<float>(std::max(.0001, simulation.params().front_width)));
    glUniform1f(m_curl,
        simulation.params().consume
            ? 0.F
            : static_cast<float>(std::clamp(simulation.params().curl, 0.0, 1.5)));
    glUniform1f(m_alpha, std::clamp(target.alpha, 0.F, 1.F));
    glUniform1i(m_closing, front.closing ? 1 : 0);
    glUniform1i(m_top_first, target.output_top_first ? 1 : 0);
    glUniform1i(m_image, 0);
    const auto &s = target.source;
    const auto &o = target.texture_origin;
    const auto &t = target.texture_size;
    glUniform4f(m_uv,
        static_cast<float>((s.x - o.x) / t.x),
        static_cast<float>((s.y - o.y) / t.y),
        static_cast<float>(s.w / t.x),
        static_cast<float>(s.h / t.y));
    glUniform4f(m_uv_bounds,
        static_cast<float>(std::max(.5, s.x - o.x + .5) / t.x),
        static_cast<float>(std::max(.5, s.y - o.y + .5) / t.y),
        static_cast<float>(std::min(t.x - .5, s.x + s.w - o.x - .5) / t.x),
        static_cast<float>(std::min(t.y - .5, s.y + s.h - o.y - .5) / t.y));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, image);
    glBindSampler(0, 0);
    if (front.progress > 0) {
        glBindVertexArray(m_vao[0]);
        const bool flat = !front.closing || simulation.params().consume ||
                          simulation.params().curl <= 0 || front.progress >= 1;
        glDrawArrays(GL_TRIANGLES, flat ? 0 : 6, flat ? 6 : static_cast<GLsizei>(GRID * GRID * 6));
    }
    const auto count = debris(simulation, target);
    if (count > 0) {
        glBindVertexArray(m_vao[1]);
        glBindBuffer(GL_ARRAY_BUFFER, m_buffer[1]);
        glBufferSubData(
            GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(count * sizeof(Vertex)), m_debris.data());
        glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(count));
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, output_framebuffer);
    glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    return true;
}
