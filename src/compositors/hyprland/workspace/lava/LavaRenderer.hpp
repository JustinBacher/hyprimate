#pragma once

#include <memory>
#include <optional>

#include <GLES3/gl32.h>

#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "workspace/WorkspaceTransition.hpp"
#include "workspace/lava/LavaMaterial.hpp"

class CShader;

namespace hyprimate::workspace {
    struct WorkspaceFrame;

    namespace lava {
        class Renderer {
          public:
            Renderer();
            ~Renderer();
            Renderer(const Renderer &) = delete;
            Renderer &operator=(const Renderer &) = delete;
            Renderer(Renderer &&) = delete;
            Renderer &operator=(Renderer &&) = delete;

            bool initialize();
            void release();
            bool draw(const WorkspaceFrame &frame,
                double progress,
                Direction direction,
                const Material &material);

            // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
            bool draw_raw(GLuint source,
                GLuint destination,
                GLuint output,
                GLuint framebuffer,
                int width,
                int height,
                double progress,
                Direction direction,
                const Material &material,
                WindowPlanes planes = {});

          private:
            bool initialize_bindings();
            void release_objects();
            void draw_material(int width,
                int height,
                double progress,
                Direction direction,
                const Material &material);

            struct Uniforms {
                GLint source_image = -1;
                GLint destination_image = -1;
                GLint source_bottom = -1;
                GLint source_windows = -1;
                GLint destination_bottom = -1;
                GLint destination_windows = -1;
                GLint burn_up = -1;
                GLint size = -1;
                GLint progress = -1;
                GLint direction = -1;
                GLint variant = -1;
                GLint shared_a = -1;
                GLint shared_b = -1;
                GLint special_a = -1;
                GLint special_b = -1;
            };

            gl::CompositorContextOwner m_context;
            std::unique_ptr<CShader> m_shader;
            GLuint m_program = 0;
            GLuint m_vao = 0;
            Uniforms m_uniforms;
            std::optional<Material> m_bound_material;
        };
    }  // namespace lava
}  // namespace hyprimate::workspace
