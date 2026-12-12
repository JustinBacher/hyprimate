#include <array>
#include <cmath>
#include <cstddef>
#include <span>
#include <utility>

#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/Shader.hpp>
#include <hyprland/src/render/gl/GLFramebuffer.hpp>

#include "compositors/hyprland/gl/RawGlBracket.hpp"
#include "compositors/hyprland/workspace/lava/LavaRenderer.hpp"
#include "workspace/lava/LavaShaders.hpp"

namespace hyprimate::workspace::lava {
    namespace {
        bool usable_backend() {
            return g_pHyprRenderer && Render::GL::g_pHyprOpenGL &&
                   g_pHyprRenderer->type() == Render::IHyprRenderer::RT_GL &&
                   g_pHyprRenderer->glBackend() == Render::GL::g_pHyprOpenGL;
        }

        template <std::size_t Units>
        class DrawState {
          public:
            explicit DrawState(const gl::SShadowedState &baseline) : m_state(baseline) {
            }

          private:
            Render::GL::CFramebufferBindingGuard m_bindings{g_pHyprRenderer->glBackend()};
            gl::CRawGlBracket<Units> m_state;
        };

        bool bind_images(std::span<const GLuint> images, GLuint output) {
            GLuint unit = 0;
            for (const GLuint TEXTURE : images) {
                if (TEXTURE == 0 || TEXTURE == output) {
                    return false;
                }
                glActiveTexture(GL_TEXTURE0 + unit++);
                glBindTexture(GL_TEXTURE_2D, TEXTURE);
            }
            return true;
        }
    }  // namespace

    Renderer::Renderer() = default;

    Renderer::~Renderer() {
        release();
    }

    bool Renderer::initialize() {
        if (!usable_backend()) {
            return false;
        }
        const gl::ScopedCompositorContext CONTEXT;
        if (!CONTEXT || !m_context.ensure_current()) {
            return false;
        }
        if (m_program != 0) {
            return true;
        }
        const DrawState<0> STATE{{}};
        auto shader = std::make_unique<CShader>();
        if (!shader->createProgram(VERTEX_SHADER, FRAGMENT_SHADER, true, true)) {
            return false;
        }
        m_program = shader->program();
        m_shader = std::move(shader);
        if (!initialize_bindings()) {
            release_objects();
            return false;
        }
        return true;
    }

    bool Renderer::initialize_bindings() {
        if (m_program == 0) {
            return false;
        }
        static constexpr std::array LOCATIONS{
            std::pair{"sourceImage", &Uniforms::source_image},
            std::pair{"destinationImage", &Uniforms::destination_image},
            std::pair{"sourceBottom", &Uniforms::source_bottom},
            std::pair{"sourceWindows", &Uniforms::source_windows},
            std::pair{"destinationBottom", &Uniforms::destination_bottom},
            std::pair{"destinationWindows", &Uniforms::destination_windows},
            std::pair{"burnUp", &Uniforms::burn_up},
            std::pair{"size", &Uniforms::size},
            std::pair{"progress", &Uniforms::progress},
            std::pair{"direction", &Uniforms::direction},
            std::pair{"variant", &Uniforms::variant},
            std::pair{"sharedA", &Uniforms::shared_a},
            std::pair{"sharedB", &Uniforms::shared_b},
            std::pair{"specialA", &Uniforms::special_a},
            std::pair{"specialB", &Uniforms::special_b},
        };
        for (const auto &[NAME, MEMBER] : LOCATIONS) {
            const GLint LOCATION = glGetUniformLocation(m_program, NAME);
            if (LOCATION < 0) {
                return false;
            }
            m_uniforms.*MEMBER = LOCATION;
        }
        glGenVertexArrays(1, &m_vao);
        if (m_vao == 0) {
            return false;
        }
        glBindVertexArray(m_vao);
        if (glIsVertexArray(m_vao) == GL_FALSE) {
            return false;
        }
        glUseProgram(m_program);
        glUniform1i(m_uniforms.source_image, 0);
        glUniform1i(m_uniforms.destination_image, 1);
        return true;
    }

