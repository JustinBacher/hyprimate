#pragma once

#include <array>
#include <utility>

#include <GLES3/gl3.h>

#include "gl/RawGlState.hpp"

namespace hyprimate::gl {
    namespace detail {
        // Shadow that deliberately never touches any host cache: the enclosing
        // caller restores the host's own bindings itself.
        struct SNoShadow {
            void forget_framebuffer(GLuint) const {
            }
            void sync(const SRawGlShadowState &) const {
            }
        };

        [[nodiscard]] inline SRawGlShadowState snapshot_shadow_state() {
            SRawGlShadowState state;
            glGetIntegerv(GL_VIEWPORT, state.viewport.data());
            glGetIntegerv(GL_ACTIVE_TEXTURE, &state.active_texture);
            glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &state.array_buffer);
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &state.draw_framebuffer);
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &state.read_framebuffer);
            glGetIntegerv(GL_BLEND_SRC_RGB, &state.src);
            glGetIntegerv(GL_BLEND_DST_RGB, &state.dst);
            state.scissor = glIsEnabled(GL_SCISSOR_TEST) != GL_FALSE;
            state.stencil = glIsEnabled(GL_STENCIL_TEST) != GL_FALSE;
            state.blend = glIsEnabled(GL_BLEND) != GL_FALSE;
            return state;
        }

        inline GLuint live_object(GLint name, GLboolean (*is_object)(GLuint)) {
            return name != 0 && is_object(static_cast<GLuint>(name)) != GL_FALSE
                       ? static_cast<GLuint>(name)
                       : 0;
        }

        inline void set_enabled(GLenum capability, bool enabled) {
            if (enabled) {
                glEnable(capability);
            } else {
                glDisable(capability);
            }
        }

        // Shared snapshot/registration/synchronization for the minimal scopes.
        // Unlike CRawGlState, this saves only the host-shadowed fields and lets
        // each derived scope raw-bind just the fields its operation touches.
        // The registration zeroes saved framebuffer bindings (and notifies the
        // shadow) when delete_framebuffers destroys them mid-scope, so an
        // exit never rebinds a stale name; names deleted outside that wrapper
        // are caught by the liveness check in sanitize_prior(). The destructor
        // synchronizes the (sanitized) prior snapshot to the host shadow, as
        // CRawGlState::apply_shadow does on exit. Construct and destroy with
        // the owning context current.
        template <class Shadow>
        class CShadowSnapshotScope {
          protected:
            explicit CShadowSnapshotScope(Shadow &shadow)
                : m_shadow(shadow),
                  m_prior(snapshot_shadow_state()),
                  m_framebuffer_registration(this, &CShadowSnapshotScope::invalidate_saved) {
            }
            ~CShadowSnapshotScope() {
                sanitize_prior();
                m_shadow.sync(m_prior);
            }
            CShadowSnapshotScope(const CShadowSnapshotScope &) = delete;
            CShadowSnapshotScope &operator=(const CShadowSnapshotScope &) = delete;
            CShadowSnapshotScope(CShadowSnapshotScope &&) = delete;
            CShadowSnapshotScope &operator=(CShadowSnapshotScope &&) = delete;

            void publish(const SRawGlShadowState &installed) {
                m_shadow.sync(installed);
            }

            void sanitize_prior() {
                const GLint draw = m_prior.draw_framebuffer;
                const GLint read = m_prior.read_framebuffer;
                if (draw != 0 && live_object(draw, glIsFramebuffer) == 0) {
                    m_prior.draw_framebuffer = 0;
                    if (read == draw) m_prior.read_framebuffer = 0;
                    m_shadow.forget_framebuffer(static_cast<GLuint>(draw));
                }
                if (read != 0 && read != draw && live_object(read, glIsFramebuffer) == 0) {
                    m_prior.read_framebuffer = 0;
                    m_shadow.forget_framebuffer(static_cast<GLuint>(read));
                }
            }

            Shadow &m_shadow;
            SRawGlShadowState m_prior;

          private:
            static void invalidate_saved(void *owner, GLuint framebuffer) {
                auto &scope = *static_cast<CShadowSnapshotScope *>(owner);
                if (scope.m_prior.draw_framebuffer == static_cast<GLint>(framebuffer)) {
                    scope.m_prior.draw_framebuffer = 0;
                }
                if (scope.m_prior.read_framebuffer == static_cast<GLint>(framebuffer)) {
                    scope.m_prior.read_framebuffer = 0;
                }
                scope.m_shadow.forget_framebuffer(framebuffer);
            }

            SFramebufferGuardRegistration m_framebuffer_registration;
        };
    }  // namespace detail

    // Binds the given draw (and optionally read) framebuffer only, restoring the
    // prior bindings on exit. The host shadow is synchronized to the installed
    // bindings on entry and to the sanitized prior bindings on exit.
    template <class Shadow>
    class FramebufferBindingScope : public detail::CShadowSnapshotScope<Shadow> {
      public:
        explicit FramebufferBindingScope(Shadow &shadow, GLuint draw_framebuffer)
            : FramebufferBindingScope(shadow, 0, draw_framebuffer, false) {
        }
        FramebufferBindingScope(Shadow &shadow, GLuint read_framebuffer, GLuint draw_framebuffer)
            : FramebufferBindingScope(shadow, read_framebuffer, draw_framebuffer, true) {
        }
        ~FramebufferBindingScope() {
            this->sanitize_prior();
            glBindFramebuffer(
                GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(this->m_prior.draw_framebuffer));
            glBindFramebuffer(
                GL_READ_FRAMEBUFFER, static_cast<GLuint>(this->m_prior.read_framebuffer));
        }
        FramebufferBindingScope(const FramebufferBindingScope &) = delete;
        FramebufferBindingScope &operator=(const FramebufferBindingScope &) = delete;
        FramebufferBindingScope(FramebufferBindingScope &&) = delete;
        FramebufferBindingScope &operator=(FramebufferBindingScope &&) = delete;

      private:
        FramebufferBindingScope(
            Shadow &shadow, GLuint read_framebuffer, GLuint draw_framebuffer, bool bind_read)
            : detail::CShadowSnapshotScope<Shadow>(shadow) {
            auto installed = this->m_prior;
            if (bind_read) {
                installed.read_framebuffer = static_cast<GLint>(read_framebuffer);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, read_framebuffer);
            }
            installed.draw_framebuffer = static_cast<GLint>(draw_framebuffer);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw_framebuffer);
            this->publish(installed);
        }
    };

    // Disables the scissor test (blits and buffer clears must not clip),
    // restoring the prior enable on exit, host-synced in both directions.
    template <class Shadow>
    class ScissorDisabledScope : public detail::CShadowSnapshotScope<Shadow> {
      public:
        explicit ScissorDisabledScope(Shadow &shadow)
            : detail::CShadowSnapshotScope<Shadow>(shadow) {
            detail::set_enabled(GL_SCISSOR_TEST, false);
            auto installed = this->m_prior;
            installed.scissor = false;
            this->publish(installed);
        }
        ~ScissorDisabledScope() {
            detail::set_enabled(GL_SCISSOR_TEST, this->m_prior.scissor);
        }
        ScissorDisabledScope(const ScissorDisabledScope &) = delete;
        ScissorDisabledScope &operator=(const ScissorDisabledScope &) = delete;
        ScissorDisabledScope(ScissorDisabledScope &&) = delete;
        ScissorDisabledScope &operator=(ScissorDisabledScope &&) = delete;
    };

    // Binds one 2D texture on the currently active unit (e.g. for
    // glGenerateMipmap) without switching units. The prior binding is restored
    // on the entry unit on exit, dropped to 0 if its object is gone. Texture
    // bindings are not host-shadowed, so the entry/exit sync only re-asserts
    // the unchanged shadow snapshot, mirroring CRawGlState.
    template <class Shadow>
    class Texture2DBindingScope : public detail::CShadowSnapshotScope<Shadow> {
      public:
        Texture2DBindingScope(Shadow &shadow, GLuint texture)
            : detail::CShadowSnapshotScope<Shadow>(shadow) {
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_texture_2d);
            glBindTexture(GL_TEXTURE_2D, texture);
            this->publish(this->m_prior);
        }
        ~Texture2DBindingScope() {
            glActiveTexture(static_cast<GLenum>(this->m_prior.active_texture));
            glBindTexture(GL_TEXTURE_2D, detail::live_object(m_texture_2d, glIsTexture));
        }
        Texture2DBindingScope(const Texture2DBindingScope &) = delete;
        Texture2DBindingScope &operator=(const Texture2DBindingScope &) = delete;
        Texture2DBindingScope(Texture2DBindingScope &&) = delete;
        Texture2DBindingScope &operator=(Texture2DBindingScope &&) = delete;

      private:
        GLint m_texture_2d = 0;
    };

    // Selects GL_COLOR_ATTACHMENT0 as the read buffer, restoring the prior
    // selection on the still-bound read framebuffer on exit. Not host-shadowed
    // (CRawGlState never saved it either). Raw-only; compose inside a
    // FramebufferBindingScope so the restore runs before bindings change.
    class ReadBufferScope {
      public:
        ReadBufferScope() {
            glGetIntegerv(GL_READ_BUFFER, &m_buffer);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
        }
        ~ReadBufferScope() {
            GLint bound = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &bound);
            if (detail::live_object(bound, glIsFramebuffer) != 0) {
                glReadBuffer(static_cast<GLenum>(m_buffer));
            }
        }
        ReadBufferScope(const ReadBufferScope &) = delete;
        ReadBufferScope &operator=(const ReadBufferScope &) = delete;
        ReadBufferScope(ReadBufferScope &&) = delete;
        ReadBufferScope &operator=(ReadBufferScope &&) = delete;

      private:
        GLint m_buffer = 0;
    };

    // Enables all color writes (buffer clears must not be masked), restoring
    // the prior writemask on exit. Raw-only like CRawGlState's color-mask
    // restore; indexed masks beyond draw buffer 0 are not touched.
    class ColorMaskScope {
      public:
        ColorMaskScope() {
            const auto &caps = current_raw_gl_capabilities();
            if (caps.indexed.any()) {
                m_indexed = caps.entry_points.mask_slot;
                if (!m_indexed) return;
                std::array<GLint, 4> saved{};
                glGetIntegeri_v(GL_COLOR_WRITEMASK, 0, saved.data());
                for (std::size_t i = 0; i < saved.size(); ++i) m_mask[i] = saved[i] != 0;
            } else {
                glGetBooleanv(GL_COLOR_WRITEMASK, m_mask.data());
            }
            set(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            m_active = true;
        }
        ~ColorMaskScope() {
            if (m_active) set(m_mask[0], m_mask[1], m_mask[2], m_mask[3]);
        }
        [[nodiscard]] explicit operator bool() const noexcept {
            return m_active;
        }
        ColorMaskScope(const ColorMaskScope &) = delete;
        ColorMaskScope &operator=(const ColorMaskScope &) = delete;
        ColorMaskScope(ColorMaskScope &&) = delete;
        ColorMaskScope &operator=(ColorMaskScope &&) = delete;

      private:
        void set(GLboolean r, GLboolean g, GLboolean b, GLboolean a) const {
            if (m_indexed)
                m_indexed(0, r, g, b, a);
            else
                glColorMask(r, g, b, a);
        }
        SIndexedEntryPoints::Mask m_indexed = nullptr;
        std::array<GLboolean, 4> m_mask{};
        bool m_active = false;
    };
}  // namespace hyprimate::gl
