#pragma once

#include <optional>

#include <GLES3/gl32.h>

#include "gl/EglContext.hpp"
#include "workspace/WorkspaceTransition.hpp"
#include "workspace/lava/LavaMaterial.hpp"

namespace hyprimate::workspace::lava {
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

        // Requires the owning GLES context current. The three images are distinct 2D
        // textures of the given extent; output is level zero at the framebuffer's sole
        // color attachment (COLOR_ATTACHMENT0). Caller GL state is restored on return.
        // Burn requires four matching linear RGBA planes, none aliased with output.
        // Without native allocation metadata, burn validation needs GLES 3.1 level queries.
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
        void draw_material(
            int width, int height, double progress, Direction direction, const Material &material);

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

        gl::EglContextId m_context;
        GLuint m_program = 0;
        GLuint m_vao = 0;
        Uniforms m_uniforms;
        std::optional<Material> m_bound_material;
    };
}  // namespace hyprimate::workspace::lava