    void Renderer::release() {
        if (m_program != 0 || m_vao != 0) {
            const gl::ScopedCompositorContext CONTEXT{m_context};
            if (CONTEXT) {
                const DrawState<0> STATE{{}};
                release_objects();
            } else {
                // CShader has no detach API. Its destructor must never delete in another context.
                [[maybe_unused]] const auto *const ABANDONED = m_shader.release();
            }
        }
        m_program = 0;
        m_vao = 0;
        m_bound_material.reset();
        m_context.reset();
    }

    void Renderer::release_objects() {
        if (m_vao != 0) {
            glDeleteVertexArrays(1, &m_vao);
        }
        m_shader.reset();
        m_program = 0;
        m_vao = 0;
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    bool Renderer::draw_raw(GLuint source,
        GLuint destination,
        GLuint output,
        GLuint framebuffer,
        int width,
        int height,
        double progress,
        Direction direction,
        const Material &material,
        WindowPlanes planes) {
        if (m_program == 0 || m_vao == 0 || source == 0 || destination == 0 || output == 0 ||
            framebuffer == 0 || source == destination || source == output ||
            destination == output || width <= 0 || height <= 0 || !std::isfinite(progress) ||
            progress < 0 || progress > 1 ||
            (direction != Direction::Forward && direction != Direction::Backward) ||
            material.variant < 0 || material.variant > 3) {
            return false;
        }
        if (!usable_backend() || !m_context.ensure_current()) {
            return false;
        }

        const gl::SShadowedState BASELINE{
            .viewport_width = width, .viewport_height = height, .framebuffer = framebuffer};
        const auto DRAW = [&]<std::size_t Units>(const std::array<GLuint, Units> &images) {
            const DrawState<Units> STATE{BASELINE};
            if (!bind_images(images, output)) {
                return false;
            }
            draw_material(width, height, progress, direction, material);
            return true;
        };
        if (material.burn_up) {
            return DRAW(std::array{source,
                destination,
                planes.source_bottom,
                planes.source_windows,
                planes.destination_bottom,
                planes.destination_windows});
        }
        return DRAW(std::array{source, destination});
    }

    void Renderer::draw_material(
        int width, int height, double progress, Direction direction, const Material &material) {
        glUseProgram(m_program);
        glUniform2f(m_uniforms.size, static_cast<float>(width), static_cast<float>(height));
        glUniform1f(m_uniforms.progress, static_cast<float>(progress));
        glUniform1f(m_uniforms.direction, direction == Direction::Forward ? 1.F : -1.F);
        if (!m_bound_material || m_bound_material->burn_up != material.burn_up) {
            // In unified mode the caller's other units may contain the framebuffer texture.
            glUniform1i(m_uniforms.burn_up, material.burn_up ? 1 : 0);
            glUniform1i(m_uniforms.source_bottom, material.burn_up ? 2 : 0);
            glUniform1i(m_uniforms.source_windows, material.burn_up ? 3 : 0);
            glUniform1i(m_uniforms.destination_bottom, material.burn_up ? 4 : 0);
            glUniform1i(m_uniforms.destination_windows, material.burn_up ? 5 : 0);
        }
        if (m_bound_material != material) {
            glUniform1i(m_uniforms.variant, material.variant);
            glUniform4fv(m_uniforms.shared_a, 1, material.sharedA.data());
            glUniform4fv(m_uniforms.shared_b, 1, material.sharedB.data());
            glUniform4fv(m_uniforms.special_a, 1, material.specialA.data());
            glUniform2fv(m_uniforms.special_b, 1, material.specialB.data());
            m_bound_material = material;
        }
        glBindVertexArray(m_vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
}  // namespace hyprimate::workspace::lava
