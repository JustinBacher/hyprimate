#pragma once

#include "gl/Storage.hpp"

namespace hyprimate::gl {
    // Native framebuffer allocation uploads through the current texture unit and
    // may disable depth writes when allocating a stencil attachment. It also binds
    // a renderbuffer for stencil/depth storage, so restore that borrowed binding.
    // Do not reset framebuffer/viewport state here: beginRender intentionally
    // establishes those.
    class FramebufferAllocationState {
      public:
        FramebufferAllocationState() : m_depth(glIsEnabled(GL_DEPTH_TEST)) {
            glGetBooleanv(GL_DEPTH_WRITEMASK, &m_depth_mask);
            GLint saved = 0;
            glGetIntegerv(GL_RENDERBUFFER_BINDING, &saved);
            m_renderbuffer = static_cast<GLuint>(saved);
        }
        ~FramebufferAllocationState() {
            if (m_depth != GL_FALSE) {
                glEnable(GL_DEPTH_TEST);
            } else {
                glDisable(GL_DEPTH_TEST);
            }
            glDepthMask(m_depth_mask);
            const GLint saved = static_cast<GLint>(m_renderbuffer);
            glBindRenderbuffer(GL_RENDERBUFFER,
                (saved == 0 || glIsRenderbuffer(static_cast<GLuint>(saved)) == GL_TRUE)
                    ? static_cast<GLuint>(saved)
                    : 0);
        }
        FramebufferAllocationState(const FramebufferAllocationState &) = delete;
        FramebufferAllocationState &operator=(const FramebufferAllocationState &) = delete;
        FramebufferAllocationState(FramebufferAllocationState &&) = delete;
        FramebufferAllocationState &operator=(FramebufferAllocationState &&) = delete;

      private:
        TextureUploadBinding m_texture;
        // TexImage2D(nullptr) allocates storage, not client pixel data. Row
        // length/alignment/skips are immaterial, but a PBO makes nullptr offset 0.
        ClientPixelUnpackBuffer m_unpack_buffer;
        GLboolean m_depth = GL_FALSE;
        GLboolean m_depth_mask = GL_TRUE;
        GLuint m_renderbuffer = 0;
    };
}  // namespace hyprimate::gl
