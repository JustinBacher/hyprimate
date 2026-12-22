#pragma once

#include <array>
#include <cstddef>

#include <GLES3/gl3.h>

#include "PixelTransferState.hpp"

namespace hyprimate::gl {
    // Establishes the error baseline for one scoped operation: discards errors
    // queued before the operation begins (by definition not errors of this
    // operation) so a later glGetError measures only this operation. Bounded: a
    // context that keeps reporting errors never yields a baseline, so the caller
    // fails closed instead of spinning.
    [[nodiscard]] inline bool clear_preexisting_gl_errors() {
        int remaining = 16;
        while (remaining > 0 && glGetError() != GL_NO_ERROR) --remaining;
        return remaining > 0;
    }

    // Initialization uploads provide tightly packed CPU data, not offsets into
    // the compositor PBO, and the pre-existing pixel-unpack state is preserved.
    class ClientPixelUnpack {
      public:
        explicit ClientPixelUnpack(bool volume = false) : M_STATE(volume) {
        }
        ~ClientPixelUnpack() = default;
        ClientPixelUnpack(const ClientPixelUnpack &) = delete;
        ClientPixelUnpack &operator=(const ClientPixelUnpack &) = delete;

      private:
        const ClientPixelUnpackState M_STATE;
    };

    // Hyprland's CPU texture constructor binds and unbinds on the current unit.
    // Restore the real binding without changing its shadowed active-texture state.
    class TextureUploadBinding {
      public:
        TextureUploadBinding() {
            glGetIntegerv(GL_ACTIVE_TEXTURE, &m_active);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_binding);
        }
        ~TextureUploadBinding() {
            glActiveTexture(static_cast<GLenum>(m_active));
            const auto prior = static_cast<GLuint>(m_binding);
            glBindTexture(GL_TEXTURE_2D, prior != 0 && glIsTexture(prior) == GL_TRUE ? prior : 0);
        }
        TextureUploadBinding(const TextureUploadBinding &) = delete;
        TextureUploadBinding &operator=(const TextureUploadBinding &) = delete;
        TextureUploadBinding(TextureUploadBinding &&) = delete;
        TextureUploadBinding &operator=(TextureUploadBinding &&) = delete;

      private:
        GLint m_active = GL_TEXTURE0;
        GLint m_binding = 0;
    };

    // Allocation/upload scopes that bind on the caller's active unit without ever
    // switching units (and without callbacks that could delete the saved binding)
    // only need that unit's binding saved and restored directly: one query, one
    // bind. Use TextureUploadBinding above where the active unit may change or
    // the saved binding may be deleted during the scope.
    class ScopedTextureBinding {
      public:
        ScopedTextureBinding() {
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_binding);
        }
        ~ScopedTextureBinding() {
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(m_binding));
        }
        ScopedTextureBinding(const ScopedTextureBinding &) = delete;
        ScopedTextureBinding &operator=(const ScopedTextureBinding &) = delete;
        ScopedTextureBinding(ScopedTextureBinding &&) = delete;
        ScopedTextureBinding &operator=(ScopedTextureBinding &&) = delete;

      private:
        GLint m_binding = 0;
    };

    // Native mesh rendering samples the source on unit 0 and an optional ICC LUT
    // on unit 8. Sampler objects would override Hyprland's texture parameters.
    class NativeMeshSamplers {
      public:
        NativeMeshSamplers() {
            GLint active = GL_TEXTURE0;
            glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
            for (std::size_t i = 0; i < UNITS.size(); ++i) {
                glActiveTexture(GL_TEXTURE0 + UNITS[i]);
                glGetIntegerv(GL_SAMPLER_BINDING, &m_saved[i]);
                glBindSampler(UNITS[i], 0);
            }
            glActiveTexture(static_cast<GLenum>(active));
        }
        ~NativeMeshSamplers() {
            for (std::size_t i = 0; i < UNITS.size(); ++i) {
                glBindSampler(UNITS[i], static_cast<GLuint>(m_saved[i]));
            }
        }
        NativeMeshSamplers(const NativeMeshSamplers &) = delete;
        NativeMeshSamplers &operator=(const NativeMeshSamplers &) = delete;
        NativeMeshSamplers(NativeMeshSamplers &&) = delete;
        NativeMeshSamplers &operator=(NativeMeshSamplers &&) = delete;

      private:
        static constexpr std::array<GLuint, 2> UNITS{0, 8};
        std::array<GLint, UNITS.size()> m_saved{};
    };

    [[nodiscard]] inline bool framebuffer_attachment_is(
        GLenum attachment, GLuint name, GLenum object_type) {
        GLint attached = 0;
        GLint attached_type = GL_NONE;
        glGetFramebufferAttachmentParameteriv(
            GL_DRAW_FRAMEBUFFER, attachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &attached);
        glGetFramebufferAttachmentParameteriv(
            GL_DRAW_FRAMEBUFFER, attachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &attached_type);
        return static_cast<GLuint>(attached) == name &&
               static_cast<GLenum>(attached_type) == object_type;
    }

    // Construction writes one output and must not publish a texture routed elsewhere.
    [[nodiscard]] inline bool framebuffer_has_single_draw_buffer(GLenum attachment) {
        GLint draw_buffer = GL_NONE;
        glGetIntegerv(GL_DRAW_BUFFER0, &draw_buffer);
        if (static_cast<GLenum>(draw_buffer) != attachment) {
            return false;
        }
        GLint max_draw_buffers = 0;
        glGetIntegerv(GL_MAX_DRAW_BUFFERS, &max_draw_buffers);
        for (GLint index = 1; index < max_draw_buffers; ++index) {
            const GLenum drawBuffer = GL_DRAW_BUFFER0 + static_cast<GLenum>(index);
            glGetIntegerv(drawBuffer, &draw_buffer);
            if (draw_buffer != GL_NONE) {
                return false;
            }
        }
        return true;
    }

    // Hyprland's createTexture returns a wrapper even when its first TexImage2D fails.
    // Only for fresh color-renderable 2D textures: an empty level cannot complete a fresh FBO.
    [[nodiscard]] inline bool has_color_storage(GLuint texture) {
        if (texture == 0) {
            return false;
        }
        GLuint probe = 0;
        glGenFramebuffers(1, &probe);
        if (probe == 0) {
            return false;
        }
        GLint previous = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previous);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, probe);
        glFramebufferTexture2D(
            GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        const bool complete =
            glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        // The caller's binding may already be stale; never rebind a deleted name.
        const auto previousValue = static_cast<GLuint>(previous);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,
            previousValue != 0 && glIsFramebuffer(previousValue) == GL_TRUE ? previousValue : 0);
        glDeleteFramebuffers(1, &probe);
        return complete;
    }

    // A fresh, nonzero texture must be bound. GLES 3.0 sets IMMUTABLE_FORMAT only when
    // storage was actually created; querying the object leaves the caller's error flag alone.
    [[nodiscard]] inline bool allocate_texture_2d(GLenum format, GLsizei width, GLsizei height) {
        glTexStorage2D(GL_TEXTURE_2D, 1, format, width, height);
        GLint immutable = GL_FALSE;
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_IMMUTABLE_FORMAT, &immutable);
        return immutable == GL_TRUE;
    }

    [[nodiscard]] inline bool allocate_texture_3d(
        GLenum format, GLsizei width, GLsizei height, GLsizei depth) {
        glTexStorage3D(GL_TEXTURE_3D, 1, format, width, height, depth);
        GLint immutable = GL_FALSE;
        glGetTexParameteriv(GL_TEXTURE_3D, GL_TEXTURE_IMMUTABLE_FORMAT, &immutable);
        return immutable == GL_TRUE;
    }

    // Fresh storage or growth to different dimensions; framebuffer completeness alone
    // cannot tell an unchanged, smaller attachment from the requested one.
    [[nodiscard]] inline bool allocate_renderbuffer(GLenum format, GLsizei width, GLsizei height) {
        glRenderbufferStorage(GL_RENDERBUFFER, format, width, height);
        GLint allocated_width = 0;
        GLint allocated_height = 0;
        glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_WIDTH, &allocated_width);
        glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_HEIGHT, &allocated_height);
        return width > 0 && height > 0 && allocated_width == width && allocated_height == height;
    }

    // Call only on a fresh buffer or for a change of size. A failed same-size reupload
    // would be indistinguishable from the old data store. Use SubData for existing capacity.
    [[nodiscard]] inline bool allocate_buffer(
        GLenum target, GLsizeiptr bytes, const void *data, GLenum usage) {
        glBufferData(target, bytes, data, usage);
        GLint64 allocated = -1;
        glGetBufferParameteri64v(target, GL_BUFFER_SIZE, &allocated);
        return bytes > 0 && allocated == bytes;
    }
}  // namespace hyprimate::gl
